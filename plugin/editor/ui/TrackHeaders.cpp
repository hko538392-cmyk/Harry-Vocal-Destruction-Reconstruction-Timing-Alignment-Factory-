#include "TrackHeaders.h"

#include "Workspace.h"

namespace hvda::ui
{
class TrackHeaders::Row : public juce::Component, public juce::SettableTooltipClient
{
public:
    Row(Workspace& w, size_t index)
        : ws_(w), index_(index), solo_("S", FlatButton::Style::Chip, Theme::accent), mute_("M", FlatButton::Style::Chip, Theme::warn),
          expand_("Orig/Out", FlatButton::Style::Split)
    {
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
            expand_.setVisible(ws_.mode() == Workspace::Mode::Stack);
            setTooltip(t->snap.name);
        }
        repaint();
    }

    bool compact() const { return getHeight() < 40; }

    void resized() override
    {
        constexpr int bw = 19, bh = 17;
        const int right = getWidth() - 8;
        const int y = compact() ? (getHeight() - bh) / 2 : 26;
        solo_.setBounds(right - bw, y, bw, bh);
        mute_.setBounds(right - 2 * bw - 2, y, bw, bh);
        expand_.setBounds(right - bw, 6, bw, bh);
    }

    void paint(juce::Graphics& g) override
    {
        auto* t = model();
        if (t == nullptr)
            return;
        const bool sel = ws_.selectedTrack() == t->snap.id;
        g.fillAll(sel ? Theme::laneSelected : index_ % 2 == 0 ? Theme::lane : Theme::laneAlt);
        g.setColour(Theme::hairline);
        g.fillRect(0, getHeight() - 1, getWidth(), 1);
        g.setColour(t->colour);
        g.fillRect(3, 5, 4, getHeight() - 11);

        const int nameW = getWidth() - 16 - (compact() ? 52 : 30);
        g.setColour(Theme::text);
        g.setFont(Theme::din(compact() ? 13.0f : 15.0f));
        g.drawText(t->snap.name, 16, compact() ? 0 : 5, nameW, compact() ? getHeight() - 1 : 20, juce::Justification::centredLeft, true);

        using S = plugin::AnalysisState;
        juce::String line;
        float progress = -1.0f;
        switch (t->snap.state)
        {
        case S::WaitingForAccess: line = "waiting for audio"; break;
        case S::Queued: line = "queued"; break;
        case S::Reading:
            line = "reading";
            progress = t->snap.progress;
            break;
        case S::Analysing:
            line = "analysing";
            progress = t->snap.progress;
            break;
        case S::Ready:
            line = (t->snap.analysis ? juce::String(static_cast<int>(t->snap.analysis->notes.size())) : juce::String("0")) + " notes";
            break;
        case S::Failed: line = "analysis failed"; break;
        }
        if (t->snap.hashMismatch)
            line << " (source changed)";
        if (!compact())
        {
            g.setColour(t->snap.state == S::Failed ? Theme::warn : Theme::textDim);
            g.setFont(Theme::din(11.0f));
            g.drawText(line, 16, 26, getWidth() - 16 - 52, 17, juce::Justification::centredLeft, true);
        }
        if (progress >= 0.0f)
        {
            auto bar = juce::Rectangle<float>(16.0f, static_cast<float>(getHeight() - 6), static_cast<float>(getWidth() - 24), 2.5f);
            g.setColour(Theme::hairline);
            g.fillRoundedRectangle(bar, 1.25f);
            g.setColour(t->colour);
            g.fillRoundedRectangle(bar.withWidth(bar.getWidth() * std::clamp(progress, 0.0f, 1.0f)), 1.25f);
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
    g.fillAll(Theme::screen);
}
} // namespace hvda::ui
