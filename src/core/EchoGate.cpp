// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "core/EchoGate.h"

#include "core/OggOpus.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>

namespace afterline::echo {

namespace {
constexpr int kLevelRate = 16000;
constexpr size_t kFrame = kLevelRate / kFramesPerSecond;
}  // namespace

std::vector<float> frameLevels(const std::string &path)
{
    std::vector<float> out;
    OggOpusReader reader;
    if (!reader.open(path, kLevelRate, nullptr))
        return out;
    std::vector<float> buf(kFrame);
    for (;;) {
        const size_t n = reader.read(buf.data(), buf.size());
        if (n == 0)
            break;
        double s = 0;
        for (size_t i = 0; i < n; ++i)
            s += double(buf[i]) * buf[i];
        out.push_back(float(std::sqrt(s / double(n))));
    }
    return out;
}

std::vector<bool> mask(const std::vector<float> &mic, const std::vector<float> &computer, std::string *report, Use use)
{
    const size_t n = std::min(mic.size(), computer.size());
    std::vector<bool> out(mic.size(), false);
    if (n < 50)
        return out;
    // Delay of the echo (speaker output + room + input buffering), 0-500 ms,
    // from the correlation of the two level envelopes.
    size_t lag = 0;
    double bestCorr = -1;
    for (size_t L = 0; L <= 5; ++L) {
        double xy = 0, xx = 0, yy = 0;
        for (size_t j = L; j < n; ++j) {
            xy += double(mic[j]) * computer[j - L];
            xx += double(mic[j]) * mic[j];
            yy += double(computer[j - L]) * computer[j - L];
        }
        const double c = (xx > 0 && yy > 0) ? xy / std::sqrt(xx * yy) : 0;
        if (c > bestCorr) {
            bestCorr = c;
            lag = L;
        }
    }
    auto callAt = [&](size_t j, int offset) -> float {
        const long k = long(j) - long(lag) + offset;
        return (k >= 0 && size_t(k) < n) ? computer[size_t(k)] : 0.f;
    };
    std::vector<float> ratios;
    std::vector<float> near(n, 0.f);
    for (size_t j = 0; j < n; ++j) {
        near[j] = std::max({callAt(j, -1), callAt(j, 0), callAt(j, 1)});
        const float c = callAt(j, 0);
        if (c > 0.02f)
            ratios.push_back(mic[j] / c);
    }
    if (ratios.size() < 30)
        return out;  // not enough call audio to learn the echo level
    // Most moments with call audio are echo only (you are listening), so a
    // low percentile of mic/call is the echo's level.
    std::nth_element(ratios.begin(), ratios.begin() + long(ratios.size() * 3 / 10), ratios.end());
    const float echoGain = ratios[ratios.size() * 3 / 10];
    std::nth_element(ratios.begin(), ratios.begin() + long(ratios.size() * 7 / 10), ratios.end());
    const float echoHigh = ratios[ratios.size() * 7 / 10];
    char line[160];
    std::snprintf(line, sizeof line, "echo gate: delay %zu00 ms, echo gain %.3f (correlation %.2f)", lag,
                  double(echoGain), bestCorr);
    if (report)
        *report = line;
    if (echoGain < 0.02f)
        return out;  // headphones: there is no echo to remove
    // Recognition mutes generously: up to 2.5 times the echo level. Playback
    // mutes only where the microphone is about as loud as the echo itself,
    // allowing for how much the echo varies in this room (the spread between
    // the low and high percentiles), so your voice over the call stays.
    const float limit = use == Use::Playback ? std::min(2.5f * echoGain, std::max(1.2f * echoGain, 1.2f * echoHigh))
                                             : 2.5f * echoGain;
    std::vector<bool> echo(n, false);
    for (size_t j = 0; j < n; ++j)
        echo[j] = near[j] > 0.005f && mic[j] < limit * near[j];
    if (use == Use::Playback) {
        for (size_t j = 0; j < n; ++j)
            out[j] = echo[j];
    }
    // Decide per stretch of sound (frames above the noise floor separated by
    // 300 ms of quiet), not per frame: muting individual frames leaves
    // fragments the recogniser turns into invented words.
    size_t j = use == Use::Playback ? n : 0;
    while (j < n) {
        if (mic[j] < 0.004f) {
            ++j;
            continue;
        }
        size_t end = j, quiet = 0;
        while (end < n && quiet < 3) {
            quiet = mic[end] < 0.004f ? quiet + 1 : 0;
            ++end;
        }
        int echoFrames = 0, loud = 0;
        for (size_t k = j; k < end; ++k)
            if (mic[k] >= 0.004f) {
                ++loud;
                echoFrames += echo[k];
            }
        const bool mostlyEcho = loud > 0 && echoFrames >= 0.6 * loud;
        for (size_t k = j; k < end; ++k)
            out[k] = mostlyEcho || echo[k];
        j = end;
    }
    if (report) {
        std::snprintf(line, sizeof line, "\necho gate: %ld of %zu frames muted",
                      long(std::count(out.begin(), out.end(), true)), out.size());
        *report += line;
    }
    return out;
}

bool save(const std::string &path, const std::vector<bool> &mask)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    for (const bool m : mask)
        f.put(m ? '\1' : '\0');
    return bool(f);
}

bool load(const std::string &path, std::vector<bool> *mask)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    mask->clear();
    for (char c; f.get(c);)
        mask->push_back(c != 0);
    return true;
}

void PlaybackGate::setMask(std::vector<bool> mask)
{
    m_mask = std::move(mask);
    if (std::find(m_mask.begin(), m_mask.end(), true) == m_mask.end())
        m_mask.clear();  // no echo anywhere: nothing to do
}

void PlaybackGate::seek(uint64_t sample)
{
    m_position = sample;
    const size_t frame = size_t(sample * kFramesPerSecond / uint64_t(m_rate));
    m_gain = active() && frame < m_mask.size() && m_mask[frame] ? kFloor : 1.f;
}

void PlaybackGate::apply(float *samples, size_t n)
{
    if (!active()) {
        m_position += n;
        m_gain = 1.f;
        return;
    }
    const float step = 1.f / (0.01f * float(m_rate));  // 10 ms fade
    for (size_t i = 0; i < n; ++i, ++m_position) {
        const size_t frame = size_t(m_position * kFramesPerSecond / uint64_t(m_rate));
        const float target = frame < m_mask.size() && m_mask[frame] ? kFloor : 1.f;
        if (m_gain < target)
            m_gain = std::min(target, m_gain + step);
        else if (m_gain > target)
            m_gain = std::max(target, m_gain - step);
        samples[i] *= m_gain;
    }
}

}  // namespace afterline::echo
