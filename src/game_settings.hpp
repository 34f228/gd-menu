#pragma once

namespace gameSettings {
    void draw(bool&);
    void reset();
    bool modalOpen();
    void editKeybind(int action = 0, int chord = 0);
    void registerKeybinds();
}
