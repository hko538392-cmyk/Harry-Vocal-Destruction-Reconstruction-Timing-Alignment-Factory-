#include "PluginProcessor.h"

#include "EditorView.h"

namespace hvda::plugin
{
HvdaEditorProcessor::HvdaEditorProcessor()
    : juce::AudioProcessor(BusesProperties()
                               .withInput("Input", juce::AudioChannelSet::stereo(), true)
                               .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                               .withInput("Sidechain", juce::AudioChannelSet::stereo(), false))
{
    setLatencySamples(0);
}

bool HvdaEditorProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;
    if (layouts.getMainInputChannelSet() != out)
        return false;
    if (layouts.inputBuses.size() > 1)
    {
        const auto sc = layouts.getChannelSet(true, 1);
        if (!sc.isDisabled() && sc != juce::AudioChannelSet::mono() && sc != juce::AudioChannelSet::stereo())
            return false;
    }
    return true;
}

void HvdaEditorProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    prepareToPlayForARA(sampleRate, samplesPerBlock, getMainBusNumOutputChannels(), getProcessingPrecision());
}

void HvdaEditorProcessor::releaseResources()
{
    releaseResourcesForARA();
}

double HvdaEditorProcessor::getTailLengthSeconds() const
{
    double tail = 0.0;
    if (getTailLengthSecondsForARA(tail))
        return tail;
    return 0.0;
}

void HvdaEditorProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int mainOut = getMainBusNumOutputChannels();
    const int n = buffer.getNumSamples();
    if (mainOut <= 0 || n <= 0 || buffer.getNumChannels() < mainOut)
        return;
    // A non-owning view of the main output channels (the sidechain channels follow them); no allocation.
    juce::AudioBuffer<float> main(buffer.getArrayOfWritePointers(), mainOut, n);
    if (processBlockForARA(main, isRealtime(), getPlayHead()))
        return;
    // Not bound to ARA: pass-through. The main output already holds the main input; leave it untouched.
}

juce::AudioProcessorEditor* HvdaEditorProcessor::createEditor()
{
    return new HvdaEditorComponent(*this);
}
} // namespace hvda::plugin

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new hvda::plugin::HvdaEditorProcessor();
}
