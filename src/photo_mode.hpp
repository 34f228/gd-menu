#pragma once

class PlayLayer;

namespace photoMode {
    bool available(PlayLayer* play);
    bool begin(PlayLayer* play, bool reviewDeath = false);
    void end();
    bool active();
    bool generatingHitboxes(PlayLayer* play);
    bool toggleHitboxes();
    bool toggleTrail();
    bool resetCamera();
    bool requestCapture();
    bool draw();
}
