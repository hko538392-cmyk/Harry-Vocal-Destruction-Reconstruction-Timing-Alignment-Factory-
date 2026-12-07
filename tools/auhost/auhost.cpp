// Tiny AU host: loads an installed AU OUT OF PROCESS (as native Logic does: AUHostingService), plays a
// synthetic vocal-ish signal through it with a playing transport, and checks what HVDA Editor for Logic
// must do there: pass the audio through unchanged (nothing edited yet), capture it into
// ~/Music/HVDA/Captures/<session key>/capture.wav (file write from the sandboxed hosting process), and
// keep only references in its state (ClassInfo). Removes the capture it made.
//
//   hvda_auhost [type subtype manufacturer]   (default: aufx Hvlg Hvda)
// Exit 0 = PASS, 1 = FAIL, 77 = SKIP (component not installed).

#include <AudioToolbox/AudioToolbox.h>
#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <mach-o/dyld.h>

#include <pwd.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace
{
constexpr double kRate = 48000.0;
constexpr UInt32 kBlock = 512;
constexpr int kChannels = 2;

OSType fourcc(const char* s)
{
    return (OSType(uint8_t(s[0])) << 24) | (OSType(uint8_t(s[1])) << 16) | (OSType(uint8_t(s[2])) << 8) | OSType(uint8_t(s[3]));
}

struct HostState
{
    Float64 samplePos = 0.0;
    bool playing = true;
};
HostState g_host;

float signalAt(int64_t i)
{
    const double t = static_cast<double>(i) / kRate;
    const double f0 = 220.0 * (t < 1.0 ? 1.0 : 1.25);
    double v = 0.0;
    for (int h = 1; h <= 6; ++h)
        v += std::sin(2.0 * M_PI * f0 * h * t) / h;
    return static_cast<float>(0.15 * v);
}

OSStatus renderInput(void*, AudioUnitRenderActionFlags*, const AudioTimeStamp* ts, UInt32, UInt32 frames, AudioBufferList* io)
{
    const auto start = static_cast<int64_t>(ts->mSampleTime);
    for (UInt32 b = 0; b < io->mNumberBuffers; ++b)
    {
        auto* d = static_cast<float*>(io->mBuffers[b].mData);
        for (UInt32 i = 0; i < frames; ++i)
            d[i] = signalAt(start + i);
    }
    return noErr;
}

OSStatus transportState(void*, Boolean* isPlaying, Boolean* isRecording, Boolean* changed, Float64* currentSample, Boolean* cycling,
                        Float64* cycleStart, Float64* cycleEnd)
{
    if (isPlaying)
        *isPlaying = g_host.playing;
    if (isRecording)
        *isRecording = false;
    if (changed)
        *changed = false;
    if (currentSample)
        *currentSample = g_host.samplePos;
    if (cycling)
        *cycling = false;
    if (cycleStart)
        *cycleStart = 0;
    if (cycleEnd)
        *cycleEnd = 0;
    return noErr;
}

OSStatus beatAndTempo(void*, Float64* beat, Float64* tempo)
{
    if (beat)
        *beat = g_host.samplePos / kRate * 2.0;
    if (tempo)
        *tempo = 120.0;
    return noErr;
}

std::string hex(const uint8_t* p, size_t n)
{
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i)
    {
        s += d[p[i] >> 4];
        s += d[p[i] & 15];
    }
    return s;
}

int fail(const char* what, OSStatus st = noErr)
{
    std::fprintf(stderr, "FAIL: %s (OSStatus %d)\n", what, static_cast<int>(st));
    return 1;
}
} // namespace

int main(int argc, char** argv)
{
    AudioComponentDescription desc{};
    desc.componentType = fourcc(argc > 3 ? argv[1] : "aufx");
    desc.componentSubType = fourcc(argc > 3 ? argv[2] : "Hvlg");
    desc.componentManufacturer = fourcc(argc > 3 ? argv[3] : "Hvda");
    AudioComponent comp = AudioComponentFindNext(nullptr, &desc);
    if (comp == nullptr)
    {
        std::fprintf(stderr, "SKIP: component not installed\n");
        return 77;
    }

    // Out of process, like native Logic Pro.
    __block AudioUnit unit = nullptr;
    __block OSStatus instErr = noErr;
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    AudioComponentInstantiate(comp, kAudioComponentInstantiation_LoadOutOfProcess, ^(AudioComponentInstance inst, OSStatus err) {
      unit = inst;
      instErr = err;
      dispatch_semaphore_signal(sem);
    });
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 30 * NSEC_PER_SEC)) != 0)
        return fail("instantiate timed out");
    if (instErr != noErr || unit == nullptr)
        return fail("instantiate out of process", instErr);
    // Out of process means the plug-in's binary is NOT mapped into this process.
    for (uint32_t i = 0, count = _dyld_image_count(); i < count; ++i)
        if (const char* img = _dyld_get_image_name(i); img != nullptr && std::strstr(img, ".component/") != nullptr)
        {
            std::fprintf(stderr, "FAIL: the AU was loaded in process (%s)\n", img);
            return 1;
        }
    std::printf("loaded out of process (no .component image in this process)\n");

    AudioStreamBasicDescription fmt{};
    fmt.mSampleRate = kRate;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kAudioFormatFlagsNativeFloatPacked | kAudioFormatFlagIsNonInterleaved;
    fmt.mBitsPerChannel = 32;
    fmt.mChannelsPerFrame = kChannels;
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerFrame = 4;
    fmt.mBytesPerPacket = 4;
    OSStatus st = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &fmt, sizeof fmt);
    if (st == noErr)
        st = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &fmt, sizeof fmt);
    if (st != noErr)
        return fail("stream format", st);
    UInt32 maxFrames = kBlock;
    AudioUnitSetProperty(unit, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &maxFrames, sizeof maxFrames);
    AURenderCallbackStruct cb{renderInput, nullptr};
    if ((st = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb)) != noErr)
        return fail("render callback", st);
    HostCallbackInfo hci{};
    hci.beatAndTempoProc = beatAndTempo;
    hci.transportStateProc2 = transportState;
    if ((st = AudioUnitSetProperty(unit, kAudioUnitProperty_HostCallbacks, kAudioUnitScope_Global, 0, &hci, sizeof hci)) != noErr)
        return fail("host callbacks", st);
    if ((st = AudioUnitInitialize(unit)) != noErr)
        return fail("initialize", st);

    // Play 2 s with a running transport (realtime-ish pacing is not needed: the FIFO holds seconds).
    std::vector<float> l(kBlock), r(kBlock);
    std::vector<uint8_t> ablStorage(offsetof(AudioBufferList, mBuffers) + sizeof(AudioBuffer) * kChannels);
    auto* abl = reinterpret_cast<AudioBufferList*>(ablStorage.data());
    int64_t mismatches = 0;
    const int64_t total = static_cast<int64_t>(2.0 * kRate);
    for (int64_t pos = 0; pos < total; pos += kBlock)
    {
        g_host.samplePos = static_cast<Float64>(pos);
        abl->mNumberBuffers = kChannels;
        abl->mBuffers[0] = {1, kBlock * 4, l.data()};
        abl->mBuffers[1] = {1, kBlock * 4, r.data()};
        AudioTimeStamp ts{};
        ts.mSampleTime = static_cast<Float64>(pos);
        ts.mFlags = kAudioTimeStampSampleTimeValid;
        AudioUnitRenderActionFlags flags = 0;
        if ((st = AudioUnitRender(unit, &flags, &ts, 0, kBlock, abl)) != noErr)
            return fail("render", st);
        for (UInt32 i = 0; i < kBlock; ++i)
            mismatches += (l[i] != signalAt(pos + i)) ? 1 : 0;
    }
    // stop, then give the capture worker / analysis a moment
    g_host.playing = false;
    for (int k = 0; k < 4; ++k)
    {
        g_host.samplePos = static_cast<Float64>(total);
        abl->mBuffers[0] = {1, kBlock * 4, l.data()};
        abl->mBuffers[1] = {1, kBlock * 4, r.data()};
        AudioTimeStamp ts{};
        ts.mSampleTime = static_cast<Float64>(total + k * kBlock);
        ts.mFlags = kAudioTimeStampSampleTimeValid;
        AudioUnitRenderActionFlags flags = 0;
        AudioUnitRender(unit, &flags, &ts, 0, kBlock, abl);
    }
    std::this_thread::sleep_for(std::chrono::seconds(2));
    std::printf("output == input (unedited): %s (%lld mismatches)\n", mismatches == 0 ? "yes" : "NO", static_cast<long long>(mismatches));

    // State: JUCE keeps the plug-in's blob under "jucePluginState".
    CFPropertyListRef classInfo = nullptr;
    UInt32 size = sizeof classInfo;
    if ((st = AudioUnitGetProperty(unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &classInfo, &size)) != noErr || classInfo == nullptr)
        return fail("ClassInfo", st);
    auto data = static_cast<CFDataRef>(CFDictionaryGetValue(static_cast<CFDictionaryRef>(classInfo), CFSTR("jucePluginState")));
    if (data == nullptr || CFGetTypeID(data) != CFDataGetTypeID())
        return fail("no jucePluginState in ClassInfo");
    const auto* bytes = CFDataGetBytePtr(data);
    const CFIndex n = CFDataGetLength(data);
    std::printf("state: %ld bytes\n", static_cast<long>(n));
    // StateCodec: "HVDA" | schema u32 | len u64 | payload (revision u64 | sessionKey 16 bytes | ...)
    if (n < 40 || std::memcmp(bytes, "HVDA", 4) != 0)
        return fail("state is not an HVDA blob");
    const std::string key = hex(bytes + 24, 16);
    const passwd* pw = getpwuid(getuid());
    const std::filesystem::path dir = std::filesystem::path(pw ? pw->pw_dir : "/") / "Music/HVDA/Captures" / key;
    const auto wav = dir / "capture.wav";
    std::error_code ec;
    const auto wavSize = std::filesystem::file_size(wav, ec);
    std::printf("capture: %s (%lld bytes)\n", wav.c_str(), ec ? -1ll : static_cast<long long>(wavSize));
    const bool captured = !ec && wavSize > 44 + static_cast<uintmax_t>(1.5 * kRate) * kChannels * 4;
    const bool small = n < 4096;

    CFRelease(classInfo);
    AudioUnitUninitialize(unit);
    AudioComponentInstanceDispose(unit);
    std::filesystem::remove_all(dir, ec); // our own test capture

    if (mismatches != 0)
        return fail("output differs from input with nothing edited");
    if (!captured)
        return fail("the out-of-process instance did not write its capture");
    if (!small)
        return fail("state is not references-only");
    std::printf("PASS\n");
    return 0;
}
