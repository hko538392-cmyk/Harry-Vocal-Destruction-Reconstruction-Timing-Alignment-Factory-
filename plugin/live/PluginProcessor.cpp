#include "PluginProcessor.h"

namespace hvda::plugin
{
HvdaLiveProcessor::HvdaLiveProcessor()
    : juce::AudioProcessor(BusesProperties()
                               .withInput("Input", juce::AudioChannelSet::stereo(), true)
                               .withOutput("Output", juce::AudioChannelSet::stereo(), true))
{
    setLatencySamples(0);
}

bool HvdaLiveProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo())
           && layouts.getMainInputChannelSet() == out;
}

void HvdaLiveProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    // Pass-through: input == output channel layout, so the buffer already holds the input.
    for (int c = getTotalNumInputChannels(); c < getTotalNumOutputChannels(); ++c)
        buffer.clear(c, 0, buffer.getNumSamples());
}
} // namespace hvda::plugin

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new hvda::plugin::HvdaLiveProcessor();
}
