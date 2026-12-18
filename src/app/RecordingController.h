// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Everything about recording that the window needs: the list of things that
// can be recorded, starting/pausing/stopping, live levels and states, and
// plain-language warnings when something goes wrong mid-meeting (a source
// disappears, the disk fills up, the computer was suspended). A recording is
// always saved; problems are reported and logged in the meeting.
#pragma once

#include "app/MeetingStore.h"
#include "audio/PipeWireGraph.h"
#include "audio/Recorder.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QLockFile>
#include <QObject>
#include <QSet>
#include <QTimer>

#include <memory>

namespace afterline {

struct SourceOption {
    QString key;     // stable across sessions: "default", "app:bin:firefox", "sink:<node.name>", "mic:<node.name>"
    QString label;
    QString detail;  // "Playing audio", "Open, not playing audio yet", device description
    QString icon;    // icon theme name
    audio::CaptureStream::Kind kind = audio::CaptureStream::Kind::DefaultOutput;
    QString target;
    bool playing = false;
};

class RecordingController : public QObject {
    Q_OBJECT
public:
    RecordingController(MeetingStore &store, QObject *parent = nullptr);
    ~RecordingController() override;

    bool audioAvailable() const;
    QString audioError() const { return m_audioError; }
    audio::PipeWireGraph &graph() { return m_graph; }

    QVector<SourceOption> computerSources() const;
    QVector<SourceOption> microphoneSources() const;

    bool start(const SourceOption &computer, const SourceOption *microphone, QString *error);
    // Microphone off and on during the recording (see Recorder). `microphone`
    // is used when the recording started without one.
    bool setMicrophoneOn(bool on, const SourceOption *microphone, QString *error);
    bool microphoneOn() const;
    // Stop and save by itself when the call being recorded ends (the call app
    // stops using the microphone, or the recorded app closes), after a
    // 30-second countdown that keepRecording() cancels.
    void setAutoStopWhenCallEnds(bool on) { m_autoStopEnabled = on; }
    void keepRecording();
    void pause();
    void resume();
    // Stops and saves. Returns the meeting id.
    QString stop();
    bool recording() const { return m_recorder && m_recorder->active(); }
    bool paused() const;
    QString meetingId() const { return m_meeting.id; }
    audio::RecorderStatus status() const;
    double elapsed() const;
    // "Mark this moment": saved at once to the meeting's marks.json. Returns
    // the mark's number (for addMarkNote), or -1 when not recording.
    int addMark();
    void setMarkNote(int index, const QString &note);
    int markCount() const { return m_marks.size(); }

    // Live microphone level on the record page, before recording.
    void startMicrophonePreview(const SourceOption &mic);
    void stopMicrophonePreview();
    float microphonePreviewLevel() const { return m_previewLevel.load(); }

Q_SIGNALS:
    void marked(int index, double seconds);
    void sourcesChanged();
    void recordingStarted(const QString &meetingId);
    void recordingStopped(const QString &meetingId);
    void pausedChanged(bool paused);
    void statusChanged();
    void microphoneChanged(bool on);
    // A problem the person should know about now.
    void warning(const QString &title, const QString &message);
    void warningCleared();
    // A call app (or browser) started using the microphone while not recording.
    void callDetected(const QString &appLabel, const QString &sourceKey);
    // The call seems to have ended: stopping in `seconds` unless cancelled.
    void autoStopPending(const QString &appLabel, int seconds);
    void autoStopCancelled();
    void autoStopped(const QString &appLabel, const QString &meetingId);

private:
    void poll();
    void checkAudioSetup();
    void detectCalls();
    void checkCallEnded();
    QSet<QString> m_callApps;  // apps seen using the microphone
    void event(const QString &type, const QString &message);
    void watchTrack(const audio::TrackStatus &now, audio::TrackStatus &before, bool microphone);

    MeetingStore &m_store;
    audio::PipeWireGraph m_graph;
    QString m_audioError;
    std::unique_ptr<audio::Recorder> m_recorder;
    MeetingInfo m_meeting;
    QJsonArray m_marks;
    QString m_marksPath;  // kept after stopping, for a late note
    void saveMarks();
    std::unique_ptr<QLockFile> m_lock;
    QTimer m_poll;
    QTimer m_sourcesDebounce;
    int m_graphListener = 0;
    audio::TrackStatus m_lastComputer, m_lastMicrophone;
    qint64 m_lastBootDelta = 0;
    bool m_lowDiskWarned = false;
    bool m_micSilentWarned = false;
    QElapsedTimer m_micToggled;  // no "no sound" warning right after turning the mic on
    std::unique_ptr<audio::CaptureStream> m_preview;
    std::atomic<float> m_previewLevel{0.f};
    // Auto-stop when the call ends.
    bool m_autoStopEnabled = true;
    bool m_autoStopSuppressed = false;  // "Keep recording" was chosen
    bool m_autoStopPending = false;
    QString m_autoStopLabel;
    QHash<QString, QString> m_callAppsInRecording;  // app key -> name, seen in the call
    QString m_sourceAppKey, m_sourceAppLabel;       // when recording one application
    bool m_sourceSeenRunning = false;
    QElapsedTimer m_callGoneFor, m_autoStopCountdown;
    // Silence on both tracks: a second sign that the meeting is over.
    QElapsedTimer m_quietFor;
    bool m_heardSound = false;      // silence only counts after something was heard
    bool m_autoStopForSilence = false;
    int m_pollCount = 0;
};

}  // namespace afterline
