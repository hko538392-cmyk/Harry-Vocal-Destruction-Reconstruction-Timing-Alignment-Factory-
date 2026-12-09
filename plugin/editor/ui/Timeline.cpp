#include "Timeline.h"

#include "Workspace.h"

#include <cmath>

namespace hvda::ui
{
Timeline::Timeline(Workspace& w) : ws_(w)
{
    addAndMakeVisible(zoomOut_);
    addAndMakeVisible(zoomIn_);
    zoomOut_.onClick = [this] { ws_.zoom(0.5); };
    zoomIn_.onClick = [this] { ws_.zoom(2.0); };
    zoomOut_.setTooltip("Zoom out around the cursor");
    zoomIn_.setTooltip("Zoom in around the cursor");
    setOpaque(true);
}

void Timeline::resized()
{
    zoomOut_.setBounds(14, 3, 24, getHeight() - 6);
    zoomIn_.setBounds(42, 3, 24, getHeight() - 6);
}

double Timeline::tickStepSeconds(double seconds, double pixels)
{
    const double perPixel = seconds / std::max(1.0, pixels);
    const double target = perPixel * 84.0;
    static const double steps[] = {0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300, 600};
    for (double s : steps)
        if (s >= target)
            return s;
    return 600.0;
}

juce::String Timeline::formatTime(double sec, double step)
{
    sec += 1.0e-6; // tick positions are accumulated floating point: 3.9999999 s is the 0:04 tick
    const int mins = static_cast<int>(std::floor(sec / 60.0));
    const double rem = sec - mins * 60.0;
    if (step >= 1.0)
        return juce::String(mins) + ":" + juce::String(static_cast<int>(std::floor(rem))).paddedLeft('0', 2);
    const int decimals = step >= 0.1 ? 1 : step >= 0.01 ? 2 : 3;
    return juce::String(mins) + ":" + juce::String(rem, decimals).paddedLeft('0', decimals + 3);
}

void Timeline::paint(juce::Graphics& g)
{
    g.fillAll(Theme::panel);
    g.setColour(Theme::hairline);
    g.fillRect(0, getHeight() - 1, getWidth(), 1);

    const TimeAxis tm = ws_.timeMap();
    const double sr = ws_.tracks().empty() ? 48000.0 : ws_.tracks().front()->snap.sampleRate;
    const double seconds = static_cast<double>(ws_.timeline().span()) / sr;
    const double step = tickStepSeconds(seconds, tm.x1 - tm.x0);
    const double t0 = static_cast<double>(ws_.timeline().viewStart) / sr;
    const double t1 = static_cast<double>(ws_.timeline().viewEnd) / sr;

    g.setFont(Theme::mono(9.5f));
    g.saveState();
    g.reduceClipRegion(static_cast<int>(tm.x0), 0, std::max(0, getWidth() - static_cast<int>(tm.x0)), getHeight());
    const int minors = 5;
    for (double t = std::floor(t0 / step) * step; t <= t1 + step; t += step / minors)
    {
        const double k = std::round(t / step * minors);
        const bool major = std::fmod(k, minors) == 0.0;
        const float x = static_cast<float>(tm.sampleToX(static_cast<int64_t>(std::llround(t * sr))));
        if (x < tm.x0 - 1 || x > tm.x1 + 1)
            continue;
        g.setColour(major ? Theme::textFaint : Theme::gridMajor);
        g.drawVerticalLine(juce::roundToInt(x), static_cast<float>(getHeight() - (major ? 9 : 4)), static_cast<float>(getHeight() - 1));
        if (major)
        {
            g.setColour(Theme::textDim);
            g.drawText(formatTime(t, step), juce::Rectangle<float>(x + 3.0f, 2.0f, 70.0f, 12.0f), juce::Justification::centredLeft, false);
        }
    }
    g.restoreState();

    const auto& tl = ws_.timeline();
    if (tl.cursor >= tl.viewStart && tl.cursor <= tl.viewEnd)
    {
        const float x = static_cast<float>(tm.sampleToX(tl.cursor));
        g.setColour(Theme::text);
        juce::Path p;
        p.addTriangle(x - 5.0f, static_cast<float>(getHeight() - 9), x + 5.0f, static_cast<float>(getHeight() - 9), x, static_cast<float>(getHeight() - 1));
        g.fillPath(p);
    }
}

void Timeline::placeCursor(const juce::MouseEvent& e)
{
    const TimeAxis tm = ws_.timeMap();
    const double x = std::clamp(static_cast<double>(e.position.x), tm.x0, tm.x1);
    ws_.setCursor(std::max<int64_t>(0, tm.xToSample(x)));
}

void Timeline::mouseDown(const juce::MouseEvent& e)
{
    placeCursor(e);
}

void Timeline::mouseDrag(const juce::MouseEvent& e)
{
    placeCursor(e);
}
} // namespace hvda::ui
