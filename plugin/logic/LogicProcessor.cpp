#include "LogicProcessor.h"

#include "LogicEditor.h"

#include <hvda/persist/SessionMirror.h>

namespace hvda::plugin
{
HvdaLogicProcessor::HvdaLogicProcessor()
    : juce::AudioProcessor(BusesProperties()
                               .withInput("Input", juce::AudioChannelSet::stereo(), true)
                               .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                               .withInput("Sidechain", juce::AudioChannelSet::stereo(), false))
{
    CaptureEngine::Config cfg;
    cfg.capturesRoot = CaptureEngine::defaultCapturesRoot();
    cfg.mirrorRoot = defaultSessionsRoot();
    cfg.renderWorkers = juce::jlimit(1, 4, juce::SystemStats::getNumCpus() / 4);
    cfg.analysisWorkers = 1;
    engine_ = std::make_unique<CaptureEngine>(std::move(cfg));
    PeerRegistry::Config pc;
    pc.peersDir = PeerRegistry::defaultPeersDir();
    pc.logFile = PeerRegistry::defaultLogFile();
    peers_ = std::make_unique<PeerRegistry>(std::move(pc));
    setLatencySamples(0);
    startTimerHz(20);
}

HvdaLogicProcessor::~HvdaLogicProcessor()
{
    stopTimer();
    peers_.reset(); // leaves the peer list and deletes the heartbeat file
    engine_.reset(); // joins the capture / analysis / render workers, flushes the crash mirror
}

bool HvdaLogicProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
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

void HvdaLogicProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    engine_->prepare(sampleRate, samplesPerBlock, juce::jmax(1, getMainBusNumOutputChannels()));
}

void HvdaLogicProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int mainOut = getMainBusNumOutputChannels();
    const int n = buffer.getNumSamples();
    if (mainOut <= 0 || n <= 0 || buffer.getNumChannels() < mainOut)
        return;
    CaptureTransport t;
    if (auto* ph = getPlayHead())
        if (const auto pos = ph->getPosition())
        {
            t.playing = pos->getIsPlaying();
            if (const auto s = pos->getTimeInSamples())
            {
                t.hasPosition = true;
                t.timeInSamples = *s;
            }
        }
    // In place: the main output channels hold the main input on entry (the sidechain channels follow them).
    engine_->process(buffer.getArrayOfWritePointers(), mainOut, n, t, !isNonRealtime());
}

void HvdaLogicProcessor::getStateInformation(juce::MemoryBlock& dest)
{
    const std::vector<uint8_t> bytes = engine_->getState();
    dest.replaceAll(bytes.data(), bytes.size());
}

void HvdaLogicProcessor::setStateInformation(const void* data, int size)
{
    if (data == nullptr || size <= 0)
        return;
    engine_->setState(static_cast<const uint8_t*>(data), static_cast<size_t>(size));
}

void HvdaLogicProcessor::timerCallback()
{
    engine_->tick();
    if (peers_ != nullptr && peers_->due())
    {
        const CaptureStatus st = engine_->status();
        std::vector<std::pair<int64_t, int64_t>> ranges;
        for (const auto& sp : st.spans)
            ranges.emplace_back(sp.start + st.timelineOrigin, sp.end + st.timelineOrigin);
        std::string path;
        if (st.captured && !st.captureDir.empty())
            path = (std::filesystem::path(st.captureDir) / CaptureStore::kFileName).string();
        peers_->setCapture(st.sampleRate, std::move(ranges), path);
        peers_->tick();
    }
}

void HvdaLogicProcessor::updateTrackProperties(const TrackProperties& properties)
{
    {
        const juce::ScopedLock lock(trackNameLock_);
        trackName_ = properties.name.value_or(juce::String());
    }
    if (peers_ != nullptr)
        peers_->setIdentity(properties.name ? properties.name->toStdString() : std::string(), properties.colourARGB.value_or(0));
}

juce::String HvdaLogicProcessor::trackName() const
{
    const juce::ScopedLock lock(trackNameLock_);
    return trackName_;
}

juce::String HvdaLogicProcessor::peerSummary() const
{
    return peers_ != nullptr ? juce::String(peers_->summary()) : juce::String();
}

juce::AudioProcessorEditor* HvdaLogicProcessor::createEditor()
{
    return new HvdaLogicEditor(*this);
}
} // namespace hvda::plugin

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new hvda::plugin::HvdaLogicProcessor();
}
