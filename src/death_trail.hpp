#pragma once

class PlayLayer;
class PlayerObject;
class GameObject;
namespace cocos2d {
    class CCPoint;
    class CCDrawNode;
}

namespace deathTrail {
    void resetLevel();
    void resetAttempt();
    void releaseInputs();
    void update(PlayLayer* play, bool visible, bool advanced);
    void input(PlayLayer* play, bool down, int button, bool player1);
    void collision(PlayLayer* play, PlayerObject* player, GameObject* object);
    bool available(bool lastDeath);
    cocos2d::CCPoint deathPosition();
    cocos2d::CCDrawNode* liveDrawing();
    cocos2d::CCDrawNode* createPhotoDrawing(PlayLayer* play, bool lastDeath);
}
