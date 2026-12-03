#include "keybinds.hpp"
#include "game_settings.hpp"

#include <Geode/Geode.hpp>
#include <Geode/Enums.hpp>
#include <Geode/binding/GJKeybindManager.hpp>
#include <imgui.h>
#include <algorithm>
#include <optional>
#include <ranges>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace geode::prelude;

namespace {
using keybinds::Group;

struct Binding {
    Group group;
    std::string id;
    std::string name;
    keybinds::Action action;
    keybinds::Action state;
    Keybind key;
    bool inPhoto;
};

constexpr std::string_view menuId = "menu";
constexpr std::string_view favoritesId = "favorites";
constexpr char favoritesKey[] = "favorite_actions";
std::vector<Binding> bindings;
std::string capture;
std::optional<Keybind> modifierCandidate;
std::optional<Keybind> conflict;
std::unordered_set<enumKeyCodes> consumed;
const char* popup = nullptr;
std::optional<Group> popupGroup;
bool openEditor = false;
bool editingFavorites = false;
ImGuiTextFilter menuSearch;
std::vector<size_t> menuMatches;
bool menuSearchDirty = true;
std::string unavailableSearchAction;
void (*openMenu)() = nullptr;

Binding* findId(std::string_view id) {
    const auto it = std::ranges::find(bindings, id, &Binding::id);
    return it == bindings.end() ? nullptr : &*it;
}

Binding* findKey(const Keybind& key) {
    if (key.key == KEY_None) return nullptr;
    const auto it = std::ranges::find(bindings, key, &Binding::key);
    return it == bindings.end() ? nullptr : &*it;
}

bool canFavorite(const Binding& item) {
    return item.id != menuId && item.id != favoritesId && (!item.inPhoto || item.id == "photo_mode");
}

std::vector<std::string> loadFavorites() {
    auto items = Mod::get()->getSavedValue<std::vector<std::string>>(favoritesKey,
        {"noclip", "hitboxes", "photo_mode", "startpos_list"});
    std::unordered_set<std::string> seen;
    std::erase_if(items, [&](const std::string& id) {
        const auto* item = findId(id);
        return !item || !canFavorite(*item) || !seen.insert(id).second;
    });
    return items;
}

bool isModifier(enumKeyCodes key) {
    return (key >= KEY_LeftShift && key <= KEY_RightMenu) || key == KEY_Shift || key == KEY_Control
        || key == KEY_Alt || key == KEY_LeftWindowsKey || key == KEY_RightWindowsKey;
}

void saveKey(Binding& item, const Keybind& key) {
    item.key = key;
    Mod::get()->setSavedValue("bind_" + item.id, key);
}

void cancelCapture() {
    capture.clear();
    conflict.reset();
    modifierCandidate.reset();
}

void assignKey(const Keybind& key, bool resolveConflict = false) {
    auto* target = findId(capture);
    if (!target || (target->id == menuId && key.key == KEY_None)) return;
    auto* other = findKey(key);
    if (other && other != target) {
        if (!resolveConflict || (other->id == menuId && target->key.key == KEY_None)) {
            conflict = key;
            return;
        }
        saveKey(*other, target->key);
    }
    saveKey(*target, key);
    cancelCapture();
}

void drawOriginal(ImGuiTextFilter& filter) {
    using enum GJActionID;
    constexpr std::pair<GJActionID, const char*> actions[] = {
        {Player1Jump, "Jump"}, {Player1Left, "Move left"}, {Player1Right, "Move right"},
        {Pause, "Pause / resume"}, {Retry, "Retry"}, {FullReset, "Restart from beginning"},
        {TogglePracticeMode, "Practice mode"}, {PlaceCheckpoint, "Place checkpoint"},
        {DeleteCheckpoint, "Remove checkpoint"}, {ToggleAutoCheckpoints, "Auto checkpoints"},
        {Player2Jump, "Player 2 jump"}, {Player2Left, "Player 2 move left"}, {Player2Right, "Player 2 move right"},
    };
    const auto edit = [](int action, int chord = 0) {
        cancelCapture();
        gameSettings::editKeybind(action, chord);
    };
    auto* manager = GJKeybindManager::sharedState();
    ImGui::SeparatorText("Original Geometry Dash");
    if (ImGui::Button("All original keybinds")) edit(0);
    if (!ImGui::BeginTable("##original-binds", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 0.60f);
    ImGui::TableSetupColumn("Binding", ImGuiTableColumnFlags_WidthStretch, 0.40f);
    for (const auto& [action, title] : actions) {
        if (!filter.PassFilter(title)) continue;
        const int id = static_cast<int>(action);
        ImGui::PushID(id);
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(title);
        ImGui::TableNextColumn();
        if (ImGui::SmallButton("+")) edit(id);
        ImGui::SetItemTooltip("Add a shortcut in Geometry Dash's editor");
        for (const int chord : manager->globalChordsForAction(id)) {
            if (GJKeybindManager::isControllerChord(chord)) continue;
            ImGui::SameLine();
            ImGui::PushID(chord);
            const auto text = GJKeybindManager::chordToString(chord);
            if (ImGui::SmallButton(text.c_str())) edit(id, chord);
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    ImGui::EndTable();
}

void drawCustom(ImGuiTextFilter& filter) {
    ImGui::SeparatorText("GD Menu");
    for (std::size_t index = 0; index < keybinds::groupNames.size(); ++index) {
        const auto group = static_cast<Group>(index);
        const auto* name = keybinds::groupName(group);
        auto visible = bindings | std::views::filter([&](const Binding& item) {
            return item.group == group && filter.PassFilter(item.name.c_str());
        });
        if (visible.empty()) continue;
        ImGui::TextDisabled("%s", name);
        ImGui::PushID(name);
        if (ImGui::BeginTable("##mod-binds", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 0.60f);
            ImGui::TableSetupColumn("Binding", ImGuiTableColumnFlags_WidthStretch, 0.40f);
            for (const auto& item : visible) {
                ImGui::PushID(item.id.c_str());
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(item.name.c_str());
                ImGui::TableNextColumn();
                const auto key = capture == item.id ? "Press..." : item.key.key == KEY_None ? "Unbound" : item.key.toString();
                if (ImGui::SmallButton((key + "###bind").c_str())) {
                    cancelCapture();
                    capture = item.id;
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
    }
}

} // namespace

void keybinds::setMenuOpener(void (*open)()) { openMenu = open; }

void keybinds::add(Group group, std::string_view id, std::string_view name, Action action, Keybind fallback, bool inPhoto, Action state) {
    if (findId(id)) return;
    if (findKey(fallback)) fallback = {};
    auto key = Mod::get()->getSavedValue<Keybind>("bind_" + std::string(id), fallback);
    if (id == menuId && (key.key == KEY_None || key.key == KEY_Unknown)) key = fallback;
    bindings.push_back({group, std::string(id), std::string(name), std::move(action), std::move(state), key, inPhoto});
    menuSearchDirty = true;
}

void keybinds::addPopup(Group group, const char* id, const char* name, Action available) {
    add(group, id, name, [id, group, available = std::move(available)] {
        return (!available || available()) && requestPopup(id, group);
    });
}

bool keybinds::requestPopup(const char* id, Group group) {
    if (!openMenu) return false;
    menuSearch.Clear();
    menuSearchDirty = true;
    unavailableSearchAction.clear();
    popup = id;
    popupGroup = group;
    openMenu();
    return true;
}

std::optional<keybinds::Group> keybinds::requestedGroup() { return popupGroup; }

bool keybinds::takePopup(std::string_view id) {
    if (!popup || id != popup) return false;
    popup = nullptr;
    popupGroup.reset();
    return true;
}

void keybinds::edit(std::string_view id) {
    if (!findId(id)) return;
    cancelCapture();
    capture = id;
    openEditor = true;
}

void keybinds::cancel() {
    cancelCapture();
    popup = nullptr;
    popupGroup.reset();
    openEditor = false;
    editingFavorites = false;
    menuSearch.Clear();
    menuSearchDirty = true;
    unavailableSearchAction.clear();
}

bool keybinds::handle(KeyboardInputData& event, bool menuOpen, bool inputBlocked, bool photoOpen) {
    using enum KeyboardInputData::Action;
    if (!event.native.code || event.key == KEY_None || event.key == KEY_Unknown) return false;

    const auto allowed = [&](const Binding* item) {
        return item && (!menuOpen || item->id == menuId
            || (!photoOpen && item->id == favoritesId) || (photoOpen && item->inPhoto));
    };
    const bool typing = menuOpen && ImGui::GetCurrentContext() && ImGui::GetIO().WantTextInput;
    if (event.action == Release) {
        const bool eat = consumed.erase(event.key) != 0;
        if (modifierCandidate && event.key == modifierCandidate->key) {
            const auto key = *modifierCandidate;
            modifierCandidate.reset();
            if (!inputBlocked) {
                if (!capture.empty()) assignKey(key);
                else if (auto* item = findKey(key); !typing && allowed(item)) item->action();
            }
        }
        return eat;
    }
    if (event.action == Repeat) return consumed.contains(event.key);
    consumed.erase(event.key);
    modifierCandidate.reset();
    if (inputBlocked) return false;

    const Keybind key{event.key, event.modifiers};
    if (!capture.empty()) {
        consumed.insert(event.key);
        if (isModifier(event.key)) modifierCandidate = key;
        else assignKey(key);
        return true;
    }
    if (typing) return false;
    auto* item = findKey(key);
    if (!allowed(item)) return false;
    if (isModifier(event.key)) modifierCandidate = key;
    else if (!item->action()) return false;
    consumed.insert(event.key);
    return true;
}

void keybinds::draw() {
    constexpr char title[] = "Keybinds###gdmenu-bindings";
    if (ImGui::Button("Keybinds") || openEditor) ImGui::OpenPopup(title);
    openEditor = false;
    if (!ImGui::IsPopupOpen(title)) return;
    const auto size = ImGui::GetIO().DisplaySize;
    const auto font = std::max(13.f, ImGui::GetFontSize());
    ImGui::PushFont(nullptr, font / ImGui::GetStyle().FontScaleMain);
    ImGui::SetNextWindowSize({std::min(size.x - 12.f, font * 43.f), std::min(size.y - 12.f, font * 36.f)}, ImGuiCond_Appearing);
    bool open = true;
    if (!ImGui::BeginPopupModal(title, &open, ImGuiWindowFlags_NoSavedSettings)) {
        cancelCapture();
        ImGui::PopFont();
        return;
    }

    static ImGuiTextFilter filter;
    filter.Draw("Search", font * 16.f);
    if (auto* target = findId(capture)) {
        ImGui::TextWrapped("Press a key or combination for %s.", target->name.c_str());
        if (ImGui::Button("Cancel##capture")) cancelCapture();
        if (target->id != menuId) {
            ImGui::SameLine();
            if (ImGui::Button("Clear binding")) assignKey({});
        }
        if (conflict) {
            if (const auto* other = findKey(*conflict)) {
                ImGui::TextWrapped("%s is bound to %s.", conflict->toString().c_str(), other->name.c_str());
                if (other->id == menuId && target->key.key == KEY_None) {
                    ImGui::TextUnformatted("Change the menu shortcut first.");
                } else if (ImGui::Button(target->key.key == KEY_None ? "Replace binding" : "Swap bindings")) {
                    const Keybind key = *conflict;
                    assignKey(key, true);
                }
            }
        }
    }

    if (ImGui::BeginChild("##bind-list")) {
        drawOriginal(filter);
        drawCustom(filter);
    }
    ImGui::EndChild();
    ImGui::EndPopup();
    ImGui::PopFont();
}

bool keybinds::drawSearch(float leftInset) {
    ImGui::SetNextItemWidth(std::min(ImGui::GetContentRegionAvail().x, ImGui::GetFontSize() * 22.f));
    if (ImGui::InputTextWithHint("##menu-search", "Search menu", menuSearch.InputBuf,
            sizeof(menuSearch.InputBuf), ImGuiInputTextFlags_EscapeClearsAll)) {
        menuSearch.Build();
        menuSearchDirty = true;
        unavailableSearchAction.clear();
    }
    if (!menuSearch.IsActive()) return false;
    ImGui::SameLine();
    if (ImGui::Button("Clear##search")) {
        menuSearch.Clear();
        menuSearchDirty = true;
        unavailableSearchAction.clear();
        return false;
    }

    if (std::exchange(menuSearchDirty, false)) {
        menuMatches.clear();
        for (size_t i = 0; i < groupNames.size(); ++i) {
            const auto group = static_cast<Group>(i);
            const bool matchGroup = menuSearch.PassFilter(groupName(group));
            for (size_t index = 0; index < bindings.size(); ++index) {
                const auto& item = bindings[index];
                if (item.group != group || !canFavorite(item)) continue;
                if (matchGroup || menuSearch.PassFilter(item.name.c_str()) || menuSearch.PassFilter(item.id.c_str())) {
                    menuMatches.push_back(index);
                }
            }
        }
    }

    ImGui::SetCursorPosX(leftInset);
    if (ImGui::BeginChild("##menu-search-results", {-leftInset, 0.f}, ImGuiChildFlags_Borders)) {
        std::optional<Group> previousGroup;
        for (const auto index : menuMatches) {
            const auto& item = bindings[index];
            if (previousGroup != item.group) ImGui::SeparatorText(groupName(item.group));
            previousGroup = item.group;
            ImGui::PushID(item.id.c_str());
            const bool on = item.state && item.state();
            const auto label = item.name + (item.state ? (on ? "  [On]" : "  [Off]") : "") + "###action";
            if (ImGui::Selectable(label.c_str(), on)) {
                unavailableSearchAction = item.action() ? std::string{} : item.id;
            }
            if (unavailableSearchAction == item.id) ImGui::SetItemTooltip("Unavailable here");
            else if (item.key.key != KEY_None) ImGui::SetItemTooltip("%s", item.key.toString().c_str());
            ImGui::PopID();
            if (!menuSearch.IsActive()) break;
        }
        if (menuMatches.empty()) ImGui::TextDisabled("No matching actions");
    }
    ImGui::EndChild();
    return true;
}

bool keybinds::drawFavorites() {
    static auto items = loadFavorites();
    auto& editing = editingFavorites;
    const auto& display = ImGui::GetIO().DisplaySize;
    const float font = std::max(ImGui::GetFontSize(), std::clamp(display.y / 62.f, 16.f, 24.f));
    ImGui::PushFont(nullptr, font / ImGui::GetStyle().FontScaleMain);
    const float width = std::min(display.x - 16.f, 20.f * ImGui::GetFontSize());
    ImGui::SetNextWindowPos({display.x * 0.5f, display.y * 0.37f}, ImGuiCond_Appearing, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({width, 0.f}, ImGuiCond_Always);
    bool open = true;
    bool changed = false;

    if (ImGui::Begin("Favorites", &open, ImGuiWindowFlags_AlwaysAutoResize
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse)) {
        if (ImGui::Button(editing ? "Done" : "Edit favorites")) editing = !editing;
        const float row = editing ? ImGui::GetFrameHeightWithSpacing() : ImGui::GetTextLineHeightWithSpacing();
        const float height = std::min(display.y * 0.49f, row * std::max<size_t>(1, items.size()));
        if (ImGui::BeginChild("##favorites-actions", {0.f, height})) {
            if (items.empty()) ImGui::TextDisabled("Choose actions with Edit favorites.");
            for (size_t i = 0; i < items.size(); ++i) {
                const auto* item = findId(items[i]);
                ImGui::PushID(item->id.c_str());
                if (editing) {
                    ImGui::BeginDisabled(i == 0);
                    const bool up = ImGui::ArrowButton("##up", ImGuiDir_Up);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::BeginDisabled(i + 1 == items.size());
                    const bool down = ImGui::ArrowButton("##down", ImGuiDir_Down);
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    const bool remove = ImGui::SmallButton("X");
                    ImGui::SameLine();
                    ImGui::TextUnformatted(item->name.c_str());
                    if (up || down) std::swap(items[i], items[up ? i - 1 : i + 1]);
                    if (remove) items.erase(items.begin() + i);
                    changed |= up || down || remove;
                } else {
                    const bool on = item->state && item->state();
                    const auto label = item->name + (item->state ? (on ? "  [On]" : "  [Off]") : "");
                    if (ImGui::Selectable(label.c_str(), on)) item->action();
                    if (item->key.key != KEY_None) ImGui::SetItemTooltip("%s", item->key.toString().c_str());
                }
                ImGui::PopID();
                if (changed) break;
            }
        }
        ImGui::EndChild();
        if (editing && ImGui::BeginCombo("##pin-favorite", "Add action", ImGuiComboFlags_HeightLarge)) {
            for (std::size_t index = 0; index < groupNames.size(); ++index) {
                const auto group = static_cast<Group>(index);
                auto available = bindings | std::views::filter([&](const Binding& item) {
                    return item.group == group && canFavorite(item)
                        && std::ranges::find(items, item.id) == items.end();
                });
                if (available.empty()) continue;
                ImGui::SeparatorText(groupName(group));
                for (const auto& item : available) {
                    ImGui::PushID(item.id.c_str());
                    if (ImGui::Selectable(item.name.c_str())) {
                        items.push_back(item.id);
                        changed = true;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndCombo();
        }
    }
    ImGui::End();
    ImGui::PopFont();
    if (changed) Mod::get()->setSavedValue(favoritesKey, items);
    return !open || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
}
