// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// macOS implementation of CaptureStream (see CaptureStream.h), on Core Audio:
//  - the whole computer or one output: a process tap of everything playing
//    (except AfterLine itself), macOS 14.2 and later;
//  - one application: a process tap of that application's processes (a
//    browser's helpers included), and nothing else;
//  - a microphone: an Audio Queue on that device, delivered as mono 48 kHz.
// Taps need no driver: macOS asks once for permission to record system audio
// ("System Audio Recording Only" in Privacy & Security).
// Each stream runs its own thread that reopens the source when it goes away
// (a headset unplugged, the default device changed, the app restarted).
#include "audio/CaptureStream.h"
#include "audio/mac/MacCommon.h"

#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CATapDescription.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <Foundation/Foundation.h>

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <set>
#include <thread>

namespace afterline::audio {

using namespace mac;

const char *stateName(CaptureStream::State s)
{
    switch (s) {
    case CaptureStream::State::Idle: return "idle";
    case CaptureStream::State::Waiting: return "waiting";
    case CaptureStream::State::Active: return "active";
    case CaptureStream::State::Lost: return "lost";
    case CaptureStream::State::Failed: return "failed";
    }
    return "?";
}

namespace {

std::string statusText(OSStatus st)
{
    char buf[64];
    snprintf(buf, sizeof buf, "macOS audio error %d", int(st));
    return buf;
}

// Process objects of the application with this key (see appKey()).
std::set<AudioObjectID> appProcesses(const std::string &key)
{
    std::set<AudioObjectID> out;
    for (const auto &p : audioProcesses()) {
        NodeInfo n;
        n.appBinary = appForPid(p.pid);
        if (!n.appBinary.empty() && appKey(n) == key)
            out.insert(p.object);
    }
    return out;
}

std::set<AudioObjectID> ownProcesses()
{
    std::set<AudioObjectID> out;
    const int self = int(getpid());
    for (const auto &p : audioProcesses())
        if (p.pid == self)
            out.insert(p.object);
    return out;
}

NSArray<NSNumber *> *numbers(const std::set<AudioObjectID> &ids)
{
    NSMutableArray<NSNumber *> *a = [NSMutableArray array];
    for (AudioObjectID id : ids)
        [a addObject:@(id)];
    return a;
}

// A process tap and the private aggregate device that reads it.
struct Tap {
    AudioObjectID tap = kAudioObjectUnknown;
    AudioObjectID device = kAudioObjectUnknown;
    AudioDeviceIOProcID proc = nullptr;
    dispatch_queue_t queue = nullptr;

    void close()
    {
        if (device != kAudioObjectUnknown) {
            if (proc) {
                AudioDeviceStop(device, proc);
                AudioDeviceDestroyIOProcID(device, proc);
            }
            AudioHardwareDestroyAggregateDevice(device);
        }
        if (tap != kAudioObjectUnknown)
            AudioHardwareDestroyProcessTap(tap);
        tap = device = kAudioObjectUnknown;
        proc = nullptr;
        queue = nullptr;
    }

    // `include`: tap only these processes; otherwise everything except
    // `exclude`. Calls `onData` with mono 48 kHz float.
    OSStatus open(bool global, const std::set<AudioObjectID> &include, const std::set<AudioObjectID> &exclude,
                  const CaptureStream::DataFn &onData, ToMono48k &convert)
    {
        @autoreleasepool {
            CATapDescription *desc =
                global ? [[CATapDescription alloc] initMonoGlobalTapButExcludeProcesses:numbers(exclude)]
                       : [[CATapDescription alloc] initMonoMixdownOfProcesses:numbers(include)];
            desc.name = @"AfterLine";
            desc.privateTap = YES;
            desc.muteBehavior = CATapUnmuted;
            OSStatus st = AudioHardwareCreateProcessTap(desc, &tap);
            if (st != noErr) {
                tap = kAudioObjectUnknown;
                return st;
            }
            AudioStreamBasicDescription format{};
            AudioObjectPropertyAddress fa = {kAudioTapPropertyFormat, kAudioObjectPropertyScopeGlobal,
                                             kAudioObjectPropertyElementMain};
            UInt32 size = sizeof format;
            AudioObjectGetPropertyData(tap, &fa, 0, nullptr, &size, &format);

            // The default output drives the clock; the tap is the input.
            NSString *output = [NSString stringWithUTF8String:deviceUID(defaultDevice(false)).c_str()];
            NSString *uid = [@"afterline-" stringByAppendingString:[[NSUUID UUID] UUIDString]];
            NSMutableDictionary *agg = [@{
                @kAudioAggregateDeviceNameKey: @"AfterLine",
                @kAudioAggregateDeviceUIDKey: uid,
                @kAudioAggregateDeviceIsPrivateKey: @YES,
                @kAudioAggregateDeviceIsStackedKey: @NO,
                @kAudioAggregateDeviceTapAutoStartKey: @YES,
                @kAudioAggregateDeviceTapListKey: @[@{
                    @kAudioSubTapUIDKey: desc.UUID.UUIDString,
                    @kAudioSubTapDriftCompensationKey: @YES,
                }],
            } mutableCopy];
            if (output.length) {
                agg[@kAudioAggregateDeviceMainSubDeviceKey] = output;
                agg[@kAudioAggregateDeviceSubDeviceListKey] = @[@{@kAudioSubDeviceUIDKey: output}];
            }
            st = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)agg, &device);
            if (st != noErr) {
                device = kAudioObjectUnknown;
                close();
                return st;
            }
            const double rate = format.mSampleRate > 0 ? format.mSampleRate : 48000;
            convert.setFormat(rate, 1);
            queue = dispatch_queue_create("afterline.tap", DISPATCH_QUEUE_SERIAL);
            ToMono48k *conv = &convert;
            CaptureStream::DataFn sink = onData;
            __block int channels = 1;
            st = AudioDeviceCreateIOProcIDWithBlock(
                &proc, device, queue,
                ^(const AudioTimeStamp *, const AudioBufferList *in, const AudioTimeStamp *, AudioBufferList *,
                  const AudioTimeStamp *) {
                    if (!in)
                        return;
                    std::vector<float> out;
                    for (UInt32 b = 0; b < in->mNumberBuffers; ++b) {
                        const AudioBuffer &buf = in->mBuffers[b];
                        const UInt32 ch = std::max<UInt32>(1, buf.mNumberChannels);
                        const UInt32 frames = buf.mDataByteSize / (sizeof(float) * ch);
                        if (!frames)
                            continue;
                        if (int(ch) != channels) {
                            channels = int(ch);
                            conv->setFormat(rate, channels);
                        }
                        conv->convert(static_cast<const float *>(buf.mData), frames, out);
                        break;  // one tap, one stream
                    }
                    if (!out.empty())
                        sink(out.data(), out.size());
                });
            if (st == noErr)
                st = AudioDeviceStart(device, proc);
            if (st != noErr)
                close();
            return st;
        }
    }
};

// The microphone through an Audio Queue that converts to mono 48 kHz float.
struct Mic {
    AudioQueueRef queue = nullptr;
    CaptureStream::DataFn onData;
    std::atomic<bool> running{false};

    static void callback(void *user, AudioQueueRef q, AudioQueueBufferRef buf, const AudioTimeStamp *, UInt32,
                         const AudioStreamPacketDescription *)
    {
        auto *self = static_cast<Mic *>(user);
        if (buf->mAudioDataByteSize)
            self->onData(static_cast<const float *>(buf->mAudioData), buf->mAudioDataByteSize / sizeof(float));
        if (self->running)
            AudioQueueEnqueueBuffer(q, buf, 0, nullptr);
    }

    OSStatus open(const std::string &uid)
    {
        AudioStreamBasicDescription f{};
        f.mSampleRate = 48000;
        f.mFormatID = kAudioFormatLinearPCM;
        f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        f.mChannelsPerFrame = 1;
        f.mBitsPerChannel = 32;
        f.mBytesPerFrame = 4;
        f.mFramesPerPacket = 1;
        f.mBytesPerPacket = 4;
        OSStatus st = AudioQueueNewInput(&f, callback, this, nullptr, nullptr, 0, &queue);
        if (st != noErr) {
            queue = nullptr;
            return st;
        }
        CFStringRef device = CFStringCreateWithCString(nullptr, uid.c_str(), kCFStringEncodingUTF8);
        st = AudioQueueSetProperty(queue, kAudioQueueProperty_CurrentDevice, &device, sizeof device);
        CFRelease(device);
        for (int i = 0; st == noErr && i < 4; ++i) {
            AudioQueueBufferRef buf = nullptr;
            st = AudioQueueAllocateBuffer(queue, 4800 * sizeof(float), &buf);  // 100 ms
            if (st == noErr)
                st = AudioQueueEnqueueBuffer(queue, buf, 0, nullptr);
        }
        running = true;
        if (st == noErr)
            st = AudioQueueStart(queue, nullptr);
        if (st != noErr)
            close();
        return st;
    }

    void close()
    {
        running = false;
        if (queue) {
            AudioQueueStop(queue, true);
            AudioQueueDispose(queue, true);
            queue = nullptr;
        }
    }
};

bool microphoneDenied()
{
    const AVAuthorizationStatus s = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    return s == AVAuthorizationStatusDenied || s == AVAuthorizationStatusRestricted;
}

}  // namespace

struct CaptureStream::Impl {
    CaptureStream *q = nullptr;
    DataFn onData;
    std::thread thread;
    std::mutex wakeMutex;
    std::condition_variable wake;
    bool quit = false;

    const Config &config() const { return q->m_config; }

    bool sleep(int ms)
    {
        std::unique_lock<std::mutex> lock(wakeMutex);
        return wake.wait_for(lock, std::chrono::milliseconds(ms), [this] { return quit; });
    }

    void runMicrophone()
    {
        const bool followDefault = config().kind == Kind::DefaultInput;
        bool everOpened = false;
        while (true) {
            if (microphoneDenied()) {
                q->setState(State::Failed, "macOS blocked the microphone. Open System Settings → Privacy & "
                                           "Security → Microphone and turn on AfterLine.");
                if (sleep(2000))
                    return;
                continue;
            }
            const AudioDeviceID dev = followDefault ? defaultDevice(true) : deviceForUID(config().target);
            if (dev == kAudioObjectUnknown) {
                q->setState(everOpened ? State::Lost : State::Waiting,
                            followDefault ? "No microphone is available" : "The selected microphone is not available");
                if (sleep(1000))
                    return;
                continue;
            }
            const std::string uid = deviceUID(dev);
            Mic mic;
            mic.onData = onData;
            const OSStatus st = mic.open(uid);
            if (st != noErr) {
                q->setState(everOpened ? State::Lost : State::Waiting, statusText(st));
                if (sleep(1000))
                    return;
                continue;
            }
            if (everOpened)
                q->m_reconnects++;
            everOpened = true;
            q->setState(State::Active, {});
            bool reopen = false;
            while (!reopen) {
                if (sleep(500)) {
                    mic.close();
                    return;
                }
                if (!deviceAlive(dev))
                    reopen = true;
                else if (followDefault && deviceUID(defaultDevice(true)) != uid)
                    reopen = true;  // the default changed in System Settings
            }
            mic.close();
        }
    }

    void runTap()
    {
        const bool app = config().kind == Kind::Application;
        bool everOpened = false;
        while (true) {
            std::set<AudioObjectID> procs;
            if (app) {
                procs = appProcesses(config().target);
                if (procs.empty()) {
                    q->setState(State::Waiting, "Waiting for the application to play audio");
                    if (sleep(1000))
                        return;
                    continue;
                }
            }
            Tap tap;
            ToMono48k convert;
            const OSStatus st = tap.open(!app, procs, ownProcesses(), onData, convert);
            if (st != noErr) {
                q->setState(everOpened ? State::Lost : State::Failed,
                            "macOS did not allow recording system audio (" + statusText(st) +
                                "). Recording the sound of other apps needs macOS 14.2 or later.");
                if (sleep(2000))
                    return;
                continue;
            }
            if (everOpened)
                q->m_reconnects++;
            everOpened = true;
            q->m_linkedStreams = app ? int(procs.size()) : 0;
            q->setState(State::Active, {});
            bool reopen = false;
            int ticks = 0;
            while (!reopen) {
                if (sleep(500)) {
                    tap.close();
                    return;
                }
                if (!deviceAlive(tap.device)) {
                    reopen = true;
                    continue;
                }
                // The application started or stopped a helper process: follow it.
                if (app && ++ticks % 3 == 0) {
                    const auto now = appProcesses(config().target);
                    if (now != procs)
                        reopen = true;
                }
            }
            tap.close();
            q->m_linkedStreams = 0;
        }
    }
};

CaptureStream::CaptureStream(PipeWireGraph &graph, Config config, DataFn onData)
    : m_graph(graph), m_config(std::move(config))
{
    d = std::make_unique<Impl>();
    d->q = this;
    d->onData = std::move(onData);
}

CaptureStream::~CaptureStream() { stop(); }

void CaptureStream::setState(State s, const std::string &message)
{
    m_state = s;
    std::lock_guard<std::mutex> lock(m_messageMutex);
    m_message = message;
}

std::string CaptureStream::message() const
{
    std::lock_guard<std::mutex> lock(m_messageMutex);
    return m_message;
}

bool CaptureStream::start(std::string *error)
{
    if (d->thread.joinable())
        return true;
    if (m_config.kind == Kind::Application && m_config.target.empty()) {
        if (error)
            *error = "No application selected";
        return false;
    }
    if (m_config.kind == Kind::InputDevice && deviceForUID(m_config.target) == kAudioObjectUnknown) {
        if (error)
            *error = "The selected microphone is not available";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(d->wakeMutex);
        d->quit = false;
    }
    setState(State::Waiting, "Connecting");
    if (isInput(m_config.kind))
        d->thread = std::thread([impl = d.get()] { impl->runMicrophone(); });
    else
        d->thread = std::thread([impl = d.get()] { impl->runTap(); });
    return true;
}

void CaptureStream::stop()
{
    if (!d || !d->thread.joinable())
        return;
    {
        std::lock_guard<std::mutex> lock(d->wakeMutex);
        d->quit = true;
    }
    d->wake.notify_all();
    d->thread.join();
    m_state = State::Idle;
}

}  // namespace afterline::audio
