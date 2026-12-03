#include "level_stats.hpp"
#include "hud.hpp"
#include "keybinds.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/GameLevelManager.hpp>
#include <Geode/binding/LocalLevelManager.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/binding/StartPosObject.hpp>
#include <Geode/modify/LevelEditorLayer.hpp>
#include <Geode/utils/cocos.hpp>
#include <fmt/format.h>
#include <imgui.h>

#include <cvolton.level-id-api/EditorIDs.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

using namespace geode::prelude;

namespace {

constexpr char statsKey[] = "level_stats";
constexpr char oldSelectionKey[] = "attempt_levels";
constexpr char displayKey[] = "attempt_display_flags";
constexpr char autoStartPosKey[] = "auto_startpos_best_run";
constexpr char deleteRunsPopup[] = "Delete Best Runs";
const std::string fullRunKey = "start";

using levelStats::BestRun;

struct AttemptTotals {
    int64_t session = 0;
    int64_t total = 0;
};

struct LevelProgress {
    std::string name;
    int64_t attempts = 0;
    int64_t sessionAttempts = 0;
    std::unordered_map<std::string, BestRun> runs;
    std::string pinned;
    std::vector<std::string> selectedLevels;
    mutable AttemptTotals selectedTotals;
    mutable uint64_t totalsRevision = 0;
    bool ignoreNativeBest = false;
    bool dirty = false;
};

enum AttemptDisplay : unsigned {
    ThisVisit = 1 << 0,
    LevelTotal = 1 << 1,
    SelectedTotal = 1 << 2,
    SelectedSession = 1 << 3,
};

std::unordered_map<std::string, LevelProgress> levels;
std::vector<std::string> previousSelection;
unsigned attemptDisplay = 0;
bool autoStartPosRun = true;
bool loaded = false;
uint64_t attemptsRevision = 1;
uint64_t levelListRevision = 1;

struct Visit {
    LevelProgress* progress = nullptr;
    int64_t attempts = 0;
    CCPoint startPosition;
    std::string startPositionKey;
};

Visit playVisit;
std::string currentStart;
float currentFrom = 0.f;
float bestAtStart = 0.f;

struct RunDeletion {
    LevelProgress* owner = nullptr;
    std::string start;
};

RunDeletion pendingRunDeletion;

std::string startKey(StartPosObject* start) {
    const auto pos = start->getPosition();
    return fmt::format("{:.3f}:{:.3f}", pos.x, pos.y);
}

const std::string& activeRunKey(const PlayLayer& play) {
    auto* start = play.m_startPosObject;
    if (!start) return fullRunKey;
    const auto position = start->getPosition();
    if (playVisit.startPositionKey.empty() || playVisit.startPosition != position) {
        playVisit.startPosition = position;
        playVisit.startPositionKey = startKey(start);
    }
    return playVisit.startPositionKey;
}

std::vector<std::string> readSelection(const matjson::Value& saved) {
    std::vector<std::string> result;
    for (const auto& value : saved) {
        auto key = value.asString().unwrapOrDefault();
        if (!key.empty() && std::ranges::find(result, key) == result.end()) result.push_back(std::move(key));
    }
    return result;
}

void load() {
    if (loaded) return;
    loaded = true;
    auto* mod = Mod::get();
    autoStartPosRun = mod->getSavedValue<bool>(autoStartPosKey, true);
    constexpr std::array<unsigned, 4> oldDisplay{0, ThisVisit, LevelTotal, SelectedTotal};
    const int oldMode = mod->getSavedValue<int>("attempt_display");
    const unsigned fallback = oldMode >= 0 && oldMode < static_cast<int>(oldDisplay.size()) ? oldDisplay[oldMode] : 0;
    attemptDisplay = mod->getSavedValue<unsigned>(displayKey, fallback);
    previousSelection = readSelection(mod->getSaveContainerConst()[oldSelectionKey]);
    for (const auto& value : mod->getSaveContainerConst()[statsKey]) {
        const auto key = value.getKey();
        if (!key || !value.isObject()) continue;
        auto& progress = levels[*key];
        progress.name = value["name"].asString().unwrapOrDefault();
        progress.attempts = std::max<int64_t>(0, value["attempts"].asInt().unwrapOrDefault());
        progress.pinned = value["pinned"].asString().unwrapOrDefault();
        progress.selectedLevels = readSelection(value["selected"]);
        progress.ignoreNativeBest = value["ignore_native_best"].asBool().unwrapOrDefault();
        for (const auto& entry : value["runs"]) {
            const auto start = entry.getKey();
            if (!start || !entry.isArray() || entry.size() != 2) continue;
            const double from = entry[size_t(0)].asDouble().unwrapOr(-1.);
            const double best = entry[size_t(1)].asDouble().unwrapOr(-1.);
            if (from >= 0. && from < best && best <= 100.) {
                progress.runs.emplace(*start, BestRun{float(from), float(best)});
            }
        }
    }
}

std::string levelKey(GJGameLevel* level) {
    if (!level) return {};
    const int id = level->m_levelID;
    if (level->m_levelType == GJLevelType::Editor) {
        const int editorID = EditorIDs::getID(level);
        return editorID > 0 ? fmt::format("editor:{}", editorID) : std::string{};
    }
    if (id <= 0) return {};
    if (level->m_levelType == GJLevelType::Main) return fmt::format("main:{}", id);
    const int daily = level->m_dailyID;
    if (daily > 0) return fmt::format("daily:{}:{}", daily, id);
    if (level->m_gauntletLevel || level->m_gauntletLevel2) return fmt::format("gauntlet:{}", id);
    return fmt::format("online:{}", id);
}

LevelProgress* remember(GJGameLevel* level) {
    auto key = levelKey(level);
    if (key.empty()) return nullptr;
    auto& progress = levels[std::move(key)];
    const int nativeAttempts = level->m_attempts;
    if (progress.name != level->m_levelName || nativeAttempts > progress.attempts) {
        if (progress.name != level->m_levelName) ++levelListRevision;
        if (nativeAttempts > progress.attempts) ++attemptsRevision;
        progress.name = level->m_levelName;
        progress.attempts = std::max<int64_t>(progress.attempts, nativeAttempts);
        progress.dirty = true;
    }
    const int nativeBest = std::clamp(level->getNormalPercent(), 0, 100);
    if (!progress.ignoreNativeBest && !level->isPlatformer() && nativeBest > 0) {
        auto& run = progress.runs.try_emplace(std::string(fullRunKey), BestRun{0.f, 0.f}).first->second;
        if (nativeBest > run.best) {
            run = {0.f, static_cast<float>(nativeBest)};
            progress.dirty = true;
        }
    }
    return &progress;
}

void deleteBestRuns(LevelProgress& progress, const std::string& start) {
    const bool all = start.empty();
    if (all) progress.runs.clear();
    else progress.runs.erase(start);
    if (all || progress.pinned == start) progress.pinned.clear();
    // An explicit deletion resets the mod's record without importing GD's old percent again.
    if (all || start == fullRunKey) progress.ignoreNativeBest = true;
    if (all || start == currentStart) currentStart.clear();
    progress.dirty = true;
    (void)Mod::get()->saveData();
}

void drawRunDeletion(LevelProgress* progress) {
    if (!ImGui::BeginPopupModal(deleteRunsPopup, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    const auto& start = pendingRunDeletion.start;
    const bool all = start.empty();
    if (!progress || pendingRunDeletion.owner != progress || progress->runs.empty()
        || (!all && !progress->runs.contains(start))) {
        pendingRunDeletion = {};
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    if (all) {
        ImGui::Text("Clear all %zu Best Runs on this level?", progress->runs.size());
    } else {
        const auto& run = progress->runs.at(start);
        ImGui::Text("Delete the %.2f%% - %.2f%% run?", run.from, run.best);
    }
    ImGui::TextWrapped("%s", progress->name.c_str());
    const bool cancel = ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    const bool confirm = ImGui::Button(all ? "Clear all" : "Delete run");
    if (confirm && !cancel) deleteBestRuns(*progress, start);
    if (confirm || cancel) {
        pendingRunDeletion = {};
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void addAttempt(Visit& visit) {
    ++visit.attempts;
    if (auto* progress = visit.progress) {
        ++progress->attempts;
        ++progress->sessionAttempts;
        ++attemptsRevision;
        progress->dirty = true;
    }
}

AttemptTotals selectedAttempts(const LevelProgress& owner) {
    if (owner.totalsRevision == attemptsRevision) return owner.selectedTotals;
    AttemptTotals result;
    for (const auto& key : owner.selectedLevels) {
        if (auto it = levels.find(key); it != levels.end()) {
            result.session += it->second.sessionAttempts;
            result.total += it->second.attempts;
        }
    }
    owner.selectedTotals = result;
    owner.totalsRevision = attemptsRevision;
    return result;
}

void updateAttemptHud(hud::Overlay& overlay, CCNode* parent, const Visit& visit) {
    using hud::Metric;
    const auto setCounter = [&](Metric metric, const char* label, unsigned flag, bool available, int64_t count) {
        if (available && (attemptDisplay & flag)) {
            overlay.setValue(parent, metric, {count}, [&] { return fmt::format("{}: {}", label, count); });
        } else overlay.hide(metric);
    };
    const auto* progress = visit.progress;
    setCounter(Metric::VisitAttempts, "Visit attempts", ThisVisit, true, visit.attempts);
    setCounter(Metric::LevelAttempts, "Level attempts", LevelTotal, progress, progress ? progress->attempts : 0);
    const bool hasSelection = progress && !progress->selectedLevels.empty();
    const auto selected = hasSelection && (attemptDisplay & (SelectedSession | SelectedTotal))
        ? selectedAttempts(*progress) : AttemptTotals{};
    setCounter(Metric::SelectedSession, "Selected session", SelectedSession, hasSelection, selected.session);
    setCounter(Metric::SelectedTotal, "Selected total", SelectedTotal, hasSelection, selected.total);
}

class $modify(StatsEditorLayer, LevelEditorLayer) {
    struct Fields {
        Visit visit;
        hud::Overlay overlay;
        bool testing = false;
    };

    bool init(GJGameLevel* level, bool noUI) {
        if (!LevelEditorLayer::init(level, noUI)) return false;
        load();
        m_fields->visit.progress = remember(level);
        return true;
    }

    void onPlaytest() {
        LevelEditorLayer::onPlaytest();
        m_fields->testing = true;
        addAttempt(m_fields->visit);
    }

    void onStopPlaytest() {
        m_fields->testing = false;
        m_fields->overlay.hide();
        LevelEditorLayer::onStopPlaytest();
    }

    void postUpdate(float dt) {
        LevelEditorLayer::postUpdate(dt);
        if (!m_fields->testing) return;
        auto& overlay = m_fields->overlay;
        updateAttemptHud(overlay, this, m_fields->visit);
        overlay.layout(false, true);
    }
};

Visit* currentVisit() {
    if (PlayLayer::get()) return &playVisit;
    if (auto* editor = LevelEditorLayer::get()) return &static_cast<StatsEditorLayer*>(editor)->m_fields->visit;
    return nullptr;
}

void refreshAttemptLevels() {
    auto* local = LocalLevelManager::get();
    auto* game = GameLevelManager::get();
    if (!local || !game) return;
    for (int id = 1; id <= 22; ++id) remember(game->getMainLevel(id, true));
    for (int id = 5001; id <= 5004; ++id) remember(game->getMainLevel(id, true));
    if (auto* created = local->getCreatedLevels(0)) {
        for (auto* level : CCArrayExt<GJGameLevel*>(created)) remember(level);
    }
    if (auto* saved = game->getSavedLevels(false, 0)) {
        for (auto* level : CCArrayExt<GJGameLevel*>(saved)) remember(level);
    }
}

std::string_view sourceLabel(std::string_view key) {
    if (key.starts_with("editor:")) return "Creator";
    if (key.starts_with("main:")) return "Official";
    if (key.starts_with("daily:")) return "Daily / Weekly";
    if (key.starts_with("gauntlet:")) return "Gauntlet";
    return "Online";
}

} // namespace

$on_mod(DataSaved) {
    for (auto& [key, progress] : levels) {
        if (!progress.dirty) continue;
        auto runs = matjson::Value::object();
        for (const auto& [start, run] : progress.runs) {
            if (run.best > run.from) runs.set(start, std::array{run.from, run.best});
        }
        auto& container = Mod::get()->getSaveContainer()[statsKey];
        if (!container.isObject()) container = matjson::Value::object();
        container.set(key, matjson::makeObject({
            {"name", progress.name}, {"attempts", progress.attempts},
            {"pinned", progress.pinned}, {"runs", std::move(runs)}, {"selected", progress.selectedLevels},
            {"ignore_native_best", progress.ignoreNativeBest},
        }));
        progress.dirty = false;
    }
}

void levelStats::enterPlay(GJGameLevel* level) {
    load();
    playVisit = {remember(level), 0};
    pendingRunDeletion = {};
    clearRun();
}

void levelStats::leavePlay() {
    playVisit = {};
    pendingRunDeletion = {};
    clearRun();
}

void levelStats::addPlayAttempt() {
    addAttempt(playVisit);
}

void levelStats::clearRun() {
    currentStart.clear();
}

void levelStats::selectRun(PlayLayer* play) {
    if (!playVisit.progress || !play->m_player1 || play->m_isPlatformer) return;
    if (auto* start = play->m_startPosObject) {
        const float from = play->getCurrentPercent();
        if (!std::isfinite(from)) return;
        currentStart = startKey(start);
        currentFrom = std::clamp(from, 0.f, 100.f);
    } else {
        currentStart = fullRunKey;
        currentFrom = 0.f;
    }
    const auto best = playVisit.progress->runs.find(currentStart);
    bestAtStart = best == playVisit.progress->runs.end() ? currentFrom : best->second.best;
}

void levelStats::updateRun(float percent) {
    if (currentStart.empty() || !std::isfinite(percent) || percent <= currentFrom) return;
    auto& progress = *playVisit.progress;
    auto& run = progress.runs.try_emplace(currentStart, BestRun{currentFrom, currentFrom}).first->second;
    percent = std::clamp(percent, 0.f, 100.f);
    if (percent > run.best) {
        run = {currentFrom, percent};
        progress.dirty = true;
    }
}

bool levelStats::newBestThisAttempt() {
    if (currentStart.empty()) return false;
    const auto& runs = playVisit.progress->runs;
    const auto best = runs.find(currentStart);
    return best != runs.end() && best->second.best > bestAtStart;
}

std::optional<levelStats::BestRun> levelStats::bestRunForStart(StartPosObject* start) {
    if (const auto* progress = playVisit.progress) {
        const auto key = start ? startKey(start) : std::string(fullRunKey);
        const auto run = progress->runs.find(key);
        if (run != progress->runs.end()) return run->second;
    }
    return std::nullopt;
}

void levelStats::updateRunHud(hud::Overlay& overlay, CCNode* parent, const PlayLayer& play) {
    const auto* progress = playVisit.progress;
    if (progress) {
        const auto& runKey = autoStartPosRun && !play.m_isPlatformer ? activeRunKey(play) : progress->pinned;
        if (const auto run = progress->runs.find(runKey); run != progress->runs.end()) {
            const auto [from, best] = run->second;
            overlay.setValue(parent, hud::Metric::BestRun,
                {std::bit_cast<uint32_t>(from), std::bit_cast<uint32_t>(best)},
                [&] { return fmt::format("Run: {:.2f}% - {:.2f}%", from, best); });
            return;
        }
    }
    overlay.hide(hud::Metric::BestRun);
}

void levelStats::updatePlayAttemptHud(hud::Overlay& overlay, CCNode* parent) {
    updateAttemptHud(overlay, parent, playVisit);
}

void levelStats::registerKeybinds() {
    using keybinds::Group;
    keybinds::add(Group::Progress, "auto_best_run", "Auto Best Run HUD", [] {
        load();
        autoStartPosRun = !autoStartPosRun;
        Mod::get()->setSavedValue(autoStartPosKey, autoStartPosRun);
        return true;
    }, {}, false, [] { load(); return autoStartPosRun; });
    keybinds::addPopup(Group::Progress, "delete_current_best_run", "Delete Best Run for current start", [] {
        const auto* play = PlayLayer::get();
        return play && !play->m_isPlatformer && playVisit.progress
            && playVisit.progress->runs.contains(activeRunKey(*play));
    });
    keybinds::addPopup(Group::Progress, "clear_best_runs", "Clear Best Runs on this level", [] {
        const auto* play = PlayLayer::get();
        return play && !play->m_isPlatformer && playVisit.progress && !playVisit.progress->runs.empty();
    });
    struct CounterBinding { const char* id; const char* name; unsigned flag; };
    constexpr CounterBinding counters[] = {
        {"visit_attempts", "Attempts this visit", ThisVisit}, {"level_attempts", "Level attempts total", LevelTotal},
        {"selected_session", "Selected attempts this session", SelectedSession}, {"selected_total", "Selected attempts total", SelectedTotal},
    };
    for (const auto& [id, name, flag] : counters) {
        keybinds::add(Group::Progress, id, name, [flag = flag] {
            load();
            attemptDisplay ^= flag;
            Mod::get()->setSavedValue(displayKey, attemptDisplay);
            return true;
        }, {}, false, [flag = flag] { load(); return (attemptDisplay & flag) != 0; });
    }
    keybinds::addPopup(Group::Progress, "choose_attempt_levels", "Choose levels for Selected attempts", [] {
        const auto* visit = currentVisit();
        return visit && visit->progress;
    });
}

void levelStats::drawBestRuns(bool&) {
    load();
    if (ImGui::Checkbox("Auto Best Run HUD", &autoStartPosRun)) {
        Mod::get()->setSavedValue(autoStartPosKey, autoStartPosRun);
    }
    ImGui::SetItemTooltip("Show the record for the current start, including 0%%.");

    const bool deleteCurrent = keybinds::takePopup("delete_current_best_run");
    const bool clearAll = keybinds::takePopup("clear_best_runs");
    auto* play = PlayLayer::get();
    auto* progress = play && !play->m_isPlatformer ? playVisit.progress : nullptr;
    if (!progress || progress->runs.empty()) {
        if (!play) ImGui::TextWrapped("Play a level to see runs.");
        else if (play->m_isPlatformer) ImGui::TextWrapped("Classic levels only.");
        else ImGui::TextWrapped("Play from the start or a StartPos.");
        drawRunDeletion(progress);
        return;
    }

    std::optional<std::string> deleteRequest;
    if (ImGui::Button("Clear all") || clearAll) deleteRequest.emplace();
    ImGui::SetItemTooltip("Clear Best Runs for this level.");
    if (deleteCurrent) {
        auto start = activeRunKey(*play);
        if (progress->runs.contains(start)) deleteRequest = std::move(start);
    }

    std::unordered_map<std::string, unsigned> starts;
    if (auto* objects = play->getStartPosObjectsForCurrentMode()) {
        for (unsigned i = 0; i < objects->count(); ++i) {
            starts.try_emplace(startKey(static_cast<StartPosObject*>(objects->objectAtIndex(i))), i + 1);
        }
    }
    std::vector<const std::unordered_map<std::string, BestRun>::value_type*> rows;
    for (const auto& entry : progress->runs) rows.push_back(&entry);
    std::ranges::sort(rows, [](const auto* a, const auto* b) {
        if (a->second.from != b->second.from) return a->second.from < b->second.from;
        return a->first < b->first;
    });

    constexpr size_t visibleRows = 8;
    ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame;
    float height = 0.f;
    if (rows.size() > visibleRows) {
        flags |= ImGuiTableFlags_ScrollY;
        height = (visibleRows + 1) * (ImGui::GetTextLineHeight() + 2.f * ImGui::GetStyle().CellPadding.y);
    }
    if (ImGui::BeginTable("##best-runs", 3, flags, ImVec2(0.f, height))) {
        ImGui::TableSetupColumn("From");
        ImGui::TableSetupColumn("Best");
        ImGui::TableSetupColumn("##delete", ImGuiTableColumnFlags_WidthFixed,
            ImGui::CalcTextSize("X").x + 2.f * ImGui::GetStyle().FramePadding.x);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        for (const auto* row : rows) {
            const auto& [key, run] = *row;
            ImGui::TableNextRow();
            if (key == currentStart) {
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, ImGui::GetColorU32(ImGuiCol_Header));
            }
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID(key.c_str());
            const bool pinned = progress->pinned == key;
            const auto start = starts.find(key);
            const auto label = start == starts.end() ? fmt::format("{:.2f}%###run", run.from)
                : fmt::format("{:.2f}% #{}###run", run.from, start->second);
            const char* pinTooltip = autoStartPosRun ? (pinned ? "Clear manual pin" : "Pin for manual display")
                : (pinned ? "Unpin from HUD" : "Pin to HUD");
            bool togglePin = ImGui::Selectable(label.c_str(), pinned);
            ImGui::SetItemTooltip("%s", pinTooltip);
            ImGui::TableSetColumnIndex(1);
            const auto best = fmt::format("{:.2f}%###best", run.best);
            togglePin |= ImGui::Selectable(best.c_str(), pinned);
            ImGui::SetItemTooltip("%s", pinTooltip);
            if (togglePin) {
                progress->pinned = pinned ? std::string{} : key;
                progress->dirty = true;
            }
            ImGui::TableSetColumnIndex(2);
            if (ImGui::SmallButton("X")) deleteRequest = key;
            ImGui::SetItemTooltip("Delete this run");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (deleteRequest) {
        pendingRunDeletion = {progress, std::move(*deleteRequest)};
        ImGui::OpenPopup(deleteRunsPopup);
    }
    drawRunDeletion(progress);
}

void levelStats::drawAttempts(bool&) {
    load();
    const auto* current = currentVisit();
    auto* owner = current ? current->progress : nullptr;

    const auto previousDisplay = attemptDisplay;
    const auto counter = [](const char* title, unsigned flag, std::optional<int64_t> count, const char* description) {
        auto label = count ? fmt::format("{}: {}", title, *count) : std::string(title);
        label += fmt::format("###attempt-{}", flag);
        ImGui::CheckboxFlags(label.c_str(), &attemptDisplay, flag);
        ImGui::SetItemTooltip("Show on HUD. %s", description);
    };
    const auto selected = owner && !owner->selectedLevels.empty() ? std::optional{selectedAttempts(*owner)} : std::nullopt;
    counter("This visit", ThisVisit, current ? std::optional{current->attempts} : std::nullopt,
        "Attempts since entering this level.");
    counter("Level total", LevelTotal, current && current->progress ? std::optional{current->progress->attempts} : std::nullopt,
        "All attempts on this level.");
    counter("Selected session", SelectedSession, selected ? std::optional{selected->session} : std::nullopt,
        "Attempts this session on the group selected for this level.");
    counter("Selected total", SelectedTotal, selected ? std::optional{selected->total} : std::nullopt,
        "All attempts on the group selected for this level.");
    if (attemptDisplay != previousDisplay) Mod::get()->setSavedValue(displayKey, attemptDisplay);

    static LevelProgress* popupOwner = nullptr;
    ImGui::BeginDisabled(!owner);
    const bool choose = ImGui::Button("Choose levels");
    ImGui::EndDisabled();
    if ((choose || keybinds::takePopup("choose_attempt_levels")) && owner) {
        refreshAttemptLevels();
        popupOwner = owner;
        ImGui::OpenPopup("Levels for attempt total");
    }
    if (!owner) ImGui::SetItemTooltip("Open a level or its editor to choose its group.");
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 31.f, ImGui::GetFontSize() * 22.f), ImGuiCond_Appearing);
    bool popupOpen = true;
    if (!ImGui::BeginPopupModal("Levels for attempt total", &popupOpen, ImGuiWindowFlags_NoSavedSettings)) return;
    if (!owner || owner != popupOwner) {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    auto& selection = owner->selectedLevels;
    ImGui::TextWrapped("For %s", owner->name.c_str());
    if (selection.empty() && !previousSelection.empty() && ImGui::Button("Use previous selection")) {
        selection = previousSelection;
        owner->totalsRevision = 0;
        owner->dirty = true;
    }
    static ImGuiTextFilter filter;
    static int source = 0;
    const char* sources[] = {"All levels", "Creator", "Official", "Online", "Daily / Weekly", "Gauntlet"};
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10.f);
    const bool sourceChanged = ImGui::Combo("##level-source", &source, sources, IM_ARRAYSIZE(sources));
    ImGui::SameLine();
    const bool filterChanged = filter.Draw("Search", ImGui::GetFontSize() * 12.f);

    struct Row {
        const std::string* key;
        LevelProgress* progress;
        std::string_view source;
    };
    static std::vector<Row> rows;
    static uint64_t rowsRevision = 0;
    if (ImGui::IsWindowAppearing() || sourceChanged || filterChanged || rowsRevision != levelListRevision) {
        rows.clear();
        for (auto& [key, progress] : levels) {
            const auto label = sourceLabel(key);
            if (progress.name.empty() || (source && label != sources[source])) continue;
            if (filter.PassFilter(progress.name.c_str()) || filter.PassFilter(key.c_str())) rows.push_back({&key, &progress, label});
        }
        std::ranges::sort(rows, [](const Row& a, const Row& b) {
            if (a.progress->name != b.progress->name) return a.progress->name < b.progress->name;
            return *a.key < *b.key;
        });
        rowsRevision = levelListRevision;
    }

    if (ImGui::BeginChild("##attempt-levels", ImVec2(0.f, -ImGui::GetFrameHeightWithSpacing()), ImGuiChildFlags_Borders)) {
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()));
        while (clipper.Step()) {
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const auto& [key, progress, label] = rows[i];
                auto it = std::ranges::find(selection, *key);
                bool selected = it != selection.end();
                ImGui::PushID(key->c_str());
                if (ImGui::Checkbox("##level", &selected)) {
                    if (selected) selection.push_back(*key);
                    else selection.erase(it);
                    owner->totalsRevision = 0;
                    owner->dirty = true;
                }
                ImGui::SameLine();
                ImGui::Text("%s (%s)  %lld", progress->name.c_str(), label.data(),
                    static_cast<long long>(progress->attempts));
                ImGui::SetItemTooltip("%s", key->c_str());
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
    if (ImGui::Button("Done")) ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    const auto totals = selectedAttempts(*owner);
    ImGui::Text("%zu levels  |  Session: %lld  |  Total: %lld", selection.size(),
        static_cast<long long>(totals.session), static_cast<long long>(totals.total));
    ImGui::EndPopup();
}
