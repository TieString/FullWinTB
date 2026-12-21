#include "taskbar_text_ink.h"

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <algorithm>
#include <utility>

namespace fullwintb::appearance {
namespace xaml = winrt::Windows::UI::Xaml;
namespace animation = xaml::Media::Animation;

void TaskbarTextInk::Apply(Entry& entry, Ink ink) noexcept try {
    const auto target = entry.glyph.get();
    if (!target) return;
    const auto property = target.try_as<xaml::Controls::TextBlock>()
        ? xaml::Controls::TextBlock::ForegroundProperty() : xaml::Controls::IconElement::ForegroundProperty();
    if (entry.watch) {
        target.UnregisterPropertyChangedCallback(property, std::exchange(entry.watch, 0));
    }
    if (entry.foreground) {
        entry.foreground.Stop();
        entry.foreground = nullptr;
    }
    if (ink == Ink::system || !target.IsLoaded()) return;
    const auto brush = target.GetValue(property).try_as<xaml::Media::SolidColorBrush>();
    if (!brush) return;
    const auto color = brush.Color();
    if (!color.A || std::max({color.R, color.G, color.B}) - std::min({color.R, color.G, color.B}) > 16) return;

    // A single held value leaves the local binding and the shared system
    // brush intact. Stop reveals the current system value, even after a theme change.
    const std::uint8_t shade = ink == Ink::white ? 255 : 0;
    animation::DiscreteObjectKeyFrame key;
    key.KeyTime({{}});
    const xaml::Media::SolidColorBrush tint{{color.A, shade, shade, shade}};
    key.Value(tint);
    animation::ObjectAnimationUsingKeyFrames value;
    value.KeyFrames().Append(key);
    animation::Storyboard::SetTarget(value, target);
    animation::Storyboard::SetTargetProperty(value, L"Foreground");
    animation::Storyboard hold;
    hold.Children().Append(value);
    hold.Begin();
    entry.foreground = std::move(hold);
    // Template bindings can replace a held value when Windows updates a glyph.
    // Ignore our own keyframe and remove the watch before stopping the hold.
    entry.watch = target.RegisterPropertyChangedCallback(property,
        [this, id = entry.id, tint](const auto& sender, const auto& changed) noexcept {
            try {
                if (sender.GetValue(changed) != tint) Refresh(id);
            } catch (const winrt::hresult_error&) {}
        });
} catch (const winrt::hresult_error&) {
    // The shell can discard the visual while changing the layout.
}

void TaskbarTextInk::Track(std::uint64_t id, IconGroup group, const Element& glyph) {
    if (entries_.size() >= 256 ||
        std::any_of(entries_.begin(), entries_.end(), [id](const Entry& item) { return item.id == id; })) return;
    entries_.push_back({id, group, winrt::make_weak(glyph)});
    auto& entry = entries_.back();
    if (glyph.IsLoaded()) Apply(entry, Wanted(group));
    else entry.loaded = glyph.Loaded([this, id](const auto&, const auto&) { Refresh(id); });
}

void TaskbarTextInk::Refresh(std::uint64_t id) {
    for (auto& entry : entries_) {
        if (entry.id == id) {
            Apply(entry, Wanted(entry.group));
            break;
        }
    }
}

void TaskbarTextInk::Forget(std::uint64_t id) noexcept try {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [id](const Entry& item) { return item.id == id; });
    if (found == entries_.end()) return;
    Entry removed = std::move(*found);
    entries_.erase(found);
    Apply(removed, Ink::system);
    if (const auto glyph = removed.glyph.get(); glyph && removed.loaded) glyph.Loaded(removed.loaded);
} catch (const winrt::hresult_error&) {}

void TaskbarTextInk::SetInk(Ink apps, Ink notification) {
    if (apps == apps_ && notification == notification_) return;
    const auto previousApps = std::exchange(apps_, apps);
    const auto previousNotification = std::exchange(notification_, notification);
    for (auto& entry : entries_) {
        const auto previous = entry.group == IconGroup::apps ? previousApps : previousNotification;
        if (Wanted(entry.group) != previous) Apply(entry, Wanted(entry.group));
    }
}

} // namespace fullwintb::appearance
