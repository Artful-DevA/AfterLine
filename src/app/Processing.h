// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Runs the transcription and notes engines one job at a time, in the
// background, at low priority.
//
// While a recording is in progress, a running engine is paused (SIGSTOP) and
// queued jobs wait, so a call never competes with AI processing for the CPU.
// Engine failures never touch the recording; they are reported in plain words
// and the job can be retried. An interrupted transcription resumes where it
// stopped.
#pragma once

#include "app/MeetingStore.h"
#include "app/Settings.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QElapsedTimer>
#include <QTimer>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QQueue>
#include <QSet>

namespace afterline {

class Processing : public QObject {
    Q_OBJECT
public:
    enum class Kind { Transcript, Notes, Ask, Organize };
    Q_ENUM(Kind)

    Processing(MeetingStore &store, Settings &settings, QObject *parent = nullptr);
    ~Processing() override;

    // Returns false with a reason (e.g. no model installed).
    bool transcribe(const QString &meetingId, QString *error = nullptr);
    bool writeNotes(const QString &meetingId, QString *error = nullptr);
    // Transcribes, then writes notes when the notes model is installed (even
    // with automatic notes turned off).
    bool transcribeAndWriteNotes(const QString &meetingId, QString *error = nullptr);
    // Answers a question from transcript passages; the answer arrives via
    // answerReady(requestId, ...).
    bool ask(const QString &requestId, const QString &question, const QStringList &meetingIds,
             QString *error = nullptr);
    // Catch me up during a recording: from the live transcript `lines`
    // ([{start, source, text}], the newest last), what is going on now, or
    // (with a question) an answer from the meeting so far. The result
    // arrives via answerReady(requestId, ...): {now, asked_you, your_move,
    // points, directed, request, quote, start} or, with a question, {found,
    // answer, sources}. Whether the user was asked something comes first,
    // via catchUpUrgent.
    bool catchUp(const QString &requestId, const QJsonArray &lines, const QString &question,
                 QString *error = nullptr);
    // Files a meeting into one of the folders (or suggests a new one) from
    // its notes. Returns false when it cannot run (no notes or no model).
    bool organize(const QString &meetingId);
    // Organizes every meeting with notes that has no folder; returns how many.
    int organizeAll();
    // Meetings that could be transcribed, or have a transcript but no notes,
    // and are not already queued. Notes count only when the notes model is
    // installed.
    void countPending(int *transcripts, int *notes) const;
    // Queues all of them; each transcribed meeting then gets notes too.
    // Returns how many meetings were queued.
    int processAll();
    // After a model finishes downloading: starts the work that was waiting
    // for it. Meetings never transcribed are transcribed (if Settings say to
    // transcribe automatically); meetings with a transcript but no notes,
    // never tried, get notes (if Settings say to write them automatically).
    // Work that failed or was cancelled is left alone. Returns how many
    // meetings were queued.
    int startWaiting();
    void cancel(const QString &meetingId);
    // Moves this meeting to the front. Work running for another meeting is
    // stopped and put back in line right after it (a transcription resumes
    // where it stopped).
    void prioritize(const QString &meetingId);
    void cancelAsk(const QString &requestId);
    // The passages an Ask request was answered from (citations index into it).
    QJsonArray passagesOf(const QString &requestId) const;
    // Called when recording starts/stops.
    void setRecordingActive(bool active);
    // Re-queues work interrupted by a crash or by closing the app.
    void resumeInterrupted();

    bool busy() const { return m_proc != nullptr; }
    // Transcription or notes for this meeting (folder filing does not count).
    bool isQueuedOrRunning(const QString &meetingId) const;
    QString currentMeetingId() const { return m_current.meetingId; }
    Kind currentKind() const { return m_current.kind; }
    double currentProgress() const { return m_progress; }
    QString currentStage() const
    {
        if (m_pausedForAsk)
            return tr("Paused while answering your question");
        if (m_paused)
            return tr("Paused while recording");
        return m_stage;
    }
    static bool engineAvailable(Kind kind);

Q_SIGNALS:
    void progress(const QString &meetingId, afterline::Processing::Kind kind, double fraction, const QString &stage);
    void started(const QString &meetingId, afterline::Processing::Kind kind);
    void finished(const QString &meetingId, afterline::Processing::Kind kind, bool ok, const QString &error);
    void answerReady(const QString &requestId, const QJsonObject &answer, const QString &error);
    // Catch me up, before the rest of the answer: {directed: you |
    // someone_else | unclear | nobody, request, your_move, and with a request
    // the line it was said in: quote, start}.
    void catchUpUrgent(const QString &requestId, const QJsonObject &urgent);
    void queueChanged();
    // A meeting was filed into a folder, or a new folder was suggested for it.
    void organized(const QString &meetingId, const QString &folder, const QString &suggestion);

private:
    struct Job {
        Kind kind = Kind::Transcript;
        QString meetingId;  // or the request id for Ask
        QStringList args;
        QString output;
        QString tempDir;
    };
    void enqueue(const Job &job);
    void startNext();
    // Questions have their own lane: background work pauses while one is
    // answered, so a question never waits behind an hour of transcription.
    void startAsk();
    void onAskExit(int code, QProcess::ExitStatus status);
    void onLine(const QByteArray &line);
    void onExit(int code, QProcess::ExitStatus status);
    void setState(const QString &meetingId, Kind kind, const QString &state, const QString &error = {});
    int threads() const;
    // The graphics card, unless the setting is off or an engine crashed on
    // it this session (then the processor does the rest of the work).
    bool useGpu() const;
    bool m_gpuCrashed = false;
    // A job whose engine crashed on the graphics card: true if it was put
    // back in line to run on the processor.
    bool retryOnProcessor(const Job &job, QProcess::ExitStatus status, QQueue<Job> &queue);

    MeetingStore &m_store;
    Settings &m_settings;
    QQueue<Job> m_queue;
    QSet<QString> m_notesAfter;  // write notes once these are transcribed
    QHash<QString, QJsonArray> m_lastPassages;
    Job m_current;
    QPointer<QProcess> m_proc;
    QQueue<Job> m_askQueue;
    Job m_askJob;
    QPointer<QProcess> m_askProc;
    QByteArray m_askBuffer;
    QString m_askError;
    bool m_askCancelled = false;
    bool m_pausedForAsk = false;  // the background job is paused for a question
    // An engine that shows no sign of life for this long is stopped, so one
    // stuck job cannot hold up every meeting behind it.
    QTimer *m_watchdog = nullptr;
    QElapsedTimer m_lastActivity;
    QElapsedTimer m_jobTime, m_askTime;  // for the log: how long each job took
    static constexpr qint64 kStallMs = 10 * 60 * 1000;
    QByteArray m_buffer;
    QString m_error;
    QString m_stage;
    double m_progress = 0;
    bool m_recording = false;
    bool m_paused = false;
    bool m_cancelled = false;
    qint64 m_lastTick = 0;  // wall clock at the watchdog's last tick
    QString m_requeueAfter;  // the running job goes back in line after this meeting
};

}  // namespace afterline

Q_DECLARE_METATYPE(afterline::Processing::Kind)
