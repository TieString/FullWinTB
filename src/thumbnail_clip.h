#pragma once

#include "geometry.h"
#include <memory>

namespace fullwintb::appearance {

// The modern flyout lives on a monitor-sized island. Its window region clips
// both the XAML thumbnail and pointer input, independently of Translation.
class ThumbnailClip {
    using Region = std::unique_ptr<std::remove_pointer_t<HRGN>, decltype(&DeleteObject)>;
    HWND window_ = nullptr;
    Region original_{nullptr, DeleteObject};
    Region applied_{nullptr, DeleteObject};

    static Region Read(HWND window) {
        Region region(CreateRectRgn(0, 0, 0, 0), DeleteObject);
        if (region && GetWindowRgn(window, region.get()) <= NULLREGION) region.reset();
        return region;
    }

    static Region Copy(HRGN source) {
        Region copy(CreateRectRgn(0, 0, 0, 0), DeleteObject);
        if (copy && CombineRgn(copy.get(), source, nullptr, RGN_COPY) == ERROR) copy.reset();
        return copy;
    }

public:
    static bool CanBind(HWND window, const RECT& nativeFrame) {
        if (!IsWindowVisible(window)) return false;
        const auto current = Read(window);
        RECT bounds{};
        return current && GetRgnBox(current.get(), &bounds) != ERROR && Overlaps(bounds, nativeFrame);
    }

    void Restore() {
        if (window_ && applied_ && original_ && IsWindow(window_)) {
            const auto current = Read(window_);
            if (current && EqualRgn(current.get(), applied_.get()) &&
                SetWindowRgn(window_, original_.get(), FALSE)) original_.release();
        }
        window_ = nullptr;
        original_.reset();
        applied_.reset();
    }

    void Move(HWND window, const RECT& nativeFrame, LONG dx, LONG dy) {
        if (window_ && window_ != window) Restore();
        if (!dx && !dy) return Restore();
        auto current = Read(window);
        if (!current) return;
        if (!applied_ || !EqualRgn(current.get(), applied_.get())) {
            // Explorer can replace its region on hover, layout or dismissal.
            // Never move a stale or unrelated popup sharing this island.
            RECT bounds{};
            if (GetRgnBox(current.get(), &bounds) == ERROR || !Overlaps(bounds, nativeFrame)) return;
            original_ = std::move(current);
            applied_.reset();
            window_ = window;
        }
        auto target = Copy(original_.get());
        if (!target || OffsetRgn(target.get(), dx, dy) == ERROR ||
            (applied_ && EqualRgn(target.get(), applied_.get()))) return;
        auto owned = Copy(target.get());
        if (owned && SetWindowRgn(window, owned.get(), FALSE)) {
            owned.release();
            applied_ = std::move(target);
        }
    }
};

} // namespace fullwintb::appearance
