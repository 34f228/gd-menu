#pragma once

class PlayLayer;

namespace trajectory {

void update(PlayLayer* play, bool enabled, bool singleStep);
void clear();
void reset();
bool interceptDeath(PlayLayer* play);

}
