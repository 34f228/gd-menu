#pragma once

#include <optional>
#include <string>

class GJGameLevel;
class PlayLayer;
class StartPosObject;
namespace cocos2d { class CCNode; }
namespace hud { class Overlay; }

namespace levelStats {
    struct BestRun {
        float from;
        float best;
    };

    void enterPlay(GJGameLevel* level);
    void leavePlay();
    void addPlayAttempt();

    void clearRun();
    void selectRun(PlayLayer* play);
    void updateRun(float percent);
    bool newBestThisAttempt();
    std::optional<BestRun> bestRunForStart(StartPosObject* start);

    void drawBestRuns(bool& changed);
    void drawAttempts(bool& changed);
    void registerKeybinds();
    void updateRunHud(hud::Overlay& overlay, cocos2d::CCNode* parent, const PlayLayer& play);
    void updatePlayAttemptHud(hud::Overlay& overlay, cocos2d::CCNode* parent);
}
