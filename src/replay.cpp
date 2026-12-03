// Replay scheduling, frame fixes and practice rollback adapted from xdBot
// (Zilko and contributors; slideglide/xdBot at 054764c2), with author permission
// as conveyed by the GD Menu maintainer. See docs/replay.md.
#include "replay.hpp"
#include "keybinds.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/GameToolbox.hpp>
#include <Geode/binding/DashRingObject.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/file.hpp>
#include <imgui.h>
#include <asp/fs/fs.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cfloat>
#include <limits>
#include <climits>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <unordered_map>
#include <utility>

using namespace geode::prelude;

namespace {
constexpr int tickRate = 240;
constexpr auto filename = "xdbot-replay.json";

enum class Mode { idle, record, play };

struct Input {
    int frame;
    int button;
    bool player1;
    bool down;

    bool operator==(const Input&) const = default;
};

struct Pose {
    CCPoint position;
    float rotation;
    double yVelocity;
    double xVelocity;

    static Pose capture(PlayerObject* p) {
        if (!p) return {};
        return {p->getPosition(), p->getRotation(), p->m_yVelocity, p->m_platformerXVelocity};
    }

    void alignPosition(PlayerObject* p) const {
        const auto current = p->getPosition();
        if (current.x != position.x || current.y != position.y) p->setPosition(position);
    }

    void apply(PlayerObject* p) const {
        if (!p) return;
        alignPosition(p);
        if (p->getRotation() != rotation) p->setRotation(rotation);
        p->m_yVelocity = yVelocity;
        p->m_platformerXVelocity = xVelocity;
    }
};

struct FrameFix {
    int frame;
    Pose p1, p2;
    bool dual;
};

struct PlayerState {
    Pose pose;
    std::map<int, bool> held;
    bool jumpBuffered;
    bool left, right, leftFirst;
    bool grounded, onSlope, wasOnSlope;
    float slopeVelocity;
    bool dashing;
    double dashX, dashY, dashAngle, dashStartTime;
    Ref<DashRingObject> dashRing;

    static PlayerState capture(PlayerObject* p) {
        if (!p) return {};
        return {
            Pose::capture(p), p->m_holdingButtons, p->m_jumpBuffered,
            p->m_holdingLeft, p->m_holdingRight, p->m_leftPressedFirst,
            p->m_isOnGround, p->m_isOnSlope, p->m_wasOnSlope, p->m_slopeVelocity,
            p->m_isDashing, p->m_dashX, p->m_dashY, p->m_dashAngle, p->m_dashStartTime, p->m_dashRing
        };
    }

    void apply(PlayerObject* p) const {
        if (!p) return;
        pose.apply(p);
        p->m_holdingButtons = held;
        p->m_jumpBuffered = jumpBuffered;
        p->m_holdingLeft = left;
        p->m_holdingRight = right;
        p->m_leftPressedFirst = leftFirst;
        p->m_isOnGround = grounded;
        p->m_isOnSlope = onSlope;
        p->m_wasOnSlope = wasOnSlope;
        p->m_slopeVelocity = slopeVelocity;
        p->m_isDashing = dashing;
        p->m_dashX = dashX;
        p->m_dashY = dashY;
        p->m_dashAngle = dashAngle;
        p->m_dashStartTime = dashStartTime;
        p->m_dashRing = dashRing.data();
    }
};

struct Checkpoint {
    size_t inputs, fixes;
    int frame;
    uint64_t seed;
    PlayerState p1, p2;
    bool dual;
    std::array<bool, 6> recordedButtons;
};

struct Macro {
    std::string level;
    int levelType = -1;
    int editorIndex = 0;
    uint64_t seed = 0;
    std::vector<Input> inputs;
    std::vector<FrameFix> fixes;

    bool empty() const { return inputs.empty() && fixes.empty(); }
};

struct TracePoint {
    int frame;
    CCPoint p1, p2;
    bool dual;
};

struct Trace {
    std::string level;
    int levelType;
    int editorIndex;
    std::vector<Input> inputs;
    std::vector<TracePoint> points;
};

struct ComparedAttempt {
    std::string name;
    std::shared_ptr<const Trace> trace;
    asp::fs::Path path;
};

constexpr size_t comparisonLimit = 8;
constexpr int traceLength = tickRate * 3 / 4;
constexpr char compareTitle[] = "Compare Attempts";
constexpr ImU32 traceColors[comparisonLimit] = {
    IM_COL32(77, 208, 255, 255), IM_COL32(255, 163, 77, 255), IM_COL32(143, 226, 108, 255),
    IM_COL32(219, 148, 255, 255), IM_COL32(255, 224, 105, 255), IM_COL32(255, 110, 150, 255),
    IM_COL32(87, 237, 199, 255), IM_COL32(154, 164, 255, 255),
};

struct Comparison {
    std::deque<ComparedAttempt> recent;
    std::vector<ComparedAttempt> selected;
    std::vector<std::optional<int>> differences;
    unsigned recordedCount = 0;
    double frame = 0.;
    bool playing = false;
    bool showGhosts = false;
    std::string status;
    Ref<CCDrawNode> ghosts;
    uint64_t selectionRevision = 0;
    GJGameLevel* ghostLevel = nullptr;
    uint64_t ghostRevision = 0;
    bool ghostLevelMatches = false;
    std::optional<int> ghostFrame;
} comparison;

struct Session {
    Mode mode = Mode::idle;
    Mode pending = Mode::idle;
    PlayLayer* owner = nullptr;
    Macro macro;
    std::unordered_map<CheckpointObject*, Checkpoint> checkpoints;
    size_t nextInput = 0;
    size_t nextFix = 0;
    int frame = 0;
    int previousFrame = -1;
    bool inputsOnly = false;
    bool resetting = false;
    bool processing = false;
    bool restored = false;
    std::array<bool, 6> recordedButtons{};
    uint64_t loadRequest = 0;
    std::string status = "Ready";
    std::string loadedName;
    asp::fs::Path loadedPath;
} s;

std::string levelKey(PlayLayer* pl) {
    return pl && pl->m_level
        ? fmt::format("{}:{}", static_cast<int>(pl->m_level->m_levelID), pl->m_level->m_levelName)
        : "";
}

bool matchesLevel(PlayLayer* pl, std::string_view key, int levelType, int editorIndex) {
    if (!pl || !pl->m_level || key != levelKey(pl)) return false;
    auto* level = pl->m_level;
    return (levelType < 0 || levelType == static_cast<int>(level->m_levelType))
        && (editorIndex == 0 || editorIndex == level->m_levelIndex);
}

bool sameSource(PlayLayer* pl) {
    return matchesLevel(pl, s.macro.level, s.macro.levelType, s.macro.editorIndex);
}

std::shared_ptr<const Trace> makeTrace(const Macro& macro) {
    if (macro.fixes.empty()) return {};
    auto trace = std::make_shared<Trace>(Trace{macro.level, macro.levelType, macro.editorIndex, macro.inputs, {}});
    trace->points.reserve(macro.fixes.size());
    for (const auto& fix : macro.fixes) {
        trace->points.push_back({fix.frame, fix.p1.position, fix.p2.position, fix.dual});
    }
    return trace;
}

void rememberAttempt() {
    if (s.macro.fixes.size() < 2) return;
    auto name = fmt::format("Attempt {}", ++comparison.recordedCount);
    comparison.recent.push_front({std::move(name), makeTrace(s.macro), {}});
    if (comparison.recent.size() > comparisonLimit) comparison.recent.pop_back();
}

std::optional<int> firstDifference(const Trace& reference, const Trace& other) {
    const auto [a, b] = std::mismatch(reference.inputs.begin(), reference.inputs.end(),
        other.inputs.begin(), other.inputs.end());
    if (a == reference.inputs.end() && b == other.inputs.end()) return std::nullopt;
    const int frame = std::min(a == reference.inputs.end() ? INT_MAX : a->frame,
        b == other.inputs.end() ? INT_MAX : b->frame);
    return frame <= std::min(reference.points.back().frame, other.points.back().frame)
        ? std::optional{frame} : std::nullopt;
}

void resetComparisonPlayback() {
    ++comparison.selectionRevision;
    comparison.frame = 0.;
    comparison.playing = false;
    comparison.differences.clear();
    if (comparison.selected.size() < 2) comparison.showGhosts = false;
    if (comparison.selected.empty()) return;
    const auto& base = *comparison.selected.front().trace;
    for (const auto& entry : comparison.selected) comparison.differences.push_back(firstDifference(base, *entry.trace));
}

void selectAttempt(ComparedAttempt entry) {
    comparison.status.clear();
    if (comparison.selected.size() == comparisonLimit) {
        comparison.status = fmt::format("Select up to {} attempts", comparisonLimit);
        return;
    }
    if (!comparison.selected.empty()) {
        const auto& first = *comparison.selected.front().trace;
        const auto& next = *entry.trace;
        if (first.level != next.level || (first.levelType >= 0 && next.levelType >= 0 && first.levelType != next.levelType)
            || (first.editorIndex != 0 && next.editorIndex != 0 && first.editorIndex != next.editorIndex)) {
            comparison.status = "Choose attempts from the same level";
            return;
        }
    }
    comparison.selected.push_back(std::move(entry));
    resetComparisonPlayback();
}

std::span<const TracePoint> frameTrail(const Trace& trace, int frame, bool keepEnd = false) {
    const auto& points = trace.points;
    if (frame < points.front().frame || (!keepEnd && frame > points.back().frame)) return {};
    frame = std::min(frame, points.back().frame);
    const auto first = std::lower_bound(points.begin(), points.end(), std::max(0, frame - traceLength),
        [](const TracePoint& p, int tick) { return p.frame < tick; });
    const auto last = std::upper_bound(first, points.end(), frame,
        [](int tick, const TracePoint& p) { return tick < p.frame; });
    return {first, last};
}

bool continuousTrace(CCPoint from, CCPoint to, int ticks) {
    return ticks <= 16 && std::abs(to.x - from.x) <= 120.f && std::abs(to.y - from.y) <= 120.f;
}

bool playingTick(PlayLayer* pl) {
    return pl && !pl->m_hasCompletedLevel && !pl->m_isPaused
        && pl->m_player1 && !pl->m_player1->m_isDead
        && (!pl->m_gameState.m_isDualMode || (pl->m_player2 && !pl->m_player2->m_isDead));
}

void resetClock() {
    s.frame = 0;
    s.previousFrame = -1;
    s.recordedButtons = {};
    s.nextInput = 0;
    s.nextFix = s.mode == Mode::play && s.inputsOnly ? s.macro.fixes.size() : 0;
}

void releaseButtons(PlayLayer* pl) {
    if (!pl) return;
    pl->m_queuedButtons.clear();
    if (pl->m_player1) pl->m_player1->releaseAllButtons();
    if (pl->m_player2) pl->m_player2->releaseAllButtons();
}

matjson::Value writePose(Pose const& pose) {
    auto out = matjson::Value::array();
    out.push(pose.position.x);
    out.push(pose.position.y);
    out.push(pose.rotation);
    out.push(pose.yVelocity);
    out.push(pose.xVelocity);
    return out;
}

bool readPose(matjson::Value const& in, Pose& pose) {
    if (!in.isArray() || in.size() != 5) return false;
    double numbers[5];
    for (size_t i = 0; i < 5; ++i) {
        numbers[i] = in[i].asDouble().unwrapOr(std::numeric_limits<double>::quiet_NaN());
        if (!std::isfinite(numbers[i]) || std::abs(numbers[i]) > 1e9) return false;
    }
    pose = {{static_cast<float>(numbers[0]), static_cast<float>(numbers[1])},
        static_cast<float>(numbers[2]), numbers[3], numbers[4]};
    return true;
}

asp::fs::Path libraryDirectory() {
    return Mod::get()->getSaveDir() / "macros";
}

void invalidateLibrary();

void save(std::string name = {}) {
    if (s.macro.empty()) { s.status = "Nothing to save"; return; }
    if (name.empty()) {
        const auto separator = s.macro.level.find(':');
        name = s.macro.level.substr(separator == std::string::npos ? 0 : separator + 1);
    }
    for (auto& ch : name) {
        if (static_cast<unsigned char>(ch) < 32 || std::string_view("<>:\"/\\|?*").find(ch) != std::string_view::npos) {
            ch = '_';
        }
    }
    if (name.empty()) name = "Replay";
    const auto directory = libraryDirectory();
    if (!directory.exists() && !utils::file::createDirectoryAll(directory)) {
        s.status = "Cannot create macro library";
        return;
    }
    // The prefix also keeps Windows device names from becoming file names.
    const std::string base = "Macro - " + name;
    std::string unique = base;
    for (unsigned i = 2; (directory / (unique + ".json")).exists(); ++i) {
        unique = fmt::format("{} ({})", base, i);
    }
    auto out = matjson::Value();
    out["version"] = 1;
    out["tps"] = tickRate;
    out["level"] = s.macro.level;
    out["levelType"] = s.macro.levelType;
    out["editorIndex"] = s.macro.editorIndex;
    out["seed"] = std::to_string(s.macro.seed);
    out["inputs"] = matjson::Value::array();
    out["fixes"] = matjson::Value::array();
    for (auto const& input : s.macro.inputs) {
        auto item = matjson::Value::array();
        item.push(input.frame);
        item.push(input.button);
        item.push(input.player1);
        item.push(input.down);
        out["inputs"].push(std::move(item));
    }
    for (auto const& fix : s.macro.fixes) {
        auto item = matjson::Value::array();
        item.push(fix.frame);
        item.push(writePose(fix.p1));
        item.push(writePose(fix.p2));
        item.push(fix.dual);
        out["fixes"].push(std::move(item));
    }
    const auto path = directory / (unique + ".json");
    const auto result = utils::file::writeStringSafe(path, out.dump());
    s.status = result ? "Saved" : "Save failed";
    if (result) {
        ++s.loadRequest;
        invalidateLibrary();
        s.loadedPath = path;
        s.loadedName = unique.substr(8);
        log::info("Replay saved: {} inputs, {} frame fixes", s.macro.inputs.size(), s.macro.fixes.size());
    }
}

bool decode(matjson::Value const& in, Macro& macro) {
    if (in["version"].asInt().unwrapOr(0) != 1 || in["tps"].asInt().unwrapOr(0) != tickRate
        || !in["inputs"].isArray() || !in["fixes"].isArray()) return false;
    macro.level = in["level"].asString().unwrapOr("");
    if (macro.level.empty()) return false;
    macro.levelType = in["levelType"].asInt().unwrapOr(-1);
    macro.editorIndex = in["editorIndex"].asInt().unwrapOr(0);
    auto seed = utils::numFromString<uint64_t>(in["seed"].asString().unwrapOr(""));
    if (!seed) return false;
    macro.seed = seed.unwrap();
    int last = 0;
    for (auto const& item : in["inputs"]) {
        if (!item.isArray() || item.size() != 4) return false;
        const auto frame = item[0].asInt().unwrapOr(-1);
        const auto button = item[1].asInt().unwrapOr(0);
        auto p1 = item[2].asBool();
        auto down = item[3].asBool();
        if (frame < last || frame > INT_MAX || button < 1 || button > 3 || !p1 || !down) return false;
        last = static_cast<int>(frame);
        macro.inputs.push_back({last, static_cast<int>(button), p1.unwrap(), down.unwrap()});
    }
    last = -1;
    for (auto const& item : in["fixes"]) {
        if (!item.isArray() || item.size() != 4) return false;
        const auto frame = item[0].asInt().unwrapOr(-1);
        auto dual = item[3].asBool();
        FrameFix fix{};
        if (frame <= last || frame > INT_MAX || !dual || !readPose(item[1], fix.p1)
            || !readPose(item[2], fix.p2)) return false;
        fix.frame = last = static_cast<int>(frame);
        fix.dual = dual.unwrap();
        macro.fixes.push_back(fix);
    }
    return !macro.empty();
}

struct FileStamp {
    uint64_t size;
    std::optional<asp::SystemTime> modifiedAt;

    bool operator==(const FileStamp&) const = default;
};

std::optional<FileStamp> fileStamp(const asp::fs::Path& path) {
    const auto info = path.metadata();
    if (!info || !info.unwrap().isFile()) return std::nullopt;
    const auto& file = info.unwrap();
    return FileStamp{file.size, file.modifiedAt};
}

struct LibraryEntry {
    asp::fs::Path path;
    std::string name;
    std::string level;
    FileStamp stamp;
};

struct Library {
    std::vector<LibraryEntry> entries;
    bool readFailed = false;
};

Library catalog;
bool libraryLoading = false;
bool libraryDirty = true;
uint64_t libraryRevision = 0;

void invalidateLibrary() {
    libraryDirty = true;
    ++libraryRevision;
}

Library readLibrary(const asp::fs::Path& saveDir, const Library& previous) {
    Library library;
    auto& entries = library.entries;
    std::unordered_map<asp::fs::PathView, const LibraryEntry*> indexed;
    indexed.reserve(previous.entries.size());
    for (const auto& entry : previous.entries) indexed.emplace(entry.path.view(), &entry);
    auto add = [&](asp::fs::Path const& path, std::string name) {
        const auto stamp = fileStamp(path);
        if (!stamp) return;
        if (const auto old = indexed.find(path.view()); old != indexed.end() && stamp->modifiedAt
            && old->second->stamp == *stamp && !old->second->level.empty()) {
            entries.push_back(*old->second);
            return;
        }
        auto json = utils::file::readJson(path);
        auto level = json ? json.unwrap()["level"].asString().unwrapOr("") : "";
        entries.push_back({path, std::move(name), std::move(level), *stamp});
    };
    const auto directory = saveDir / "macros";
    if (directory.exists()) {
        if (auto files = utils::file::readDirectory(directory); files) {
            for (auto const& path : files.unwrap()) {
                const auto file = path.filename();
                if (!file) continue;
                auto name = file->view();
                if (name.starts_with("Macro - ") && name.ends_with(".json"))
                    add(path, std::string(name.substr(8, name.size() - 13)));
            }
        } else library.readFailed = true;
    }
    add(saveDir / filename, "Previous save");
    std::sort(entries.begin(), entries.end(), [](auto const& a, auto const& b) {
        return a.name < b.name;
    });
    return library;
}

void refreshLibrary() {
    if (ImGui::IsWindowAppearing() && !libraryLoading) libraryDirty = true;
    if (libraryLoading || !std::exchange(libraryDirty, false)) return;
    libraryLoading = true;
    async::runtime().spawnBlocking<void>([saveDir = Mod::get()->getSaveDir(), previous = catalog, revision = libraryRevision] {
        queueInMainThread([result = readLibrary(saveDir, previous), revision] mutable {
            if (revision == libraryRevision) catalog = std::move(result);
            libraryLoading = false;
        });
    });
}

template <class Convert, class Complete>
void readReplayAsync(LibraryEntry entry, Convert convert, Complete complete) {
    async::runtime().spawnBlocking<void>([entry = std::move(entry), convert, complete] mutable {
        std::optional<std::invoke_result_t<Convert, Macro&&>> value;
        const char* error = "Replay changed. Reopen the library.";
        if (fileStamp(entry.path) == entry.stamp) {
            auto json = utils::file::readJson(entry.path);
            Macro macro;
            if (!json) error = "Cannot read saved replay";
            else if (!decode(json.unwrap(), macro)) error = "Invalid saved replay";
            else if (fileStamp(entry.path) == entry.stamp) value.emplace(convert(std::move(macro)));
        }
        queueInMainThread([entry = std::move(entry), value = std::move(value), error, complete] mutable {
            complete(std::move(entry), std::move(value), error);
        });
    });
}

void load(LibraryEntry entry) {
    const auto request = ++s.loadRequest;
    const auto revision = libraryRevision;
    s.status = "Loading replay...";
    readReplayAsync(std::move(entry), [](Macro&& macro) { return std::move(macro); },
        [request, revision](LibraryEntry loaded, std::optional<Macro> macro, const char* error) {
            if (request != s.loadRequest || replay::active()) return;
            if (revision != libraryRevision) { s.status = "Library changed"; return; }
            if (!macro) { s.status = error; return; }
            s.macro = std::move(*macro);
            s.loadedPath = std::move(loaded.path);
            s.loadedName = std::move(loaded.name);
            s.status = "Loaded";
        });
}

struct PendingAttempt {
    uint64_t request;
    ComparedAttempt attempt;
    bool ready = false;
    const char* error = nullptr;
};

std::deque<PendingAttempt> pendingAttempts;
uint64_t nextAttemptRequest = 0;

void applyPendingAttempts() {
    while (!pendingAttempts.empty() && pendingAttempts.front().ready) {
        auto item = std::move(pendingAttempts.front());
        pendingAttempts.pop_front();
        if (item.error) comparison.status = item.error;
        else selectAttempt(std::move(item.attempt));
    }
}

bool canQueueAttempt() {
    if (comparison.selected.size() + pendingAttempts.size() < comparisonLimit) return true;
    comparison.status = fmt::format("Select up to {} attempts", comparisonLimit);
    return false;
}

void loadComparisonAttempt(const LibraryEntry& entry) {
    if (!canQueueAttempt()) return;
    const auto request = ++nextAttemptRequest;
    const auto revision = libraryRevision;
    comparison.status.clear();
    pendingAttempts.push_back({request, {entry.name, {}, entry.path}});
    readReplayAsync(entry, [](Macro&& macro) { return makeTrace(macro); },
        [request, revision](LibraryEntry, std::optional<std::shared_ptr<const Trace>> trace, const char* error) {
            const auto pending = std::ranges::find(pendingAttempts, request, &PendingAttempt::request);
            if (pending == pendingAttempts.end()) return;
            pending->ready = true;
            if (revision != libraryRevision) pending->error = "Library changed";
            else if (!trace) pending->error = error;
            else if (!*trace) pending->error = "This replay has no recorded positions";
            else pending->attempt.trace = std::move(*trace);
            applyPendingAttempts();
        });
}

struct PreviewLine {
    std::vector<ImVec2> points;
    std::vector<int> starts;
    std::optional<ImVec2> marker;
};

using PreviewLines = std::array<std::array<PreviewLine, 2>, comparisonLimit>;

bool projectTraces(PreviewLines& lines, int frame, ImVec2 origin, ImVec2 area) {
    CCPoint low{FLT_MAX, FLT_MAX}, high{-FLT_MAX, -FLT_MAX};
    const auto include = [&](const CCPoint& point) {
        low.x = std::min(low.x, point.x);
        low.y = std::min(low.y, point.y);
        high.x = std::max(high.x, point.x);
        high.y = std::max(high.y, point.y);
    };
    std::array<std::span<const TracePoint>, comparisonLimit> trails;
    for (size_t i = 0; i < comparison.selected.size(); ++i) {
        const auto& trace = *comparison.selected[i].trace;
        trails[i] = frameTrail(trace, frame, true);
        for (const auto& point : trails[i]) {
            include(point.p1);
            if (point.dual) include(point.p2);
        }
    }
    if (low.x > high.x) return false;

    const float scale = std::min(area.x / std::max(180.f, high.x - low.x + 48.f),
        area.y / std::max(120.f, high.y - low.y + 48.f));
    const CCPoint center{(low.x + high.x) * .5f, (low.y + high.y) * .5f};
    const auto toPixel = [&](const CCPoint& point) -> ImVec2 {
        return {origin.x + area.x * .5f + (point.x - center.x) * scale,
            origin.y + area.y * .5f - (point.y - center.y) * scale};
    };
    for (size_t i = 0; i < comparison.selected.size(); ++i) {
        const auto trail = trails[i];
        for (size_t player = 0; player < 2; ++player) {
            auto& line = lines[i][player];
            line.points.clear();
            line.starts.clear();
            line.marker.reset();
            const TracePoint* previous = nullptr;
            for (const auto& next : trail) {
                if (player && !next.dual) {
                    previous = nullptr;
                    continue;
                }
                const auto& point = player ? next.p2 : next.p1;
                if (!previous || !continuousTrace(player ? previous->p2 : previous->p1, point, next.frame - previous->frame)) {
                    line.starts.push_back(static_cast<int>(line.points.size()));
                }
                line.points.push_back(toPixel(point));
                previous = &next;
            }
            if (previous) line.marker = line.points.back();
        }
    }
    return true;
}

void drawTracePreview(int frame, ImVec2 area) {
    struct Preview {
        PreviewLines lines;
        ImVec2 origin, area;
        uint64_t revision = 0;
        int frame = -1;
        bool hasPositions = false;
    };
    static Preview preview;
    const auto origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(area);
    const ImVec2 end{origin.x + area.x, origin.y + area.y};
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, end, IM_COL32(19, 22, 27, 255), 3.f);
    if (preview.revision != comparison.selectionRevision || preview.frame != frame
        || preview.origin.x != origin.x || preview.origin.y != origin.y
        || preview.area.x != area.x || preview.area.y != area.y) {
        preview.revision = comparison.selectionRevision;
        preview.frame = frame;
        preview.origin = origin;
        preview.area = area;
        preview.hasPositions = projectTraces(preview.lines, frame, origin, area);
    }
    if (!preview.hasPositions) {
        draw->AddText({origin.x + 8.f, origin.y + 8.f}, ImGui::GetColorU32(ImGuiCol_TextDisabled), "No positions at this frame");
        return;
    }
    draw->PushClipRect(origin, end, true);
    for (size_t i = 0; i < comparison.selected.size(); ++i) {
        const auto color = traceColors[i];
        const float radius = 4.f + 1.7f * i;
        for (size_t player = 0; player < 2; ++player) {
            const auto& line = preview.lines[i][player];
            for (size_t index = 0; index < line.starts.size(); ++index) {
                const int start = line.starts[index];
                const int end = index + 1 < line.starts.size() ? line.starts[index + 1] : static_cast<int>(line.points.size());
                if (end - start > 1) draw->AddPolyline(line.points.data() + start, end - start, color, 0, player ? 1.f : 1.7f);
            }
            if (line.marker) draw->AddCircle(*line.marker, radius, color, 0, player ? 1.f : 1.6f);
        }
    }
    draw->PopClipRect();
}

void drawComparison(PlayLayer* play) {
    refreshLibrary();
    auto& selected = comparison.selected;
    const auto available = ImGui::GetContentRegionAvail();
    if (ImGui::BeginChild("##comparison-attempts", {available.x * .31f, available.y}, ImGuiChildFlags_Borders)) {
        ImGui::BeginDisabled(selected.empty() && pendingAttempts.empty());
        if (ImGui::Button("Clear selection")) {
            selected.clear();
            pendingAttempts.clear();
            comparison.status.clear();
            resetComparisonPlayback();
        }
        ImGui::EndDisabled();
        if (!comparison.status.empty()) ImGui::TextWrapped("%s", comparison.status.c_str());

        ImGui::SeparatorText("Recent attempts");
        if (comparison.recent.empty()) ImGui::TextWrapped("Record a replay and retry to collect attempts.");
        for (const auto& entry : comparison.recent) {
            auto chosen = std::ranges::find(selected, entry.trace, &ComparedAttempt::trace);
            const auto pending = std::ranges::find_if(pendingAttempts, [&](const PendingAttempt& item) {
                return item.attempt.trace == entry.trace;
            });
            ImGui::PushID(entry.trace.get());
            if (ImGui::Selectable(entry.name.c_str(), chosen != selected.end() || pending != pendingAttempts.end())) {
                if (chosen != selected.end()) {
                    selected.erase(chosen);
                    resetComparisonPlayback();
                } else if (pending != pendingAttempts.end()) {
                    pendingAttempts.erase(pending);
                    applyPendingAttempts();
                } else if (canQueueAttempt()) {
                    pendingAttempts.push_back({++nextAttemptRequest, entry, true});
                    applyPendingAttempts();
                }
            }
            ImGui::SetItemTooltip("%s", entry.trace->level.c_str());
            ImGui::PopID();
        }

        ImGui::SeparatorText("Saved replays");
        if (libraryLoading) ImGui::TextDisabled("Loading replays...");
        else if (catalog.readFailed) ImGui::TextDisabled("Cannot read replay library");
        else if (catalog.entries.empty()) ImGui::TextDisabled("No saved replays");
        if (!libraryLoading) {
            for (const auto& entry : catalog.entries) {
                auto chosen = std::ranges::find(selected, entry.path, &ComparedAttempt::path);
                const auto pending = std::ranges::find_if(pendingAttempts, [&](const PendingAttempt& item) {
                    return item.attempt.path == entry.path;
                });
                const bool waiting = pending != pendingAttempts.end();
                ImGui::PushID(&entry);
                ImGui::BeginDisabled(entry.level.empty());
                const auto label = entry.name + (waiting ? " (loading)###saved" : "###saved");
                if (ImGui::Selectable(label.c_str(), chosen != selected.end() || waiting)) {
                    if (chosen != selected.end()) {
                        selected.erase(chosen);
                        resetComparisonPlayback();
                    } else if (waiting) {
                        pendingAttempts.erase(pending);
                        applyPendingAttempts();
                    } else loadComparisonAttempt(entry);
                }
                ImGui::EndDisabled();
                ImGui::SetItemTooltip("%s", entry.level.c_str());
                ImGui::PopID();
            }
        }
    }
    ImGui::EndChild();
    ImGui::SameLine();
    if (ImGui::BeginChild("##comparison-preview", {0.f, available.y}, ImGuiChildFlags_Borders)) {
        if (selected.size() < 2) {
            ImGui::TextWrapped("Select two or more attempts from the same level.");
        } else {
            int lastFrame = 0;
            for (const auto& entry : selected) lastFrame = std::max(lastFrame, entry.trace->points.back().frame);
            if (comparison.playing) {
                comparison.frame = std::min<double>(lastFrame, comparison.frame + ImGui::GetIO().DeltaTime * tickRate);
                if (comparison.frame >= lastFrame) comparison.playing = false;
            }
            if (ImGui::Button(comparison.playing ? "Pause" : "Play")) {
                if (comparison.frame >= lastFrame) comparison.frame = 0.;
                comparison.playing = !comparison.playing;
            }
            ImGui::SameLine();
            const auto& source = *selected.front().trace;
            const bool canShowGhosts = matchesLevel(play, source.level, source.levelType, source.editorIndex);
            ImGui::BeginDisabled(!canShowGhosts);
            if (ImGui::Checkbox("Show ghosts in level", &comparison.showGhosts)) replay::updateGhosts(play);
            ImGui::EndDisabled();
            if (!canShowGhosts) ImGui::SetItemTooltip("Open the level to overlay these attempts in play.");

            int frame = static_cast<int>(comparison.frame);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::SliderInt("##comparison-frame", &frame, 0, lastFrame,
                    "Frame %d", ImGuiSliderFlags_AlwaysClamp)) {
                comparison.frame = frame;
                comparison.playing = false;
            }
            for (size_t i = 0; i < selected.size(); ++i) {
                const auto& entry = selected[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(traceColors[i]), "%s", entry.name.c_str());
                ImGui::SameLine();
                if (i == 0) ImGui::TextDisabled("Reference");
                else if (const auto first = comparison.differences[i]) {
                    if (ImGui::SmallButton(fmt::format("First input difference at frame {}", *first).c_str())) {
                        frame = *first;
                        comparison.frame = *first;
                        comparison.playing = false;
                    }
                } else ImGui::TextDisabled("Same inputs in shared frames");
                ImGui::PopID();
            }
            auto area = ImGui::GetContentRegionAvail();
            area.y = std::max(area.y, ImGui::GetFontSize() * 6.f);
            if (area.x > 0.f) drawTracePreview(frame, area);
        }
    }
    ImGui::EndChild();
}

void clearGhosts() {
    comparison.ghostFrame.reset();
    if (!comparison.ghosts) return;
    comparison.ghosts->removeFromParent();
    comparison.ghosts = nullptr;
}

bool currentLevelOnly = false;
bool clearLibraryRequested = false;

void drawLibrary(PlayLayer* pl) {
    static std::vector<LibraryEntry> pending;
    static bool clearAll = false;
    if (ImGui::IsWindowAppearing()) pending.clear();
    refreshLibrary();
    if (libraryLoading) {
        ImGui::TextDisabled("Loading macros...");
        return;
    }
    if (catalog.readFailed) ImGui::TextDisabled("Cannot read macro library");
    auto& entries = catalog.entries;
    const auto level = levelKey(pl);
    if (!level.empty()) ImGui::Checkbox("Current level only", &currentLevelOnly);
    ImGui::BeginDisabled(entries.empty());
    const bool clear = ImGui::Button("Clear library...") || clearLibraryRequested;
    clearLibraryRequested = false;
    if (clear && !entries.empty()) {
        clearAll = true;
        pending = entries;  // Snapshot all levels, including rows hidden by the filter.
    }
    ImGui::EndDisabled();
    bool found = false;
    if (ImGui::BeginTable("macros", 2, ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
            ImGui::GetContentRegionAvail())) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("Delete...").x + ImGui::GetStyle().FramePadding.x * 2.f);
        for (size_t i = 0; i < entries.size(); ++i) {
            auto const& entry = entries[i];
            if (currentLevelOnly && !level.empty() && entry.level != level) continue;
            found = true;
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(entry.level.empty());
            if (ImGui::Selectable(entry.name.c_str())) {
                load(entry);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();
            const auto separator = entry.level.find(':');
            ImGui::SetItemTooltip("%s", entry.level.c_str() + (separator == std::string::npos ? 0 : separator + 1));
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("Delete...")) {
                clearAll = false;
                pending = {entry};
            }
            ImGui::PopID();
        }
        if (!found) {
            ImGui::TableNextColumn();
            ImGui::TextDisabled("No macros to show");
        }
        ImGui::EndTable();
    }

    if (!pending.empty() && !ImGui::IsPopupOpen("Confirm deletion")) ImGui::OpenPopup("Confirm deletion");
    if (ImGui::BeginPopupModal("Confirm deletion", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (clearAll) ImGui::Text("Delete all %zu saved macros from every level?", pending.size());
        else ImGui::Text("Delete the saved macro '%s'?", pending.front().name.c_str());
        if (ImGui::Button("Cancel")) {
            pending.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button(clearAll ? "Delete all" : "Delete macro")) {
            size_t removed = 0;
            for (auto const& entry : pending) {
                if (!asp::fs::removeFile(entry.path)) continue;
                ++removed;
                std::erase_if(entries, [&](auto const& saved) { return saved.path == entry.path; });
                if (s.loadedPath == entry.path) {
                    s.macro = {};
                    s.loadedName.clear();
                    s.loadedPath = {};
                }
            }
            if (removed) {
                ++s.loadRequest;
                invalidateLibrary();
            }
            s.status = fmt::format("Deleted {} of {} macros", removed, pending.size());
            pending.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

// xdBot records button transitions at the point the game consumes them.
// Ignore repeated presses and releases that have no matching press.
void recordMacroInput(Input input) {
    auto& button = s.recordedButtons[(input.player1 ? 0 : 3) + input.button - 1];
    if (button == input.down) return;
    s.macro.inputs.push_back(input);
    button = input.down;
}

void finish(PlayLayer* pl) {
    const auto mode = s.mode;
    s.pending = s.mode = Mode::idle;
    s.checkpoints.clear();
    s.owner = nullptr;
    if (mode == Mode::record) {
        rememberAttempt();
        save();
    }
    if (mode == Mode::play) {
        releaseButtons(pl);
        s.status = "Playback stopped";
    }
}

void scheduleReplay(PlayLayer* play, Mode mode) {
    ++s.loadRequest;
    s.owner = play;
    s.pending = mode;
    s.status = "Close menu to start";
}
} // namespace

bool replay::active() {
    return s.mode != Mode::idle || s.pending != Mode::idle;
}

bool replay::playing() {
    return s.mode == Mode::play;
}

void replay::registerKeybinds() {
    using keybinds::Group;
    keybinds::add(Group::Replay, "record_replay", "Record replay from start", [] {
        auto* play = PlayLayer::get();
        if (active() || levelKey(play).empty()) return false;
        if (!s.macro.empty()) return keybinds::requestPopup("record_replay", Group::Replay);
        scheduleReplay(play, Mode::record);
        return true;
    });
    keybinds::add(Group::Replay, "play_replay", "Play replay from start", [] {
        auto* play = PlayLayer::get();
        if (active() || !play || !play->m_level || play->m_isPracticeMode || s.macro.empty()
            || (s.macro.inputs.empty() && !sameSource(play))) return false;
        scheduleReplay(play, Mode::play);
        return true;
    });
    keybinds::add(Group::Replay, "stop_replay", "Stop replay or recording", [] {
        if (!active()) return false;
        finish(PlayLayer::get());
        return true;
    });
    keybinds::addPopup(Group::Replay, "save_replay_as", "Save replay as", [] { return !active() && !s.macro.empty(); });
    keybinds::addPopup(Group::Replay, "replay_library", "Open replay library", [] { return !active(); });
    keybinds::addPopup(Group::Replay, "compare_attempts", "Compare Attempts", [] { return !active(); });
    keybinds::addPopup(Group::Replay, "clear_replay_library", "Clear replay library (confirm)", [] { return !active(); });
    keybinds::add(Group::Replay, "replay_library_filter", "Replay library: current level only", [] {
        if (levelKey(PlayLayer::get()).empty()) return false;
        currentLevelOnly = !currentLevelOnly;
        return true;
    });
}

void replay::beforeUpdate() {
    if (s.pending == Mode::idle) return;
    auto* pl = PlayLayer::get();
    if (!pl || pl != s.owner) { finish(nullptr); return; }
    if (pl->m_isPaused) return;
    if (s.pending == Mode::play && pl->m_isPracticeMode) {
        finish(nullptr);
        s.status = "Switch to Normal Mode";
        return;
    }
    s.mode = s.pending;
    s.pending = Mode::idle;
    s.checkpoints.clear();
    s.inputsOnly = s.mode == Mode::play && !sameSource(pl);
    resetClock();
    if (s.mode == Mode::record) {
        s.macro = {};
        s.loadedName.clear();
        s.loadedPath = {};
        s.macro.level = levelKey(pl);
        s.macro.levelType = static_cast<int>(pl->m_level->m_levelType);
        if (pl->m_level->m_levelType == GJLevelType::Editor) s.macro.editorIndex = pl->m_level->m_levelIndex;
    }
    releaseButtons(pl);
    pl->resetLevelFromStart();
    s.status = s.mode == Mode::record ? "Recording" : (s.inputsOnly ? "Playing inputs only" : "Playing");
}

void replay::draw() {
    auto* pl = PlayLayer::get();
    if (active()) {
        if (ImGui::Button("Stop", ImVec2(-FLT_MIN, 0))) finish(pl);
    } else {
        ImGui::BeginDisabled(!pl || levelKey(pl).empty());
        if (ImGui::Button("Record from start", ImVec2(-FLT_MIN, 0)) || keybinds::takePopup("record_replay")) {
            if (s.macro.empty()) {
                scheduleReplay(pl, Mode::record);
            } else {
                ImGui::OpenPopup("Replace replay?");
            }
        }
        if (ImGui::BeginPopup("Replace replay?")) {
            ImGui::TextUnformatted("Start a new replay?");
            if (ImGui::Button("Record")) {
                scheduleReplay(pl, Mode::record);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        ImGui::EndDisabled();
        const bool canPlay = pl && pl->m_level && !s.macro.empty() && (!s.macro.inputs.empty() || sameSource(pl));
        ImGui::BeginDisabled(!canPlay || pl->m_isPracticeMode);
        if (ImGui::Button("Play from start", ImVec2(-FLT_MIN, 0))) {
            scheduleReplay(pl, Mode::play);
        }
        ImGui::EndDisabled();
        if (pl && pl->m_isPracticeMode && canPlay) ImGui::TextWrapped("Play in Normal Mode");
        if (canPlay && !sameSource(pl)) ImGui::TextWrapped("Other level: inputs only");
        ImGui::BeginDisabled(s.macro.empty());
        if (ImGui::Button("Save as") || keybinds::takePopup("save_replay_as")) ImGui::OpenPopup("Save macro");
        if (ImGui::BeginPopup("Save macro")) {
            static char name[81]{};
            ImGui::InputTextWithHint("##macro-name", "Macro name", name, sizeof(name));
            if (ImGui::Button("Save")) {
                save(name);
                name[0] = '\0';
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Library") || keybinds::takePopup("replay_library")) ImGui::OpenPopup("Macro library");
        if (keybinds::takePopup("clear_replay_library")) {
            clearLibraryRequested = true;
            ImGui::OpenPopup("Macro library");
        }
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {0.5f, 0.5f});
        ImGui::SetNextWindowSize(ImVec2(440.f, 320.f), ImGuiCond_Always);
        if (ImGui::BeginPopup("Macro library")) {
            drawLibrary(pl);
            ImGui::EndPopup();
        }
        if (!ImGui::IsPopupOpen("Macro library")) clearLibraryRequested = false;
        if (ImGui::Button(compareTitle) || keybinds::takePopup("compare_attempts")) ImGui::OpenPopup(compareTitle);
        const auto display = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, {.5f, .5f});
        ImGui::SetNextWindowSize({display.x * .87f, display.y * .76f}, ImGuiCond_Appearing);
        bool open = true;
        if (ImGui::BeginPopupModal(compareTitle, &open, ImGuiWindowFlags_NoSavedSettings)) {
            drawComparison(pl);
            ImGui::EndPopup();
        }
        if (!ImGui::IsPopupOpen(compareTitle)) comparison.playing = false;
    }
    if (!s.loadedName.empty()) ImGui::TextWrapped("%s", s.loadedName.c_str());
    ImGui::TextWrapped("%s", s.status.c_str());
    if (!s.macro.level.empty()) {
        const auto separator = s.macro.level.find(':');
        ImGui::TextWrapped("%s", s.macro.level.c_str() + separator + 1);
    }
    ImGui::TextWrapped("%zu inputs", s.macro.inputs.size());
}

void replay::updateGhosts(PlayLayer* play) {
    const auto& selected = comparison.selected;
    if (!comparison.showGhosts || selected.size() < 2 || !play || !play->m_started || !play->m_objectLayer) {
        clearGhosts();
        return;
    }
    if (comparison.ghostLevel != play->m_level || comparison.ghostRevision != comparison.selectionRevision) {
        const auto& source = *selected.front().trace;
        comparison.ghostLevelMatches = matchesLevel(play, source.level, source.levelType, source.editorIndex);
        comparison.ghostLevel = play->m_level;
        comparison.ghostRevision = comparison.selectionRevision;
        comparison.ghostFrame.reset();
    }
    if (!comparison.ghostLevelMatches) {
        clearGhosts();
        return;
    }
    if (comparison.ghosts && comparison.ghosts->getParent() != play->m_objectLayer) clearGhosts();
    if (!comparison.ghosts) {
        comparison.ghosts = CCDrawNode::create();
        if (!comparison.ghosts) return;
        comparison.ghosts->setID("replay-ghosts"_spr);
        play->m_objectLayer->addChild(comparison.ghosts, 1000);
    }
    const int frame = std::max(0, static_cast<int>(play->m_gameState.m_levelTime * tickRate));
    if (comparison.ghostFrame == frame) return;
    comparison.ghostFrame = frame;
    auto* drawing = comparison.ghosts.data();
    drawing->clear();
    for (size_t i = selected.size(); i-- > 0;) {
        const auto trail = frameTrail(*selected[i].trace, frame);
        if (trail.empty()) continue;
        const auto tint = ImGui::ColorConvertU32ToFloat4(traceColors[i]);
        const ccColor4F line{tint.x, tint.y, tint.z, .55f};
        const ccColor4F marker{tint.x, tint.y, tint.z, .85f};
        for (size_t j = 12; j < trail.size(); j += 12) {
            const auto& from = trail[j - 12];
            const auto& to = trail[j];
            if (continuousTrace(from.p1, to.p1, to.frame - from.frame))
                drawing->drawSegment(from.p1, to.p1, 1.15f, line);
            if (from.dual && to.dual && continuousTrace(from.p2, to.p2, to.frame - from.frame))
                drawing->drawSegment(from.p2, to.p2, 1.15f, line);
        }
        const auto& current = trail.back();
        const float radius = 4.f + 1.8f * i;
        drawing->drawDot(current.p1, radius, marker);
        if (current.dual) drawing->drawDot(current.p2, radius, marker);
    }
}

class $modify(XdReplayPlayLayer, PlayLayer) {
    void resetLevel() {
        if (s.owner != this || s.mode == Mode::idle) return PlayLayer::resetLevel();
        s.restored = false;
        s.resetting = true;
        PlayLayer::resetLevel();
        s.resetting = false;
        if (s.restored) return;

        resetClock();
        s.checkpoints.clear();
        if (s.mode == Mode::record) {
            rememberAttempt();
            s.macro.inputs.clear();
            s.macro.fixes.clear();
            s.macro.seed = GameToolbox::getfast_srand();
        } else if (!s.inputsOnly) {
            GameToolbox::fast_srand(s.macro.seed);
        }
    }

    void storeCheckpoint(CheckpointObject* cp) {
        PlayLayer::storeCheckpoint(cp);
        if (!cp || s.owner != this || s.mode != Mode::record || s.resetting) return;
        const bool dual = m_gameState.m_isDualMode;
        s.checkpoints.insert_or_assign(cp, Checkpoint{
            s.macro.inputs.size(), s.macro.fixes.size(), s.frame, GameToolbox::getfast_srand(),
            PlayerState::capture(m_player1), PlayerState::capture(dual ? m_player2 : nullptr), dual, s.recordedButtons});
    }

    void removeCheckpoint(bool first) {
        PlayLayer::removeCheckpoint(first);
        if (s.owner != this || !m_checkpointArray) return;
        std::erase_if(s.checkpoints, [&](auto const& item) {
            return !m_checkpointArray->containsObject(item.first);
        });
    }

    void loadFromCheckpoint(CheckpointObject* cp) {
        const bool wasResetting = s.resetting;
        const bool recording = s.owner == this && s.mode == Mode::record;
        auto it = s.checkpoints.find(cp);
        std::optional<Checkpoint> checkpoint;
        if (recording && it != s.checkpoints.end()) checkpoint = it->second;
        if (recording) s.resetting = true;
        PlayLayer::loadFromCheckpoint(cp);
        s.resetting = wasResetting;
        if (!checkpoint) return;

        auto const& state = *checkpoint;
        if (s.macro.fixes.size() > state.fixes + 1) rememberAttempt();
        // Roll back the active macro, keeping the route up to this checkpoint.
        s.macro.inputs.resize(std::min(state.inputs, s.macro.inputs.size()));
        s.macro.fixes.resize(std::min(state.fixes, s.macro.fixes.size()));
        s.recordedButtons = state.recordedButtons;
        s.frame = state.frame;
        s.previousFrame = s.macro.fixes.empty() ? -1 : s.macro.fixes.back().frame;
        s.restored = true;
        state.p1.apply(m_player1);
        if (state.dual) state.p2.apply(m_player2);
        GameToolbox::fast_srand(state.seed);
        std::erase_if(s.checkpoints, [&](auto const& item) {
            return item.second.inputs > state.inputs || item.second.fixes > state.fixes;
        });
    }

    void levelComplete() {
        if (s.owner == this) finish(this);
        PlayLayer::levelComplete();
    }

    void onQuit() {
        if (s.owner == this) finish(this);
        clearGhosts();
        comparison.ghostLevel = nullptr;
        PlayLayer::onQuit();
    }
};

class $modify(XdReplayGameLayer, GJBaseGameLayer) {
    void processQueuedButtons(float dt, bool clearInputQueue) {
        auto* pl = PlayLayer::get();
        if (static_cast<GJBaseGameLayer*>(pl) != static_cast<GJBaseGameLayer*>(this) || s.owner != pl || s.mode == Mode::idle || s.resetting || !playingTick(pl)) {
            GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);
            return;
        }

        const int frame = s.frame;
        const FrameFix* last = nullptr;
        if (s.mode == Mode::play) {
            const int lastInput = s.macro.inputs.empty() ? 0 : s.macro.inputs.back().frame;
            const int lastFix = s.macro.fixes.empty() ? 0 : s.macro.fixes.back().frame;
            if (s.nextInput == s.macro.inputs.size() && s.nextFix == s.macro.fixes.size()
                && frame > std::max(lastInput, lastFix)) {
                finish(pl);
                s.status = "Playback finished";
                GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);
                return;
            }
            m_queuedButtons.clear();
            // The queue stores isPlayer2. handleButton receives the inverse flag.
            while (s.nextInput < s.macro.inputs.size() && s.macro.inputs[s.nextInput].frame <= frame) {
                auto const& input = s.macro.inputs[s.nextInput++];
                queueButton(input.button, input.down, !input.player1, 0.0);
            }
            while (s.nextFix < s.macro.fixes.size() && s.macro.fixes[s.nextFix].frame <= frame)
                last = &s.macro.fixes[s.nextFix++];
            if (last && !m_queuedButtons.empty()) {
                // Wave presses and releases commit trail corners at the current position.
                if (m_player1->m_isDart) last->p1.alignPosition(m_player1);
                if (last->dual && m_gameState.m_isDualMode && m_player2->m_isDart)
                    last->p2.alignPosition(m_player2);
            }
        }

        s.processing = true;
        GJBaseGameLayer::processQueuedButtons(dt, clearInputQueue);
        s.processing = false;
        if (s.owner != pl || s.mode == Mode::idle || !playingTick(pl)) return;
        if (s.mode == Mode::play && last) {
            last->p1.apply(m_player1);
            if (last->dual && m_gameState.m_isDualMode) last->p2.apply(m_player2);
        }
        if (s.mode == Mode::record && frame > s.previousFrame) {
            const bool dual = m_gameState.m_isDualMode;
            s.macro.fixes.push_back({frame, Pose::capture(m_player1),
                Pose::capture(dual ? m_player2 : nullptr), dual});
            s.previousFrame = frame;
        }
        // xdBot's Windows frame counter derives the next tick from game time,
        // not render frames or player X.
        s.frame = std::max(frame, static_cast<int>(m_gameState.m_levelTime * tickRate) + 1);
    }

    void handleButton(bool down, int button, bool player1) {
        auto* pl = PlayLayer::get();
        const bool ours = static_cast<GJBaseGameLayer*>(pl) == static_cast<GJBaseGameLayer*>(this) && pl == s.owner && !s.resetting;
        if (ours && s.mode == Mode::play && !s.processing) return;

        GJBaseGameLayer::handleButton(down, button, player1);
        if (ours && s.mode == Mode::record && s.processing && playingTick(pl) && button >= 1 && button <= 3) {
            recordMacroInput({s.frame, button, player1, down});
        }
    }
};
