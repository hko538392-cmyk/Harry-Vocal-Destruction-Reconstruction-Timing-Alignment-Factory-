#include "TopBar.h"

#include "Workspace.h"

namespace hvda::ui
{
TopBar::TopBar(Workspace& w) : ws_(w)
{
    for (auto* b : {&stack_, &pitch_, &undo_, &redo_, &abA_, &abB_, &recovery_, &settings_})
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
    recovery_.onClick = [this] { showRecovery(); };
    recovery_.setTooltip("Restore the crash-recovery copy, or keep the current session");
    abA_.setTooltip("Play the unprocessed source");
    abB_.setTooltip("Play the edited result");
    stack_.setTooltip("All takes, with the selected one in the pitch editor");
    pitch_.setTooltip("A large pitch editor");
    undo_.setTooltip("Undo on the selected take");
    redo_.setTooltip("Redo on the selected take");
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
    const bool rec = be != nullptr && be->recoveryAvailable();
    if (ab != showAB_ || rec != showRecovery_)
    {
        showAB_ = ab;
        showRecovery_ = rec;
        resized();
    }
    if (ab)
    {
        const bool orig = be->auditionOriginal();
        abA_.setToggleState(orig, juce::dontSendNotification);
        abB_.setToggleState(!orig, juce::dontSendNotification);
    }
}

void TopBar::resized()
{
    const auto f = ws_.frame();
    constexpr int y = 17, h = 28 + 2 * FlatButton::kInset, in = FlatButton::kInset;
    const int tabs = f.margin >= 24 && getWidth() >= 1040 ? 250 : f.margin + 88;
    stack_.setBounds(tabs, 20, 62, 32);
    pitch_.setBounds(tabs + 70, 20, 52, 32);

    // the keys end flush with the screen's right edge
    int x = f.screen.getRight() + in;
    const auto place = [&](FlatButton& b, int faceW, int gapBefore) {
        x -= faceW + 2 * in;
        b.setBounds(x, y, faceW + 2 * in, h);
        x -= gapBefore - 2 * in;
    };
    abA_.setVisible(showAB_);
    abB_.setVisible(showAB_);
    if (showAB_)
    {
        place(abB_, 98, 4);
        place(abA_, 90, 20);
    }
    recovery_.setVisible(showRecovery_);
    if (showRecovery_)
        place(recovery_, 72, showAB_ ? 20 : 12);
    place(redo_, 54, 6);
    place(undo_, 54, 6);
    settings_.setBounds(getWidth() - f.margin - 80 + in, y, 80, h);
}

void TopBar::paint(juce::Graphics& g)
{
    const auto f = ws_.frame();
    const int x = f.margin + 4;
    // engraved: a dark copy one pixel below the ivory
    g.setFont(Theme::display(31.0f));
    g.setColour(juce::Colours::black.withAlpha(0.55f));
    g.drawText("HVDA", x, 21, 90, 34, juce::Justification::centredLeft, false);
    g.setColour(Theme::text);
    g.drawText("HVDA", x, 20, 90, 34, juce::Justification::centredLeft, false);
    if (stack_.getX() >= 240)
    {
        g.setColour(Theme::textDim);
        g.setFont(Theme::din(12.0f));
        g.drawText("VOCAL EDITOR", x + 76, 20, 110, 30, juce::Justification::centredLeft, false);
    }
}

void TopBar::showRecovery()
{
    ws_.recoveryMenu().showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&recovery_), [this](int r) {
        if (r == 1)
            ws_.acceptRecovery();
        else if (r == 2)
            ws_.dismissRecovery();
    });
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
