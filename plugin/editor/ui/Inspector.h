#pragma once

#include "FlatButton.h"
#include "WorkspaceBackend.h"

namespace hvda::ui
{
class Workspace;

/// The right-hand control panel. Two pages when the plug-in has auto-lead (the Logic plug-in), one otherwise:
///   Note  the selected note's pitch offset (a knob in cents with a value window, one undo step per change,
///         with Reset) and what the analysis knows about the note.
///   Lead  who the lead vocal is, "Align to lead", Tightness and Feel, "Make lead" / "Use auto lead", and the
///         status sentence (waiting, aligning, aligned, in time, or why it failed), always shown whole.
class Inspector : public juce::Component
{
public:
    explicit Inspector(Workspace& w);
    void paint(juce::Graphics& g) override;
    void resized() override;
    void refreshState();

    /// True when the Lead page's status sentence fits its window at the current size (it is wrapped, and the
    /// type steps down before anything is cut off).
    bool syncTextFits() const;

private:
    enum class Page
    {
        Note,
        Lead
    };
    void setPage(Page p);
    void updateVisibility();
    void layoutNote(juce::Rectangle<int> r);
    void layoutLead(juce::Rectangle<int> r);
    void paintNote(juce::Graphics& g);
    void paintLead(juce::Graphics& g);
    /// The sentence laid out in `w` x `h`; `fits` says whether all of it is inside; `font` is the size used.
    struct StatusLayout
    {
        juce::TextLayout layout;
        float fontSize = 12.0f;
        bool fits = true;
    };
    StatusLayout layoutStatus(int w, int h) const;
    void sliderMoved(juce::Slider& s, SyncControl c);

    Workspace& ws_;
    juce::Slider offset_{juce::Slider::RotaryVerticalDrag, juce::Slider::TextBoxBelow};
    FlatButton reset_{"Reset pitch"};
    FlatButton tabNote_{"Note", FlatButton::Style::Tab};
    FlatButton tabLead_{"Lead", FlatButton::Style::Tab};
    FlatButton align_{"Align to lead"};
    FlatButton make_{"Make lead"};
    juce::Slider tight_{juce::Slider::LinearHorizontal, juce::Slider::NoTextBox};
    juce::Slider feel_{juce::Slider::LinearHorizontal, juce::Slider::NoTextBox};
    juce::SharedResourcePointer<Skin> skin_;
    juce::Rectangle<int> header_, knobLabels_, valueWindow_, details_;
    juce::Rectangle<int> leadRow_, tightLabel_, feelLabel_, statusWell_;
    bool updating_ = false;
    bool sliderDragging_[2] = {false, false}; ///< Tightness, Feel: a drag gesture is open
    bool haveNote_ = false;
    bool syncAvailable_ = false;
    Page page_ = Page::Note;
    SyncView sync_;
};
} // namespace hvda::ui
