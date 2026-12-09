#pragma once

#include "Theme.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace hvda::ui
{
/// The bottom strip of the faceplate: a lamp and the session status on the left, the instance's peer
/// report (HVDA Editor for Logic) on the right. Nothing is cut off: both wrap, the strip grows with them
/// (up to kMaxLines), and the tooltip always carries the full text.
class StatusBar : public juce::Component, public juce::SettableTooltipClient
{
public:
    static constexpr int kBaseHeight = 56;
    static constexpr int kMaxLines = 6;

    /// Returns true when the text changed.
    bool setText(const juce::String& status, const juce::String& peers, juce::Colour lamp);
    /// Height that shows the current text at `width`.
    int heightFor(int width) const;
    const juce::String& peerText() const noexcept { return peers_; }
    void paint(juce::Graphics& g) override;

private:
    struct Columns
    {
        juce::TextLayout status, peers;
        float statusX = 0, statusW = 0, peersX = 0, peersW = 0;
    };
    Columns layout(int width) const;

    juce::String status_, peers_;
    juce::Colour lamp_ = Theme::textFaint;
};
} // namespace hvda::ui
