#include "death_trail.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/binding/PlayerObject.hpp>
#include <algorithm>
#include <array>
#include <deque>
#include <optional>
#include <utility>

using namespace geode::prelude;

namespace {
constexpr double historySeconds = 2.;
constexpr double sampleInterval = 1. / 60.;
constexpr ccColor4F p1Color{0.19f, 0.91f, 1.f, 1.f};
constexpr ccColor4F p2Color{0.91f, 0.49f, 1.f, 1.f};
constexpr ccColor4F deathColor{1.f, 0.28f, 0.22f, 1.f};
constexpr ccColor4F clearColor{0.f, 0.f, 0.f, 0.f};

enum class Mark { Press, Release, Death };

struct Sample {
    double time;
    std::array<std::optional<CCRect>, 2> players;
};

struct Marker {
    double time;
    CCPoint position;
    int player;
    Mark mark;
};

struct Trail {
    std::deque<Sample> samples;
    std::deque<Marker> markers;
    std::optional<CCRect> obstacle;
};

Trail live;
Trail lastDeath;
Ref<CCDrawNode> liveNode;
std::array<std::array<bool, 3>, 2> held;
CCPoint lastPosition;
bool dirty = false;

void trim(Trail& trail, double time) {
    const double first = time - historySeconds;
    while (!trail.samples.empty() && (trail.samples.front().time < first || trail.samples.size() > 121))
        trail.samples.pop_front();
    while (!trail.markers.empty() && (trail.markers.front().time < first || trail.markers.size() > 512))
        trail.markers.pop_front();
}

void sample(PlayLayer* play, bool force = false) {
    const double time = play->m_gameState.m_levelTime;
    if (!live.samples.empty() && time < live.samples.back().time) deathTrail::resetAttempt();
    if (!force && !live.samples.empty() && time - live.samples.back().time < sampleInterval - 0.00001) return;
    Sample frame{time, {}};
    if (play->m_player1) frame.players[0] = play->m_player1->getObjectRect();
    if (play->m_gameState.m_isDualMode && play->m_player2) frame.players[1] = play->m_player2->getObjectRect();
    live.samples.push_back(frame);
    trim(live, time);
    dirty = true;
}

void drawRect(CCDrawNode* drawing, const CCRect& rect, float width, const ccColor4F& color) {
    CCPoint points[]{
        {rect.getMinX(), rect.getMinY()}, {rect.getMaxX(), rect.getMinY()},
        {rect.getMaxX(), rect.getMaxY()}, {rect.getMinX(), rect.getMaxY()},
    };
    drawing->drawPolygon(points, 4, clearColor, width, color);
}

void drawTrail(CCDrawNode* drawing, const Trail& trail) {
    if (trail.samples.empty()) return;
    const double time = trail.samples.back().time;
    for (size_t index = 0; index < trail.samples.size(); ++index) {
        if (index % 2 && index + 1 != trail.samples.size()) continue;
        const auto& frame = trail.samples[index];
        for (size_t player = 0; player < frame.players.size(); ++player) {
            if (!frame.players[player]) continue;
            auto color = player == 0 ? p1Color : p2Color;
            color.a = 0.13f + 0.55f * static_cast<float>(
                std::clamp(1. - (time - frame.time) / historySeconds, 0., 1.));
            drawRect(drawing, *frame.players[player], 0.55f, color);
        }
    }
    if (trail.obstacle) drawRect(drawing, *trail.obstacle, 1.f, deathColor);
    for (const auto& marker : trail.markers) {
        const auto point = marker.position;
        const auto color = marker.player == 0 ? p1Color : p2Color;
        switch (marker.mark) {
            case Mark::Press:
                drawing->drawDot(point, 2.5f, color);
                break;
            case Mark::Release: {
                CCPoint diamond[]{point + CCPoint{0.f, 3.f}, point + CCPoint{3.f, 0.f},
                    point + CCPoint{0.f, -3.f}, point + CCPoint{-3.f, 0.f}};
                drawing->drawPolygon(diamond, 4, clearColor, 0.85f, color);
                break;
            }
            case Mark::Death:
                drawing->drawSegment(point + CCPoint{-5.f, -5.f}, point + CCPoint{5.f, 5.f}, 1.3f, deathColor);
                drawing->drawSegment(point + CCPoint{-5.f, 5.f}, point + CCPoint{5.f, -5.f}, 1.3f, deathColor);
                break;
        }
    }
}

CCDrawNode* createDrawing(PlayLayer* play) {
    if (!play->m_objectLayer) return nullptr;
    auto* drawing = CCDrawNode::create();
    if (drawing) play->m_objectLayer->addChild(drawing, 998);
    return drawing;
}
} // namespace

void deathTrail::resetLevel() {
    if (liveNode) liveNode->removeFromParent();
    liveNode = nullptr;
    lastDeath = {};
    resetAttempt();
}

void deathTrail::resetAttempt() {
    live = {};
    releaseInputs();
    dirty = true;
    if (liveNode) liveNode->clear();
}

void deathTrail::releaseInputs() { held = {}; }

void deathTrail::update(PlayLayer* play, bool visible, bool advanced) {
    if (advanced && play->m_started && !play->m_isPaused && !play->m_playerDied && !play->m_hasCompletedLevel)
        sample(play);
    if (!visible) {
        if (liveNode && liveNode->isVisible()) liveNode->setVisible(false);
        return;
    }
    if (liveNode && liveNode->getParent() != play->m_objectLayer) {
        liveNode->removeFromParent();
        liveNode = nullptr;
    }
    if (!liveNode) {
        liveNode = createDrawing(play);
        dirty = true;
    }
    if (!liveNode) return;
    if (!liveNode->isVisible()) liveNode->setVisible(true);
    if (!std::exchange(dirty, false)) return;
    liveNode->clear();
    drawTrail(liveNode, live);
}

void deathTrail::input(PlayLayer* play, bool down, int button, bool player1) {
    if (button < 1 || button > 3) return;
    const int index = player1 ? 0 : 1;
    auto* player = player1 ? play->m_player1 : play->m_player2;
    if (!player || (!player1 && !play->m_gameState.m_isDualMode)) return;
    if (std::exchange(held[index][button - 1], down) == down) return;
    const double time = play->m_gameState.m_levelTime;
    live.markers.push_back({time, player->getPosition(), index, down ? Mark::Press : Mark::Release});
    trim(live, time);
    dirty = true;
}

void deathTrail::collision(PlayLayer* play, PlayerObject* player, GameObject* object) {
    sample(play, true);
    lastPosition = player->getPosition();
    const double time = play->m_gameState.m_levelTime;
    live.markers.push_back({time, lastPosition, player == play->m_player2 ? 1 : 0, Mark::Death});
    trim(live, time);
    lastDeath = live;
    if (object) lastDeath.obstacle = object->getObjectRect();
}

bool deathTrail::available(bool useLastDeath) {
    return !(useLastDeath ? lastDeath : live).samples.empty();
}

CCPoint deathTrail::deathPosition() { return lastPosition; }

CCDrawNode* deathTrail::liveDrawing() { return liveNode; }

CCDrawNode* deathTrail::createPhotoDrawing(PlayLayer* play, bool useLastDeath) {
    auto* drawing = createDrawing(play);
    if (drawing) drawTrail(drawing, useLastDeath ? lastDeath : live);
    return drawing;
}
