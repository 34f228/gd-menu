#pragma once

class PlayLayer;

namespace replay {
    void draw();
    void registerKeybinds();
    bool active();
    bool playing();
    void beforeUpdate();
    void updateGhosts(PlayLayer* play);
}
