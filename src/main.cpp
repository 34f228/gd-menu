#define NOMINMAX
#include <windows.h>

#include <Geode/Geode.hpp>
#include <Geode/Enums.hpp>
#include <Geode/binding/CheckpointObject.hpp>
#include <Geode/binding/FMODAudioEngine.hpp>
#include <Geode/binding/PauseLayer.hpp>
#include <Geode/binding/PlatformToolbox.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <Geode/binding/UILayer.hpp>
#include <Geode/binding/StartPosObject.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/LocalLevelManager.hpp>
#include <Geode/loader/Event.hpp>
#include <Geode/modify/MenuLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/GJGameLevel.hpp>
#include <Geode/modify/CCScheduler.hpp>
#include <Geode/utils/cocos.hpp>
#include <Geode/utils/Keyboard.hpp>
#include <Geode/binding/GameStatsManager.hpp>
#include <Geode/modify/CCParticleBatchNode.hpp>
#include <Geode/modify/CCParticleSystemQuad.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include "game_settings.hpp"
#include "death_trail.hpp"
#include "replay.hpp"
#include "gameplay_copy.hpp"
#include "hud.hpp"
#include "keybinds.hpp"
#include "level_stats.hpp"
#include "photo_mode.hpp"
#include "trajectory.hpp"
#include <imgui-cocos.hpp>
#include <imgui.h>
#include <fmt/format.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <array>
#include <chrono>
#include <deque>
#include <optional>
#include <unordered_set>

using namespace geode::prelude;
using keybinds::Group;

struct Features {
    bool autoSafeMode = true;
    bool noclip = false;
    bool accuracy = false;
    bool noclipDeaths = false;
    bool trajectory = false;
    bool speedhack = false;
    bool autoclicker = false;
    bool showHitboxes = false;
    bool showHitboxTrail = false;
    bool showClicks = false;
    bool showInputs = false;
    bool showSessionTime = false;
    bool hidePlayer = false;
    bool keepIconOnDeath = true;
    bool noParticles = false;
    bool customRespawn = false;
    float speed = 1.5f;
    float respawnDelay = 0.5f;
    float newBestDelay = 1.5f;
    float menuScale = 1.2f;
    float menuOpacity = 1.f;
    std::array<float, 3> menuColor{234.f / 255.f, 54.f / 255.f, 102.f / 255.f};
    ccColor3B flashColor{255, 32, 32};
};

static Features F;
static bool g_menuOpen = false;
static bool s_favoritesOnly = false;
static bool s_inLevel = false;
static bool s_pausedLevel = false;
static bool s_gameWasPaused = false;
static PlayLayer* s_levelLayer = nullptr;
static constexpr float stepSeconds = 1.f / 240.f;
static PlayLayer* s_stepOwner = nullptr;
static unsigned s_stepsPending = 0;
static unsigned s_stepsAdvanced = 0;
static bool s_stepping = false;
static void refreshStatsHud(PlayLayer* play);
static void refreshAccuracyHud(PlayLayer* play, bool advanced = false);
static void releasePhotoInputs(PlayLayer* play);

static void loadFeatures() {
    auto* mod = Mod::get();
    F.autoSafeMode = mod->getSavedValue<bool>("auto_safe_mode", true);
    F.noclip = mod->getSavedValue<bool>("noclip", false);
    F.accuracy = mod->getSavedValue<bool>("noclip_accuracy", false);
    F.noclipDeaths = mod->getSavedValue<bool>("noclip_deaths", F.accuracy);
    F.trajectory = mod->getSavedValue<bool>("trajectory", false);
    F.speedhack = mod->getSavedValue<bool>("speedhack", false);
    F.autoclicker = mod->getSavedValue<bool>("autoclicker", false);
    F.showHitboxes = mod->getSavedValue<bool>("show_hitboxes", false);
    F.showHitboxTrail = mod->getSavedValue<bool>("show_hitbox_trail", false);
    F.showClicks = mod->getSavedValue<bool>("show_clicks", false);
    F.showInputs = mod->getSavedValue<bool>("show_inputs", false);
    F.showSessionTime = mod->getSavedValue<bool>("show_session_time", false);
    F.hidePlayer = mod->getSavedValue<bool>("hide_player", false);
    F.keepIconOnDeath = mod->getSavedValue<bool>("keep_icon_on_death", true);
    F.noParticles = mod->getSavedValue<bool>("no_particles", false);
    F.customRespawn = mod->getSavedValue<bool>("custom_respawn", false);
    for (const auto& [key, target] : {std::pair{"respawn_delay", &F.respawnDelay},
            std::pair{"new_best_delay", &F.newBestDelay}}) {
        const float delay = mod->getSavedValue(key, *target);
        if (std::isfinite(delay)) *target = std::clamp(delay, 0.5f, 5.f);
    }
    F.speed = mod->getSavedValue<float>("speed_mult", 1.5f);
    const float menuScale = mod->getSavedValue<float>("menu_scale", 1.2f);
    F.menuScale = std::isfinite(menuScale) ? std::clamp(menuScale, 0.8f, 2.f) : 1.2f;
    const float opacity = mod->getSavedValue<float>("menu_opacity", F.menuOpacity);
    if (std::isfinite(opacity)) F.menuOpacity = std::clamp(opacity, 0.20f, 1.f);
    const auto menuColor = mod->getSavedValue("menu_color", F.menuColor);
    for (size_t i = 0; i < F.menuColor.size(); ++i) {
        if (std::isfinite(menuColor[i])) F.menuColor[i] = std::clamp(menuColor[i], 0.f, 1.f);
    }

    int color = mod->getSavedValue<int>("flash_color", 0xFF2020);
    F.flashColor = {
        static_cast<GLubyte>((color >> 16) & 0xFF),
        static_cast<GLubyte>((color >> 8) & 0xFF),
        static_cast<GLubyte>(color & 0xFF),
    };

    if (F.speed < 0.1f) F.speed = 0.1f;
    if (F.speed > 5.f) F.speed = 5.f;
}

static void saveFeatures() {
    auto* mod = Mod::get();
    mod->setSavedValue("auto_safe_mode", F.autoSafeMode);
    mod->setSavedValue("noclip", F.noclip);
    mod->setSavedValue("noclip_accuracy", F.accuracy);
    mod->setSavedValue("noclip_deaths", F.noclipDeaths);
    mod->setSavedValue("trajectory", F.trajectory);
    mod->setSavedValue("speedhack", F.speedhack);
    mod->setSavedValue("autoclicker", F.autoclicker);
    mod->setSavedValue("show_hitboxes", F.showHitboxes);
    mod->setSavedValue("show_hitbox_trail", F.showHitboxTrail);
    mod->setSavedValue("show_clicks", F.showClicks);
    mod->setSavedValue("show_inputs", F.showInputs);
    mod->setSavedValue("show_session_time", F.showSessionTime);
    mod->setSavedValue("hide_player", F.hidePlayer);
    mod->setSavedValue("keep_icon_on_death", F.keepIconOnDeath);
    mod->setSavedValue("no_particles", F.noParticles);
    mod->setSavedValue("custom_respawn", F.customRespawn);
    mod->setSavedValue("respawn_delay", F.respawnDelay);
    mod->setSavedValue("new_best_delay", F.newBestDelay);
    mod->setSavedValue("speed_mult", F.speed);
    mod->setSavedValue("menu_scale", F.menuScale);
    mod->setSavedValue("menu_opacity", F.menuOpacity);
    mod->setSavedValue("menu_color", F.menuColor);
    mod->setSavedValue<int>(
        "flash_color",
        (F.flashColor.r << 16) | (F.flashColor.g << 8) | F.flashColor.b);
}

struct NoclipAttemptStats {
    int frames = 0;
    int badFrames = 0;
    int deaths = 0;
    bool badFrame = false;
    std::unordered_set<GameObject*> hitObjects;
    std::array<std::optional<int>, 2> lastAnonymousFrame{};
};

using NoclipCheckpointStats = ObjWrapper<NoclipAttemptStats>;
static NoclipAttemptStats s_noclipAttempt;
static PlayLayer* s_accOwner = nullptr;
static int s_lastAttempts = 0;

static bool showNoclipStats() { return F.accuracy || F.noclipDeaths; }
static bool s_safeAttempt = false;
static GJGameLevel* s_protectedQuitLevel = nullptr;

static bool autoSafeRequired() {
    return F.autoSafeMode && (F.noclip || showNoclipStats() || F.speedhack
        || F.autoclicker || F.trajectory || replay::playing() || s_stepOwner);
}

static bool safeModeEnabled() {
    return GameManager::sharedState()->getGameVariable(GameVar::SafeMode) || autoSafeRequired();
}

static bool safeModeActive() {
    return s_safeAttempt || safeModeEnabled();
}

static void updateBestRun(float percent) {
    if (!safeModeActive()) levelStats::updateRun(percent);
}

static CCLayerColor* s_flash = nullptr;
static CCScene* s_flashScene = nullptr;

static void doFlash() {
    auto* scene = CCDirector::sharedDirector()->getRunningScene();
    if (!scene) {
        return;
    }
    if (s_flashScene != scene) {
        s_flashScene = scene;
        s_flash = nullptr;
    }
    if (!s_flash) {
        s_flash = CCLayerColor::create(ccc4(255, 255, 255, 0));
        s_flash->setID("noclip-flash"_spr);
        s_flash->setZOrder(998);
        scene->addChild(s_flash);
    }
    s_flash->setColor(F.flashColor);
    s_flash->setOpacity(80);
    s_flash->stopAllActions();
    s_flash->runAction(CCFadeTo::create(0.3f, 0));
}

static void resetAccuracy() {
    s_noclipAttempt = {};
}

static void applyAudioPitch(float pitch) {
    static float last = -1.f;
    if (std::abs(pitch - last) < 0.001f) {
        return;
    }
    last = pitch;

    auto* engine = FMODAudioEngine::sharedEngine();
    if (!engine || !engine->m_system) {
        return;
    }
    FMOD::ChannelGroup* master = nullptr;
    if (engine->m_system->getMasterChannelGroup(&master) == FMOD_OK && master) {
        master->setPitch(pitch);
    }
}

static void setMenuVisible(bool visible) {
    if (g_menuOpen == visible) {
        return;
    }
    g_menuOpen = visible;

    auto& imgui = ImGuiCocos::get();
    if (imgui.isInitialized()) {
        imgui.setInputMode(
            visible ? ImGuiCocos::InputMode::Blocking : ImGuiCocos::InputMode::Default);
        imgui.setVisible(visible);
    }

    if (visible) {
        PlatformToolbox::showCursor();
        PlatformToolbox::toggleLockCursor(false);

        if (s_inLevel && s_levelLayer && !s_levelLayer->m_isPaused) {
            s_pausedLevel = true;
            if (auto* scheduler = CCDirector::sharedDirector()->getScheduler()) {
                scheduler->pauseTarget(s_levelLayer);
            }
            if (auto* audio = FMODAudioEngine::sharedEngine()) {
                audio->pauseAllMusic(true);
            }
        }
    } else {
        s_favoritesOnly = false;
        hud::close();
        if (photoMode::active()) {
            photoMode::end();
            auto* play = PlayLayer::get();
            if (play && !play->m_isPaused && !replay::playing()) releasePhotoInputs(play);
        }
        keybinds::cancel();
        gameSettings::reset();
        if (s_pausedLevel) {
            if (s_levelLayer) {
                if (auto* scheduler = CCDirector::sharedDirector()->getScheduler()) {
                    scheduler->resumeTarget(s_levelLayer);
                }
            }
            if (!s_stepOwner) FMODAudioEngine::sharedEngine()->resumeAllMusic();
            auto* gm = GameManager::sharedState();
            if (!gm->getGameVariable(GameVar::ShowCursor)) PlatformToolbox::hideCursor();
            PlatformToolbox::toggleLockCursor(gm->getGameVariable(GameVar::LockCursor));
            s_pausedLevel = false;
        }
        if (auto* play = PlayLayer::get(); play && play->m_started) {
            refreshAccuracyHud(play);
            refreshStatsHud(play);
        }
    }
}

static bool toggleFavorites() {
    if (photoMode::active()) return false;
    if (s_favoritesOnly) {
        setMenuVisible(false);
    } else {
        s_favoritesOnly = true;
        setMenuVisible(true);
    }
    return true;
}

static bool toggleHudEditor() {
    if (photoMode::active() || gameSettings::modalOpen()) return false;
    if (hud::editing()) {
        hud::close();
    } else {
        auto* play = PlayLayer::get();
        hud::open(play && play->m_isPracticeMode);
        s_favoritesOnly = false;
        setMenuVisible(true);
    }
    return true;
}

static bool togglePhotoMode() {
    if (photoMode::active()) {
        setMenuVisible(false);
        return true;
    }
    if (!photoMode::begin(PlayLayer::get())) return false;
    hud::close();
    setMenuVisible(true);
    return true;
}

static bool reviewLastDeath() {
    if (!photoMode::begin(PlayLayer::get(), true)) return false;
    hud::close();
    setMenuVisible(true);
    return true;
}

static bool frameStepperAvailable(PlayLayer* play) {
    return !photoMode::active() && photoMode::available(play) && !play->m_isPaused && !replay::active();
}

static void clearFramePause() {
    s_stepOwner = nullptr;
    s_stepsPending = 0;
    s_stepsAdvanced = 0;
}

static bool toggleFramePause() {
    auto* play = PlayLayer::get();
    if (play && s_stepOwner == play) {
        clearFramePause();
        if (!g_menuOpen && !play->m_isPaused && (!play->m_playerDied || play->m_gameState.m_audioOnDeath))
            FMODAudioEngine::sharedEngine()->resumeAllMusic();
    } else {
        if (!frameStepperAvailable(play)) return false;
        s_stepOwner = play;
        s_safeAttempt = safeModeActive();
        FMODAudioEngine::sharedEngine()->pauseAllMusic(true);
    }
    refreshStatsHud(play);
    return true;
}

static bool requestFrameStep() {
    auto* play = PlayLayer::get();
    if (!frameStepperAvailable(play)) return false;
    if (s_stepOwner != play) toggleFramePause();
    if (g_menuOpen) setMenuVisible(false);
    ++s_stepsPending;
    return true;
}

static bool handleHotkeys(KeyboardInputData& event) {
    const bool inputBlocked = g_menuOpen ? gameSettings::modalOpen() : CCIMEDispatcher::sharedDispatcher()->hasDelegate();
    return keybinds::handle(event, g_menuOpen, inputBlocked, photoMode::active());
}

static bool featureRow(const char* label, bool* value) {
    if (ImGui::Selectable(label, *value)) {
        *value = !*value;
        return true;
    }
    return false;
}

static void drawSettings(bool& changed) {
    ImGui::SeparatorText("Interface");
    ImGui::SetNextItemWidth(-FLT_MIN);
    changed |= ImGui::SliderFloat(
        "##interface-scale", &F.menuScale, 0.8f, 2.f, "Interface Scale %.1fx");
    float opacity = F.menuOpacity * 100.f;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::SliderFloat("##menu-opacity", &opacity, 20.f, 100.f, "Opacity %.0f%%", ImGuiSliderFlags_AlwaysClamp)) {
        F.menuOpacity = opacity / 100.f;
        changed = true;
    }
    ImGui::SetNextItemWidth(ImGui::GetFrameHeight());
    changed |= ImGui::ColorEdit3("Menu Color", F.menuColor.data(), ImGuiColorEditFlags_NoInputs);

    ImGui::SeparatorText("Geometry Dash");
    gameSettings::draw(changed);
}

static void drawSpeedhack(bool& changed) {
    changed |= featureRow("Speedhack", &F.speedhack);

    const float fieldWidth = ImGui::CalcTextSize("0.00x").x + ImGui::GetStyle().FramePadding.x * 2.f;
    ImGui::SetNextItemWidth(
        ImGui::GetContentRegionAvail().x - fieldWidth - ImGui::GetStyle().ItemSpacing.x);
    changed |= ImGui::SliderFloat(
        "##speed-slider", &F.speed, 0.1f, 5.f, "", ImGuiSliderFlags_NoInput);
    ImGui::SameLine();

    ImGui::SetNextItemWidth(fieldWidth);
    ImGui::PushItemFlag(ImGuiItemFlags_NoTabStop | ImGuiItemFlags_NoNavDefaultFocus, true);
    float typed = F.speed;
    if (ImGui::InputFloat("##speed-value", &typed, 0.f, 0.f, "%.2fx") && std::isfinite(typed)) {
        const float speed = std::clamp(typed, 0.1f, 5.f);
        changed |= speed != F.speed;
        F.speed = speed;
    }
    ImGui::PopItemFlag();
}

struct GameToggle {
    const char* id;
    const char* title;
    const char* gameVariable;
};

static constexpr GameToggle graphicToggles[] = {
    {"auto_ldm", "Auto LDM", GameVar::LowDetail},
    {"ldm_lite", "LDM Lite", GameVar::ExtraLDM},
    {"disable_shader_aa", "Disable Shader AA", GameVar::DisableShaderAntiAliasing},
};

static void setGameToggle(const char* variable, bool enabled) {
    GameManager::sharedState()->setGameVariable(variable, enabled);
    if (std::string_view(variable) == GameVar::ShowFPS) {
        CCDirector::sharedDirector()->toggleShowFPS(enabled, "chatFont.fnt", {0.f, 0.f});
    } else if (auto* play = PlayLayer::get()) {
        play->updateGameSettings();
    }
}

static void drawGameToggle(const char* title, const char* variable) {
    bool enabled = GameManager::sharedState()->getGameVariable(variable);
    if (featureRow(title, &enabled)) setGameToggle(variable, enabled);
}

static constexpr int practiceMusicItem = 17;

static bool setPracticeMusic(bool enabled) {
    auto* items = GameStatsManager::sharedState();
    if (!items->isItemUnlocked(UnlockType::GJItem, practiceMusicItem)) return false;
    items->toggleEnableItem(UnlockType::GJItem, practiceMusicItem, enabled);
    if (auto* play = PlayLayer::get()) play->updateGameSettings();
    return true;
}

static void drawVisuals(bool& changed) {
    changed |= featureRow("Hide Player", &F.hidePlayer);
    changed |= featureRow("Keep Icon on Death", &F.keepIconOnDeath);
    changed |= featureRow("No Particles", &F.noParticles);

    for (const auto& option : graphicToggles) drawGameToggle(option.title, option.gameVariable);

    ImGui::SeparatorText("HUD");
    drawGameToggle("FPS Counter", GameVar::ShowFPS);
    changed |= featureRow("CPS / Attempt Clicks", &F.showClicks);
    changed |= featureRow("Input Indicator", &F.showInputs);
    changed |= featureRow("Session Time", &F.showSessionTime);
    if (ImGui::Button("Edit HUD")) toggleHudEditor();
}

static bool canCopyLevel() {
    const auto* play = PlayLayer::get();
    return play && play->m_level && !play->m_level->m_levelString.empty();
}

static void drawCreator(bool&) {
    auto* play = PlayLayer::get();
    auto* level = play ? play->m_level : nullptr;
    const bool canCopy = level && !level->m_levelString.empty();
    static bool gameplayOnly = false;
    static std::string result;

    ImGui::BeginDisabled(!canCopy);
    if (ImGui::Button("Copy to My Levels", ImVec2(-FLT_MIN, 0.f)) || keybinds::takePopup("copy_level")) {
        gameplayOnly = false;
        ImGui::OpenPopup("Create level copy");
    }
    if (ImGui::Button("Copy Gameplay Only", ImVec2(-FLT_MIN, 0.f)) || keybinds::takePopup("copy_gameplay")) {
        gameplayOnly = true;
        ImGui::OpenPopup("Create level copy");
    }
    ImGui::SetItemTooltip("Save a playable copy with white structures and a black background.");
    ImGui::EndDisabled();

    if (ImGui::BeginPopup("Create level copy")) {
        ImGui::TextUnformatted(gameplayOnly ? "Save a gameplay-only copy to My Levels?" : "Create an editable local copy?");
        if (canCopy && ImGui::Button("Create copy")) {
            auto stripped = gameplayOnly ? makeGameplayCopy(*play) : std::nullopt;
            if (gameplayOnly && !stripped) {
                result = "Could not read level objects";
            } else if (auto* copy = GameLevelManager::sharedState()->createNewLevel()) {
                copy->copyLevelInfo(level);
                copy->m_levelName = (gameplayOnly ? "Gameplay of " : "Copy of ") + level->m_levelName;
                copy->m_password = 0;
                const int original = level->m_originalLevel.value();
                copy->m_originalLevel = original != 0 ? original : level->m_levelID.value();
                if (stripped) {
                    copy->m_levelString = std::move(stripped->data);
                    copy->m_objectCount = stripped->objectCount;
                    copy->m_isVerified = 0;
                    copy->m_isVerifiedRaw = false;
                }
                LocalLevelManager::sharedState()->save(false);
                result = gameplayOnly ? "Gameplay copy saved" : "Copied to My Levels";
            } else {
                result = "Could not create a copy";
            }
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (!result.empty()) ImGui::TextWrapped("%s", result.c_str());
}

static CCArray* availableStartPositions(PlayLayer* play) {
    if (!play || !play->m_started || !play->m_player1 || replay::active() || play->m_hasCompletedLevel
        || play->m_levelEndAnimationStarted) return nullptr;
    return play->getStartPosObjectsForCurrentMode();
}

static int selectedStartPosition(PlayLayer* play, CCArray* starts) {
    return play->m_startPosObject && starts->containsObject(play->m_startPosObject)
        ? static_cast<int>(starts->indexOfObject(play->m_startPosObject)) + 1 : 0;
}

static bool setStartPosition(PlayLayer* play, StartPosObject* start) {
    if (play->m_startPosObject == start) return false;
    play->switchToStartPosObject(start);
    if (s_pausedLevel) CCDirector::get()->getScheduler()->pauseTarget(play);
    if (play->m_isPaused) {
        auto* pause = play->getChildByType<PauseLayer>();
        if (!pause) {
            if (auto* scene = CCDirector::get()->getRunningScene()) pause = scene->getChildByType<PauseLayer>();
        }
        if (pause && pause->m_startposLabel && pause->m_startPositions) {
            auto* starts = pause->m_startPositions;
            if (!start || starts->containsObject(start)) {
                const int index = start ? static_cast<int>(starts->indexOfObject(start)) + 1 : 0;
                pause->startPosSelected(nullptr, index, start);
            }
        }
    }
    if (s_pausedLevel || play->m_isPaused || s_stepOwner == play) FMODAudioEngine::sharedEngine()->pauseAllMusic(true);
    refreshAccuracyHud(play);
    refreshStatsHud(play);
    return true;
}

static bool switchStartPosition(PlayLayer* play, int direction) {
    auto* starts = availableStartPositions(play);
    if (!starts || !starts->count()) return false;
    const int slots = static_cast<int>(starts->count()) + 1;
    const int target = (selectedStartPosition(play, starts) + direction + slots) % slots;
    auto* start = target ? static_cast<StartPosObject*>(starts->objectAtIndex(target - 1)) : nullptr;
    return setStartPosition(play, start);
}

static bool requestStartPositions() {
    auto* starts = availableStartPositions(PlayLayer::get());
    return starts && starts->count() && keybinds::requestPopup("startpos_list", Group::Practice);
}

static StartPosObject* startPositionAt(CCArray* starts, int index) {
    return index ? static_cast<StartPosObject*>(starts->objectAtIndex(index - 1)) : nullptr;
}

static std::string startPositionLabel(PlayLayer* play, StartPosObject* start, int index) {
    const auto best = levelStats::bestRunForStart(start);
    if (!start) return best ? fmt::format("0%   Best {:.2f}%", best->best) : "0%   Best -";
    if (play->m_isPlatformer) return fmt::format("#{}", index);
    if (best) return fmt::format("#{}   {:.2f}%   Best {:.2f}%", index, best->from, best->best);
    if (play->m_levelLength <= 0.f) return fmt::format("#{}   Best -", index);
    const float percent = std::clamp(100.f * start->getPositionX() / play->m_levelLength, 0.f, 100.f);
    return fmt::format("#{}   ~{:.1f}%   Best -", index, percent);
}

static void drawStartPositions() {
    const bool requested = keybinds::takePopup("startpos_list");
    auto* play = PlayLayer::get();
    auto* starts = availableStartPositions(play);
    if (!starts || !starts->count()) return;
    const int selected = selectedStartPosition(play, starts);
    ImGui::Text("StartPos %d / %u", selected, starts->count());
    if (ImGui::Button("<##prev-start")) switchStartPosition(play, -1);
    ImGui::SameLine();
    if (ImGui::Button(">##next-start")) switchStartPosition(play, 1);
    ImGui::SameLine();
    ImGui::BeginDisabled(!play->m_startPosObject);
    if (ImGui::Button("0%")) setStartPosition(play, nullptr);
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("Play from the beginning");
    static int focus = 0;
    if (ImGui::Button("Choose StartPos") || requested) {
        focus = selected;
        ImGui::OpenPopup("##startpos-list");
    }
    if (!ImGui::IsPopupOpen("##startpos-list")) return;
    const auto& display = ImGui::GetIO().DisplaySize;
    const float font = std::max(ImGui::GetFontSize(), std::clamp(display.y / 62.f, 16.f, 24.f));
    ImGui::PushFont(nullptr, font / ImGui::GetStyle().FontScaleMain);
    if (requested) ImGui::SetNextWindowPos({display.x * 0.5f, display.y * 0.37f},
        ImGuiCond_Appearing, {0.5f, 0.5f});
    if (!ImGui::BeginPopup("##startpos-list")) {
        ImGui::PopFont();
        return;
    }
    const bool appearing = ImGui::IsWindowAppearing();
    const int move = ImGui::IsKeyPressed(ImGuiKey_DownArrow) - ImGui::IsKeyPressed(ImGuiKey_UpArrow);
    focus = std::clamp(focus + move, 0, static_cast<int>(starts->count()));
    int target = ImGui::IsKeyPressed(ImGuiKey_Enter, false) ? focus : -1;
    const float height = std::min(10u, starts->count() + 1) * ImGui::GetTextLineHeightWithSpacing();
    if (ImGui::BeginChild("##positions", {ImGui::GetFontSize() * 19.f, height})) {
        for (int index = 0; index <= static_cast<int>(starts->count()); ++index) {
            ImGui::PushID(index);
            const auto label = startPositionLabel(play, startPositionAt(starts, index), index);
            if (ImGui::Selectable(label.c_str(), index == focus)) target = index;
            if (index == focus && (move || appearing)) ImGui::SetScrollHereY();
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    if (target >= 0) {
        setStartPosition(play, startPositionAt(starts, target));
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    ImGui::PopFont();
}

static void drawPractice(bool& changed) {
    drawStartPositions();

    ImGui::SeparatorText("Frame Stepper");
    auto* play = PlayLayer::get();
    const bool canStep = frameStepperAvailable(play);
    ImGui::BeginDisabled(!canStep && (!play || s_stepOwner != play));
    if (ImGui::Button(s_stepOwner ? "Resume simulation" : "Freeze simulation")) toggleFramePause();
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!canStep);
    if (ImGui::Button("Advance one tick")) requestFrameStep();
    ImGui::EndDisabled();

    ImGui::Separator();
    changed |= featureRow("Custom Respawn Time", &F.customRespawn);
    if (F.customRespawn) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        changed |= ImGui::SliderFloat("##respawn-delay", &F.respawnDelay, 0.5f, 5.f,
            "Normal %.2f s", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetNextItemWidth(-FLT_MIN);
        changed |= ImGui::SliderFloat("##best-respawn-delay", &F.newBestDelay, 0.5f, 5.f,
            "New Best %.2f s", ImGuiSliderFlags_AlwaysClamp);
    }

    auto* items = GameStatsManager::sharedState();
    const bool unlocked = items->isItemUnlocked(UnlockType::GJItem, practiceMusicItem);
    bool music = items->isItemEnabled(UnlockType::GJItem, practiceMusicItem);
    ImGui::BeginDisabled(!unlocked);
    if (featureRow("Practice Music", &music)) setPracticeMusic(music);
    ImGui::EndDisabled();
    if (!unlocked && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Requires the Practice Music Sync unlock");
}

static void drawAssists(bool& changed) {
    drawGameToggle("Safe Mode", GameVar::SafeMode);
    ImGui::SetItemTooltip("Play without saving level progress or rewards.");
    changed |= featureRow("Auto Safe Mode", &F.autoSafeMode);
    if (PlayLayer::get() && safeModeActive()) {
        ImGui::TextDisabled("Progress protected");
        ImGui::SetItemTooltip("Safe Mode protects level progress and Best Runs.");
    }

    ImGui::Separator();
    changed |= featureRow("Noclip", &F.noclip);
    changed |= featureRow("Noclip Accuracy", &F.accuracy);
    changed |= featureRow("Noclip Deaths", &F.noclipDeaths);

    float color[3] = {
        F.flashColor.r / 255.f,
        F.flashColor.g / 255.f,
        F.flashColor.b / 255.f,
    };
    ImGui::SetNextItemWidth(ImGui::GetFrameHeight());
    if (ImGui::ColorEdit3("Flash Color", color, ImGuiColorEditFlags_NoInputs)) {
        F.flashColor = {
            static_cast<GLubyte>(color[0] * 255.f),
            static_cast<GLubyte>(color[1] * 255.f),
            static_cast<GLubyte>(color[2] * 255.f),
        };
        changed = true;
    }

    ImGui::Separator();
    drawSpeedhack(changed);
    changed |= featureRow("Auto Clicker", &F.autoclicker);
}

static void drawAnalysis(bool& changed) {
    changed |= featureRow("Show Hitboxes", &F.showHitboxes);
    changed |= featureRow("Hitbox Trail", &F.showHitboxTrail);
    changed |= featureRow("Dual Trajectory (Beta)", &F.trajectory);
    ImGui::SetItemTooltip("Classic modes: cyan = release, pink = hold. Red = collision, amber = upcoming interaction.");

    ImGui::Separator();
    const bool canTakePhoto = photoMode::available(PlayLayer::get());
    ImGui::BeginDisabled(!canTakePhoto || !deathTrail::available(true));
    if (ImGui::Button("Review last death")) reviewLastDeath();
    ImGui::EndDisabled();
    ImGui::BeginDisabled(!canTakePhoto);
    if (ImGui::Button("Photo Mode")) togglePhotoMode();
    ImGui::EndDisabled();
}

static void drawProgress(bool& changed) {
    ImGui::SeparatorText("Best Runs");
    levelStats::drawBestRuns(changed);
    ImGui::SeparatorText("Attempts");
    levelStats::drawAttempts(changed);
}

static void drawReplay(bool&) { replay::draw(); }

static void registerKeybinds() {
    auto* mod = Mod::get();
    const auto oldMenuKey = mod->getSavedValue<int>("menu_key", VK_TAB);
    const Keybind menuKey{oldMenuKey >= 8 && oldMenuKey < 256 ? static_cast<enumKeyCodes>(oldMenuKey) : KEY_Tab, KeyboardModifier::None};
    keybinds::setMenuOpener([] { s_favoritesOnly = false; setMenuVisible(true); });
    keybinds::add(Group::Settings, "menu", "Open / close GD Menu", [] {
        if (s_favoritesOnly) s_favoritesOnly = false;
        else setMenuVisible(!g_menuOpen);
        return true;
    }, menuKey);
    keybinds::add(Group::Practice, "previous_start", "Previous StartPos", [] {
        return switchStartPosition(PlayLayer::get(), -1);
    }, mod->getSavedValue<Keybind>("previous_startpos_key", {KEY_LeftBracket, KeyboardModifier::None}));
    keybinds::add(Group::Practice, "next_start", "Next StartPos", [] {
        return switchStartPosition(PlayLayer::get(), 1);
    }, mod->getSavedValue<Keybind>("next_startpos_key", {KEY_RightBracket, KeyboardModifier::None}));
    keybinds::add(Group::Practice, "zero_start", "StartPos: go to 0%", [] {
        auto* play = PlayLayer::get();
        return availableStartPositions(play) && setStartPosition(play, nullptr);
    });

    const struct { Group group; const char* id; const char* title; bool* enabled; } toggles[] = {
        {Group::Practice, "custom_respawn", "Custom Respawn Time", &F.customRespawn},
        {Group::Assists, "auto_safe_mode", "Auto Safe Mode", &F.autoSafeMode},
        {Group::Assists, "noclip", "Noclip", &F.noclip},
        {Group::Assists, "noclip_accuracy", "Noclip Accuracy", &F.accuracy},
        {Group::Assists, "noclip_deaths", "Noclip Deaths", &F.noclipDeaths},
        {Group::Assists, "speedhack", "Speedhack", &F.speedhack},
        {Group::Assists, "autoclicker", "Auto Clicker", &F.autoclicker},
        {Group::Analysis, "hitboxes", "Show Hitboxes", &F.showHitboxes},
        {Group::Analysis, "hitbox_trail", "Hitbox Trail", &F.showHitboxTrail},
        {Group::Analysis, "trajectory", "Dual Trajectory", &F.trajectory},
        {Group::Visuals, "hide_player", "Hide Player", &F.hidePlayer},
        {Group::Visuals, "keep_icon_on_death", "Keep Icon on Death", &F.keepIconOnDeath},
        {Group::Visuals, "no_particles", "No Particles", &F.noParticles},
        {Group::Visuals, "show_clicks", "CPS / Attempt Clicks", &F.showClicks},
        {Group::Visuals, "show_inputs", "Input Indicator", &F.showInputs},
        {Group::Visuals, "session_time", "Session Time", &F.showSessionTime},
    };
    for (const auto& [group, id, title, enabled] : toggles) {
        keybinds::add(group, id, title, [enabled] { *enabled = !*enabled; saveFeatures(); return true; },
            {}, false, [enabled] { return *enabled; });
    }
    const auto addGameToggle = [](Group group, const GameToggle& option) {
        keybinds::add(group, option.id, option.title, [variable = option.gameVariable] {
            setGameToggle(variable, !GameManager::sharedState()->getGameVariable(variable));
            return true;
        }, {}, false, [variable = option.gameVariable] { return GameManager::sharedState()->getGameVariable(variable); });
    };
    for (const auto& option : graphicToggles) addGameToggle(Group::Visuals, option);
    addGameToggle(Group::Assists, {"safe_mode", "Safe Mode", GameVar::SafeMode});
    addGameToggle(Group::Visuals, {"fps_counter", "FPS Counter", GameVar::ShowFPS});
    keybinds::add(Group::Visuals, "hud_editor", "Edit HUD", toggleHudEditor, {}, false, hud::editing);
    keybinds::add(Group::Practice, "practice_music", "Practice Music", [] {
        return setPracticeMusic(!GameStatsManager::sharedState()->isItemEnabled(UnlockType::GJItem, practiceMusicItem));
    }, {}, false, [] { return GameStatsManager::sharedState()->isItemEnabled(UnlockType::GJItem, practiceMusicItem); });
    for (const int step : {-1, 1}) {
        keybinds::add(Group::Assists, step < 0 ? "speed_down" : "speed_up",
            step < 0 ? "Decrease speed" : "Increase speed", [step] {
            F.speed = std::clamp(F.speed + 0.1f * step, 0.1f, 5.f);
            saveFeatures();
            return true;
        });
    }

    keybinds::addPopup(Group::Creator, "copy_level", "Copy to My Levels", canCopyLevel);
    keybinds::addPopup(Group::Creator, "copy_gameplay", "Copy Gameplay Only", canCopyLevel);
    levelStats::registerKeybinds();
    replay::registerKeybinds();
    gameSettings::registerKeybinds();
    keybinds::add(Group::Analysis, "photo_mode", "Open / close Photo Mode", togglePhotoMode, {KEY_F6, KeyboardModifier::None}, true,
        photoMode::active);
    keybinds::add(Group::Analysis, "photo_capture", "Save photo as PNG", photoMode::requestCapture, {KEY_Enter, KeyboardModifier::None}, true);
    keybinds::add(Group::Analysis, "photo_hitboxes", "Photo Mode: Hitboxes", photoMode::toggleHitboxes, {}, true);
    keybinds::add(Group::Analysis, "photo_trail", "Photo Mode: Trail", photoMode::toggleTrail, {}, true);
    keybinds::add(Group::Analysis, "photo_reset", "Photo Mode: Reset camera", photoMode::resetCamera, {}, true);
    keybinds::add(Group::Analysis, "death_review", "Review last death", reviewLastDeath);
    keybinds::add(Group::Practice, "startpos_list", "Choose StartPos", requestStartPositions, {KEY_F5, KeyboardModifier::None});
    keybinds::add(Group::Settings, "favorites", "Open / close Favorites", toggleFavorites, {KEY_F4, KeyboardModifier::None});
    keybinds::add(Group::Practice, "freeze_simulation", "Freeze / resume simulation", toggleFramePause,
        {KEY_F7, KeyboardModifier::None}, false, [] { return s_stepOwner != nullptr; });
    keybinds::add(Group::Practice, "advance_tick", "Advance one tick", requestFrameStep, {KEY_F8, KeyboardModifier::None});
}

struct MenuPanel {
    Group group;
    void (*draw)(bool&);
    bool expanded = true;
};

static ImVec4 menuAccent(float strength = 1.f, float base = 0.f) {
    const auto channel = [=](float color) { return std::lerp(base, color, strength); };
    return {channel(F.menuColor[0]), channel(F.menuColor[1]), channel(F.menuColor[2]), 1.f};
}

static void drawPanel(MenuPanel& panel, float width, bool& changed) {
    const auto* title = keybinds::groupName(panel.group);
    const bool requested = keybinds::requestedGroup() == panel.group;
    ImGuiChildFlags flags = ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_Borders;
    if (requested) {
        panel.expanded = true;
        flags |= ImGuiChildFlags_AlwaysAutoResize;
    }
    if (ImGui::BeginChild(title, ImVec2(width, 0.f), flags)) {
        const auto accent = menuAccent();
        const float luminance = 0.2126f * accent.x + 0.7152f * accent.y + 0.0722f * accent.z;
        ImGui::PushStyleColor(ImGuiCol_Button, accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, menuAccent(0.86f, 1.f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, menuAccent(0.90f));
        ImGui::PushStyleColor(ImGuiCol_Text, luminance > 0.58f ? IM_COL32_BLACK : IM_COL32_WHITE);
        if (ImGui::Button(title, ImVec2(-FLT_MIN, 0.f))) {
            panel.expanded = !panel.expanded;
        }
        const auto start = ImGui::GetItemRectMin();
        const auto padding = ImGui::GetStyle().FramePadding;
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(start.x + padding.x, start.y + padding.y),
            ImGui::GetColorU32(ImGuiCol_Text), panel.expanded ? "-" : "+");
        ImGui::PopStyleColor(4);

        if (panel.expanded) {
            panel.draw(changed);
        }
    }
    ImGui::EndChild();
    if (requested) ImGui::SetScrollHereY(0.f);
}

static void applyMenuColors() {
    auto& style = ImGui::GetStyle();
    style.Alpha = F.menuOpacity;
    auto* colors = style.Colors;
    colors[ImGuiCol_ChildBg] = menuAccent(0.035f, 0.15f);
    colors[ImGuiCol_TitleBg] = menuAccent(0.20f, 0.10f);
    colors[ImGuiCol_TitleBgActive] = menuAccent(0.34f, 0.12f);
    colors[ImGuiCol_FrameBgHovered] = menuAccent(0.16f, 0.18f);
    colors[ImGuiCol_FrameBgActive] = menuAccent(0.22f, 0.18f);
    colors[ImGuiCol_Header] = menuAccent(0.25f, 0.14f);
    colors[ImGuiCol_HeaderHovered] = menuAccent(0.32f, 0.14f);
    colors[ImGuiCol_HeaderActive] = menuAccent(0.42f, 0.14f);
    colors[ImGuiCol_ButtonHovered] = menuAccent(0.18f, 0.13f);
    colors[ImGuiCol_ButtonActive] = menuAccent(0.36f, 0.15f);
    colors[ImGuiCol_SliderGrab] = menuAccent();
    colors[ImGuiCol_SliderGrabActive] = menuAccent(0.86f, 1.f);
    colors[ImGuiCol_CheckMark] = colors[ImGuiCol_SliderGrab];
    colors[ImGuiCol_TextSelectedBg] = menuAccent(0.5f, 0.14f);
    colors[ImGuiCol_NavCursor] = colors[ImGuiCol_SliderGrab];
}

static void applyMenuStyle(float scale) {
    auto& style = ImGui::GetStyle();
    style = ImGuiStyle{};
    style.WindowPadding = ImVec2(4.f, 2.f);
    style.FramePadding = ImVec2(4.f, 2.f);
    style.ItemSpacing = ImVec2(4.f, 1.f);
    style.ItemInnerSpacing = ImVec2(3.f, 2.f);
    style.ChildBorderSize = 1.f;
    style.WindowBorderSize = 0.f;
    style.ScrollbarSize = 7.f;
    style.GrabMinSize = 8.f;

    auto* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImColor(13, 14, 15, 239);
    colors[ImGuiCol_Border] = ImColor(58, 58, 58);
    colors[ImGuiCol_Text] = ImColor(217, 217, 217);
    colors[ImGuiCol_TextDisabled] = ImColor(171, 171, 171);
    colors[ImGuiCol_FrameBg] = ImColor(28, 28, 28);
    colors[ImGuiCol_Button] = ImColor(32, 32, 32);

    style.ScaleAllSizes(scale);
    style.FontScaleMain = scale;
    style.FontSizeBase = 11.f;
}

static void drawMenu() {
    if (!g_menuOpen || gameSettings::modalOpen()) {
        return;
    }

    static MenuPanel panels[] = {
        {Group::Practice, drawPractice},
        {Group::Assists, drawAssists},
        {Group::Analysis, drawAnalysis},
        {Group::Progress, drawProgress},
        {Group::Replay, drawReplay},
        {Group::Creator, drawCreator},
        {Group::Visuals, drawVisuals},
        {Group::Settings, drawSettings},
    };

    const auto display = ImGui::GetIO().DisplaySize;
    const float scale = std::clamp(display.x / 1400.f, 0.85f, 2.f) * (F.menuScale / 1.2f);
    if (ImGui::GetStyle().FontScaleMain != scale) {
        applyMenuStyle(scale);
    }
    applyMenuColors();
    if (photoMode::active()) {
        if (photoMode::draw()) setMenuVisible(false);
        return;
    }
    if (hud::editing()) {
        hud::drawEditor();
        if (auto* play = PlayLayer::get(); play && play->m_started) {
            refreshAccuracyHud(play);
            refreshStatsHud(play);
        }
        return;
    }
    if (s_favoritesOnly) {
        if (keybinds::drawFavorites()) setMenuVisible(false);
        if (auto* play = PlayLayer::get(); play && play->m_started) refreshStatsHud(play);
        return;
    }

    bool changed = false;
    ImGui::SetNextWindowPos(ImVec2(0.f, 0.f));
    ImGui::SetNextWindowSize(display);
    if (ImGui::Begin("##gdmenu-panels", nullptr,
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize
        | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        const float inset = 12.f * scale;
        ImGui::SetCursorPos(ImVec2(inset, std::max(24.f, inset)));
        keybinds::draw();
        ImGui::SameLine();
        if (ImGui::Button("Favorites")) toggleFavorites();
        ImGui::SameLine();
        if (!keybinds::drawSearch(inset)) {

            ImGui::SetCursorPosX(inset);
            const float available = std::max(1.f, ImGui::GetContentRegionAvail().x - inset);
            const float spacing = ImGui::GetStyle().ItemSpacing.x;
            const int panelCount = static_cast<int>(std::size(panels));
            const int maxColumns = std::clamp(
                static_cast<int>((available + spacing) / (180.f * scale + spacing)), 1, panelCount);
            const int rowCount = (panelCount + maxColumns - 1) / maxColumns;

            int nextPanel = 0;
            for (int row = 0; row < rowCount; ++row) {
                ImGui::Spacing();
                ImGui::SetCursorPosX(inset);
                const int columns = panelCount / rowCount + (row < panelCount % rowCount);
                const float width = (available - spacing * (columns - 1)) / columns;
                for (int column = 0; column < columns; ++column) {
                    if (column > 0) ImGui::SameLine();
                    // Fill the last card to the margin after ImGui rounds the previous widths.
                    const float panelWidth = column + 1 == columns
                        ? std::max(1.f, ImGui::GetContentRegionAvail().x - inset)
                        : width;
                    drawPanel(panels[nextPanel], panelWidth, changed);
                    ++nextPanel;
                }
            }
        }
    }
    ImGui::End();
    if (changed) {
        saveFeatures();
    }
    if (auto* play = PlayLayer::get(); play && play->m_started) refreshStatsHud(play);
}

$on_mod(Loaded) {
    loadFeatures();
    hud::load();
    registerKeybinds();
    KeyboardInputEvent().listen(handleHotkeys, -10).leak();

    auto& imgui = ImGuiCocos::get();
    imgui.setup([]() {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        char windowsDir[MAX_PATH];
        auto length = GetWindowsDirectoryA(windowsDir, MAX_PATH);
        if (length && length < MAX_PATH) {
            auto fontPath = fmt::format("{}/Fonts/segoeui.ttf", windowsDir);
            if (GetFileAttributesA(fontPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
                io.FontDefault = io.Fonts->AddFontFromFileTTF(fontPath.c_str());
            }
        }
        applyMenuStyle(1.f);
        ImGuiCocos::get().setVisible(g_menuOpen);
    });
    imgui.draw(drawMenu);
}


class $modify(MyMenuLayer, MenuLayer) {
    bool init() {
        if (!MenuLayer::init()) {
            return false;
        }
        auto* mod = Mod::get();
        auto* gm = GameManager::sharedState();
        if (!mod->getSavedValue<bool>("native_settings_migrated")) {
            if (mod->getSavedValue<bool>("safe_mode")) gm->setGameVariable(GameVar::SafeMode, true);
            if (mod->getSavedValue<bool>("show_fps")) {
                gm->setGameVariable(GameVar::ShowFPS, true);
                CCDirector::sharedDirector()->toggleShowFPS(true, "chatFont.fnt", {0.f, 0.f});
            }
            auto* items = GameStatsManager::sharedState();
            if (mod->getSavedValue<bool>("practice_music") && items->isItemUnlocked(UnlockType::GJItem, 17))
                items->toggleEnableItem(UnlockType::GJItem, 17, true);
            mod->setSavedValue("native_settings_migrated", true);
        }
        s_inLevel = false;
        applyAudioPitch(1.0f);
        log::info("gdmenu: main menu ready");
        return true;
    }
};

class $modify(GdMenuScheduler, CCScheduler) {
    static void onModify(auto& self) {
        // Keep Geode's main-thread queue and the render loop responsive while gameplay is frozen.
        (void)self.setHookPriority("cocos2d::CCScheduler::update", Priority::VeryLate);
    }

    void update(float dt) {
        if (photoMode::active()) return;
        auto* play = PlayLayer::get();
        if (!play || s_stepOwner != play) return CCScheduler::update(dt);
        if (replay::active() || play->m_hasCompletedLevel || play->m_levelEndAnimationStarted) {
            toggleFramePause();
            return CCScheduler::update(dt);
        }
        if (play->m_isPaused) return CCScheduler::update(dt);
        if (g_menuOpen || !s_stepsPending) return;
        // Let GD finish its resume countdown before consuming a physics step.
        if (play->m_resumeTimer > 0) return CCScheduler::update(0.f);
        --s_stepsPending;
        ++s_stepsAdvanced;
        s_stepping = true;
        CCScheduler::update(stepSeconds);
        s_stepping = false;
        if (s_stepOwner == play) FMODAudioEngine::sharedEngine()->pauseAllMusic(true);
    }
};

using StatsClock = std::chrono::steady_clock;

static double s_sessionSeconds = 0.0;

struct InputHold {
    std::optional<unsigned> pressedAt;
    unsigned lastFrames = 0;

    unsigned frames(unsigned now) const {
        if (!pressedAt) return lastFrames;
        return now > *pressedAt ? now - *pressedAt : 1;
    }

    bool release(unsigned now) {
        if (!pressedAt) return false;
        lastFrames = frames(now);
        pressedAt.reset();
        return true;
    }
};

struct AttemptStats {
    hud::Overlay overlay;
    bool resumedFromCheckpoint = false;
    std::array<bool, 2> held{};
    std::array<std::array<InputHold, 3>, 2> buttons{};
    int64_t inputRevision = 0;
    std::deque<StatsClock::time_point> clicks;
    unsigned totalClicks = 0;
    bool forcedHitboxes = false;

    void resetInputs() {
        held = {};
        buttons = {};
        ++inputRevision;
        clicks.clear();
        totalClicks = 0;
    }
};

static AttemptStats s_attemptStats;

static void releasePhotoInputs(PlayLayer* play) {
    if (play->m_player1) play->m_player1->releaseAllButtons();
    if (play->m_player2) play->m_player2->releaseAllButtons();
    s_attemptStats.held = {};
    for (auto& player : s_attemptStats.buttons) {
        for (auto& button : player) button.release(play->m_gameState.m_currentProgress);
    }
    ++s_attemptStats.inputRevision;
    deathTrail::releaseInputs();
}

static std::string inputHudText(const PlayLayer& play) {
    constexpr const char* names[] = {"Jump", "Left", "Right"};
    const bool dual = play.m_gameState.m_isDualMode;
    const unsigned frame = play.m_gameState.m_currentProgress;
    std::string text;
    for (int player = 0; player < (dual ? 2 : 1); ++player) {
        if (player) text += '\n';
        if (dual) fmt::format_to(std::back_inserter(text), "P{}  ", player + 1);
        for (size_t i = 0; i < std::size(names); ++i) {
            const auto& button = s_attemptStats.buttons[player][i];
            const auto count = button.frames(frame);
            if (i > 0 && !play.m_isPlatformer && !count) continue;
            if (i > 0) text += "   ";
            if (count) fmt::format_to(std::back_inserter(text), "{} {}f{}", names[i], count, button.pressedAt ? " (held)" : "");
            else fmt::format_to(std::back_inserter(text), "{} -", names[i]);
        }
    }
    return text;
}

static void refreshStatsHud(PlayLayer* play) {
    auto& stats = s_attemptStats;
    auto* parent = play->m_uiLayer;
    using hud::Metric;
    auto& overlay = stats.overlay;
    levelStats::updateRunHud(overlay, parent, *play);
    if (s_stepOwner == play) {
        overlay.setValue(parent, Metric::FrameStepper, {s_stepsAdvanced},
            [] { return fmt::format("Frame Stepper   Ticks {}", s_stepsAdvanced); });
    } else overlay.hide(Metric::FrameStepper);
    levelStats::updatePlayAttemptHud(overlay, parent);

    if (!stats.clicks.empty()) {
        const auto cutoff = StatsClock::now() - std::chrono::seconds(1);
        while (!stats.clicks.empty() && stats.clicks.front() <= cutoff) stats.clicks.pop_front();
    }
    if (F.showClicks) {
        overlay.setValue(parent, Metric::Cps, {static_cast<int64_t>(stats.clicks.size())},
            [&] { return fmt::format("CPS: {}", stats.clicks.size()); });
        overlay.setValue(parent, Metric::Clicks, {stats.totalClicks},
            [&] { return fmt::format("Clicks: {}", stats.totalClicks); });
    } else {
        overlay.hide(Metric::Cps);
        overlay.hide(Metric::Clicks);
    }
    if (F.showInputs) {
        const bool held = std::ranges::any_of(stats.buttons, [](const auto& buttons) {
            return std::ranges::any_of(buttons, [](const InputHold& button) { return button.pressedAt.has_value(); });
        });
        overlay.setValue(parent, Metric::Inputs,
            {stats.inputRevision, held ? play->m_gameState.m_currentProgress : 0,
                play->m_gameState.m_isDualMode, play->m_isPlatformer},
            [&] { return inputHudText(*play); });
    } else overlay.hide(Metric::Inputs);
    if (F.showSessionTime) {
        const auto seconds = static_cast<int64_t>(s_sessionSeconds);
        overlay.setValue(parent, Metric::SessionTime, {seconds}, [&] {
            return fmt::format("Session: {:02}:{:02}:{:02}", seconds / 3600, seconds / 60 % 60, seconds % 60);
        });
    } else overlay.hide(Metric::SessionTime);
    overlay.layout(play->m_isPracticeMode);
}

static void updateSessionStats(PlayLayer* play, float dt) {
    if (play->m_started && !play->m_isPaused && !play->m_hasCompletedLevel) {
        s_sessionSeconds += std::max(dt, 0.f);
        if (play->m_player1 && !play->m_playerDied && !safeModeActive()) {
            levelStats::updateRun(play->getCurrentPercent());
        }
    }
    refreshStatsHud(play);
}

class $modify(SafeModeGameLevel, GJGameLevel) {
    void savePercentage(int percent, bool practice, int clicks, int attempts, bool valid) {
        const auto* play = PlayLayer::get();
        if (s_protectedQuitLevel == this || (play && play->m_level == this && safeModeActive())) return;
        GJGameLevel::savePercentage(percent, practice, clicks, attempts, valid);
    }
};

class $modify(GdMenuPlayLayer, PlayLayer) {
    static void onModify(auto& self) {
        (void)self.setHookPriority("PlayLayer::levelComplete", -100);
    }

    bool init(GJGameLevel* level, bool dontCreateObjects) {
        clearFramePause();
        s_safeAttempt = false;
        s_accOwner = this;
        s_lastAttempts = 0;
        resetAccuracy();
        s_attemptStats = {};
        deathTrail::resetLevel();
        levelStats::enterPlay(level);
        trajectory::reset();
        if (PlayLayer::init(level, dontCreateObjects)) return true;
        levelStats::leavePlay();
        return false;
    }

    void setupHasCompleted() {
        PlayLayer::setupHasCompleted();
        if (!s_attemptStats.resumedFromCheckpoint) levelStats::selectRun(this);
    }

    void updateAttempts() {
        PlayLayer::updateAttempts();
        levelStats::addPlayAttempt();
    }

    bool shouldDrawDebugHitboxes() {
        return photoMode::generatingHitboxes(this) || F.showHitboxes || PlayLayer::shouldDrawDebugHitboxes();
    }

    void destroyPlayer(PlayerObject* player, GameObject* object) {
        if (trajectory::interceptDeath(this)) return;
        // GD needs its collision marker for normal physics, including slope exits.
        if (object && object == m_anticheatSpike) return PlayLayer::destroyPlayer(player, object);
        auto* target = player ? player : m_player1;
        const bool activeDeath = m_started && !m_isPaused && !m_hasCompletedLevel && !m_playerDied
            && m_player1 && !m_player1->m_isLocked && target && !target->m_isDead;
        if (activeDeath) {
            updateBestRun(getCurrentPercent());
            if (showNoclipStats()) recordNoclipDeath(target, object);
        }
        if (F.noclip || showNoclipStats()) return;
        if (!activeDeath) return PlayLayer::destroyPlayer(player, object);

        const bool adjustRespawn = F.customRespawn;
        const float previousDelay = m_gameState.m_respawnTime;
        if (adjustRespawn) {
            const bool newBest = !safeModeActive() && levelStats::newBestThisAttempt();
            m_gameState.m_respawnTime = newBest ? F.newBestDelay : F.respawnDelay;
        }
        PlayLayer::destroyPlayer(player, object);
        if (adjustRespawn) m_gameState.m_respawnTime = previousDelay;
        if (m_playerDied || target->m_isDead) deathTrail::collision(this, target, object);
    }

    void recordNoclipDeath(PlayerObject* player, GameObject* object) {
        auto& stats = s_noclipAttempt;
        if (object) {
            if (!stats.hitObjects.insert(object).second) return;
        } else {
            // Some lethal checks run just once per gameplay update. Keep the
            // contact active until an update advances without another report.
            auto& last = stats.lastAnonymousFrame[player == m_player2];
            const bool continued = last && stats.frames - *last <= 1;
            last = stats.frames;
            if (continued) return;
        }
        stats.badFrame = true;
        ++stats.deaths;
        deathTrail::collision(this, player, object);
        doFlash();
    }

    void levelComplete() {
        updateBestRun(100.f);
        // The game uses its test-mode completion path for editor playtests.
        const bool wasTestMode = m_isTestMode;
        if (safeModeActive()) m_isTestMode = true;
        PlayLayer::levelComplete();
        m_isTestMode = wasTestMode;
    }

    void resetLevel() {
        s_attemptStats.resetInputs();
        s_attemptStats.resumedFromCheckpoint = false;
        levelStats::clearRun();
        deathTrail::resetAttempt();
        trajectory::clear();
        if (s_accOwner == this) resetAccuracy();
        PlayLayer::resetLevel();
        if (s_accOwner == this) s_lastAttempts = m_attempts;
        if (!s_attemptStats.resumedFromCheckpoint) levelStats::selectRun(this);
        s_safeAttempt = safeModeEnabled();
    }

    void storeCheckpoint(CheckpointObject* checkpoint) {
        PlayLayer::storeCheckpoint(checkpoint);
        if (m_isPracticeMode && s_accOwner == this && checkpoint && m_checkpointArray
            && m_checkpointArray->containsObject(checkpoint)) {
            checkpoint->setUserObject("noclip-checkpoint"_spr, NoclipCheckpointStats::create(s_noclipAttempt));
        }
    }

    void loadFromCheckpoint(CheckpointObject* checkpoint) {
        Ref<NoclipCheckpointStats> checkpointStats;
        // GD also uses this function for the cached state of a StartPos.
        if (checkpoint && m_checkpointArray && m_checkpointArray->containsObject(checkpoint)) {
            s_attemptStats.resumedFromCheckpoint = true;
            levelStats::clearRun();
            deathTrail::resetAttempt();
            if (m_isPracticeMode && s_accOwner == this) {
                checkpointStats = static_cast<NoclipCheckpointStats*>(checkpoint->getUserObject("noclip-checkpoint"_spr));
            }
        }
        PlayLayer::loadFromCheckpoint(checkpoint);
        if (checkpointStats) {
            s_noclipAttempt = checkpointStats->getValue();
            s_lastAttempts = m_attempts;
        }
    }

    void resume() {
        PlayLayer::resume();
        if (s_stepOwner == this) FMODAudioEngine::sharedEngine()->pauseAllMusic(true);
    }

    void onQuit() {
        if (photoMode::active()) setMenuVisible(false);
        s_protectedQuitLevel = safeModeActive() ? m_level : nullptr;
        s_attemptStats = {};
        deathTrail::resetLevel();
        if (s_stepOwner == this) clearFramePause();
        levelStats::leavePlay();
        trajectory::reset();
        s_inLevel = false;
        s_levelLayer = nullptr;
        s_pausedLevel = false;
        PlayLayer::onQuit();
        s_protectedQuitLevel = nullptr;
        s_safeAttempt = false;
    }
};

class $modify(GdMenuPlayer, PlayerObject) {
    struct Fields {
        bool forced = false;
        bool wanted = true;
    };

    void playerDestroyed(bool noEffects) {
        auto* play = PlayLayer::get();
        if (!F.keepIconOnDeath || !play || (this != play->m_player1 && this != play->m_player2)) {
            return PlayerObject::playerDestroyed(noEffects);
        }
        const bool wasVisible = isVisible();
        PlayerObject::playerDestroyed(true);
        if (wasVisible) setVisible(true);
    }

    void setVisible(bool visible) {
        auto* play = PlayLayer::get();
        if (F.hidePlayer && play && (this == play->m_player1 || this == play->m_player2)) {
            m_fields->forced = true;
            m_fields->wanted = visible;
            visible = false;
        } else m_fields->forced = false;
        PlayerObject::setVisible(visible);
    }

    void refreshVisibility() {
        if (F.hidePlayer && !m_fields->forced) setVisible(isVisible());
        else if (!F.hidePlayer && m_fields->forced) setVisible(m_fields->wanted);
    }
};

class $modify(GdMenuParticles, CCParticleSystemQuad) {
    void draw() {
        if (!F.noParticles || !s_inLevel) CCParticleSystemQuad::draw();
    }
};

class $modify(GdMenuParticleBatch, CCParticleBatchNode) {
    void draw() {
        if (!F.noParticles || !s_inLevel) CCParticleBatchNode::draw();
    }
};

class $modify(GdMenuGameplay, GJBaseGameLayer) {
    static void onModify(auto& self) {
        // Observe gameplay and replay inputs after playback has filtered live presses.
        (void)self.setHookPriority("GJBaseGameLayer::handleButton", Priority::VeryLate);
    }

    void update(float dt) {
        float speed = F.speedhack ? F.speed : 1.0f;
        applyAudioPitch(speed);

        if (!g_menuOpen && static_cast<GJBaseGameLayer*>(this) == static_cast<GJBaseGameLayer*>(PlayLayer::get())) replay::beforeUpdate();
        auto* pl = typeinfo_cast<PlayLayer*>(this);
        const bool stepping = s_stepping && pl && s_stepOwner == pl;
        const bool nativeDebugDraw = m_isDebugDrawEnabled;
        const bool nativeHitboxesOnDeath = m_hitboxesOnDeath;
        const bool nativeDisablePlayerHitbox = m_disablePlayerHitbox;
        if (pl && F.showHitboxes) {
            m_isDebugDrawEnabled = true;
            m_hitboxesOnDeath = false;
            m_disablePlayerHitbox = false;
            s_attemptStats.forcedHitboxes = true;
        } else if (pl && s_attemptStats.forcedHitboxes) {
            if (m_debugDrawNode) m_debugDrawNode->clear();
            if (m_debugDrawNode2) m_debugDrawNode2->clear();
            s_attemptStats.forcedHitboxes = false;
        }

        if (pl) s_safeAttempt = safeModeActive();
        const auto progressBefore = m_gameState.m_currentProgress;
        const double timeBefore = m_gameState.m_levelTime;
        const double extraDelta = m_extraDelta;
        const int attemptsBefore = pl ? pl->m_attempts : 0;
        if (stepping) {
            m_extraDelta = 0.;
            dt = stepSeconds * std::min(1.f, m_gameState.m_timeWarp);
        }
        GJBaseGameLayer::update(stepping ? dt : dt * speed);
        if (stepping && pl->m_attempts == attemptsBefore) m_extraDelta = extraDelta;
        if (pl && F.showHitboxes) {
            m_isDebugDrawEnabled = nativeDebugDraw;
            m_hitboxesOnDeath = nativeHitboxesOnDeath;
            m_disablePlayerHitbox = nativeDisablePlayerHitbox;
        }
        if (pl) {
            s_inLevel = true;
            s_levelLayer = pl;
            if (pl->m_player1) static_cast<GdMenuPlayer*>(pl->m_player1)->refreshVisibility();
            if (pl->m_player2) static_cast<GdMenuPlayer*>(pl->m_player2)->refreshVisibility();
            const bool advanced = m_gameState.m_currentProgress != progressBefore || m_gameState.m_levelTime != timeBefore;
            if (stepping && advanced) log::debug("Frame Stepper tick {} advanced {:.8f} s and {} substeps",
                s_stepsAdvanced, m_gameState.m_levelTime - timeBefore, m_gameState.m_currentProgress - progressBefore);
            refreshAccuracyHud(pl, m_gameState.m_currentProgress > progressBefore);
            deathTrail::update(pl, F.showHitboxTrail, advanced);
            updateSessionStats(pl, dt);
            trajectory::update(pl, F.trajectory, stepping && advanced);
            replay::updateGhosts(pl);
        }

        if (!F.autoclicker || replay::active()) {
            return;
        }
        if (!pl || !pl->m_player1 || !pl->m_player1->m_isOnGround) {
            return;
        }

        static int frame = 0;
        if ((frame++ & 1) == 0) {
            pl->m_player1->pushButton(PlayerButton::Jump);
        } else {
            pl->m_player1->releaseButton(PlayerButton::Jump);
        }
    }

    void handleButton(bool down, int button, bool player1) {
        auto* play = PlayLayer::get();
        const bool inPlay = play && static_cast<GJBaseGameLayer*>(play) == static_cast<GJBaseGameLayer*>(this);
        if (inPlay && button >= 1 && button <= 3) {
            auto& input = s_attemptStats.buttons[player1 ? 0 : 1][button - 1];
            const auto frame = m_gameState.m_currentProgress;
            if (!down) {
                if (input.release(frame)) ++s_attemptStats.inputRevision;
            } else if (!input.pressedAt && play->m_started && !g_menuOpen && !play->m_isPaused
                && !play->m_playerDied && !play->m_hasCompletedLevel) {
                input.pressedAt = frame;
                ++s_attemptStats.inputRevision;
            }
        }
        if (inPlay && play->m_started && !g_menuOpen && !play->m_isPaused && !play->m_playerDied
            && !play->m_hasCompletedLevel) deathTrail::input(play, down, button, player1);
        if (inPlay && button == static_cast<int>(PlayerButton::Jump) && !replay::playing()) {
            bool& held = s_attemptStats.held[player1 ? 0 : 1];
            if (down && !held && !g_menuOpen && !play->m_isPaused && !play->m_hasCompletedLevel
                && play->m_player1 && !play->m_player1->m_isDead) {
                ++s_attemptStats.totalClicks;
                s_attemptStats.clicks.push_back(StatsClock::now());
            }
            held = down;
        }
        GJBaseGameLayer::handleButton(down, button, player1);
    }

};

static void refreshAccuracyHud(PlayLayer* pl, bool advanced) {
    if (s_accOwner != pl) {
        s_accOwner = pl;
        s_lastAttempts = pl->m_attempts;
        resetAccuracy();
    } else if (pl->m_attempts < s_lastAttempts) {
        s_lastAttempts = pl->m_attempts;
        resetAccuracy();
    } else {
        s_lastAttempts = pl->m_attempts;
    }

    auto& stats = s_noclipAttempt;
    if (showNoclipStats() && pl->m_started && !pl->m_isPaused && !pl->m_hasCompletedLevel
        && (advanced || stats.badFrame)) {
        ++stats.frames;
        if (stats.badFrame) {
            ++stats.badFrames;
            stats.badFrame = false;
        }
    }

    auto& overlay = s_attemptStats.overlay;
    if (F.accuracy) {
        const float accuracy = stats.frames ? 100.f * (1.f - static_cast<float>(stats.badFrames) / stats.frames) : 100.f;
        overlay.setValue(pl->m_uiLayer, hud::Metric::Accuracy,
            {static_cast<int64_t>(std::nearbyint(static_cast<double>(accuracy) * 10.))},
            [&] { return fmt::format("Acc {:.1f}%", accuracy); });
    } else overlay.hide(hud::Metric::Accuracy);
    if (F.noclipDeaths) {
        overlay.setValue(pl->m_uiLayer, hud::Metric::Deaths, {stats.deaths},
            [&] { return fmt::format("Deaths {}", stats.deaths); });
    } else overlay.hide(hud::Metric::Deaths);
}
