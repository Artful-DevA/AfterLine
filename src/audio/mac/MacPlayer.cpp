// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// macOS implementation of Player (see Player.h): the two tracks mixed and
// played through the default output with an Audio Queue. The queue only runs
// while playing, so an idle meeting keeps the sound device asleep.
#include "audio/Player.h"

#include "core/EchoGate.h"

#include <AudioToolbox/AudioToolbox.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace afterline::audio {

namespace {
constexpr UInt32 kBufferFrames = 2400;  // 50 ms
constexpr int kBuffers = 3;
}  // namespace

struct Player::Impl {
    Player *q = nullptr;
    std::mutex mutex;  // guards the readers and playback state
    OggOpusReader computer, microphone;
    bool hasComputer = false, hasMicrophone = false;
    float gainComputer = 1.f, gainMicrophone = 1.f;
    echo::PlaybackGate echoGate{48000};  // mutes the microphone where it only hears the speakers
    double rate = 1.0;
    double fraction = 0;
    uint64_t position = 0;  // samples at 48 kHz
    uint64_t length = 0;
    std::vector<float> a, b, mix, carry;
    AudioQueueRef queue = nullptr;

    size_t readMixed(float *out, size_t n)
    {
        a.assign(n, 0.f);
        b.assign(n, 0.f);
        size_t got = 0;
        if (hasComputer)
            got = std::max(got, computer.read(a.data(), n));
        if (hasMicrophone)
            got = std::max(got, microphone.read(b.data(), n));
        echoGate.apply(b.data(), n);
        for (size_t i = 0; i < n; ++i)
            out[i] = std::clamp(a[i] * gainComputer + b[i] * gainMicrophone, -1.f, 1.f);
        return got;
    }

    // Fills `frames` stereo frames (48 kHz float) and advances the position.
    void render(float *dst, uint32_t frames)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!q->m_playing) {
            std::memset(dst, 0, size_t(frames) * 2 * sizeof(float));
            return;
        }
        const size_t need = size_t(std::ceil(frames * rate + fraction)) + 2;
        mix.swap(carry);
        carry.clear();
        size_t got = mix.size();
        if (got < need) {
            mix.resize(need);
            got += readMixed(mix.data() + got, need - got);
        }
        double pos = fraction;
        uint32_t i = 0;
        for (; i < frames; ++i) {
            const size_t k = size_t(pos);
            if (k + 1 >= got)
                break;
            const float f = float(pos - double(k));
            const float v = mix[k] * (1 - f) + mix[k + 1] * f;
            dst[2 * i] = dst[2 * i + 1] = v;
            pos += rate;
        }
        for (uint32_t j = i; j < frames; ++j)
            dst[2 * j] = dst[2 * j + 1] = 0.f;
        const size_t consumed = std::min(got, size_t(pos));
        fraction = pos - double(size_t(pos));
        carry.assign(mix.begin() + long(consumed), mix.begin() + long(got));
        position += consumed;
        if (i < frames && position >= length) {
            q->m_playing = false;
            q->m_finished = true;
        }
    }

    static void callback(void *user, AudioQueueRef queue, AudioQueueBufferRef buf)
    {
        auto *self = static_cast<Impl *>(user);
        self->render(static_cast<float *>(buf->mAudioData), kBufferFrames);
        buf->mAudioDataByteSize = kBufferFrames * 2 * sizeof(float);
        AudioQueueEnqueueBuffer(queue, buf, 0, nullptr);
    }

    bool start()
    {
        if (!queue) {
            AudioStreamBasicDescription f{};
            f.mSampleRate = 48000;
            f.mFormatID = kAudioFormatLinearPCM;
            f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
            f.mChannelsPerFrame = 2;
            f.mBitsPerChannel = 32;
            f.mBytesPerFrame = 8;
            f.mFramesPerPacket = 1;
            f.mBytesPerPacket = 8;
            if (AudioQueueNewOutput(&f, callback, this, nullptr, nullptr, 0, &queue) != noErr) {
                queue = nullptr;
                return false;
            }
            for (int i = 0; i < kBuffers; ++i) {
                AudioQueueBufferRef buf = nullptr;
                if (AudioQueueAllocateBuffer(queue, kBufferFrames * 2 * sizeof(float), &buf) == noErr)
                    callback(this, queue, buf);
            }
        }
        return AudioQueueStart(queue, nullptr) == noErr;
    }

    void dispose()
    {
        if (queue) {
            AudioQueueStop(queue, true);
            AudioQueueDispose(queue, true);
            queue = nullptr;
        }
    }
};

Player::Player(PipeWireGraph &graph) : m_graph(graph) {}
Player::~Player() { close(); }

bool Player::open(const std::string &computerPath, const std::string &microphonePath, std::string *error)
{
    close();
    auto impl = std::make_unique<Impl>();
    impl->q = this;
    std::string err;
    if (!computerPath.empty() && impl->computer.open(computerPath, 48000, &err))
        impl->hasComputer = true;
    if (!microphonePath.empty() && impl->microphone.open(microphonePath, 48000, &err))
        impl->hasMicrophone = true;
    if (!impl->hasComputer && !impl->hasMicrophone) {
        if (error)
            *error = err.empty() ? "No audio to play" : err;
        return false;
    }
    impl->length = std::max(impl->hasComputer ? impl->computer.length() : 0,
                            impl->hasMicrophone ? impl->microphone.length() : 0);
    m_duration = impl->length / 48000.0;
    m_finished = false;
    m_playing = false;
    d = std::move(impl);
    return true;
}

void Player::close()
{
    if (!d)
        return;
    m_playing = false;
    d->dispose();
    d.reset();
}

bool Player::play()
{
    if (!d)
        return false;
    if (m_finished || d->position >= d->length)
        seek(0);
    m_finished = false;
    m_playing = true;
    if (!d->start()) {
        m_playing = false;
        return false;
    }
    return true;
}

void Player::pause()
{
    m_playing = false;
    if (d && d->queue)
        AudioQueuePause(d->queue);
}

void Player::seek(double seconds)
{
    if (!d)
        return;
    std::lock_guard<std::mutex> lock(d->mutex);
    const uint64_t s = std::min<uint64_t>(uint64_t(std::max(0.0, seconds) * 48000), d->length);
    if (d->hasComputer)
        d->computer.seek(s);
    if (d->hasMicrophone)
        d->microphone.seek(s);
    d->echoGate.seek(s);
    d->position = s;
    d->fraction = 0;
    d->carry.clear();
    m_finished = false;
}

double Player::position() const
{
    if (!d)
        return 0;
    std::lock_guard<std::mutex> lock(d->mutex);
    return d->position / 48000.0;
}

void Player::setVolumes(float computer, float microphone)
{
    if (!d)
        return;
    std::lock_guard<std::mutex> lock(d->mutex);
    d->gainComputer = computer;
    d->gainMicrophone = microphone;
}

void Player::setEchoMask(std::vector<bool> mask)
{
    if (!d)
        return;
    std::lock_guard<std::mutex> lock(d->mutex);
    d->echoGate.setMask(std::move(mask));
    d->echoGate.seek(d->position);
}

void Player::setEchoGate(bool on)
{
    if (!d)
        return;
    std::lock_guard<std::mutex> lock(d->mutex);
    d->echoGate.setEnabled(on);
}

void Player::setRate(double rate)
{
    if (!d)
        return;
    std::lock_guard<std::mutex> lock(d->mutex);
    d->rate = std::clamp(rate, 0.5, 2.0);
}

}  // namespace afterline::audio
