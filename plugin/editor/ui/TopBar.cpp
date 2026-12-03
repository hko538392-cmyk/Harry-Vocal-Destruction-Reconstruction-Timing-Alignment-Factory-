#include "TopBar.h"

#include "Workspace.h"

namespace hvda::ui
{
TopBar::TopBar(Workspace& w) : ws_(w)
{
    for (auto* b : {&stack_, &pitch_, &undo_, &redo_, &abA_, &abB_, &settings_})
        addAndMakeVisible(*b);
    stack_.onClick = [this] { ws_.setMode(Workspace::Mode::Stack); };
    pitch_.onClick = [this] { ws_.setMode(Workspace::Mode::Pitch); };
    undo_.onClick = [this] { ws_.undoSelected(); };
    redo_.onClick = [this] { ws_.redoSelected(); };
    abA_.onClick = [this] {
        if (auto* b = ws_.backend())
            b->setAuditionOriginal(true);
        refreshState();
    };
    abB_.onClick = [this] {
        if (auto* b = ws_.backend())
            b->setAuditionOriginal(false);
        refreshState();
    };
    settings_.onClick = [this] { showSettings(); };
    abA_.setTooltip("Play the unprocessed source");
    abB_.setTooltip("Play the edited result");
    setOpaque(true);
}

void TopBar::refreshState()
{
    stack_.setToggleState(ws_.mode() == Workspace::Mode::Stack, juce::dontSendNotification);
    pitch_.setToggleState(ws_.mode() == Workspace::Mode::Pitch, juce::dontSendNotification);
    const TrackModel* sel = ws_.find(ws_.selectedTrack());
    undo_.setEnabled(sel != nullptr && sel->snap.canUndo);
    redo_.setEnabled(sel != nullptr && sel->snap.canRedo);
    const auto* be = ws_.backend();
    const bool ab = be != nullptr && be->canAudition();
    if (ab != showAB_)
    {
        showAB_ = ab;
        resized();
    }
    if (ab)
    {
        const bool orig = be->auditionOriginal();
        abA_.setToggleState(orig, juce::dontSendNotification);
        abB_.setToggleState(!orig, juce::dontSendNotification);
    }
    if (status_ != ws_.statusText())
    {
        status_ = ws_.statusText();
        repaint();
    }
}

void TopBar::resized()
{
    auto r = getLocalBounds().reduced(10, 8);
    r.removeFromLeft(74); // wordmark
    stack_.setBounds(r.removeFromLeft(70));
    r.removeFromLeft(4);
    pitch_.setBounds(r.removeFromLeft(70));
    r.removeFromLeft(18);
    undo_.setBounds(r.removeFromLeft(60));
    r.removeFromLeft(4);
    redo_.setBounds(r.removeFromLeft(60));
    r.removeFromLeft(18);
    abA_.setVisible(showAB_);
    abB_.setVisible(showAB_);
    if (showAB_)
    {
        abA_.setBounds(r.removeFromLeft(104));
        r.removeFromLeft(4);
        abB_.setBounds(r.removeFromLeft(110));
    }
    settings_.setBounds(r.removeFromRight(76));
}

void TopBar::paint(juce::Graphics& g)
{
    g.fillAll(Theme::panel);
    g.setColour(Theme::hairline);
    g.drawHorizontalLine(getHeight() - 1, 0.0f, static_cast<float>(getWidth()));
    g.setColour(Theme::accent);
    g.setFont(Theme::font(Theme::FontRole::Title));
    g.drawText("HVDA", 12, 0, 66, getHeight(), juce::Justification::centredLeft, false);

    // status: between the last control and Settings
    const int left = (showAB_ ? abB_.getRight() : redo_.getRight()) + 16;
    const int right = settings_.getX() - 12;
    if (right > left)
    {
        g.setColour(Theme::textDim);
        g.setFont(Theme::font(Theme::FontRole::Small));
        g.drawText(status_, left, 0, right - left, getHeight(), juce::Justification::centredRight, true);
    }
}

void TopBar::showSettings()
{
    juce::PopupMenu m;
    auto p = ws_.prefs();
    m.addItem(1, "Ghost sibling tracks in Pitch view", true, p.ghostSiblings);
    m.addItem(2, "Show pitch curves", true, p.showPitchCurves);
    m.addSeparator();
    m.addItem(3, "Fit view to all tracks");
    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&settings_), [this, p](int r) mutable {
        if (r == 1)
            p.ghostSiblings = !p.ghostSiblings;
        else if (r == 2)
            p.showPitchCurves = !p.showPitchCurves;
        else if (r == 3)
        {
            ws_.fitToTracks();
            return;
        }
        else
            return;
        ws_.setPrefs(p);
    });
}
} // namespace hvda::ui
