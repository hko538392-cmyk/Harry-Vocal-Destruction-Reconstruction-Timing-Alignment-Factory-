#include "LogicProcessor.h"

#include "LogicEditor.h"

#include <hvda/persist/SessionMirror.h>

#include <cmath>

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
    VocalSync::Config syncCfg;
    syncCfg.capturesRoot = CaptureEngine::defaultCapturesRoot();
    sync_ = std::make_unique<VocalSync>(*engine_, *peers_, std::move(syncCfg));
    const SyncSettings defaults;
    addParameter(align_ = new juce::AudioParameterBool(juce::ParameterID{"align", 1}, "Align to lead", defaults.enabled));
    addParameter(tightness_ = new juce::AudioParameterFloat(juce::ParameterID{"tightness", 1}, "Tightness",
                                                             juce::NormalisableRange<float>(0.0f, 1.0f, 0.001f),
                                                             static_cast<float>(defaults.tightness)));
    addParameter(feel_ = new juce::AudioParameterFloat(juce::ParameterID{"feel", 1}, "Feel",
                                                        juce::NormalisableRange<float>(0.0f, 1.0f, 0.001f),
                                                        static_cast<float>(defaults.feel)));
    setLatencySamples(0);
    startTimerHz(20);
}

HvdaLogicProcessor::~HvdaLogicProcessor()
{
    stopTimer();
    sync_.reset(); // joins its worker (it reads the engine and the registry)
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
    const std::vector<uint8_t> bytes = wrapPluginState(engine_->getState(), sync_->encodeSettings());
    dest.replaceAll(bytes.data(), bytes.size());
}

void HvdaLogicProcessor::setStateInformation(const void* data, int size)
{
    if (data == nullptr || size <= 0)
        return;
    const UnwrappedState u = unwrapPluginState(static_cast<const uint8_t*>(data), static_cast<size_t>(size));
    if (!u.ok)
        return; // a wrapper that does not parse: keep what is live
    if (u.engineSize > 0)
        engine_->setState(u.engine, u.engineSize);
    if (u.syncSize > 0 && sync_->restoreSettings(u.sync, u.syncSize))
        publishSettingsToParameters(sync_->settings());
}

void HvdaLogicProcessor::publishSettingsToParameters(const SyncSettings& s)
{
    // The parameters are the host-visible copy: bring them to the restored values so the timer sees no change.
    align_->setValueNotifyingHost(s.enabled ? 1.0f : 0.0f);
    tightness_->setValueNotifyingHost(tightness_->convertTo0to1(static_cast<float>(s.tightness)));
    feel_->setValueNotifyingHost(feel_->convertTo0to1(static_cast<float>(s.feel)));
}

void HvdaLogicProcessor::applyParameters()
{
    SyncSettings s = sync_->settings();
    const bool on = align_->get() >= 0.5f;
    const double t = static_cast<double>(tightness_->get()), f = static_cast<double>(feel_->get());
    if (on == s.enabled && std::abs(t - s.tightness) < 1e-4 && std::abs(f - s.feel) < 1e-4)
        return;
    s.enabled = on;
    s.tightness = t;
    s.feel = f;
    sync_->setSettings(s);
}

void HvdaLogicProcessor::setTightness(double v)
{
    tightness_->setValueNotifyingHost(tightness_->convertTo0to1(static_cast<float>(juce::jlimit(0.0, 1.0, v))));
}

void HvdaLogicProcessor::setFeel(double v)
{
    feel_->setValueNotifyingHost(feel_->convertTo0to1(static_cast<float>(juce::jlimit(0.0, 1.0, v))));
}

void HvdaLogicProcessor::syncGesture(int which, bool begin)
{
    juce::AudioProcessorParameter* p = which == 0 ? static_cast<juce::AudioProcessorParameter*>(align_)
                                       : which == 1 ? static_cast<juce::AudioProcessorParameter*>(tightness_)
                                                    : static_cast<juce::AudioProcessorParameter*>(feel_);
    if (begin)
        p->beginChangeGesture();
    else
        p->endChangeGesture();
}

void HvdaLogicProcessor::setAlignEnabled(bool on)
{
    align_->setValueNotifyingHost(on ? 1.0f : 0.0f);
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
    applyParameters();
    sync_->tick();
}

void HvdaLogicProcessor::updateTrackProperties(const TrackProperties& properties)
{
    {
        const juce::ScopedLock lock(trackNameLock_);
        trackName_ = properties.name.value_or(juce::String());
    }
    if (peers_ != nullptr)
        peers_->setIdentity(properties.name ? properties.name->toStdString() : std::string(), properties.colourARGB.value_or(0));
    if (sync_ != nullptr)
        sync_->setTrackName(properties.name ? properties.name->toStdString() : std::string());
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
