#pragma once

#include <Geode/utils/cocos.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace hud {
    enum class Metric {
        Accuracy, Deaths, BestRun, FrameStepper, VisitAttempts, LevelAttempts,
        SelectedSession, SelectedTotal, Cps, Clicks, Inputs, SessionTime, Fps, Count,
    };

    class Overlay {
        using Value = std::array<int64_t, 4>;
        std::array<geode::Ref<cocos2d::CCLabelBMFont>, static_cast<size_t>(Metric::Count)> m_labels;
        std::array<std::optional<Value>, static_cast<size_t>(Metric::Count)> m_values;
        cocos2d::CCSize m_screen;
        uint64_t m_styleRevision = 0;
        bool m_practice = false;
        bool m_editor = false;
        bool m_layoutDirty = true;

        bool hasValue(cocos2d::CCNode* parent, Metric metric, const Value& value) const;

    public:
        void set(cocos2d::CCNode* parent, Metric metric, const std::string& value);
        template <class Format>
        void setValue(cocos2d::CCNode* parent, Metric metric, const Value& value, Format&& format) {
            if (!parent) return hide(metric);
            if (hasValue(parent, metric, value)) return;
            set(parent, metric, format());
            m_values[static_cast<size_t>(metric)] = value;
        }
        void layout(bool practice, bool editor = false);
        void hide(Metric metric);
        void hide();
    };

    void load();
    void open(bool practice);
    bool editing();
    void close();
    void drawEditor();
}
