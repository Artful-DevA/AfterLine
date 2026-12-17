// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Small helpers shared by AfterLine's macOS audio code (Core Audio): devices
// by UID, the application a process belongs to, and converting what a device
// delivers into mono 48 kHz float. Plain C++ so the rest of the app can use
// the process helpers.
#pragma once

#include <CoreAudio/CoreAudio.h>

#include <cstdint>
#include <string>
#include <vector>

namespace afterline::audio::mac {

std::string cfString(CFStringRef s);

// Devices. An empty UID means the default device for that direction.
AudioDeviceID deviceForUID(const std::string &uid);
AudioDeviceID defaultDevice(bool input);
std::string deviceUID(AudioDeviceID id);
std::string deviceName(AudioDeviceID id);
int deviceChannels(AudioDeviceID id, bool input);
bool deviceAlive(AudioDeviceID id);
std::vector<AudioDeviceID> allDevices();

// The application a process belongs to: the outermost "Name.app" in its
// path, so a browser's helper processes count as the browser. Processes
// outside an app bundle use their own name; WebKit's helpers count as Safari.
std::string appForPid(int pid);

struct ProcessEntry {
    int pid = 0;
    std::string app;  // as appForPid()
};
std::vector<ProcessEntry> processes();

// Core Audio's process objects (macOS 14.2+): processes that use audio.
struct AudioProcess {
    AudioObjectID object = kAudioObjectUnknown;
    int pid = 0;
    bool input = false;   // recording right now
    bool output = false;  // playing right now
};
std::vector<AudioProcess> audioProcesses();

// Turns float packets (interleaved, any channel count and rate) into mono
// float at 48 kHz.
class ToMono48k {
public:
    void setFormat(double rate, int channels);
    void convert(const float *interleaved, uint32_t frames, std::vector<float> &out);

private:
    int m_channels = 1;
    double m_rate = 48000;
    double m_phase = 0;
    float m_last = 0;
    std::vector<float> m_mono;
};

}  // namespace afterline::audio::mac
