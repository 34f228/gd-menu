#include "game_settings.hpp"
#include "keybinds.hpp"

#include <Geode/Geode.hpp>
#include <Geode/modify/GameSettingsLayer.hpp>
#include <Geode/binding/GameStatsManager.hpp>
#include <Geode/binding/KeybindingsLayer.hpp>
#include <Geode/binding/TabbedPopupTab.hpp>
#include <Geode/binding/VideoOptionsLayer.hpp>
#include <imgui-cocos.hpp>
#include <imgui.h>
#include <charconv>

using namespace geode::prelude;

namespace {
struct Option {
    int id;
    int tab;
    std::string name;
    bool disabled;
};

std::vector<Option> options;
Ref<GameSettingsLayer> settings;
bool collecting = false;
Ref<FLAlertLayer> modal;
}

// Use the rows GD actually creates for the current context, including locked rows.
class $modify(GdMenuSettingsLayer, GameSettingsLayer) {
    void addToggle(char const* name, int id, char const* description, bool disabled) {
        GameSettingsLayer::addToggle(name, id, description, disabled);
        if (collecting && name) {
            auto& row = options.emplace_back(Option{id, m_buildTab, name, disabled});
            std::replace(row.name.begin(), row.name.end(), '\n', ' ');
        }
    }
};

void gameSettings::reset() {
    settings = nullptr;
    options.clear();
}

bool gameSettings::modalOpen() {
    if (!modal) return false;
    if (modal->getParent()) return true;
    modal = nullptr;
    reset();
    ImGuiCocos::get().setInputMode(ImGuiCocos::InputMode::Blocking);
    return false;
}

namespace {
void showModal(FLAlertLayer* layer) {
    if (!layer) return;
    modal = layer;
    modal->show();
    ImGuiCocos::get().setInputMode(ImGuiCocos::InputMode::Default);
}

void showNative(int tab) {
    // Rebuild the native widgets from live values after edits in the overlay.
    auto* layer = GameSettingsLayer::create(GameManager::sharedState()->getGameLayer(), tab);
    if (layer && tab >= 0 && static_cast<size_t>(tab) < layer->m_tabs.size()) layer->showTab(tab);
    showModal(layer);
}

bool ensureSettings() {
    auto* context = GameManager::sharedState()->getGameLayer();
    if (settings && settings->m_gameLayer != context) gameSettings::reset();
    if (!settings) {
        collecting = true;
        settings = GameSettingsLayer::create(context, 0);
        collecting = false;
    }
    return settings != nullptr;
}

bool setOption(int id, bool enabled) {
    constexpr int practiceMusicOption = -2;
    if (id == practiceMusicOption && !GameStatsManager::sharedState()->isItemUnlocked(UnlockType::GJItem, 17)) {
        return false;
    }
    settings->valueDidChange(id, enabled ? 1.f : 0.f);
    if (auto* play = PlayLayer::get()) play->updateGameSettings();
    return true;
}

constexpr char optionNames[] = "bound_game_options";

std::string optionBindingId(int id) { return "game_option_" + std::to_string(id); }

void addOptionBinding(int id, std::string_view title) {
    keybinds::add(keybinds::Group::Settings, optionBindingId(id), std::string("Game setting: ") + std::string(title), [id] {
        if (!ensureSettings()) return false;
        const auto row = std::ranges::find(options, id, &Option::id);
        if (row == options.end() || row->disabled) return false;
        return setOption(id, settings->getValue(id) == 0.f);
    });
}
}

void gameSettings::editKeybind(int action, int chord) {
    auto* layer = KeybindingsLayer::create(nullptr);
    if (!layer) return;
    showModal(layer);
    if (action) layer->openBindingEditor(action, chord);
}

void gameSettings::registerKeybinds() {
    using keybinds::Group;
    keybinds::addPopup(Group::Settings, "game_settings", "Browse game settings");
    keybinds::addPopup(Group::Settings, "video_settings", "Video settings");
    keybinds::addPopup(Group::Settings, "native_settings", "Open original game settings");
    for (const auto& value : Mod::get()->getSaveContainerConst()[optionNames]) {
        const auto key = value.getKey();
        const auto name = value.asString().unwrapOrDefault();
        if (!key || key->empty() || name.empty()) continue;
        int id = 0;
        const auto end = key->data() + key->size();
        const auto result = std::from_chars(key->data(), end, id);
        if (result.ec == std::errc{} && result.ptr == end) addOptionBinding(id, name);
    }
}

void gameSettings::draw(bool&) {
    if (ImGui::Button("Browse settings") || keybinds::takePopup("game_settings")) ImGui::OpenPopup("Game options");
    if (ImGui::Button("Video settings") || keybinds::takePopup("video_settings")) showModal(VideoOptionsLayer::create());
    if (keybinds::takePopup("native_settings")) showNative(settings ? settings->m_currentTab : 0);
    ImGui::SetNextWindowSize(ImVec2(360.f * ImGui::GetStyle().FontScaleMain, 340.f * ImGui::GetStyle().FontScaleMain), ImGuiCond_Appearing);
    if (!ImGui::BeginPopup("Game options")) return;
    if (ensureSettings()) {
        if (ImGui::Button("Open original settings")) {
            showNative(settings->m_currentTab);
            ImGui::CloseCurrentPopup();
        }
        static ImGuiTextFilter filter;
        filter.Draw("Search");
        if (ImGui::BeginChild("options-list")) {
            int lastTab = -1;
            for (auto const& row : options) {
                if (!filter.PassFilter(row.name.c_str())) continue;
                if (lastTab != row.tab && row.tab >= 0 && static_cast<size_t>(row.tab) < settings->m_tabs.size()) {
                    ImGui::SeparatorText(settings->m_tabs[row.tab].m_name.c_str());
                    lastTab = row.tab;
                }
                ImGui::PushID(row.tab);
                ImGui::PushID(row.id);
                bool enabled = settings->getValue(row.id) != 0.f;
                ImGui::BeginDisabled(row.disabled);
                if (ImGui::Checkbox(row.name.c_str(), &enabled) && !setOption(row.id, enabled)) {
                    showNative(row.tab);
                    ImGui::CloseCurrentPopup();
                }
                if (!row.disabled && ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
                    auto& names = Mod::get()->getSaveContainer()[optionNames];
                    if (!names.isObject()) names = matjson::Value::object();
                    names.set(std::to_string(row.id), row.name);
                    addOptionBinding(row.id, row.name);
                    keybinds::edit(optionBindingId(row.id));
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SetItemTooltip("Right-click to assign a keybind");
                ImGui::EndDisabled();
                ImGui::PopID();
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
    } else ImGui::TextUnformatted("Game settings unavailable");
    ImGui::EndPopup();
}
