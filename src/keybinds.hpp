#pragma once

#include <Geode/utils/Keyboard.hpp>
#include <array>
#include <functional>
#include <optional>
#include <string_view>

namespace keybinds {
    using Action = std::function<bool()>;
    enum class Group { Practice, Assists, Analysis, Progress, Replay, Creator, Visuals, Settings };
    inline constexpr std::array groupNames{
        "Practice", "Assists", "Analysis", "Progress", "Replay", "Creator", "Visuals", "Settings",
    };

    constexpr const char* groupName(Group group) {
        return groupNames[static_cast<std::size_t>(group)];
    }

    void setMenuOpener(void (*open)());
    void add(Group group, std::string_view id, std::string_view name, Action action, geode::Keybind fallback = {},
        bool inPhoto = false, Action state = {});
    void addPopup(Group group, const char* id, const char* name, Action available = {});
    bool requestPopup(const char* id, Group group);
    std::optional<Group> requestedGroup();
    bool takePopup(std::string_view id);
    void edit(std::string_view id);
    void cancel();
    bool handle(geode::KeyboardInputData& event, bool menuOpen, bool inputBlocked, bool photoOpen);
    void draw();
    bool drawSearch(float leftInset);
    bool drawFavorites();
}
