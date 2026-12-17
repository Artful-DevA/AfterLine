// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "audio/mac/MacCommon.h"

#include <libproc.h>
#include <sys/param.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

namespace afterline::audio::mac {

namespace {

AudioObjectPropertyAddress address(AudioObjectPropertySelector selector,
                                   AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    return {selector, scope, kAudioObjectPropertyElementMain};
}

template <class T>
std::vector<T> listProperty(AudioObjectID object, AudioObjectPropertySelector selector,
                            AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    const auto a = address(selector, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(object, &a, 0, nullptr, &size) != noErr || size == 0)
        return {};
    std::vector<T> out(size / sizeof(T));
    if (AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, out.data()) != noErr)
        return {};
    out.resize(size / sizeof(T));
    return out;
}

template <class T>
bool getProperty(AudioObjectID object, AudioObjectPropertySelector selector, T &value,
                 AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal)
{
    const auto a = address(selector, scope);
    UInt32 size = sizeof(T);
    return AudioObjectGetPropertyData(object, &a, 0, nullptr, &size, &value) == noErr;
}

std::string stringProperty(AudioObjectID object, AudioObjectPropertySelector selector)
{
    CFStringRef s = nullptr;
    if (!getProperty(object, selector, s) || !s)
        return {};
    std::string out = cfString(s);
    CFRelease(s);
    return out;
}

}  // namespace

std::string cfString(CFStringRef s)
{
    if (!s)
        return {};
    if (const char *fast = CFStringGetCStringPtr(s, kCFStringEncodingUTF8))
        return fast;
    const CFIndex max = CFStringGetMaximumSizeForEncoding(CFStringGetLength(s), kCFStringEncodingUTF8) + 1;
    std::string out(size_t(max), '\0');
    if (!CFStringGetCString(s, out.data(), max, kCFStringEncodingUTF8))
        return {};
    out.resize(std::strlen(out.c_str()));
    return out;
}

std::vector<AudioDeviceID> allDevices()
{
    return listProperty<AudioDeviceID>(kAudioObjectSystemObject, kAudioHardwarePropertyDevices);
}

AudioDeviceID defaultDevice(bool input)
{
    AudioDeviceID id = kAudioObjectUnknown;
    getProperty(kAudioObjectSystemObject,
                input ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice, id);
    return id;
}

AudioDeviceID deviceForUID(const std::string &uid)
{
    for (AudioDeviceID id : allDevices())
        if (deviceUID(id) == uid)
            return id;
    return kAudioObjectUnknown;
}

std::string deviceUID(AudioDeviceID id) { return stringProperty(id, kAudioDevicePropertyDeviceUID); }
std::string deviceName(AudioDeviceID id) { return stringProperty(id, kAudioObjectPropertyName); }

int deviceChannels(AudioDeviceID id, bool input)
{
    const auto a = address(kAudioDevicePropertyStreamConfiguration,
                           input ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(id, &a, 0, nullptr, &size) != noErr || size == 0)
        return 0;
    std::vector<uint8_t> buf(size);
    auto *list = reinterpret_cast<AudioBufferList *>(buf.data());
    if (AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, list) != noErr)
        return 0;
    int channels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i)
        channels += int(list->mBuffers[i].mNumberChannels);
    return channels;
}

bool deviceAlive(AudioDeviceID id)
{
    UInt32 alive = 0;
    return id != kAudioObjectUnknown && getProperty(id, kAudioDevicePropertyDeviceIsAlive, alive) && alive;
}

std::string appForPid(int pid)
{
    char path[PROC_PIDPATHINFO_MAXSIZE] = {};
    if (proc_pidpath(pid, path, sizeof path) > 0) {
        const std::string p = path;
        const size_t app = p.find(".app/");
        if (app != std::string::npos) {
            const size_t start = p.rfind('/', app);
            return p.substr(start == std::string::npos ? 0 : start + 1,
                            app - (start == std::string::npos ? 0 : start + 1));
        }
        if (p.find("/WebKit.framework/") != std::string::npos)
            return "Safari";
    }
    char name[2 * MAXCOMLEN + 1] = {};
    if (proc_name(pid, name, sizeof name) > 0)
        return name;
    return {};
}

std::vector<ProcessEntry> processes()
{
    std::vector<ProcessEntry> out;
    const int count = proc_listallpids(nullptr, 0);
    if (count <= 0)
        return out;
    std::vector<pid_t> pids(size_t(count) + 64);
    const int n = proc_listallpids(pids.data(), int(pids.size() * sizeof(pid_t)));
    for (int i = 0; i < n; ++i) {
        if (pids[size_t(i)] <= 0)
            continue;
        const std::string app = appForPid(pids[size_t(i)]);
        if (!app.empty())
            out.push_back({pids[size_t(i)], app});
    }
    return out;
}

std::vector<AudioProcess> audioProcesses()
{
    std::vector<AudioProcess> out;
    for (AudioObjectID object : listProperty<AudioObjectID>(kAudioObjectSystemObject,
                                                            kAudioHardwarePropertyProcessObjectList)) {
        AudioProcess p;
        p.object = object;
        pid_t pid = 0;
        if (!getProperty(object, kAudioProcessPropertyPID, pid) || pid <= 0)
            continue;
        p.pid = pid;
        UInt32 v = 0;
        p.input = getProperty(object, kAudioProcessPropertyIsRunningInput, v) && v;
        v = 0;
        p.output = getProperty(object, kAudioProcessPropertyIsRunningOutput, v) && v;
        out.push_back(p);
    }
    return out;
}

// ---------------------------------------------------------------------------

void ToMono48k::setFormat(double rate, int channels)
{
    m_rate = rate > 0 ? rate : 48000;
    m_channels = std::max(1, channels);
    m_phase = 0;
    m_last = 0;
}

void ToMono48k::convert(const float *data, uint32_t frames, std::vector<float> &out)
{
    m_mono.resize(frames);
    for (uint32_t i = 0; i < frames; ++i) {
        float sum = 0;
        for (int c = 0; c < m_channels; ++c)
            sum += data ? data[size_t(i) * size_t(m_channels) + size_t(c)] : 0.f;
        m_mono[i] = sum / float(m_channels);
    }
    if (m_rate == 48000) {
        out.insert(out.end(), m_mono.begin(), m_mono.end());
        return;
    }
    // Linear resampling; m_phase carries the position between packets (an
    // index into [m_last, m_mono...]).
    const double step = m_rate / 48000.0;
    double pos = m_phase;
    while (pos < double(frames)) {
        const size_t k = size_t(pos);
        const float frac = float(pos - double(k));
        const float a = k == 0 ? m_last : m_mono[k - 1];
        const float b = m_mono[std::min<size_t>(k, frames - 1)];
        out.push_back(a + (b - a) * frac);
        pos += step;
    }
    m_phase = pos - double(frames);
    if (frames)
        m_last = m_mono[frames - 1];
}

}  // namespace afterline::audio::mac
