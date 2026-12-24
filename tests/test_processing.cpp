// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Processing: when an engine crashes on the graphics card, the same job runs
// again on the processor, and the card is not used again that session. When
// finishing a transcript from saved work fails, the whole recording is
// transcribed again.
// Uses a fake engine (a shell script), so it runs on Linux and macOS.
#include "app/MeetingStore.h"
#include "app/ModelCatalog.h"
#include "app/Processing.h"
#include "app/Settings.h"
#include "audio/Recorder.h"
#include "core/Transcript.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace afterline;

class ProcessingTest : public QObject {
    Q_OBJECT
    QTemporaryDir tmp;

    QStringList calls() const
    {
        QFile f(tmp.filePath("calls.txt"));
        if (!f.open(QIODevice::ReadOnly))
            return {};
        return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
    }

private Q_SLOTS:
    void initTestCase()
    {
#ifndef Q_OS_UNIX
        QSKIP("The fake engine is a shell script.");
#endif
        qputenv("AFTERLINE_DATA_DIR", tmp.filePath("data").toUtf8());
        qputenv("AFTERLINE_ENGINE_DIR", tmp.filePath("engines").toUtf8());
        qputenv("XDG_CONFIG_HOME", tmp.filePath("config").toUtf8());
        QStandardPaths::setTestModeEnabled(true);
        // A notes model of the right size (contents are never read).
        Settings settings;
        const ModelSpec *model = findModel(recommendedModel(ModelKind::Notes));
        QVERIFY(model);
        settings.setNotesModel(model->id);
        settings.setUseGpu(true);
        QDir().mkpath(QFileInfo(model->path()).absolutePath());
        QFile m(model->path());
        QVERIFY(m.open(QIODevice::WriteOnly) && m.resize(model->bytes));
        // The engine crashes whenever it is asked to use the graphics card.
        QDir().mkpath(tmp.filePath("engines/summarizer"));
        QFile e(tmp.filePath("engines/summarizer/afterline-summarizer"));
        QVERIFY(e.open(QIODevice::WriteOnly));
        e.write("#!/bin/sh\n"
                "echo \"$*\" >> \"" + tmp.filePath("calls.txt").toUtf8() + "\"\n"
                "case \" $* \" in *\" --gpu \"*) kill -SEGV $$ ;; esac\n"
                "out=; while [ $# -gt 0 ]; do [ \"$1\" = --output ] && out=$2; shift; done\n"
                "echo '{\"type\":\"urgent\",\"directed\":\"nobody\"}'\n"
                "echo '{\"now\":\"on the processor\",\"asked_you\":\"\",\"your_move\":\"\",\"points\":[]}' > \"$out\"\n"
                "echo '{\"type\":\"done\"}'\n");
        e.close();
        e.setPermissions(e.permissions() | QFile::ExeOwner);
    }

    void crashOnTheCardRetriesOnTheProcessor()
    {
        MeetingStore store;
        QVERIFY(store.open(tmp.filePath("data/meetings"), tmp.filePath("data/library.sqlite"), nullptr));
        Settings settings;
        Processing processing(store, settings);
        QSignalSpy answers(&processing, &Processing::answerReady);
        QSignalSpy urgent(&processing, &Processing::catchUpUrgent);
        const QJsonArray lines{QJsonObject{{"start", 1.0}, {"source", "computer"}, {"text", "Hello"}}};

        QString error;
        QVERIFY2(processing.catchUp("first", lines, {}, &error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(answers.size(), 1, 15000);
        QCOMPARE(answers[0][0].toString(), QString("first"));
        QCOMPARE(answers[0][2].toString(), QString());  // no error shown
        QCOMPARE(answers[0][1].toJsonObject()["now"].toString(), QString("on the processor"));
        // Whether you were asked something arrives first, for the same request.
        QCOMPARE(urgent.size(), 1);  // the crashed try never got that far
        QCOMPARE(urgent[0][0].toString(), QString("first"));
        QCOMPARE(urgent[0][1].toJsonObject()["directed"].toString(), QString("nobody"));
        QStringList c = calls();
        QCOMPARE(c.size(), 2);
        QVERIFY(c[0].contains("--gpu"));
        QVERIFY(!c[1].contains("--gpu") && c[1].contains("--cpu"));

        // The card is not tried again this session.
        QVERIFY(processing.catchUp("second", lines, {}, &error));
        QTRY_COMPARE_WITH_TIMEOUT(answers.size(), 2, 15000);
        QCOMPARE(answers[1][2].toString(), QString());
        c = calls();
        QCOMPARE(c.size(), 3);
        QVERIFY(!c[2].contains("--gpu"));
    }

    void backgroundJobsRetryToo()
    {
        MeetingStore store;
        QVERIFY(store.open(tmp.filePath("data/meetings2"), tmp.filePath("data/library2.sqlite"), nullptr));
        Settings settings;
        settings.setAutoOrganize(false);
        MeetingInfo m = store.create("Firefox", {});
        m.state = "saved";
        QVERIFY(store.save(m));
        Transcript t;
        t.segments.push_back({0, 1, 3, "computer", "We decided to ship on Friday.", 1, false});
        QVERIFY(t.save(m.path("transcript.json")));
        QFile::remove(tmp.filePath("calls.txt"));

        Processing processing(store, settings);  // a new session: the card is tried again
        QSignalSpy finished(&processing, &Processing::finished);
        QString error;
        QVERIFY2(processing.writeNotes(m.id, &error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 15000);
        QVERIFY2(finished[0][2].toBool(), qPrintable(finished[0][3].toString()));
        const QStringList c = calls();
        QCOMPARE(c.size(), 2);
        QVERIFY(c[0].contains("--gpu"));
        QVERIFY(!c[1].contains("--gpu"));
    }

    // A meeting transcribed while the notes model was still downloading gets
    // its notes once the model is ready; one whose notes failed does not.
    void waitingMeetingsStartWhenTheModelArrives()
    {
        MeetingStore store;
        QVERIFY(store.open(tmp.filePath("data/meetings5"), tmp.filePath("data/library5.sqlite"), nullptr));
        Settings settings;
        settings.setAutoOrganize(false);
        Transcript t;
        t.segments.push_back({0, 1, 3, "computer", "We decided to ship on Friday.", 1, false});
        auto meeting = [&](const QString &notesState) {
            MeetingInfo m = store.create("Firefox", {});
            m.state = "saved";
            m.notesState = notesState;
            [&] { QVERIFY(store.save(m)); QVERIFY(t.save(m.path("transcript.json"))); }();
            return m.id;
        };
        const QString waiting = meeting({});
        meeting("failed");

        Processing processing(store, settings);
        settings.setAutoNotes(false);
        QCOMPARE(processing.startWaiting(), 0);
        settings.setAutoNotes(true);
        QSignalSpy finished(&processing, &Processing::finished);
        QCOMPARE(processing.startWaiting(), 1);
        QVERIFY(processing.isQueuedOrRunning(waiting));
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 15000);
        QCOMPARE(finished[0][0].toString(), waiting);
    }

    // After a recording, the transcription finishes from the live
    // transcript's saved work. If that fails, the saved work is set aside and
    // the whole recording is transcribed from the start, once.
    void failedFinishStartsOverFromTheRecording()
    {
        MeetingStore store;
        QVERIFY(store.open(tmp.filePath("data/meetings3"), tmp.filePath("data/library3.sqlite"), nullptr));
        Settings settings;
        settings.setAutoNotes(false);
        settings.setUseGpu(false);
        const ModelSpec *speech = findModel(recommendedModel(ModelKind::Speech));
        QVERIFY(speech);
        settings.setSpeechModel(speech->id);
        QDir().mkpath(QFileInfo(speech->path()).absolutePath());
        QFile model(speech->path());
        QVERIFY(model.open(QIODevice::WriteOnly) && model.resize(speech->bytes));
        model.close();
        // A transcriber that fails whenever it is asked to resume.
        QDir().mkpath(tmp.filePath("engines/transcriber"));
        QFile e(tmp.filePath("engines/transcriber/afterline-transcriber"));
        QVERIFY(e.open(QIODevice::WriteOnly));
        e.write("#!/bin/sh\n"
                "echo \"$*\" >> \"" + tmp.filePath("transcriber-calls.txt").toUtf8() + "\"\n"
                "case \" $* \" in *\" --resume \"*) echo '{\"type\":\"error\",\"message\":\"bad saved work\"}'; "
                "exit 1 ;; esac\n"
                "out=; while [ $# -gt 0 ]; do [ \"$1\" = --output ] && out=$2; shift; done\n"
                "echo '{\"version\":1,\"segments\":[{\"id\":0,\"start\":0,\"end\":2,\"source\":\"computer\","
                "\"text\":\"Hello\"}]}' > \"$out\"\n"
                "echo '{\"type\":\"done\"}'\n");
        e.close();
        e.setPermissions(e.permissions() | QFile::ExeOwner);

        MeetingInfo m = store.create("Firefox", {});
        m.state = "saved";
        QVERIFY(store.save(m));
        QFile audio(m.path(audio::Recorder::kComputerFile));
        QVERIFY(audio.open(QIODevice::WriteOnly) && audio.write(QByteArray(200, 'x')) == 200);
        audio.close();
        QFile saved(m.path("transcript.json.partial"));
        QVERIFY(saved.open(QIODevice::WriteOnly) && saved.write("{\"live\":true}") > 0);
        saved.close();

        Processing processing(store, settings);
        QSignalSpy finished(&processing, &Processing::finished);
        QString error;
        QVERIFY2(processing.transcribe(m.id, &error), qPrintable(error));
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 15000);
        QVERIFY2(finished[0][2].toBool(), qPrintable(finished[0][3].toString()));
        QFile f(tmp.filePath("transcriber-calls.txt"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QStringList c = QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(c.size(), 2);
        QVERIFY(c[0].contains("--resume"));
        QVERIFY(!c[1].contains("--resume"));
        QVERIFY(!QFile::exists(m.path("transcript.json.partial")));
        QCOMPARE(store.get(m.id).transcriptState, QString("done"));
    }
};

QTEST_GUILESS_MAIN(ProcessingTest)
#include "test_processing.moc"
