#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

namespace hvda::plugin
{
/// HVDA Editor audio processor. Bound to ARA, rendering is done by the playback renderer
/// (processBlockForARA). Not bound to ARA (pluginval, non-ARA hosts), it is a pure pass-through that
/// touches nothing, playing or not. Buses (fixed from day one): main in/out mono or stereo (in == out),
/// plus an optional mono/stereo sidechain input (capture-mode Align, M4). Latency 0.
class HvdaEditorProcessor : public juce::AudioProcessor, public juce::AudioProcessorARAExtension
{
public:
    HvdaEditorProcessor();
    ~HvdaEditorProcessor() override = default;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override;

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    /// All persistent state lives in the ARA archive (document controller), never in plug-in state.
    void getStateInformation(juce::MemoryBlock&) override {}
    void setStateInformation(const void*, int) override {}

    juce::AudioProcessorARAExtension* getARAClientExtensions() override { return this; }

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(HvdaEditorProcessor)
};
} // namespace hvda::plugin
