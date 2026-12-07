#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <hvda/plugin/CaptureEngine.h>

#include <memory>

namespace hvda::plugin
{
/// HVDA Editor for Logic: a separate, non-ARA AU / VST3 for native Logic Pro (which hosts AUs out of
/// process, where ARA is unavailable). The JUCE shell only: processBlock, state and the timer are
/// forwarded to CaptureEngine (plugin/core), which owns capture, analysis, edits and rendering, shared
/// with the ARA plug-in through ControllerCore.
///
/// Arms itself on insert; the first time the track plays it captures the input (placed on the timeline
/// by the host playhead), analyses it as it arrives and plays the processed audio wherever it is
/// captured, analysed and edited. Nothing to press. Latency 0. The host project state holds only the
/// session key, capture references and edits (never audio); captures live in ~/Music/HVDA/Captures.
///
/// Buses as HVDA Editor: main in/out mono or stereo (in == out) plus an optional sidechain.
class HvdaLogicProcessor : public juce::AudioProcessor, private juce::Timer
{
public:
    HvdaLogicProcessor();
    ~HvdaLogicProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    /// Session key + capture references + edits (ControllerCore's StateCodec blob). Never audio.
    void getStateInformation(juce::MemoryBlock& dest) override;
    void setStateInformation(const void* data, int size) override;

    CaptureEngine& engine() noexcept { return *engine_; }

private:
    void timerCallback() override;

    std::unique_ptr<CaptureEngine> engine_;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HvdaLogicProcessor)
};
} // namespace hvda::plugin
