// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Echo gate. With speakers instead of headphones the call reaches the
// microphone a few tens of milliseconds later and quieter. The computer track
// is a perfect reference for it, so wherever the microphone is no louder than
// that echo would be, the microphone is muted: for recognition (the
// transcriber) and, optionally, for playback (the player), so the other side
// is not heard twice. The recording itself is never changed. Your own speech
// is much louder relative to the echo, so it passes, including when you talk
// over someone.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace afterline::echo {

constexpr int kFramesPerSecond = 10;  // the gate decides per 100 ms

// Loudness (RMS) of each 100 ms of a track; empty if it cannot be read.
std::vector<float> frameLevels(const std::string &path);

// Which 100 ms frames of the microphone are echo of the computer track.
// All false when there is no echo (headphones) or too little call audio to
// tell. `report`, if given, receives a line on what was found.
//
// Recognition decides per stretch of sound (muting single frames leaves
// fragments the recogniser turns into invented words), so a stretch that is
// mostly echo is muted whole. Playback must never lose your voice, so it
// decides per frame: Use::Playback.
enum class Use { Recognition, Playback };
std::vector<bool> mask(const std::vector<float> &mic, const std::vector<float> &computer,
                       std::string *report = nullptr, Use use = Use::Recognition);

bool save(const std::string &path, const std::vector<bool> &mask);
bool load(const std::string &path, std::vector<bool> *mask);

// The microphone gain while playing: -20 dB in echo frames (the echo, a
// third as loud as the call, then sits far under it; and should the gate
// misjudge a frame, your voice is quieter, not gone), 1 elsewhere, with short
// fades so it never clicks. Positions are samples at `rate`.
class PlaybackGate {
public:
    static constexpr float kFloor = 0.1f;
    explicit PlaybackGate(int rate = 48000) : m_rate(rate) {}
    void setMask(std::vector<bool> mask);
    void setEnabled(bool on) { m_enabled = on; }
    bool active() const { return m_enabled && !m_mask.empty(); }
    void seek(uint64_t sample);
    // Applies the gain to the next n microphone samples.
    void apply(float *samples, size_t n);

private:
    int m_rate;
    bool m_enabled = true;
    std::vector<bool> m_mask;
    uint64_t m_position = 0;
    float m_gain = 1.f;
};

}  // namespace afterline::echo
