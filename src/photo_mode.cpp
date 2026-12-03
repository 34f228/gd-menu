#include "photo_mode.hpp"
#include "death_trail.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/GJGroundLayer.hpp>
#include <Geode/binding/PauseLayer.hpp>
#include <Geode/binding/UILayer.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <Geode/utils/file.hpp>
#include <fmt/chrono.h>
#include <imgui.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <limits>

using namespace geode::prelude;

namespace {

struct Photo {
    PlayLayer* play = nullptr;
    CCPoint pan;
    float zoom = 1.f;
    bool dragging = false;
    bool capture = false;
    bool hitboxes = false;
    bool trail = false;
    bool reviewingDeath = false;
    bool buildingHitboxes = false;
    std::array<Ref<CCDrawNode>, 2> drawings;
    Ref<CCDrawNode> trailDrawing;
    std::string status;
};

Photo photo;

asp::fs::Path screenshotDirectory() {
    return Mod::get()->getSaveDir() / "screenshots";
}

void saveScreenshot(const ImVec2& display) {
    const int width = static_cast<int>(display.x);
    const int height = static_cast<int>(display.y);
    const size_t stride = static_cast<size_t>(std::max(0, width)) * 4;
    if (!stride || height <= 0 || height > std::numeric_limits<int>::max() / stride) {
        photo.status = "No frame to capture";
        return;
    }
    const auto directory = screenshotDirectory();
    if (!directory.exists() && !utils::file::createDirectoryAll(directory)) {
        photo.status = "Could not create the screenshots folder";
        return;
    }

    std::vector<unsigned char> pixels(stride * height);
    // The scene is in the back buffer before imgui-cocos submits its draw data.
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glPopClientAttrib();
    for (int y = 0; y < height / 2; ++y) {
        auto* row = pixels.data() + y * stride;
        std::swap_ranges(row, row + stride, pixels.data() + (height - y - 1) * stride);
    }

    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm localTime{};
    localtime_s(&localTime, &now);
    const auto base = fmt::format("GD-{:%Y-%m-%d_%H-%M-%S}", localTime);
    std::string filename = base + ".png";
    for (unsigned i = 2; (directory / filename).exists(); ++i) {
        filename = fmt::format("{}-{}.png", base, i);
    }
    CCImage image;
    if (image.initWithImageData(pixels.data(), static_cast<int>(pixels.size()),
            CCImage::kFmtRawData, width, height, 8)
        && image.saveToFile((directory / filename).string().c_str())) {
        photo.status = "Saved " + filename;
    } else {
        photo.status = "Could not save the screenshot";
    }
}

void buildHitboxes(PlayLayer* play) {
    auto* original = play->m_debugDrawNode;
    if (!original || !original->getParent()) return;
    auto* second = play->m_debugDrawNode2;
    const std::array originals{original, second};
    for (size_t i = 0; i < originals.size(); ++i) {
        auto* node = originals[i];
        if (!node || !node->getParent() || photo.drawings[i]) continue;
        auto* drawing = CCDrawNode::create();
        if (!drawing) continue;
        drawing->setPosition(node->getPosition());
        drawing->setScaleX(node->getScaleX());
        drawing->setScaleY(node->getScaleY());
        drawing->setBlendFunc(node->getBlendFunc());
        node->getParent()->addChild(drawing, node->getZOrder());
        photo.drawings[i] = drawing;
    }
    if (!photo.drawings[0] || (second && !photo.drawings[1])) return;

    // Reuse GD's collision outlines without replacing the gameplay debug geometry.
    const bool disablePlayer = std::exchange(play->m_disablePlayerHitbox, false);
    play->m_debugDrawNode = photo.drawings[0];
    play->m_debugDrawNode2 = photo.drawings[1];
    photo.buildingHitboxes = true;
    play->updateDebugDraw();
    photo.buildingHitboxes = false;
    play->m_debugDrawNode = original;
    play->m_debugDrawNode2 = second;
    play->m_disablePlayerHitbox = disablePlayer;
}

struct CameraLayer {
    Ref<CCNode> node;
    CCPoint position;
    float scaleX = 1.f;
    float scaleY = 1.f;
};

// Apply the photo framing only while drawing so the game camera and physics never move.
struct PhotoFrame {
    CCDirector* director;
    bool displayStats;
    bool displayFps;
    std::array<CameraLayer, 5> camera;
    std::array<Ref<CCNode>, 17> hud;

    PhotoFrame(CCDirector* director, PlayLayer* play, CCScene* scene)
        : director(director), displayStats(director->isDisplayStats()), displayFps(director->m_bDisplayFPS) {
        auto* objects = play->m_objectLayer;
        const std::array<CCNode*, 17> overlays{
            play->m_uiLayer, play->m_attemptLabel, play->m_percentageLabel, play->m_progressBar,
            play->m_progressFill, play->m_statusLabel, play->m_infoLabel,
            scene->getChildByType<PauseLayer>(), play->getChildByType<PauseLayer>(),
            scene->getChildByID("noclip-flash"_spr), director->getNotificationNode(),
            objects ? objects->getChildByID("trajectory"_spr) : nullptr,
            objects ? objects->getChildByID("replay-ghosts"_spr) : nullptr,
            play->m_debugDrawNode, play->m_debugDrawNode2, director->m_pFPSNode, deathTrail::liveDrawing(),
        };
        for (size_t i = 0; i < overlays.size(); ++i) {
            auto* node = overlays[i];
            if (node && node->isVisible()) {
                hud[i] = node;
                node->setVisible(false);
            }
        }
        director->setDisplayStats(false);
        director->m_bDisplayFPS = false;

        if (!photo.reviewingDeath && photo.pan.isZero() && photo.zoom == 1.f) return;
        const std::array<CCNode*, 5> layers{
            objects, play->m_inShaderObjectLayer, play->m_aboveShaderObjectLayer,
            play->m_groundLayer, play->m_groundLayer2,
        };
        const auto size = director->getWinSize();
        const CCPoint center{size.width * 0.5f, size.height * 0.5f};
        const CCPoint offset{photo.pan.x * size.width, photo.pan.y * size.height};
        const auto focus = photo.reviewingDeath && objects
            ? objects->convertToWorldSpace(deathTrail::deathPosition()) : center;
        for (size_t i = 0; i < layers.size(); ++i) {
            auto* node = layers[i];
            if (!node || !node->getParent() || std::find(layers.begin(), layers.begin() + i, node) != layers.begin() + i) continue;
            bool nested = false;
            for (auto* parent = node->getParent(); parent && parent != play; parent = parent->getParent()) {
                if (std::ranges::find(layers, parent) != layers.end()) {
                    nested = true;
                    break;
                }
            }
            if (nested) continue;
            auto* parent = node->getParent();
            const auto pivot = parent->convertToNodeSpace(focus);
            const auto movement = parent->convertToNodeSpace(center + offset) - pivot;
            const auto anchor = node->isIgnoreAnchorPointForPosition() ? node->getAnchorPointInPoints() : CCPoint{};
            auto& original = camera[i];
            original = {node, node->getPosition(), node->getScaleX(), node->getScaleY()};
            node->setPosition(original.position + (original.position + anchor - pivot) * (photo.zoom - 1.f) + movement);
            node->setScaleX(original.scaleX * photo.zoom);
            node->setScaleY(original.scaleY * photo.zoom);
        }
    }

    ~PhotoFrame() {
        for (auto& layer : camera) {
            if (!layer.node) continue;
            layer.node->setPosition(layer.position);
            layer.node->setScaleX(layer.scaleX);
            layer.node->setScaleY(layer.scaleY);
        }
        for (auto& node : hud) if (node) node->setVisible(true);
        director->setDisplayStats(displayStats);
        director->m_bDisplayFPS = displayFps;
    }
};

bool ownsScene(PlayLayer* play, CCScene* scene) {
    if (!scene) return false;
    for (auto* node = static_cast<CCNode*>(play); node; node = node->getParent()) {
        if (node == scene) return true;
    }
    return false;
}

} // namespace

bool photoMode::available(PlayLayer* play) {
    return play && play->m_started && !play->m_hasCompletedLevel && !play->m_levelEndAnimationStarted
        && ownsScene(play, CCDirector::get()->getRunningScene());
}

bool photoMode::begin(PlayLayer* play, bool reviewDeath) {
    if (photo.play || !available(play) || (reviewDeath && !deathTrail::available(true))) return false;
    photo.play = play;
    photo.reviewingDeath = reviewDeath;
    photo.trail = reviewDeath;
    return true;
}

void photoMode::end() {
    for (auto& drawing : photo.drawings) if (drawing) drawing->removeFromParent();
    if (photo.trailDrawing) photo.trailDrawing->removeFromParent();
    photo = {};
}

bool photoMode::active() {
    return photo.play != nullptr;
}

bool photoMode::generatingHitboxes(PlayLayer* play) {
    return photo.play == play && photo.buildingHitboxes;
}

bool photoMode::toggleHitboxes() {
    if (!active()) return false;
    photo.hitboxes = !photo.hitboxes;
    for (auto& drawing : photo.drawings) if (drawing) drawing->setVisible(photo.hitboxes);
    return true;
}

bool photoMode::toggleTrail() {
    if (!active() || !deathTrail::available(photo.reviewingDeath)) return false;
    photo.trail = !photo.trail;
    if (photo.trailDrawing) photo.trailDrawing->setVisible(photo.trail);
    return true;
}

bool photoMode::resetCamera() {
    if (!active()) return false;
    photo.zoom = 1.f;
    photo.pan = CCPoint{};
    return true;
}

bool photoMode::requestCapture() {
    if (!active()) return false;
    photo.capture = true;
    return true;
}

bool photoMode::draw() {
    auto* play = PlayLayer::get();
    if (play != photo.play || !available(play)) return true;

    const auto& io = ImGui::GetIO();
    if (std::exchange(photo.capture, false)) saveScreenshot(io.DisplaySize);
    bool exit = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    bool overControls = false;
    const float font = std::max(ImGui::GetFontSize(), std::clamp(io.DisplaySize.y / 60.f, 16.f, 25.f));
    ImGui::PushFont(nullptr, font / ImGui::GetStyle().FontScaleMain);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {font * 0.56f, font * 0.42f});
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {font * 0.43f, font * 0.22f});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {font * 0.5f, font * 0.32f});
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.8f, ImGui::GetStyle().Alpha));
    ImGui::SetNextWindowPos({io.DisplaySize.x * 0.5f, io.DisplaySize.y - 16.f},
        ImGuiCond_Always, {0.5f, 1.f});
    const char* title = photo.reviewingDeath ? "Death Review###gdmenu-photo" : "Photo Mode###gdmenu-photo";
    if (ImGui::Begin(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings
            | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoNav)) {
        if (ImGui::Button("Save PNG")) requestCapture();
        ImGui::SameLine();
        if (ImGui::Button("Reset camera")) resetCamera();
        ImGui::SameLine();
        bool hitboxes = photo.hitboxes;
        if (ImGui::Checkbox("Hitboxes", &hitboxes)) toggleHitboxes();
        ImGui::SameLine();
        ImGui::BeginDisabled(!deathTrail::available(photo.reviewingDeath));
        bool trail = photo.trail;
        if (ImGui::Checkbox("Trail", &trail)) toggleTrail();
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Open folder") && !utils::file::openFolder(screenshotDirectory())) {
            photo.status = "Take a photo to create the screenshots folder";
        }
        ImGui::SameLine();
        exit |= ImGui::Button("Exit");
        ImGui::TextUnformatted("Drag or use arrows to pan. Scroll to zoom.");
        if (photo.trail) ImGui::TextUnformatted("Dot = press   Diamond = release   X = collision");
        if (!photo.status.empty()) ImGui::TextUnformatted(photo.status.c_str());
        overControls = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    }
    ImGui::End();
    ImGui::PopStyleVar(4);
    ImGui::PopFont();
    if (exit || io.DisplaySize.x <= 0.f || io.DisplaySize.y <= 0.f) return exit;

    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        photo.dragging = !overControls;
    } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        photo.dragging = false;
    } else if (photo.dragging && ImGui::IsMousePosValid()) {
        photo.pan += CCPoint{io.MouseDelta.x / io.DisplaySize.x, -io.MouseDelta.y / io.DisplaySize.y};
    }
    if (!overControls && io.MouseWheel != 0.f) {
        photo.zoom = std::clamp(photo.zoom * std::pow(1.2f, io.MouseWheel), 1.f, 3.f);
    }
    const float step = std::min(io.DeltaTime, 0.05f) * 0.55f;
    photo.pan.x += step * (ImGui::IsKeyDown(ImGuiKey_LeftArrow) - ImGui::IsKeyDown(ImGuiKey_RightArrow));
    photo.pan.y += step * (ImGui::IsKeyDown(ImGuiKey_DownArrow) - ImGui::IsKeyDown(ImGuiKey_UpArrow));
    // GD keeps a margin of objects around its live camera. Reframe that area without advancing visibility triggers.
    const float limit = 0.3f + (photo.zoom - 1.f) * 0.5f;
    photo.pan.x = std::clamp(photo.pan.x, -limit, limit);
    photo.pan.y = std::clamp(photo.pan.y, -limit, limit);
    return false;
}

class $modify(PhotoDirector, CCDirector) {
    void drawScene() {
        if (!photoMode::active()) return CCDirector::drawScene();
        auto* play = PlayLayer::get();
        auto* scene = getRunningScene();
        if (play != photo.play || !ownsScene(play, scene)) return CCDirector::drawScene();
        if (photo.hitboxes && !photo.drawings[0]) buildHitboxes(play);
        if (photo.trail && !photo.trailDrawing)
            photo.trailDrawing = deathTrail::createPhotoDrawing(play, photo.reviewingDeath);
        const PhotoFrame frame(this, play, scene);
        CCDirector::drawScene();
    }
};
