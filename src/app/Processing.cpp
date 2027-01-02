// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "app/Processing.h"
#include "app/ProcessControl.h"

#include "app/ModelCatalog.h"
#include "audio/Recorder.h"
#include "core/Json.h"
#include "core/Notes.h"
#include "core/Paths.h"

#include <QDateTime>
#include <algorithm>
#include <utility>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimer>


namespace afterline {

namespace {
// "Website Redesign Meeting Summary" → "Website Redesign": the sidebar
// already says it is a meeting.
QString cleanTitle(QString t)
{
    t = t.simplified();
    static const QRegularExpression tail(
        R"(\s*[-:–—,]?\s*\b(meeting\s+(summary|notes|recap|minutes)|summary|recap|notes|minutes|meeting|call|discussion)\s*$)",
        QRegularExpression::CaseInsensitiveOption);
    for (int i = 0; i < 2; ++i) {
        const QString shorter = QString(t).remove(tail).trimmed();
        if (shorter.split(' ', Qt::SkipEmptyParts).size() >= 2)
            t = shorter;
    }
    return t;
}
}  // namespace

Processing::Processing(MeetingStore &store, Settings &settings, QObject *parent)
    : QObject(parent), m_store(store), m_settings(settings)
{
    qRegisterMetaType<afterline::Processing::Kind>();
    m_watchdog = new QTimer(this);
    m_watchdog->setInterval(30 * 1000);
    connect(m_watchdog, &QTimer::timeout, this, [this] {
        // A tick far later than due means the computer was asleep. The engine
        // was frozen too, so that time is not silence from a stuck engine
        // (the stall clock counts sleep on some systems).
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const bool slept = m_lastTick > 0 && now - m_lastTick > 3 * m_watchdog->interval();
        m_lastTick = now;
        if (slept && m_lastActivity.isValid())
            m_lastActivity.restart();
        if (!m_proc || m_paused || m_pausedForAsk || m_current.kind == Kind::Ask || !m_lastActivity.isValid() ||
            m_lastActivity.elapsed() < kStallMs)
            return;
        m_error = tr("The %1 engine stopped responding (nothing for 10 minutes), so it was stopped and the next "
                     "meeting continued. Try again; if it happens again, choose a smaller model in Settings → AI "
                     "models.")
                      .arg(m_current.kind == Kind::Transcript ? tr("transcription") : tr("notes"));
        requestEngineStop(m_proc);
        QPointer<QProcess> p = m_proc;
        QTimer::singleShot(5000, this, [p] {
            if (p)
                p->kill();
        });
        m_lastActivity.invalidate();
    });
    m_watchdog->start();
}

Processing::~Processing()
{
    if (m_askProc) {
        m_askProc->disconnect(this);
        requestEngineStop(m_askProc);
        if (!m_askProc->waitForFinished(2000))
            m_askProc->kill();
    }
    if (m_proc && m_pausedForAsk)
        resumeProcess(m_proc);
    if (m_proc) {
        // Leave the work resumable: the job state stays "running" and the
        // transcriber keeps its partial results. Disconnect first, so the
        // engine's exit is not recorded as a failure.
        m_proc->disconnect(this);
        requestEngineStop(m_proc);
        if (!m_proc->waitForFinished(3000)) {
            m_proc->kill();
            m_proc->waitForFinished(1000);
        }
    }
}

bool Processing::engineAvailable(Kind kind)
{
    return QFileInfo(enginePath(kind == Kind::Transcript ? "transcriber" : "summarizer")).isExecutable();
}

int Processing::threads() const { return m_settings.threads(); }

bool Processing::isQueuedOrRunning(const QString &meetingId) const
{
    // Filing into a folder only reads the notes; it never holds a meeting up.
    if (m_proc && m_current.meetingId == meetingId && m_current.kind != Kind::Organize)
        return true;
    for (const auto &j : m_queue)
        if (j.meetingId == meetingId && j.kind != Kind::Organize)
            return true;
    return false;
}

void Processing::setState(const QString &meetingId, Kind kind, const QString &state, const QString &error)
{
    if (kind == Kind::Ask || kind == Kind::Organize)
        return;
    MeetingInfo m = m_store.get(meetingId);
    if (!m.isValid())
        return;
    if (kind == Kind::Transcript)
        m.transcriptState = state;
    else
        m.notesState = state;
    if (!error.isEmpty() || state == "done")
        m.lastError = error;
    m_store.save(m);
}

bool Processing::transcribe(const QString &meetingId, QString *error)
{
    const MeetingInfo m = m_store.get(meetingId);
    const ModelSpec *speech = findModel(m_settings.speechModel());
    if (!m.isValid() || !m.hasAudio()) {
        if (error)
            *error = tr("This meeting has no audio to transcribe.");
        return false;
    }
    if (!speech || !speech->installed()) {
        if (error)
            *error = tr("Download a speech recognition model first (Settings → AI models).");
        return false;
    }
    if (!engineAvailable(Kind::Transcript)) {
        if (error)
            *error = tr("The transcription engine is missing from this installation. Reinstall AfterLine.");
        return false;
    }
    if (isQueuedOrRunning(meetingId)) {
        if (error)
            *error = tr("This meeting is already being processed.");
        return false;
    }
    Job job;
    job.kind = Kind::Transcript;
    job.meetingId = meetingId;
    job.output = m.path("transcript.json");
    job.args << "--model" << speech->path() << "--output" << job.output << "--quality" << m_settings.quality();
    const ModelSpec *vad = findModel(recommendedModel(ModelKind::SpeechDetector));
    if (vad && vad->installed())
        job.args << "--vad" << vad->path();
    const QString language = m.language.isEmpty() ? m_settings.language() : m.language;
    job.args << "--language" << language;
    if (const QString words = m_settings.vocabularyLine(); !words.isEmpty())
        job.args << "--prompt" << words;
    if (threads() > 0)
        job.args << "--threads" << QString::number(threads());
    if (useGpu())
        job.args << "--gpu";
    if (m.hasComputerAudio())
        job.args << "--track"
                 << (m.importedFrom.isEmpty() ? "computer=" : "room=") + m.path(audio::Recorder::kComputerFile);
    if (m.hasMicrophoneAudio())
        job.args << "--track" << "microphone=" + m.path(audio::Recorder::kMicrophoneFile);
    if (QFileInfo::exists(job.output + ".partial"))
        job.args << "--resume";
    enqueue(job);
    return true;
}

bool Processing::writeNotes(const QString &meetingId, QString *error)
{
    const MeetingInfo m = m_store.get(meetingId);
    const ModelSpec *model = findModel(m_settings.notesModel());
    if (!m.isValid() || !m.hasTranscript()) {
        if (error)
            *error = tr("Notes are written from the transcript. Transcribe the meeting first.");
        return false;
    }
    if (m.transcriptIsEmpty()) {
        if (error)
            *error = tr("No speech was found in this recording, so there is nothing to write notes about.");
        return false;
    }
    if (!model || !model->installed()) {
        if (error)
            *error = tr("Download a notes model first (Settings → AI models).");
        return false;
    }
    if (!engineAvailable(Kind::Notes)) {
        if (error)
            *error = tr("The notes engine is missing from this installation. Reinstall AfterLine.");
        return false;
    }
    if (isQueuedOrRunning(meetingId)) {
        if (error)
            *error = tr("This meeting is already being processed.");
        return false;
    }
    Job job;
    job.kind = Kind::Notes;
    job.meetingId = meetingId;
    job.output = m.path("notes.json");
    job.args << "--model" << model->path() << "--transcript" << m.path("transcript.json") << "--output" << job.output;
    if (!m.titleIsAuto)
        job.args << "--title" << m.title;
    if (const QString words = m_settings.vocabularyLine(); !words.isEmpty())
        job.args << "--names" << words;
    if (threads() > 0)
        job.args << "--threads" << QString::number(threads());
    if (useGpu())
        job.args << "--gpu";
    enqueue(job);
    return true;
}

bool Processing::ask(const QString &requestId, const QString &question, const QStringList &meetingIds, QString *error)
{
    const ModelSpec *model = findModel(m_settings.notesModel());
    if (!model || !model->installed()) {
        if (error)
            *error = tr("Ask AfterLine uses the notes model. Download it in Settings → AI models.");
        return false;
    }
    const auto hits = m_store.passagesFor(question, 12, meetingIds);
    QJsonArray passages;
    // What the notes concluded (decisions, action items with their owner,
    // open questions, dates) comes first: it is the meeting's own summary
    // of who does what, and keeps answers from taking a quote literally.
    QStringList noteMeetings = meetingIds;
    for (const auto &h : hits)
        if (!noteMeetings.contains(h.meetingId) && noteMeetings.size() < 4)
            noteMeetings << h.meetingId;
    for (const QString &id : noteMeetings) {
        const MeetingInfo m = m_store.get(id);
        if (!m.isValid() || !QFile::exists(m.path("notes.json")))
            continue;
        const QJsonObject n = readJsonFile(m.path("notes.json"));
        auto add = [&](const QString &text, double start) {
            passages.append(QJsonObject{{"meetingId", m.id}, {"meetingTitle", m.title},
                                        {"date", m.created.date().toString(Qt::ISODate)}, {"start", start},
                                        {"text", text}});
        };
        // The synthesised layer: the gist, the essentials and each theme.
        if (!n["gist"].toString().isEmpty())
            add(tr("[Meeting notes] In short: %1").arg(n["gist"].toString()), 0);
        for (const auto v : n["essentials"].toArray())
            add(tr("[Meeting notes] Key takeaway: %1").arg(v.toObject()["text"].toString()), v.toObject()["start"].toDouble());
        for (const auto th : n["themes"].toArray()) {
            const QJsonObject theme = th.toObject();
            if (theme["rest"].toBool() || theme["figures"].toBool())
                continue;  // the plain key points, found by search already
            for (const auto v : theme["points"].toArray())
                add(tr("[Meeting notes] %1: %2").arg(theme["heading"].toString(), v.toObject()["text"].toString()),
                    v.toObject()["start"].toDouble());
        }
        for (const auto v : n["decisions"].toArray())
            add(tr("[Meeting notes] Decision: %1").arg(v.toObject()["text"].toString()), v.toObject()["start"].toDouble());
        for (const auto v : n["action_items"].toArray()) {
            const QJsonObject o = v.toObject();
            QString t = tr("[Meeting notes] Action item for %1: %2")
                            .arg(o["owner"].toString().isEmpty() ? tr("someone") : o["owner"].toString(),
                                 o["task"].toString());
            if (!o["due"].toString().isEmpty())
                t += tr(" (due %1)").arg(o["due"].toString());
            add(t, o["start"].toDouble());
        }
        for (const auto v : n["open_questions"].toArray())
            add(tr("[Meeting notes] Open question: %1").arg(v.toObject()["text"].toString()), v.toObject()["start"].toDouble());
        for (const auto v : n["dates"].toArray())
            add(tr("[Meeting notes] Date: %1 — %2").arg(v.toObject()["date"].toString(), v.toObject()["text"].toString()),
                v.toObject()["start"].toDouble());
    }
    for (const auto &h : hits)
        passages.append(QJsonObject{{"meetingId", h.meetingId}, {"meetingTitle", h.meetingTitle},
                                    {"date", h.created.date().toString(Qt::ISODate)}, {"start", h.start},
                                    {"text", h.text}});
    if (passages.isEmpty()) {
        // Nothing to ground an answer on: say so without running the model.
        QTimer::singleShot(0, this, [this, requestId, question] {
            Q_EMIT answerReady(requestId,
                               {{"found", false}, {"question", question},
                                {"answer", tr("Your meetings don't mention this. Try different words, or check "
                                              "that the meetings have been transcribed.")},
                                {"sources", QJsonArray()}},
                               {});
        });
        return true;
    }
    Job job;
    job.kind = Kind::Ask;
    job.meetingId = requestId;
    auto *tmp = new QTemporaryDir(QDir::tempPath() + "/afterline-ask-XXXXXX");
    job.tempDir = tmp->path();
    tmp->setAutoRemove(false);
    delete tmp;
    QFile f(job.tempDir + "/passages.json");
    if (f.open(QIODevice::WriteOnly))
        f.write(QJsonDocument(passages).toJson());
    f.close();
    job.output = job.tempDir + "/answer.json";
    job.args << "--model" << model->path() << "--ask" << question << "--passages" << f.fileName() << "--output"
             << job.output << "--ctx" << "6144";
    if (threads() > 0)
        job.args << "--threads" << QString::number(threads());
    if (useGpu())
        job.args << "--gpu";
    // Store the passages so the UI can resolve citations.
    m_lastPassages[requestId] = passages;
    m_askQueue.enqueue(job);
    startAsk();
    return true;
}

bool Processing::catchUp(const QString &requestId, const QJsonArray &lines, const QString &question,
                         QString *error)
{
    const ModelSpec *model = findModel(m_settings.notesModel());
    if (!model || !model->installed()) {
        if (error)
            *error = tr("Catch me up uses the notes model. Download it in Settings → AI models.");
        return false;
    }
    if (!engineAvailable(Kind::Notes)) {
        if (error)
            *error = tr("The notes engine is missing from this installation.");
        return false;
    }
    Job job;
    job.kind = Kind::Ask;
    job.meetingId = requestId;
    auto *tmp = new QTemporaryDir(QDir::tempPath() + "/afterline-catchup-XXXXXX");
    job.tempDir = tmp->path();
    tmp->setAutoRemove(false);
    delete tmp;
    QFile f(job.tempDir + "/lines.json");
    if (f.open(QIODevice::WriteOnly))
        f.write(QJsonDocument(lines).toJson(QJsonDocument::Compact));
    f.close();
    job.output = job.tempDir + "/catchup.json";
    job.args << "--model" << model->path() << "--catchup" << f.fileName() << "--output" << job.output << "--ctx"
             << "6144";
    if (!question.trimmed().isEmpty())
        job.args << "--ask" << question.trimmed();
    if (threads() > 0)
        job.args << "--threads" << QString::number(threads());
    if (useGpu())
        job.args << "--gpu";
    m_askQueue.enqueue(job);
    startAsk();
    return true;
}

bool Processing::organize(const QString &meetingId)
{
    const MeetingInfo m = m_store.get(meetingId);
    const ModelSpec *model = findModel(m_settings.notesModel());
    if (!m.isValid() || !QFile::exists(m.path("notes.json")) || !model || !model->installed() ||
        !engineAvailable(Kind::Notes))
        return false;
    for (const auto &j : m_queue)
        if (j.kind == Kind::Organize && j.meetingId == meetingId)
            return true;
    Job job;
    job.kind = Kind::Organize;
    job.meetingId = meetingId;
    auto *tmp = new QTemporaryDir(QDir::tempPath() + "/afterline-organize-XXXXXX");
    job.tempDir = tmp->path();
    tmp->setAutoRemove(false);
    delete tmp;
    QStringList names;
    for (const auto &f : m_store.folders())
        names << f.name;
    QFile f(job.tempDir + "/folders.json");
    if (f.open(QIODevice::WriteOnly))
        f.write(QJsonDocument(QJsonArray::fromStringList(names)).toJson());
    f.close();
    job.output = job.tempDir + "/folder.json";
    job.args << "--model" << model->path() << "--classify" << m.path("notes.json") << "--folders" << f.fileName()
             << "--title" << m.title << "--output" << job.output << "--ctx" << "4096";
    if (threads() > 0)
        job.args << "--threads" << QString::number(threads());
    if (useGpu())
        job.args << "--gpu";
    m_queue.enqueue(job);
    Q_EMIT queueChanged();
    startNext();
    return true;
}

int Processing::organizeAll()
{
    int n = 0;
    for (const auto &m : m_store.list())
        if (m.folder.isEmpty() && m.state != "recording" && QFile::exists(m.path("notes.json")) && organize(m.id))
            ++n;
    return n;
}

void Processing::countPending(int *transcripts, int *notes) const
{
    int t = 0, n = 0;
    const ModelSpec *notesModel = findModel(m_settings.notesModel());
    const bool canNotes = notesModel && notesModel->installed() && engineAvailable(Kind::Notes);
    for (const auto &m : m_store.list()) {
        if (m.state == "recording" || isQueuedOrRunning(m.id))
            continue;
        if (!m.hasTranscript()) {
            if (m.hasAudio())
                ++t;
        } else if (canNotes && !m.hasNotes() && !m.transcriptIsEmpty()) {
            ++n;
        }
    }
    if (transcripts)
        *transcripts = t;
    if (notes)
        *notes = n;
}

bool Processing::transcribeAndWriteNotes(const QString &meetingId, QString *error)
{
    if (!transcribe(meetingId, error))
        return false;
    const ModelSpec *notesModel = findModel(m_settings.notesModel());
    if (notesModel && notesModel->installed() && engineAvailable(Kind::Notes))
        m_notesAfter.insert(meetingId);
    return true;
}

int Processing::processAll()
{
    const ModelSpec *notesModel = findModel(m_settings.notesModel());
    const bool canNotes = notesModel && notesModel->installed() && engineAvailable(Kind::Notes);
    // Oldest first, so the library fills in in order.
    QList<MeetingInfo> list = m_store.list();
    std::sort(list.begin(), list.end(),
              [](const MeetingInfo &a, const MeetingInfo &b) { return a.created < b.created; });
    int queued = 0;
    for (const auto &m : list) {
        if (m.state == "recording" || isQueuedOrRunning(m.id))
            continue;
        if (!m.hasTranscript()) {
            if (m.hasAudio() && transcribeAndWriteNotes(m.id))
                ++queued;
        } else if (canNotes && !m.hasNotes() && !m.transcriptIsEmpty() && writeNotes(m.id)) {
            ++queued;
        }
    }
    return queued;
}

int Processing::startWaiting()
{
    const ModelSpec *notesModel = findModel(m_settings.notesModel());
    const bool canNotes = m_settings.autoNotes() && notesModel && notesModel->installed() && engineAvailable(Kind::Notes);
    QList<MeetingInfo> list = m_store.list();
    std::sort(list.begin(), list.end(),
              [](const MeetingInfo &a, const MeetingInfo &b) { return a.created < b.created; });
    int queued = 0;
    for (const auto &m : list) {
        if (m.state == "recording" || isQueuedOrRunning(m.id))
            continue;
        if (!m.hasTranscript()) {
            // Notes follow on their own when the transcript is done.
            if (m_settings.autoTranscribe() && m.hasAudio() && m.transcriptState.isEmpty() && transcribe(m.id))
                ++queued;
        } else if (canNotes && !m.hasNotes() && !m.transcriptIsEmpty() && m.notesState.isEmpty() && writeNotes(m.id)) {
            ++queued;
        }
    }
    return queued;
}

QJsonArray Processing::passagesOf(const QString &requestId) const { return m_lastPassages.value(requestId); }

void Processing::enqueue(const Job &job)
{
    m_queue.enqueue(job);
    setState(job.meetingId, job.kind, "queued");
    Q_EMIT queueChanged();
    startNext();
}

void Processing::startNext()
{
    // Questions may run during a recording (the person asked); background
    // work waits until the recording ends.
    if (m_proc || m_queue.isEmpty())
        return;
    if (m_recording && m_queue.head().kind != Kind::Ask)
        return;
    if (m_askProc)
        return;  // after the answer
    // Filing meetings into folders is a nicety: transcripts and notes go
    // first, so a slow filing job never holds them up.
    int next = 0;
    for (int i = 0; i < m_queue.size(); ++i)
        if (m_queue[i].kind != Kind::Organize) {
            next = i;
            break;
        }
    m_current = m_queue.takeAt(next);
    m_buffer.clear();
    m_error.clear();
    m_stage.clear();
    m_progress = 0;
    m_cancelled = false;
    m_paused = false;

    auto *proc = new QProcess(this);
    m_proc = proc;
    proc->setProcessChannelMode(QProcess::SeparateChannels);
    // Engine diagnostics go to a log the user can attach to a bug report.
    proc->setStandardErrorFile(logsDir() + "/engines.log", QIODevice::Append);
    m_lastActivity.start();
    m_jobTime.start();
    connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc] {
        m_lastActivity.start();
        m_buffer += proc->readAllStandardOutput();
        int nl;
        while ((nl = m_buffer.indexOf('\n')) >= 0) {
            const QByteArray line = m_buffer.left(nl);
            m_buffer.remove(0, nl + 1);
            onLine(line);
        }
    });
    connect(proc, &QProcess::finished, this, &Processing::onExit);
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            m_error = tr("The engine could not be started: %1").arg(proc->errorString());
            onExit(-1, QProcess::CrashExit);
        }
    });
    const QString engine = enginePath(m_current.kind == Kind::Transcript ? "transcriber" : "summarizer");
    {
        QFile log(logsDir() + "/engines.log");
        if (log.size() > 4 * 1024 * 1024)
            log.resize(0);
        if (log.open(QIODevice::Append))
            log.write(QString("\n== %1 %2\n").arg(QDateTime::currentDateTime().toString(Qt::ISODate), engine).toUtf8());
    }
    setState(m_current.meetingId, m_current.kind, "running");
    Q_EMIT started(m_current.meetingId, m_current.kind);
    proc->start(engine, m_current.args + QStringList{"--stdin-control"});
}

void Processing::onLine(const QByteArray &line)
{
    const QJsonObject e = QJsonDocument::fromJson(line).object();
    const QString type = e["type"].toString();
    if (type == "progress") {
        m_progress = e["fraction"].toDouble();
        m_stage = e["stage"].toString();
        Q_EMIT progress(m_current.meetingId, m_current.kind, m_progress, m_stage);
    } else if (type == "error") {
        m_error = e["message"].toString();
    } else if (type == "device") {
        // Empty: the processor. Shown in problem reports.
        m_settings.setLastDevice(e["name"].toString());
    }
}

bool Processing::useGpu() const { return m_settings.useGpu() && !m_gpuCrashed; }

bool Processing::retryOnProcessor(const Job &job, QProcess::ExitStatus status, QQueue<Job> &queue)
{
    if (status != QProcess::CrashExit || !job.args.contains("--gpu"))
        return false;
    // Graphics drivers have bugs too: the same job again on the processor,
    // and no graphics card for the rest of this session.
    m_gpuCrashed = true;
    Job again = job;
    again.args.removeAll("--gpu");
    again.args << "--cpu";
    if (again.kind == Kind::Transcript && !again.args.contains("--resume") &&
        QFileInfo::exists(again.output + ".partial"))
        again.args << "--resume";
    QFile log(logsDir() + "/engines.log");
    if (log.open(QIODevice::Append))
        log.write("== the engine crashed on the graphics card; trying again on the processor\n");
    m_settings.setLastDevice({});
    queue.prepend(again);
    return true;
}

void Processing::onExit(int code, QProcess::ExitStatus status)
{
    QProcess *proc = m_proc;
    if (!proc)
        return;
    m_proc = nullptr;
    proc->deleteLater();
    const Job job = m_current;
    const bool ok = status == QProcess::NormalExit && code == 0 && QFileInfo::exists(job.output);
    {
        // How long it took, next to the engine's own lines (which say what it
        // ran on): problem reports carry this log.
        static const char *kinds[] = {"transcript", "notes", "question", "filing"};
        const MeetingInfo m = m_store.get(job.meetingId);
        QFile log(logsDir() + "/engines.log");
        if (log.open(QIODevice::Append))
            log.write(QString("== %1 %2 in %3 s%4\n")
                          .arg(kinds[int(job.kind) % 4], ok ? "done" : "stopped")
                          .arg(m_jobTime.elapsed() / 1000)
                          .arg(m.duration > 0 ? QString(" (meeting: %1 min)").arg(int(m.duration / 60)) : QString())
                          .toUtf8());
    }
    const QString requeueAfter = std::exchange(m_requeueAfter, QString());
    if (!ok && !requeueAfter.isEmpty() && !m_cancelled) {
        // Stopped to let another meeting go first: back in line after it.
        Job again = job;
        if (again.kind == Kind::Transcript && !again.args.contains("--resume") &&
            QFileInfo::exists(again.output + ".partial"))
            again.args << "--resume";
        int at = 0;
        while (at < m_queue.size() && m_queue[at].meetingId == requeueAfter)
            ++at;
        if (again.kind == Kind::Organize)
            m_queue.append(again);
        else
            m_queue.insert(at, again);
        setState(job.meetingId, job.kind, again.kind == Kind::Organize ? QString() : QStringLiteral("queued"));
        Q_EMIT queueChanged();
        startNext();
        return;
    }
    if (!ok && !m_cancelled && retryOnProcessor(job, status, m_queue)) {
        setState(job.meetingId, job.kind, job.kind == Kind::Organize ? QString() : QStringLiteral("queued"));
        Q_EMIT queueChanged();
        startNext();
        return;
    }
    if (!ok && !m_cancelled && job.kind == Kind::Transcript && job.args.contains("--resume")) {
        // Finishing from saved work (the live transcript, or an interrupted
        // run) failed: the saved work may be the cause. Once, the whole
        // recording from the start, as before there was any.
        Job again = job;
        again.args.removeAll("--resume");
        QFile::remove(again.output + ".partial");
        QFile log(logsDir() + "/engines.log");
        if (log.open(QIODevice::Append))
            log.write("== finishing from saved work failed; transcribing the whole recording again\n");
        m_queue.prepend(again);
        setState(job.meetingId, job.kind, QStringLiteral("queued"));
        Q_EMIT queueChanged();
        startNext();
        return;
    }
    QString error = m_error;
    if (!ok && error.isEmpty()) {
        if (m_cancelled)
            error = tr("Cancelled.");
        else if (status == QProcess::CrashExit)
            error = tr("The %1 engine stopped unexpectedly, possibly because the computer ran out of memory. "
                       "Your recording is safe. Close other applications and try again, or choose a smaller "
                       "model in Settings → AI models.")
                        .arg(job.kind == Kind::Transcript ? tr("transcription") : tr("notes"));
        else
            error = tr("Processing failed (code %1).").arg(code);
    }

    if (job.kind == Kind::Organize) {
        const QJsonObject r = ok ? readJsonFile(job.output) : QJsonObject();
        QDir(job.tempDir).removeRecursively();
        MeetingInfo m = m_store.get(job.meetingId);
        // Only into an existing folder, only when the match is clear, and
        // never over a folder the person chose meanwhile.
        if (ok && m.isValid() && m.folder.isEmpty()) {
            if (r["confident"].toBool() && !r["folder"].toString().isEmpty()) {
                m_store.setFolder(m.id, r["folder"].toString(), true);
                Q_EMIT organized(m.id, r["folder"].toString(), {});
            } else if (!r["newFolder"].toString().isEmpty()) {
                m.folderSuggestion = r["newFolder"].toString();
                m_store.save(m);
                Q_EMIT organized(m.id, {}, m.folderSuggestion);
            }
        }
        Q_EMIT queueChanged();
        startNext();
        return;
    }
    if (job.kind == Kind::Ask) {
        QJsonObject answer;
        if (ok)
            answer = readJsonFile(job.output);
        QDir(job.tempDir).removeRecursively();
        Q_EMIT answerReady(job.meetingId, answer, ok ? QString() : error);
    } else {
        setState(job.meetingId, job.kind, ok ? "done" : (m_cancelled ? "cancelled" : "failed"), ok ? QString() : error);
        if (ok) {
            MeetingInfo m = m_store.get(job.meetingId);
            if (job.kind == Kind::Transcript) {
                const QJsonObject t = readJsonFile(job.output);
                if (m.language.isEmpty())
                    m.language = t["language"].toString();
                m_store.save(m);
                QFile::remove(m.path("live-transcript.json"));
            } else {
                const MeetingNotes n = loadNotes(job.output);
                if (m.titleIsAuto && !cleanTitle(n.title()).isEmpty()) {
                    m.title = cleanTitle(n.title());
                    m_store.save(m);
                }
                // File the meeting into a folder (or suggest one).
                if (m.folder.isEmpty() && m_settings.autoOrganize())
                    QTimer::singleShot(0, this, [this, id = job.meetingId] { organize(id); });
            }
            m_store.reindex(job.meetingId);
        }
        Q_EMIT finished(job.meetingId, job.kind, ok, ok ? QString() : error);
        const bool notesWanted = m_notesAfter.remove(job.meetingId);
        if (ok && job.kind == Kind::Transcript && (m_settings.autoNotes() || notesWanted)) {
            const ModelSpec *notes = findModel(m_settings.notesModel());
            if (notes && notes->installed())
                writeNotes(job.meetingId);
        }
    }
    Q_EMIT queueChanged();
    startNext();
}

void Processing::cancel(const QString &meetingId)
{
    m_notesAfter.remove(meetingId);
    for (int i = m_queue.size() - 1; i >= 0; --i)
        if (m_queue[i].meetingId == meetingId) {
            setState(meetingId, m_queue[i].kind, "");
            m_queue.removeAt(i);
        }
    if (m_proc && m_current.meetingId == meetingId) {
        m_cancelled = true;
        requestEngineStop(m_proc);
        QPointer<QProcess> p = m_proc;
        QTimer::singleShot(5000, this, [p] {
            if (p)
                p->kill();
        });
    }
    Q_EMIT queueChanged();
}

void Processing::prioritize(const QString &meetingId)
{
    QList<Job> mine;
    for (int i = m_queue.size() - 1; i >= 0; --i)
        if (m_queue[i].meetingId == meetingId)
            mine.prepend(m_queue.takeAt(i));
    for (int i = mine.size() - 1; i >= 0; --i)
        m_queue.prepend(mine[i]);
    if (m_proc && m_current.meetingId != meetingId && m_current.kind != Kind::Ask && !mine.isEmpty()) {
        m_requeueAfter = meetingId;
        requestEngineStop(m_proc);
        QPointer<QProcess> p = m_proc;
        QTimer::singleShot(5000, this, [p] {
            if (p)
                p->kill();
        });
    }
    Q_EMIT queueChanged();
    startNext();
}

void Processing::cancelAsk(const QString &requestId)
{
    for (int i = m_askQueue.size() - 1; i >= 0; --i)
        if (m_askQueue[i].meetingId == requestId) {
            QDir(m_askQueue[i].tempDir).removeRecursively();
            m_askQueue.removeAt(i);
            Q_EMIT answerReady(requestId, {}, tr("Stopped."));
        }
    if (m_askProc && m_askJob.meetingId == requestId) {
        m_askCancelled = true;
        requestEngineStop(m_askProc);
        QPointer<QProcess> p = m_askProc;
        QTimer::singleShot(3000, this, [p] {
            if (p)
                p->kill();
        });
    }
}

void Processing::startAsk()
{
    if (m_askProc || m_askQueue.isEmpty())
        return;
    m_askJob = m_askQueue.dequeue();
    m_askBuffer.clear();
    m_askError.clear();
    m_askCancelled = false;
    // Give the question the whole computer: pause the background job (it
    // continues where it stopped once the answer is in).
    if (m_proc && !m_paused && !m_pausedForAsk) {
        suspendProcess(m_proc);
        m_pausedForAsk = true;
        Q_EMIT progress(m_current.meetingId, m_current.kind, m_progress, tr("Paused while answering your question"));
    }
    auto *proc = new QProcess(this);
    m_askProc = proc;
    proc->setStandardErrorFile(logsDir() + "/engines.log", QIODevice::Append);
    connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc] {
        m_askBuffer += proc->readAllStandardOutput();
        int nl;
        while ((nl = m_askBuffer.indexOf('\n')) >= 0) {
            const QJsonObject e = QJsonDocument::fromJson(m_askBuffer.left(nl)).object();
            m_askBuffer.remove(0, nl + 1);
            if (e["type"].toString() == "error")
                m_askError = e["message"].toString();
            else if (e["type"].toString() == "urgent")  // Catch me up: whether the user was asked something
                Q_EMIT catchUpUrgent(m_askJob.meetingId, e);
        }
    });
    connect(proc, &QProcess::finished, this, &Processing::onAskExit);
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            m_askError = tr("The engine could not be started: %1").arg(proc->errorString());
            onAskExit(-1, QProcess::CrashExit);
        }
    });
    m_askTime.start();
    proc->start(enginePath("summarizer"), m_askJob.args + QStringList{"--stdin-control"});
}

void Processing::onAskExit(int code, QProcess::ExitStatus status)
{
    QProcess *proc = m_askProc;
    if (!proc)
        return;
    m_askProc = nullptr;
    proc->deleteLater();
    const Job job = m_askJob;
    const bool ok = !m_askCancelled && status == QProcess::NormalExit && code == 0 && QFileInfo::exists(job.output);
    {
        QFile log(logsDir() + "/engines.log");
        if (log.open(QIODevice::Append))
            log.write(QString("== %1 %2 in %3 s\n")
                          .arg(job.args.contains("--catchup") ? "catch-up" : "question", ok ? "done" : "stopped")
                          .arg(m_askTime.elapsed() / 1000)
                          .toUtf8());
    }
    if (!ok && !m_askCancelled && retryOnProcessor(job, status, m_askQueue)) {
        startAsk();
        return;
    }
    QString error = m_askError;
    if (m_askCancelled)
        error = tr("Stopped.");
    else if (!ok && error.isEmpty())
        error = status == QProcess::CrashExit ? tr("The notes engine stopped unexpectedly while answering.")
                                              : tr("The question could not be answered (code %1).").arg(code);
    const QJsonObject answer = ok ? readJsonFile(job.output) : QJsonObject();
    QDir(job.tempDir).removeRecursively();
    Q_EMIT answerReady(job.meetingId, answer, ok ? QString() : error);
    if (!m_askQueue.isEmpty()) {
        startAsk();
        return;
    }
    // Background work continues where it was (unless a recording holds it).
    if (m_pausedForAsk) {
        m_pausedForAsk = false;
        if (m_proc && !m_recording) {
            resumeProcess(m_proc);
            m_lastActivity.start();
            Q_EMIT progress(m_current.meetingId, m_current.kind, m_progress, m_stage);
        }
    }
    startNext();
}

void Processing::setRecordingActive(bool active)
{
    m_recording = active;
    if (m_proc && m_current.kind != Kind::Ask) {
        // Freeze background work for the duration of the call.
        if (active) {
            suspendProcess(m_proc);
        } else if (!m_askProc) {
            resumeProcess(m_proc);
            m_lastActivity.start();  // paused time does not count as stuck
        } else {
            m_pausedForAsk = true;  // resumes when the answer is in
        }
        m_paused = active;
        Q_EMIT progress(m_current.meetingId, m_current.kind, m_progress,
                        active ? tr("Paused while recording") : m_stage);
    }
    if (!active)
        startNext();
}

void Processing::resumeInterrupted()
{
    for (const auto &m : m_store.list()) {
        if (m.state == "recording")
            continue;
        if (m.transcriptState == "running" || m.transcriptState == "queued")
            transcribe(m.id);
        else if (m.notesState == "running" || m.notesState == "queued")
            writeNotes(m.id);
    }
}

}  // namespace afterline
