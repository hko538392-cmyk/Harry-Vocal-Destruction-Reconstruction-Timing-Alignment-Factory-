#include "StatusBar.h"

#include <algorithm>
#include <cmath>

namespace hvda::ui
{
namespace
{
constexpr float kLampX = 10.0f, kTextX = 24.0f, kRightPad = 14.0f, kGap = 24.0f;

juce::TextLayout wrap(const juce::String& text, float width, juce::Colour colour, float size, juce::Justification just)
{
    juce::AttributedString a;
    a.append(text, Theme::din(size), colour);
    a.setJustification(just);
    // A path or other long unbroken run must still wrap, never run off the edge.
    bool longRun = false;
    for (const auto& w : juce::StringArray::fromTokens(text, " ", ""))
        longRun = longRun || w.length() * size * 0.55f > width;
    a.setWordWrap(longRun ? juce::AttributedString::byChar : juce::AttributedString::byWord);
    juce::TextLayout l;
    l.createLayout(a, std::max(40.0f, width));
    return l;
}
} // namespace

bool StatusBar::setText(const juce::String& status, const juce::String& peers, juce::Colour lamp)
{
    if (status == status_ && peers == peers_ && lamp == lamp_)
        return false;
    status_ = status;
    peers_ = peers;
    lamp_ = lamp;
    setTooltip(peers_.isEmpty() ? status_ : status_ + "\n" + peers_);
    repaint();
    return true;
}

StatusBar::Columns StatusBar::layout(int width) const
{
    Columns c;
    const float avail = static_cast<float>(width) - kTextX - kRightPad;
    c.statusX = kTextX;
    c.statusW = peers_.isEmpty() ? avail : std::floor((avail - kGap) * 0.5f);
    c.peersW = peers_.isEmpty() ? 0.0f : avail - kGap - c.statusW;
    c.peersX = c.statusX + c.statusW + kGap;
    c.status = wrap(status_, c.statusW, Theme::textDim, 13.0f, juce::Justification::topLeft);
    if (peers_.isNotEmpty())
        c.peers = wrap(peers_, c.peersW, Theme::textDim.withAlpha(0.8f), 11.0f, juce::Justification::topRight);
    return c;
}

int StatusBar::heightFor(int width) const
{
    const Columns c = layout(width);
    const float h = std::max(c.status.getHeight(), peers_.isEmpty() ? 0.0f : c.peers.getHeight());
    const float lineH = Theme::din(13.0f).getHeight();
    return std::clamp(static_cast<int>(std::ceil(std::min(h, lineH * kMaxLines))) + 24, kBaseHeight, static_cast<int>(lineH * kMaxLines) + 24);
}

void StatusBar::paint(juce::Graphics& g)
{
    const Columns c = layout(getWidth());
    const float top = 12.0f, room = static_cast<float>(getHeight()) - top - 4.0f;
    const float statusH = std::min(room, c.status.getHeight());
    const float peersH = peers_.isEmpty() ? 0.0f : std::min(room, c.peers.getHeight());
    const float block = std::max(statusH, peersH);
    const float y = std::max(top, (static_cast<float>(getHeight()) - block) * 0.5f);
    const float firstLine = Theme::din(13.0f).getHeight();
    if (status_.isNotEmpty())
    {
        g.setColour(lamp_.withAlpha(0.25f));
        g.fillEllipse(kLampX - 8.0f, y + firstLine * 0.5f - 8.0f, 16.0f, 16.0f);
        g.setColour(lamp_);
        g.fillEllipse(kLampX - 4.5f, y + firstLine * 0.5f - 4.5f, 9.0f, 9.0f);
        c.status.draw(g, {c.statusX, y, c.statusW, room});
    }
    if (peers_.isNotEmpty())
        c.peers.draw(g, {c.peersX, y + 1.0f, c.peersW, room});
}
} // namespace hvda::ui
