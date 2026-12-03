#include "TrackHeaders.h"

#include "Workspace.h"

namespace hvda::ui
{
class TrackHeaders::Row : public juce::Component
{
public:
    Row(Workspace& w, size_t index) : ws_(w), index_(index), solo_("S", Theme::accent), mute_("M", Theme::warn), expand_("Orig/Out")
    {
        solo_.setSmall(true);
        mute_.setSmall(true);
        addAndMakeVisible(solo_);
        addAndMakeVisible(mute_);
        addAndMakeVisible(expand_);
        solo_.setTooltip("Solo: hear only the soloed tracks of this editor (cleared when the editor closes)");
        mute_.setTooltip("Mute this track (cleared when the editor closes)");
        expand_.setTooltip("Show Original and Output lanes");
        solo_.onClick = [this] {
            if (auto* t = model(); t != nullptr && ws_.backend() != nullptr)
            {
                ws_.backend()->setSoloed(t->snap.id, !t->snap.soloed);
                ws_.refresh();
            }
        };
        mute_.onClick = [this] {
            if (auto* t = model(); t != nullptr && ws_.backend() != nullptr)
            {
                ws_.backend()->setMuted(t->snap.id, !t->snap.muted);
                ws_.refresh();
            }
        };
        expand_.onClick = [this] {
            if (auto* t = model())
                ws_.setExpanded(t->snap.id, !t->expanded);
        };
    }

    TrackModel* model() const
    {
        const auto& ts = ws_.tracks();
        return index_ < ts.size() ? ts[index_].get() : nullptr;
    }

    void refresh()
    {
        if (auto* t = model())
        {
            solo_.setToggleState(t->snap.soloed, juce::dontSendNotification);
            mute_.setToggleState(t->snap.muted, juce::dontSendNotification);
            expand_.setToggleState(t->expanded, juce::dontSendNotification);
            const bool stack = ws_.mode() == Workspace::Mode::Stack;
            expand_.setVisible(stack);
        }
        repaint();
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced(8, 6);
        auto btns = r.removeFromRight(46);
        const int bh = std::min(22, getHeight() - 12);
        solo_.setBounds(btns.removeFromLeft(22).withHeight(bh));
        btns.removeFromLeft(2);
        mute_.setBounds(btns.removeFromLeft(22).withHeight(bh));
        expand_.setSmall(true);
        expand_.setBounds(getWidth() - 8 - 60, getHeight() - 6 - 18, 60, 18);
    }

    void paint(juce::Graphics& g) override
    {
        auto* t = model();
        if (t == nullptr)
            return;
        const bool sel = ws_.selectedTrack() == t->snap.id;
        g.fillAll(sel ? Theme::panelRaised : Theme::panel);
        g.setColour(Theme::hairline);
        g.drawHorizontalLine(getHeight() - 1, 0.0f, static_cast<float>(getWidth()));
        g.setColour(t->colour);
        g.fillRect(0, 0, 5, getHeight() - 1);
        if (sel)
        {
            g.setColour(Theme::accent);
            g.fillRect(5, 0, 2, getHeight() - 1);
        }

        auto r = getLocalBounds().reduced(14, 6);
        r.removeFromRight(56);
        g.setColour(Theme::text);
        g.setFont(Theme::font(Theme::FontRole::Body, true));
        g.drawText(t->snap.name, r.removeFromTop(18), juce::Justification::centredLeft, true);

        using S = plugin::AnalysisState;
        juce::String line;
        float progress = -1.0f;
        switch (t->snap.state)
        {
        case S::WaitingForAccess: line = "Waiting for audio"; break;
        case S::Queued: line = "Queued"; break;
        case S::Reading:
            line = "Reading";
            progress = t->snap.progress;
            break;
        case S::Analysing:
            line = "Analysing";
            progress = t->snap.progress;
            break;
        case S::Ready:
            line = (t->snap.analysis ? juce::String(static_cast<int>(t->snap.analysis->notes.size())) : juce::String("0")) + " notes";
            break;
        case S::Failed: line = "Analysis failed"; break;
        }
        if (t->snap.hashMismatch)
            line << " (source changed)";
        g.setColour(t->snap.state == S::Failed ? Theme::warn : Theme::textDim);
        g.setFont(Theme::font(Theme::FontRole::Small));
        g.drawText(line, r.removeFromTop(15), juce::Justification::centredLeft, true);
        if (progress >= 0.0f)
        {
            auto bar = juce::Rectangle<float>(static_cast<float>(r.getX()), static_cast<float>(r.getY() + 3), static_cast<float>(r.getWidth()), 4.0f);
            g.setColour(Theme::hairline);
            g.fillRoundedRectangle(bar, 2.0f);
            g.setColour(t->colour);
            g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * std::clamp(progress, 0.0f, 1.0f)), 2.0f);
        }
    }

    void mouseDown(const juce::MouseEvent&) override
    {
        if (auto* t = model())
            ws_.selectTrack(t->snap.id);
    }
    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        if (auto* t = model())
        {
            ws_.focusTrack(t->snap.id);
            ws_.setMode(Workspace::Mode::Pitch);
        }
    }

private:
    Workspace& ws_;
    size_t index_;
    FlatButton solo_, mute_, expand_;
};

TrackHeaders::TrackHeaders(Workspace& w) : ws_(w)
{
    setOpaque(true);
}

TrackHeaders::~TrackHeaders() = default;

void TrackHeaders::rebuild()
{
    rows_.clear();
    for (size_t i = 0; i < ws_.tracks().size(); ++i)
    {
        rows_.push_back(std::make_unique<Row>(ws_, i));
        addAndMakeVisible(*rows_.back());
    }
    layoutRows();
}

void TrackHeaders::layoutRows()
{
    const auto layout = ws_.rowLayout();
    for (size_t i = 0; i < rows_.size() && i < layout.size(); ++i)
        rows_[i]->setBounds(0, layout[i].y - static_cast<int>(ws_.rowScroll()), getWidth(), layout[i].h);
}

void TrackHeaders::refreshState()
{
    for (auto& r : rows_)
        r->refresh();
}

void TrackHeaders::paint(juce::Graphics& g)
{
    g.fillAll(Theme::panel);
}
} // namespace hvda::ui
