#include "taskbar_icon_ink.h"
#include "icon_ink.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Xaml.Hosting.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Media.Imaging.h>
#include <chrono>
#include <utility>

namespace fullwintb::appearance {
namespace {

using winrt::Windows::UI::Core::CoreDispatcherPriority;
using winrt::Windows::UI::Xaml::DispatcherTimer;
using winrt::Windows::UI::Xaml::Hosting::ElementCompositionPreview;
using winrt::Windows::UI::Xaml::Media::Imaging::RenderTargetBitmap;
using winrt::Windows::UI::Xaml::Media::Imaging::WriteableBitmap;

constexpr int probeSize = 32;

bool CanSample(const winrt::Windows::UI::Xaml::Controls::Image& image) {
    return image && image.IsLoaded() && image.Source() && image.ActualWidth() >= 1 && image.ActualHeight() >= 1;
}

Ink ReadWritableIcon(const WriteableBitmap& bitmap) {
    constexpr int maxIconSize = 256;
    const int width = bitmap.PixelWidth();
    const int height = bitmap.PixelHeight();
    if (width <= 0 || height <= 0 || width > maxIconSize || height > maxIconSize) return Ink::system;
    const auto bytes = static_cast<std::size_t>(width) * height * 4;
    const auto pixels = bitmap.PixelBuffer();
    if (!pixels || pixels.Capacity() < bytes) return Ink::system;
    return ClassifyIconInk({pixels.data(), bytes});
}

} // namespace

TaskbarIconInk::Entry* TaskbarIconInk::Find(std::uint64_t id) {
    const auto found = std::find_if(entries_.begin(), entries_.end(),
                                   [id](const Entry& entry) { return entry.id == id; });
    return found == entries_.end() ? nullptr : &*found;
}

void TaskbarIconInk::Track(std::uint64_t id, IconGroup group, const Image& image) {
    if (Find(id) || entries_.size() >= 256) return;
    entries_.push_back(Entry{id, group, winrt::make_weak(image)});
    auto& entry = entries_.back();
    try {
        const auto changed = [this, id](const auto&, const auto&) { ContentChanged(id); };
        entry.sourceWatch = image.RegisterPropertyChangedCallback(Image::SourceProperty(), changed);
        entry.opened = image.ImageOpened(changed);
        entry.failed = image.ImageFailed(changed);
        entry.loaded = image.Loaded(changed);
    } catch (...) {
        Forget(id);
        throw;
    }
    ScheduleScan();
}

void TaskbarIconInk::Forget(std::uint64_t id) noexcept try {
    const auto found = std::find_if(entries_.begin(), entries_.end(),
                                   [id](const Entry& entry) { return entry.id == id; });
    if (found == entries_.end()) return;
    Entry entry = std::move(*found);
    entries_.erase(found);
    RemoveTint(entry);
    if (const auto image = entry.image.get()) {
        if (entry.opened) image.ImageOpened(entry.opened);
        if (entry.failed) image.ImageFailed(entry.failed);
        if (entry.loaded) image.Loaded(entry.loaded);
        if (entry.sourceWatch)
            image.UnregisterPropertyChangedCallback(Image::SourceProperty(), entry.sourceWatch);
    }
} catch (...) {
    // The visual can already have been destroyed by Explorer.
}

void TaskbarIconInk::SetInk(Ink apps, Ink notification) {
    if (apps_ == apps && notification_ == notification) return;
    const auto previousApps = std::exchange(apps_, apps);
    const auto previousNotification = std::exchange(notification_, notification);
    for (auto& entry : entries_) {
        const auto previous = entry.group == IconGroup::apps ? previousApps : previousNotification;
        // A new tint must be based on the current icon, even when the shell
        // has reused the same source object since we last sampled it.
        if (entry.natural != Ink::system && Wanted(entry.group) != previous) Invalidate(entry);
    }
    ScheduleScan();
}

void TaskbarIconInk::Invalidate(Entry& entry) noexcept {
    RemoveTint(entry);
    entry.natural = Ink::system;
    ++entry.revision;
    entry.pending = true;
}

void TaskbarIconInk::ContentChanged(std::uint64_t id) noexcept {
    if (auto* entry = Find(id)) {
        Invalidate(*entry);
        ScheduleScan();
    }
}

void TaskbarIconInk::ScheduleScan() noexcept try {
    if (scanning_ || scanQueued_) return;
    for (const auto& entry : entries_) {
        if (!entry.pending || Wanted(entry.group) == Ink::system) continue;
        const auto image = entry.image.get();
        if (!CanSample(image)) continue;
        scanQueued_ = true;
        image.Dispatcher().RunAsync(CoreDispatcherPriority::Low, [this, id = entry.id] {
            scanQueued_ = false;
            if (scanning_) return;
            try {
                if (auto* item = Find(id); item && item->pending && Wanted(item->group) != Ink::system) {
                    if (const auto current = item->image.get(); CanSample(current)) {
                        item->pending = false;
                        scanning_ = true;
                        Scan(item->id, item->revision, current);
                        return;
                    }
                }
            } catch (...) {
                scanning_ = false;
            }
            ScheduleScan();
        });
        return;
    }
} catch (...) {
    scanQueued_ = false;
}

winrt::fire_and_forget TaskbarIconInk::Scan(std::uint64_t id, unsigned revision, Image image) {
    Ink natural = Ink::system;
    Ink wanted = Ink::system;
    winrt::Windows::UI::Xaml::Media::ImageSource source{nullptr};
    try {
        const auto* entry = Find(id);
        if (entry) wanted = Wanted(entry->group);
        source = image.Source();
        const auto root = image.XamlRoot();
        const double scale = root ? std::max(1.0, root.RasterizationScale()) : 1.0;
        // XAML expresses the render request in effective pixels.
        const int size = std::max(1, static_cast<int>(probeSize / scale));
        Ink first = Ink::system;
        // Image assignment and compositor readback are asynchronous. Confirm
        // a neutral result once more after XAML can present any pending update.
        for (unsigned sample = 0; sample < 2; ++sample) {
            entry = Find(id);
            if (!entry || entry->revision != revision || Wanted(entry->group) != wanted ||
                !source || image.Source() != source || ElementCompositionPreview::GetElementChildVisual(image)) break;
            RenderTargetBitmap bitmap;
            co_await bitmap.RenderAsync(image, size, size);
            const auto pixels = co_await bitmap.GetPixelsAsync();
            if (!pixels || pixels.Length() > probeSize * probeSize * 4) break;
            const auto measured = ClassifyIconInk({pixels.data(), pixels.Length()});
            if (measured == Ink::system) break;
            if (sample) {
                if (measured == first) natural = measured;
            } else {
                first = measured;
                co_await winrt::resume_foreground(image.Dispatcher(), CoreDispatcherPriority::Low);
            }
        }
    } catch (...) {
        // A source can disappear while Explorer rebuilds the taskbar.
    }
    scanning_ = false;
    try {
        if (auto* entry = Find(id); entry && entry->revision == revision && entry->image.get() == image &&
            source && image.Source() == source) {
            if (Wanted(entry->group) != wanted) entry->pending = true;
            else {
                entry->natural = natural;
                Paint(*entry);
            }
        }
    } catch (...) {
        // The icon may have been recycled while its pixels were being read.
    }
    ScheduleScan();
}

void TaskbarIconInk::RemoveTint(Entry& entry) noexcept try {
    if (!entry.tint) return;
    // An unlinked hand-in visual can still be present in the compositor.
    entry.tint.Opacity(0);
    const auto image = entry.image.get();
    if (image && ElementCompositionPreview::GetElementChildVisual(image) == entry.tint)
        ElementCompositionPreview::SetElementChildVisual(image, nullptr);
    entry.tint = nullptr;
} catch (...) {
    entry.tint = nullptr;
}

void TaskbarIconInk::Paint(Entry& entry) noexcept try {
    const auto wanted = Wanted(entry.group);
    if (wanted == Ink::system || entry.natural == Ink::system || entry.natural == wanted) {
        RemoveTint(entry);
        return;
    }
    const auto image = entry.image.get();
    if (entry.tint || !image || ElementCompositionPreview::GetElementChildVisual(image)) return;
    const auto bitmap = image.Source().try_as<WriteableBitmap>();
    if (bitmap && ReadWritableIcon(bitmap) != entry.natural) {
        entry.natural = Ink::system;
        return;
    }
    const auto mask = image.GetAlphaMask();
    if (!mask) return;
    const auto compositor = ElementCompositionPreview::GetElementVisual(image).Compositor();
    const std::uint8_t shade = wanted == Ink::white ? 255 : 0;
    const auto brush = compositor.CreateMaskBrush();
    brush.Source(compositor.CreateColorBrush({255, shade, shade, shade}));
    brush.Mask(mask);
    const auto visual = compositor.CreateSpriteVisual();
    visual.RelativeSizeAdjustment({1.0f, 1.0f});
    visual.Brush(brush);
    ElementCompositionPreview::SetElementChildVisual(image, visual);
    entry.tint = visual;
    if (bitmap) WatchBitmapChanges();
} catch (...) {
    RemoveTint(entry);
}

void TaskbarIconInk::WatchBitmapChanges() {
    if (!bitmapTimer_) {
        DispatcherTimer timer;
        timer.Interval(std::chrono::seconds(1));
        bitmapTick_ = timer.Tick(winrt::auto_revoke, [this](const auto&, const auto&) { CheckTintedBitmaps(); });
        bitmapTimer_ = std::move(timer);
    }
    if (!bitmapTimer_.IsEnabled()) bitmapTimer_.Start();
}

void TaskbarIconInk::CheckTintedBitmaps() noexcept try {
    // WriteableBitmap can update its pixels without changing Image.Source.
    // Check only tinted bitmaps and read their small source buffers directly.
    bool stillNeeded = false;
    for (auto& entry : entries_) {
        if (!entry.tint) continue;
        try {
            const auto image = entry.image.get();
            if (!image) {
                RemoveTint(entry);
                continue;
            }
            const auto bitmap = image.Source().try_as<WriteableBitmap>();
            if (!bitmap) continue;
            if (ReadWritableIcon(bitmap) == entry.natural) {
                stillNeeded = true;
                continue;
            }
        } catch (...) {
            // The pixels or the image can disappear during a shell layout change.
        }
        RemoveTint(entry);
        entry.natural = Ink::system;
    }
    if (!stillNeeded) bitmapTimer_.Stop();
} catch (...) {
}

} // namespace fullwintb::appearance
