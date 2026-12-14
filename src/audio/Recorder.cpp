// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "audio/Recorder.h"

#include <algorithm>

namespace afterline::audio {

Recorder::Recorder(PipeWireGraph &graph) : m_graph(graph) {}

Recorder::~Recorder()
{
    if (active())
        stop(nullptr);
}

std::unique_ptr<CaptureStream> Recorder::makeCapture(const SourceChoice &choice, TrackWriter *writer)
{
    CaptureStream::Config cc;
    cc.kind = choice.kind;
    cc.target = choice.target;
    cc.description = CaptureStream::isInput(choice.kind) ? "AfterLine (microphone)"
                                                          : "AfterLine (" + choice.label + ")";
    return std::make_unique<CaptureStream>(m_graph, cc,
                                           [writer](const float *data, size_t n) { writer->push(data, n); });
}

bool Recorder::startTrack(Track &track, const SourceChoice &choice, const std::string &audio,
                          const std::string &peaks, int bitrate, std::string *error, double offset)
{
    track.choice = choice;
    track.writer = std::make_unique<TrackWriter>();
    TrackWriter::Options wo;
    wo.audioPath = audio;
    wo.peaksPath = peaks;
    wo.bitrate = bitrate;
    wo.title = m_config.title;
    wo.startOffsetSeconds = offset;
    if (!track.writer->start(wo, error))
        return false;
    track.capture = makeCapture(choice, track.writer.get());
    if (!track.capture->start(error)) {
        track.writer->stop();
        return false;
    }
    return true;
}

bool Recorder::setMicrophoneOn(bool on, const SourceChoice *choice, std::string *error)
{
    if (!active())
        return false;
    if (!on) {
        if (m_microphone && m_microphone->capture) {
            m_microphone->capture->stop();
            m_microphone->capture.reset();
        }
        return true;
    }
    if (m_microphone) {
        if (m_microphone->capture)
            return true;
        if (choice)
            m_microphone->choice = *choice;
        auto capture = makeCapture(m_microphone->choice, m_microphone->writer.get());
        if (!capture->start(error))
            return false;
        m_microphone->capture = std::move(capture);
        return true;
    }
    if (!choice) {
        if (error)
            *error = "No microphone chosen";
        return false;
    }
    // A microphone track joining late starts with silence up to now.
    const double now = m_computer ? m_computer->writer->seconds() : 0;
    auto track = std::make_unique<Track>();
    const std::string dir = m_config.directory + "/";
    if (!startTrack(*track, *choice, dir + kMicrophoneFile, dir + kMicrophonePeaks, 32000, error, now))
        return false;
    if (m_state == RecorderStatus::Paused)
        track->writer->setPaused(true);
    m_microphone = std::move(track);
    return true;
}

bool Recorder::start(const RecorderConfig &config, std::string *error)
{
    if (active()) {
        if (error)
            *error = "Already recording";
        return false;
    }
    if (!config.computer && !config.microphone) {
        if (error)
            *error = "Choose something to record";
        return false;
    }
    m_config = config;
    const std::string dir = config.directory + "/";
    if (config.computer) {
        m_computer = std::make_unique<Track>();
        // Computer audio may carry music and several voices: a little more
        // bitrate than the microphone.
        if (!startTrack(*m_computer, *config.computer, dir + kComputerFile, dir + kComputerPeaks, 48000,
                        error)) {
            m_computer.reset();
            return false;
        }
    }
    if (config.microphone) {
        m_microphone = std::make_unique<Track>();
        if (!startTrack(*m_microphone, *config.microphone, dir + kMicrophoneFile, dir + kMicrophonePeaks,
                        32000, error)) {
            m_microphone.reset();
            if (m_computer) {
                m_computer->capture->stop();
                m_computer->writer->stop();
                m_computer.reset();
            }
            return false;
        }
    }
    m_state = RecorderStatus::Recording;
    return true;
}

void Recorder::pause()
{
    if (m_state != RecorderStatus::Recording)
        return;
    for (Track *t : {m_computer.get(), m_microphone.get()})
        if (t)
            t->writer->setPaused(true);
    m_state = RecorderStatus::Paused;
}

void Recorder::resume()
{
    if (m_state != RecorderStatus::Paused)
        return;
    for (Track *t : {m_computer.get(), m_microphone.get()})
        if (t)
            t->writer->setPaused(false);
    m_state = RecorderStatus::Recording;
}

bool Recorder::stop(std::string *error)
{
    if (!active())
        return true;
    bool ok = true;
    std::string errors;
    // Stop capture first so no callback touches a closing writer.
    for (Track *t : {m_computer.get(), m_microphone.get()})
        if (t && t->capture)
            t->capture->stop();
    for (Track *t : {m_computer.get(), m_microphone.get()}) {
        if (t && !t->writer->stop()) {
            ok = false;
            errors += t->writer->error() + "\n";
        }
    }
    m_computer.reset();
    m_microphone.reset();
    m_state = RecorderStatus::Idle;
    if (error)
        *error = errors;
    return ok;
}

TrackStatus Recorder::trackStatus(const Track *t)
{
    TrackStatus s;
    if (!t)
        return s;
    s.enabled = true;
    s.label = t->choice.label;
    s.muted = !t->capture;
    s.state = t->capture ? t->capture->state() : CaptureStream::State::Idle;
    s.message = t->capture ? t->capture->message() : std::string();
    s.level = t->writer->level();
    s.secondsSinceData = t->writer->secondsSinceData();
    s.linkedStreams = t->capture ? t->capture->linkedStreams() : 0;
    s.reconnects = t->capture ? t->capture->reconnects() : 0;
    s.seconds = t->writer->seconds();
    s.paddedSeconds = t->writer->paddedSeconds();
    s.writeFailed = t->writer->failed();
    s.writeError = t->writer->error();
    return s;
}

RecorderStatus Recorder::status() const
{
    RecorderStatus s;
    s.state = m_state;
    s.computer = trackStatus(m_computer.get());
    s.microphone = trackStatus(m_microphone.get());
    s.seconds = std::max(s.computer.seconds, s.microphone.seconds);
    return s;
}

}  // namespace afterline::audio
