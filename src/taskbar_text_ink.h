#pragma once

#include "taskbar_layout.h"

#include <unknwn.h>
#undef GetCurrentTime
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Media.Animation.h>
#include <vector>

namespace fullwintb::appearance {

class TaskbarTextInk {
    using Element = winrt::Windows::UI::Xaml::FrameworkElement;
    struct Entry {
        std::uint64_t id;
        IconGroup group;
        winrt::weak_ref<Element> glyph;
        winrt::event_token loaded{};
        std::int64_t watch = 0;
        winrt::Windows::UI::Xaml::Media::Animation::Storyboard foreground{nullptr};
    };
    std::vector<Entry> entries_;
    Ink apps_ = Ink::system;
    Ink notification_ = Ink::system;
    Ink Wanted(IconGroup group) const { return group == IconGroup::apps ? apps_ : notification_; }
    void Refresh(std::uint64_t id);
    void Apply(Entry& entry, Ink ink) noexcept;

public:
    void Track(std::uint64_t id, IconGroup group, const Element& glyph);
    void Forget(std::uint64_t id) noexcept;
    void SetInk(Ink apps, Ink notification);
};

} // namespace fullwintb::appearance
