#include "hud.hpp"

#include <Geode/Geode.hpp>
#include <Geode/binding/LevelEditorLayer.hpp>
#include <Geode/binding/PlayLayer.hpp>
#include <Geode/modify/CCDirector.hpp>
#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <optional>

using namespace geode::prelude;

namespace {

using hud::Metric;

constexpr size_t indexOf(Metric metric) { return static_cast<size_t>(metric); }
constexpr size_t widgetCount = indexOf(Metric::Count);
constexpr size_t fpsIndex = indexOf(Metric::Fps);
constexpr float minScale = 0.5f;
constexpr float maxScale = 3.f;

constexpr struct Widget {
    const char* key;
    const char* name;
    const char* example;
    float baseScale;
} widgets[widgetCount] = {
    {"noclip-accuracy", "Noclip Accuracy", "Acc 98.4%", 0.45f},
    {"noclip-deaths", "Noclip Deaths", "Deaths 3", 0.45f},
    {"best-run", "Best Run", "Run: 0.00% - 72.50%", 0.36f},
    {"frame-stepper", "Frame Stepper", "Frame Stepper   Ticks 12", 0.36f},
    {"visit-attempts", "Visit attempts", "Visit attempts: 12", 0.36f},
    {"level-attempts", "Level attempts", "Level attempts: 247", 0.36f},
    {"selected-session", "Selected session", "Selected session: 31", 0.36f},
    {"selected-total", "Selected total", "Selected total: 823", 0.36f},
    {"cps", "CPS", "CPS: 4", 0.36f},
    {"clicks", "Attempt clicks", "Clicks: 32", 0.36f},
    {"inputs", "Input Indicator", "Jump 16f (held)  Left -  Right 6f", 0.36f},
    {"session-time", "Session Time", "Session: 00:12:34", 0.36f},
    {"fps", "FPS Counter", "FPS: 60", 0.25f},
};

struct Style {
    std::optional<CCPoint> position; // Fractions measured from the top left.
    float scale = 1.f;
    float opacity = 110.f / 255.f;
    std::array<float, 3> color{1.f, 1.f, 1.f};
};

using Layout = std::array<Style, widgetCount>;
using Sizes = std::array<CCSize, widgetCount>;
using Positions = std::array<CCPoint, widgetCount>;

Layout layouts[2];
uint64_t styleRevisions[2]{};
bool editorOpen = false;
bool editPractice = false;
size_t selected = 0;
std::optional<ImVec2> dragOffset;

Style defaults(size_t index) {
    Style style;
    if (index == fpsIndex) style.opacity = 1.f;
    return style;
}

const char* saveKey(bool practice) { return practice ? "hud_practice" : "hud_normal"; }

void saveStyle(bool practice, size_t index) {
    ++styleRevisions[practice];
    const auto& style = layouts[practice][index];
    const auto position = style.position.value_or(CCPoint{-1.f, -1.f});
    auto& saved = Mod::get()->getSaveContainer()[saveKey(practice)];
    if (!saved.isObject()) saved = matjson::Value::object();
    saved.set(widgets[index].key, matjson::makeObject({
        {"x", position.x}, {"y", position.y}, {"scale", style.scale},
        {"opacity", style.opacity}, {"color", style.color},
    }));
}

float readFloat(const matjson::Value& saved, float fallback, float min, float max) {
    const auto value = saved.asDouble().unwrapOr(fallback);
    return std::isfinite(value) ? static_cast<float>(std::clamp(value, double(min), double(max))) : fallback;
}

CCPoint fitPosition(CCPoint point, CCSize footprint, CCSize screen) {
    return {
        std::clamp(point.x, 0.f, std::max(0.f, screen.width - footprint.width)),
        std::clamp(point.y, 0.f, std::max(0.f, screen.height - footprint.height)),
    };
}

Positions arrange(const Layout& layout, const Sizes& sizes, CCSize screen, bool editor = false) {
    Positions positions;
    const auto automaticHeight = [&](Metric metric) {
        const auto i = indexOf(metric);
        return layout[i].position ? 0.f : sizes[i].height;
    };
    const float topRow = std::max(automaticHeight(Metric::Accuracy), automaticHeight(Metric::Deaths));
    float rowY = topRow > 0.f ? std::max(21.f, 6.f + topRow) : 6.f;
    if (editor) rowY = 10.f;
    for (size_t i = 0; i < sizes.size(); ++i) {
        const auto& style = layout[i];
        CCPoint point{6.f, rowY};
        if (style.position) {
            point = CCPoint{style.position->x * screen.width, style.position->y * screen.height};
        } else if (i == fpsIndex) {
            point = CCPoint{0.f, 0.f};
        } else if (i <= indexOf(Metric::Deaths)) {
            if (i == indexOf(Metric::Deaths)) {
                const float accuracyWidth = layout[indexOf(Metric::Accuracy)].position
                    ? 0.f : sizes[indexOf(Metric::Accuracy)].width;
                point.x = std::max(113.f, accuracyWidth + 12.f);
            }
            point.y = 6.f;
        } else {
            if (editor) point.x = screen.width - 6.f - sizes[i].width;
            rowY += sizes[i].height;
        }
        positions[i] = fitPosition(point, sizes[i], screen);
    }
    return positions;
}

void applyTint(CCLabelBMFont* label, const Style& style) {
    const auto channel = [](float value) { return static_cast<GLubyte>(std::lround(255.f * value)); };
    const auto color = ccc3(channel(style.color[0]), channel(style.color[1]), channel(style.color[2]));
    if (label->getColor() != color) label->setColor(color);
    const auto opacity = channel(style.opacity);
    if (label->getOpacity() != opacity) label->setOpacity(opacity);
}

void drawPreview(Layout& layout, ImVec2 area) {
    const auto screen = CCDirector::get()->getWinSize();
    if (screen.width <= 0.f || screen.height <= 0.f) return;
    const float zoom = std::min(area.x / screen.width, area.y / screen.height);
    if (zoom <= 0.f) return;

    const ImVec2 size{screen.width * zoom, screen.height * zoom};
    const auto origin = ImGui::GetCursorScreenPos();
    const ImVec2 end{origin.x + size.x, origin.y + size.y};
    ImGui::InvisibleButton("##hud-preview", size);

    Sizes sizes;
    const auto fontSize = [&](size_t i) { return 27.f * widgets[i].baseScale * layout[i].scale * zoom; };
    auto* font = ImGui::GetFont();
    for (size_t i = 0; i < widgetCount; ++i) {
        const auto textSize = font->CalcTextSizeA(fontSize(i), FLT_MAX, 0.f, widgets[i].example);
        sizes[i] = CCSize{textSize.x / zoom, textSize.y / zoom};
    }

    auto positions = arrange(layout, sizes, screen);
    const auto topLeft = [&](size_t i) {
        return ImVec2{origin.x + positions[i].x * zoom, origin.y + positions[i].y * zoom};
    };
    const auto mouse = ImGui::GetIO().MousePos;
    if (ImGui::IsItemActivated()) {
        const auto hit = [&](size_t i) {
            const auto corner = topLeft(i);
            return mouse.x >= corner.x && mouse.y >= corner.y
                && mouse.x <= corner.x + sizes[i].width * zoom
                && mouse.y <= corner.y + sizes[i].height * zoom;
        };
        if (!hit(selected)) {
            for (size_t i = widgetCount; i-- > 0;) {
                if (!hit(i)) continue;
                selected = i;
                break;
            }
        }
        if (hit(selected)) {
            const auto corner = topLeft(selected);
            dragOffset = ImVec2{mouse.x - corner.x, mouse.y - corner.y};
        }
    }
    if (!ImGui::IsItemActive()) dragOffset.reset();
    if (dragOffset && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const auto point = fitPosition({
            (mouse.x - origin.x - dragOffset->x) / zoom,
            (mouse.y - origin.y - dragOffset->y) / zoom,
        }, sizes[selected], screen);
        const CCPoint normalized{point.x / screen.width, point.y / screen.height};
        if (layout[selected].position != normalized) {
            layout[selected].position = normalized;
            saveStyle(editPractice, selected);
            positions = arrange(layout, sizes, screen);
        }
    }

    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, end, IM_COL32(19, 22, 27, 255), 3.f);
    draw->AddRect(origin, end, ImGui::GetColorU32(ImGuiCol_Border), 3.f);
    draw->PushClipRect(origin, end, true);
    const auto drawText = [&](size_t i) {
        const auto corner = topLeft(i);
        const auto& style = layout[i];
        if (i == selected) {
            draw->AddRect(corner, {corner.x + sizes[i].width * zoom, corner.y + sizes[i].height * zoom},
                ImGui::GetColorU32(ImGuiCol_SliderGrab), 2.f);
        }
        const auto color = ImGui::ColorConvertFloat4ToU32({style.color[0], style.color[1], style.color[2], style.opacity});
        draw->AddText(font, fontSize(i), corner, color, widgets[i].example);
    };
    for (size_t i = 0; i < widgetCount; ++i) {
        if (i != selected) drawText(i);
    }
    drawText(selected);
    draw->PopClipRect();
}

class $modify(HudFpsDirector, CCDirector) {
    void showFPSLabel() {
        auto* label = m_pFPSNode;
        if (!m_bDisplayFPS || !label) return CCDirector::showFPSLabel();
        auto* play = PlayLayer::get();
        if (!play && !LevelEditorLayer::get()) return CCDirector::showFPSLabel();
        const auto& style = layouts[play && play->m_isPracticeMode][fpsIndex];
        if (!style.position && style.scale == 1.f && style.opacity == 1.f && style.color == defaults(fpsIndex).color) {
            return CCDirector::showFPSLabel();
        }

        // The native label also draws outside play. Apply the level layout only for this draw.
        const auto oldPosition = label->getPosition();
        const auto oldAnchor = label->getAnchorPoint();
        const auto oldColor = label->getColor();
        const auto oldOpacity = label->getOpacity();
        const float oldScaleX = label->getScaleX();
        const float oldScaleY = label->getScaleY();
        label->setScaleX(oldScaleX * style.scale);
        label->setScaleY(oldScaleY * style.scale);
        if (style.position) {
            const auto size = label->getContentSize();
            const auto screen = getWinSize();
            const auto point = fitPosition({style.position->x * screen.width, style.position->y * screen.height},
                {size.width * label->getScaleX(), size.height * label->getScaleY()}, screen);
            label->setAnchorPoint({0.f, 1.f});
            label->setPosition({point.x, screen.height - point.y});
        }
        applyTint(label, style);
        CCDirector::showFPSLabel();
        if (style.position) {
            label->setAnchorPoint(oldAnchor);
            label->setPosition(oldPosition);
        }
        label->setScaleX(oldScaleX);
        label->setScaleY(oldScaleY);
        if (label->getColor() != oldColor) label->setColor(oldColor);
        if (label->getOpacity() != oldOpacity) label->setOpacity(oldOpacity);
    }
};

} // namespace

void hud::load() {
    const auto& container = Mod::get()->getSaveContainerConst();
    for (bool practice : {false, true}) {
        ++styleRevisions[practice];
        const auto& saved = container[saveKey(practice)];
        auto& layout = layouts[practice];
        for (size_t i = 0; i < widgetCount; ++i) {
            auto& style = layout[i] = defaults(i);
            const auto& value = saved[widgets[i].key];
            if (!value.isObject()) continue;
            const float x = readFloat(value["x"], -1.f, -1.f, 1.f);
            const float y = readFloat(value["y"], -1.f, -1.f, 1.f);
            if (x >= 0.f && y >= 0.f) style.position = CCPoint{x, y};
            style.scale = readFloat(value["scale"], style.scale, minScale, maxScale);
            style.opacity = readFloat(value["opacity"], style.opacity, 0.f, 1.f);
            const auto color = value["color"].as<std::array<float, 3>>().unwrapOr(style.color);
            for (size_t channel = 0; channel < color.size(); ++channel) {
                if (std::isfinite(color[channel])) style.color[channel] = std::clamp(color[channel], 0.f, 1.f);
            }
        }
    }
}

void hud::Overlay::set(CCNode* parent, Metric metric, const std::string& value) {
    const auto index = indexOf(metric);
    m_values[index].reset();
    auto& label = m_labels[index];
    if (!parent || value.empty()) {
        hide(metric);
        return;
    }
    if (label && label->getParent() != parent) {
        label->removeFromParent();
        label = nullptr;
    }
    if (!label) {
        label = CCLabelBMFont::create(value.c_str(), "bigFont.fnt");
        if (!label) return;
        label->setAnchorPoint({0.f, 1.f});
        parent->addChild(label, 1000);
        m_layoutDirty = true;
    } else if (value != label->getString()) {
        const auto size = label->getContentSize();
        label->setString(value.c_str());
        m_layoutDirty |= size != label->getContentSize();
    }
    if (!label->isVisible()) {
        label->setVisible(true);
        m_layoutDirty = true;
    }
}

bool hud::Overlay::hasValue(CCNode* parent, Metric metric, const Value& value) const {
    const auto index = indexOf(metric);
    const auto& label = m_labels[index];
    return m_values[index] == value && label && label->isVisible() && label->getParent() == parent;
}

void hud::Overlay::layout(bool practice, bool editor) {
    const auto screen = CCDirector::get()->getWinSize();
    const auto revision = styleRevisions[practice];
    if (!m_layoutDirty && m_practice == practice && m_editor == editor && m_styleRevision == revision && m_screen == screen) return;
    m_layoutDirty = false;
    m_practice = practice;
    m_editor = editor;
    m_styleRevision = revision;
    m_screen = screen;
    const auto& layout = layouts[practice];
    Sizes sizes{};
    for (size_t i = 0; i < m_labels.size(); ++i) {
        const auto& label = m_labels[i];
        if (!label || !label->isVisible()) continue;
        const float scale = widgets[i].baseScale * layout[i].scale;
        if (label->getScale() != scale) label->setScale(scale);
        applyTint(label, layout[i]);
        sizes[i] = label->getContentSize() * scale;
    }
    const auto positions = arrange(layout, sizes, screen, editor);
    for (size_t i = 0; i < m_labels.size(); ++i) {
        if (m_labels[i] && m_labels[i]->isVisible()) {
            const CCPoint position{positions[i].x, screen.height - positions[i].y};
            if (m_labels[i]->getPosition() != position) m_labels[i]->setPosition(position);
        }
    }
}

void hud::Overlay::hide(Metric metric) {
    const auto& label = m_labels[indexOf(metric)];
    if (label && label->isVisible()) {
        label->setVisible(false);
        m_layoutDirty = true;
    }
}

void hud::Overlay::hide() {
    for (size_t i = 0; i < m_labels.size(); ++i) hide(static_cast<Metric>(i));
}

void hud::open(bool practice) {
    editorOpen = true;
    editPractice = practice;
    dragOffset.reset();
}

bool hud::editing() { return editorOpen; }

void hud::close() {
    editorOpen = false;
    dragOffset.reset();
}

void hud::drawEditor() {
    const auto display = ImGui::GetIO().DisplaySize;
    const float font = std::max(ImGui::GetFontSize(), std::clamp(display.y / 62.f, 16.f, 24.f));
    ImGui::PushFont(nullptr, font / ImGui::GetStyle().FontScaleMain);
    ImGui::SetNextWindowSize({display.x * 0.88f, display.y * 0.74f});
    ImGui::SetNextWindowPos({display.x * 0.5f, display.y * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
    if (ImGui::Begin("HUD Layout", &editorOpen, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse
            | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        if (ImGui::RadioButton("Normal", !editPractice)) editPractice = false;
        ImGui::SameLine();
        if (ImGui::RadioButton("Practice", editPractice)) editPractice = true;

        auto& layout = layouts[editPractice];
        const auto available = ImGui::GetContentRegionAvail();
        const float inspectorWidth = available.x * 0.29f;
        const float previewWidth = available.x - inspectorWidth - ImGui::GetStyle().ItemSpacing.x;
        if (ImGui::BeginChild("##hud-canvas", {previewWidth, available.y}, ImGuiChildFlags_Borders)) {
            ImGui::TextUnformatted("Drag indicators to move them");
            drawPreview(layout, ImGui::GetContentRegionAvail());
        }
        ImGui::EndChild();
        ImGui::SameLine();
        if (ImGui::BeginChild("##hud-options", {inspectorWidth, available.y}, ImGuiChildFlags_Borders)) {
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::BeginCombo("##hud-indicator", widgets[selected].name)) {
                for (size_t i = 0; i < widgetCount; ++i) {
                    if (ImGui::Selectable(widgets[i].name, i == selected)) selected = i;
                }
                ImGui::EndCombo();
            }
            auto& style = layout[selected];
            ImGui::SetNextItemWidth(-FLT_MIN);
            bool changed = ImGui::SliderFloat("##hud-size", &style.scale, minScale, maxScale,
                "Size %.2fx", ImGuiSliderFlags_AlwaysClamp);
            int opacity = static_cast<int>(std::lround(style.opacity * 100.f));
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::SliderInt("##hud-opacity", &opacity, 0, 100, "Opacity %d%%", ImGuiSliderFlags_AlwaysClamp)) {
                style.opacity = opacity / 100.f;
                changed = true;
            }
            changed |= ImGui::ColorEdit3("Color", style.color.data(), ImGuiColorEditFlags_NoInputs);
            if (ImGui::Button("Reset indicator")) {
                style = defaults(selected);
                changed = true;
            }
            if (changed) saveStyle(editPractice, selected);
        }
        ImGui::EndChild();
    }
    ImGui::End();
    ImGui::PopFont();
}
