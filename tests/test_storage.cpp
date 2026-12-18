// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Meeting library: create/save/list, search (including Romanian without
// diacritics), deletion, rebuilding a lost index, and crash recovery.
#include "app/MeetingStore.h"
#include "app/Recap.h"
#include "app/MeetingSplit.h"
#include "app/AudioImport.h"
#include "app/Tasks.h"
#include "core/Notes.h"
#include "audio/Recorder.h"
#include "core/Json.h"
#include "core/OggOpus.h"
#include "core/Transcript.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QLockFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace afterline;

class StorageTest : public QObject {
    Q_OBJECT
    QTemporaryDir tmp;
    QString root() { return tmp.filePath("meetings"); }
    QString db() { return tmp.filePath("library.sqlite"); }

    void addTranscript(const MeetingInfo &m, const QVector<QPair<double, QString>> &lines)
    {
        Transcript t;
        int id = 0;
        for (const auto &l : lines)
            t.segments.push_back({id++, l.first, l.first + 2, "computer", l.second, 1, false});
        QVERIFY(t.save(m.path("transcript.json")));
    }

private Q_SLOTS:
    void createsSavesAndLists()
    {
        MeetingStore store;
        QString err;
        QVERIFY2(store.open(root(), db(), &err), qPrintable(err));
        MeetingInfo m = store.create("Firefox", "USB microphone");
        QVERIFY(m.isValid());
        QCOMPARE(m.state, QString("recording"));
        m.state = "saved";
        m.title = "Website redesign";
        m.titleIsAuto = false;
        m.tags = {"design", "web"};
        QVERIFY(store.save(m));
        const MeetingInfo back = store.get(m.id);
        QCOMPARE(back.title, QString("Website redesign"));
        QCOMPARE(back.tags, (QStringList{"design", "web"}));
        QCOMPARE(back.sourceLabel, QString("Firefox"));
        QCOMPARE(store.list().size(), 1);
        QVERIFY(!store.get("../etc").isValid());  // ids cannot escape the library
    }

    void searchesTranscriptsAndIgnoresDiacritics()
    {
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        MeetingInfo ro = store.create("Zoom", "");
        ro.title = "Ședința de lansare";
        ro.state = "saved";
        addTranscript(ro, {{1, "Bună dimineața. Începem ședința despre lansarea aplicației."},
                           {9, "Andrei se ocupă de site-ul web."}});
        QVERIFY(store.save(ro));
        MeetingInfo en = store.create("Firefox", "");
        en.state = "saved";
        addTranscript(en, {{2, "We keep the existing navigation."}, {20, "Maria prepares the documentation."}});
        QVERIFY(store.save(en));

        auto hits = store.search("sedinta");
        bool found = false;
        for (const auto &h : hits)
            found |= h.meetingId == ro.id && h.segmentId == 0 && h.snippet.contains("<b>");
        QVERIFY2(found, "searching without diacritics must find Romanian text");
        hits = store.search("navig");  // prefix
        QVERIFY(!hits.isEmpty());
        QCOMPARE(hits.first().meetingId, en.id);
        QCOMPARE(hits.first().start, 2.0);
        // Restricting to other meetings excludes it.
        QVERIFY(store.search("navigation", 50, {ro.id}).isEmpty());
        // Hostile input is just text.
        store.search("\"unbalanced * NEAR( OR");

        // Ask AfterLine retrieval: stop words are ignored, word forms match by prefix.
        const auto passages = store.passagesFor("What did Maria prepare?", 5);
        QCOMPARE(passages.size(), 1);
        QCOMPARE(passages.first().meetingId, en.id);
        QVERIFY(passages.first().text.contains("Others: Maria prepares the documentation."));
        QVERIFY(store.passagesFor("what was it about", 5).isEmpty());  // nothing specific to look for
    }

    void rebuildsALostIndex()
    {
        QFile::remove(db());
        QFile::remove(db() + "-wal");
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        QCOMPARE(store.list().size(), 3);
        QVERIFY(!store.search("navigation").isEmpty());
    }

    void survivesACorruptIndex()
    {
        {
            QFile f(db());
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("garbage that is not sqlite");
        }
        QFile::remove(db() + "-wal");
        QFile::remove(db() + "-shm");
        MeetingStore store;
        QString err;
        QVERIFY2(store.open(root(), db(), &err), qPrintable(err));
        QCOMPARE(store.list().size(), 3);
    }

    void recoversRecordingsInterruptedByACrash()
    {
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        MeetingInfo m = store.create("Entire computer", "");
        {
            // 12 s written and flushed, then the process "dies".
            OggOpusWriter w;
            QVERIFY(w.open(m.path(audio::Recorder::kComputerFile).toStdString(), nullptr));
            std::vector<float> s(48000 * 12, 0.1f);
            QVERIFY(w.write(s.data(), s.size()));
            QVERIFY(w.flush(true));
            QFile f(m.path(audio::Recorder::kComputerFile));
            const QString copy = m.path("crashed.opus");
            QVERIFY(QFile::copy(m.path(audio::Recorder::kComputerFile), copy));
            w.close();
            QFile::remove(m.path(audio::Recorder::kComputerFile));
            QFile::rename(copy, m.path(audio::Recorder::kComputerFile));
        }
        // A meeting whose recorder is still alive must be left alone.
        MeetingInfo live = store.create("Entire computer", "");
        QLockFile lock(MeetingStore::lockFile(live));
        QVERIFY(lock.tryLock());

        const QStringList recovered = store.recoverInterrupted();
        QCOMPARE(recovered, QStringList{m.id});
        const MeetingInfo r = store.get(m.id);
        QCOMPARE(r.state, QString("interrupted"));
        QVERIFY(r.duration > 11 && r.duration <= 12.01);
        QCOMPARE(r.events.size(), 1);
        QCOMPARE(store.get(live.id).state, QString("recording"));
    }

    void foldersKeepIconColourAndFollowRenames()
    {
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        MeetingInfo a = store.create("Zoom", {});
        MeetingInfo b = store.create("Zoom", {});
        QVERIFY(store.saveFolder(FolderInfo{"Work", "briefcase", "#3F72AF"}));
        store.setFolder(a.id, "Work", true);
        QCOMPARE(store.get(a.id).folder, QString("Work"));
        QVERIFY(store.get(a.id).folderAuto);
        // A folder named only by a meeting is listed (and remembered) too.
        store.setFolder(b.id, "Clients");
        QCOMPARE(store.folders().size(), 2);
        QCOMPARE(store.folder("work").icon, QString("briefcase"));

        // Renaming moves the meetings along; deleting keeps them, unfiled.
        QVERIFY(store.saveFolder(FolderInfo{"Job", "star", "#B4553A"}, "Work"));
        QCOMPARE(store.get(a.id).folder, QString("Job"));
        QCOMPARE(store.folder("Job").icon, QString("star"));
        store.removeFolder("Job");
        QVERIFY(store.get(a.id).isValid());
        QVERIFY(store.get(a.id).folder.isEmpty());
        QVERIFY(!store.get(a.id).folderAuto);
        QCOMPARE(store.folders().size(), 1);
    }

    void collectsTasksAndRemembersTickedOnes()
    {
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        MeetingInfo m = store.create("Zoom", "Mic");
        m.title = "Launch";
        store.save(m);
        QJsonArray items{QJsonObject{{"task", "Send the slides"}, {"owner", "You"}, {"due", "Friday"}, {"start", 12.5}},
                         QJsonObject{{"task", "Book the room"}, {"owner", "Maria"}, {"due", ""}, {"start", 30.0}}};
        QVERIFY(writeJsonFile(m.path("notes.json"), QJsonObject{{"action_items", items}}));

        auto mine = collectTasks(store, true);
        QCOMPARE(mine.size(), 1);
        QCOMPARE(mine[0].task, QString("Send the slides"));
        QCOMPARE(mine[0].due, QString("Friday"));
        QCOMPARE(mine[0].meetingTitle, QString("Launch"));
        QVERIFY(!mine[0].done);
        QCOMPARE(collectTasks(store, false).size(), 2);

        QVERIFY(setTaskDone(store, m.id, "Send the slides", true));
        QVERIFY(collectTasks(store, true)[0].done);
        QVERIFY(setTaskDone(store, m.id, "Send the slides", false));
        QVERIFY(!collectTasks(store, true)[0].done);

        // Deleting removes it from the notes, the edited notes and the ticks.
        QVERIFY(setTaskDone(store, m.id, "Book the room", true));
        QFile md(m.path("notes.md"));
        QVERIFY(md.open(QIODevice::WriteOnly));
        md.write("## Action items\n\n- [ ] Send the slides (You)\n- [x] Book the room (Maria)\n");
        md.close();
        QVERIFY(deleteTask(store, m.id, "Book the room"));
        const auto left = collectTasks(store, false);
        QCOMPARE(left.size(), 1);
        QCOMPARE(left[0].task, QString("Send the slides"));
        QVERIFY(md.open(QIODevice::ReadOnly));
        const QString edited = QString::fromUtf8(md.readAll());
        QVERIFY(!edited.contains("Book the room"));
        QVERIFY(edited.contains("Send the slides"));
        QVERIFY(!loadDoneTasks(m.path("tasks.json")).contains("Book the room"));
        QVERIFY(!deleteTask(store, m.id, "Book the room"));
    }

    void countsFillerWords()
    {
        auto count = [](const QString &text, const QStringList &own = {}) {
            int n = 0;
            for (const auto &f : countFillers(text, own))
                n += f.second;
            return n;
        };
        // Meaningful uses are not fillers.
        QCOMPARE(count("I like this proposal."), 0);
        QCOMPARE(count("I like this design and it looks like rain."), 0);
        QCOMPARE(count("Do you know the deadline?"), 0);
        QCOMPARE(count("As you know, the launch moved."), 0);
        QCOMPARE(count("I actually disagree with that."), 0);
        QCOMPARE(count("Honestly, it's a mess."), 0);
        QCOMPARE(count("I guess it's fine."), 0);
        QCOMPARE(count("It's kind of expensive."), 0);
        QCOMPARE(count("It's kind of like a car."), 0);
        QCOMPARE(count("Well, the project went well."), 0);
        QCOMPARE(count("That's the plan, right?"), 0);
        // Answers that sound like fillers mean yes or no.
        QCOMPARE(count("Uh-huh."), 0);
        QCOMPARE(count("Uh huh, that works."), 0);
        QCOMPARE(count("Mm-hmm. Mhm. Mmhmm."), 0);
        QCOMPARE(count("Um-hmm, sounds good."), 0);
        QCOMPARE(count("Uh-uh, not this week."), 0);
        QCOMPARE(count("It was hard, you know what I mean?"), 0);
        QCOMPARE(count("Uh-huh. Uh, I think so."), 1);
        QCOMPARE(count("Nuh-uh."), 0);
        // However the recogniser spells "uh-huh", it is a yes.
        QCOMPARE(count("Uhhuh."), 0);
        QCOMPARE(count("Uh, huh. Yeah."), 0);
        QCOMPARE(count("Uh... huh, okay."), 0);
        QCOMPARE(count("Uh-hum, that's right."), 0);
        QCOMPARE(count("Uh-hmm."), 0);
        QCOMPARE(count("Uh-hu."), 0);
        QCOMPARE(count("Yeah, uh-huh, uh-huh."), 0);
        // A sentence that is only "Uh." delays nothing.
        QCOMPARE(count("Uh."), 0);
        QCOMPARE(count("Um. Mm."), 0);
        QCOMPARE(count("I think, uh, Tuesday."), 1);
        QCOMPARE(count("Uh, uh, I think so."), 2);
        // "Like" as an estimate or a quote means something.
        QCOMPARE(count("It took, like, five minutes."), 0);
        QCOMPARE(count("There were, like, 20 people."), 0);
        QCOMPARE(count("She was like, no way."), 0);
        // "Ah" is a reaction at the start, padding in the middle.
        QCOMPARE(count("Ah, I see."), 0);
        QCOMPARE(count("We sent the, ah, report."), 1);
        QCOMPARE(count("Er, maybe Tuesday."), 1);
        // Padding is.
        QCOMPARE(count("It was, like, really difficult."), 1);
        QCOMPARE(count("It was, you know, complicated."), 1);
        QCOMPARE(count("Um, I think we should proceed."), 1);
        QCOMPARE(count("Like, I don't know."), 1);
        QCOMPARE(count("So basically, um, it's done."), 2);
        QCOMPARE(count("It was, like, huge. Basically we, um, you know, shipped it."), 3);
        const auto f = countFillers("Literally, literally the best. I mean, actually, fine.");
        QCOMPARE(f.first().first, QString("literally"));
        QCOMPARE(f.first().second, 2);
        // Your own words count every time.
        QCOMPARE(count("Bro that was bro amazing.", {"bro"}), 2);
        QCOMPARE(count("At the end of the day, it works.", {"at the end of the day"}), 1);
    }

    void countsFillerWordsForYouAndOthers()
    {
        Transcript t;
        auto seg = [](int id, const char *src, const char *text) {
            TranscriptSegment s;
            s.id = id;
            s.start = id * 30;
            s.end = id * 30 + 30;
            s.source = src;
            s.text = text;
            return s;
        };
        t.segments = {seg(0, "microphone", "It was, like, honestly, a lot. Basically, um, we shipped."),
                      seg(1, "computer", "Great. I like it. It was, you know, quick."),
                      seg(2, "microphone", "I actually think so.")};
        const auto [you, others] = meetingFillers(t);
        QCOMPARE(you.total, 4);  // like, honestly, basically, um
        QCOMPARE(others.total, 1);  // you know
        QCOMPARE(you.minutes, 1.0);
        QCOMPARE(others.words.first().first, QString("you know"));

        // "..., right?" now and then is a real question; at the end of
        // sentence after sentence, it is a habit.
        QVERIFY(habitualTags("We ship Friday, right? The rest is done. Then the launch.").isEmpty());
        const auto habit = habitualTags("We ship Friday, right? The docs are done, right? Marketing is ready, right? "
                                        "And the price is set, right? Great.");
        QCOMPARE(habit.size(), 1);
        QCOMPARE(habit.first().first, QString("right?"));
        QCOMPARE(habit.first().second, 4);
        // A long event: one speaker's habit in a short stretch counts, the
        // odd real question elsewhere does not.
        QString talk;
        for (int i = 0; i < 300; ++i)
            talk += QString("Point number %1 is covered here. ").arg(i);
        QString longEvent = "Is the deadline Friday, right? " + talk;
        for (int i = 0; i < 8; ++i)
            longEvent += QString("We built project %1, right? It went well. ").arg(i);
        longEvent += talk + "The venue is booked, right? " + talk;
        const auto stretch = habitualTags(longEvent);
        QCOMPARE(stretch.size(), 1);
        QCOMPARE(stretch.first().second, 8);
        Transcript h;
        TranscriptSegment hs;
        hs.source = "computer";
        hs.end = 60;
        hs.text = "We ship Friday, right? The docs are done, right? Marketing is ready, right?";
        h.segments = {hs};
        QCOMPARE(meetingFillers(h).second.total, 3);

        // "Uh-" | "huh." split over two of your segments is one yes, even
        // with the other side talking in between.
        Transcript split;
        split.segments = {seg(0, "microphone", "Sounds good. Uh-"), seg(1, "computer", "So we go Friday."),
                          seg(2, "microphone", "huh. Um, and the budget?")};
        QCOMPARE(meetingFillers(split).first.total, 1);  // the "um" only
    }

    void splitsAMeetingInTwo()
    {
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        MeetingInfo m = store.create("Zoom", "Mic");
        m.title = "Monday calls";
        m.titleIsAuto = false;
        m.created = QDateTime(QDate(2026, 12, 7), QTime(9, 0));
        m.duration = 12 * 60;
        m.state = "saved";
        m.folder = "Team";
        store.save(m);
        // 12 minutes: talking, a 4-minute silence from 5:00, talking again.
        for (const char *file : {audio::Recorder::kComputerFile, audio::Recorder::kMicrophoneFile}) {
            OggOpusWriter w;
            QVERIFY(w.open(m.path(file).toStdString(), nullptr));
            std::vector<float> sec(48000);
            for (int s = 0; s < 12 * 60; ++s) {
                const bool quiet = s >= 300 && s < 540;
                for (size_t i = 0; i < sec.size(); ++i)
                    sec[i] = quiet ? 0.f : 0.3f * float(std::sin(i * 0.05));
                w.write(sec.data(), sec.size());
            }
            QVERIFY(w.close());
        }
        QByteArray peaks;
        for (int s = 0; s < 12 * 60; ++s)
            peaks.append(QByteArray(20, (s >= 300 && s < 540) ? char(3) : char(180)));
        for (const char *f : {audio::Recorder::kComputerPeaks, audio::Recorder::kMicrophonePeaks}) {
            QFile pf(m.path(f));
            QVERIFY(pf.open(QIODevice::WriteOnly));
            pf.write(peaks);
        }
        QJsonArray segs{QJsonObject{{"id", 0}, {"start", 10.0}, {"end", 20.0}, {"source", "computer"}, {"text", "First meeting."}},
                        QJsonObject{{"id", 1}, {"start", 600.0}, {"end", 610.0}, {"source", "microphone"}, {"text", "Second meeting."}}};
        QVERIFY(writeJsonFile(m.path("transcript.json"), QJsonObject{{"version", 1}, {"segments", segs}}));
        QVERIFY(writeJsonFile(m.path("notes.json"), QJsonObject{{"summary", "Both meetings"}}));
        m.transcriptState = "done";
        m.notesState = "done";
        store.addEvent(m, 1, "started", "Recording started");
        store.addEvent(m, 700, "source-lost", "Something late");
        store.save(m);

        // The quiet stretch is found: its middle, 7:00.
        const double at = suggestSplitPoint(store.get(m.id));
        QVERIFY2(std::abs(at - 420) < 2, qPrintable(QString::number(at)));

        const QString second = prepareSplit(store, m.id, at);
        QVERIFY(!second.isEmpty());
        QString err;
        QVERIFY2(splitAudio(m.dir, store.get(second).dir, at, {}, &err), qPrintable(err));
        QVERIFY2(finishSplit(store, m.id, second, at, &err), qPrintable(err));

        const MeetingInfo a = store.get(m.id), b = store.get(second);
        QCOMPARE(a.duration, at);
        QCOMPARE(b.duration, 12 * 60 - at);
        QCOMPARE(b.title, QString("Monday calls (part 2)"));
        QCOMPARE(b.folder, QString("Team"));
        QCOMPARE(b.created, m.created.addSecs(420));
        // Audio: each part as long as it should be.
        for (const char *file : {audio::Recorder::kComputerFile, audio::Recorder::kMicrophoneFile}) {
            OggOpusReader ra, rb;
            QVERIFY(ra.open(a.path(file).toStdString(), 48000, nullptr));
            QVERIFY(rb.open(b.path(file).toStdString(), 48000, nullptr));
            QVERIFY(std::abs(double(ra.length()) / 48000 - 420) < 0.1);
            QVERIFY(std::abs(double(rb.length()) / 48000 - 300) < 0.1);
        }
        // Sizes only: no file is left open (Windows cannot delete open files).
        QCOMPARE(QFileInfo(a.path(audio::Recorder::kComputerPeaks)).size(), qint64(420 * 20));
        // Transcript: one line each, part two's times from zero.
        Transcript ta, tb;
        QVERIFY(ta.load(a.path("transcript.json")));
        QVERIFY(tb.load(b.path("transcript.json")));
        QCOMPARE(ta.segments.size(), 1);
        QCOMPARE(tb.segments.size(), 1);
        QCOMPARE(tb.segments[0].start, 180.0);
        // Notes are written again; history follows its part.
        QVERIFY(!QFile::exists(a.path("notes.json")));
        QVERIFY(a.notesState.isEmpty());
        bool lateInSecond = false;
        for (const auto e : b.events)
            lateInSecond |= e.toObject()["type"].toString() == "source-lost" && e.toObject()["t"].toDouble() == 280;
        QVERIFY(lateInSecond);
        // Too close to the ends: refused.
        QVERIFY(prepareSplit(store, m.id, 0.5).isEmpty());
        QVERIFY(store.remove(m.id, nullptr));
        QVERIFY(store.remove(second, nullptr));
    }

    void importsARecording()
    {
        if (!canImportAudio())
            QSKIP("built without FFmpeg");
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        // A phone-style file: stereo, 44.1 kHz, the date in its name.
        const QString wav = tmp.filePath("20261210_140302.wav");
        {
            const int rate = 44100, n = rate * 3;
            QByteArray pcm;
            for (int i = 0; i < n; ++i) {
                const qint16 v = qint16(std::sin(i * 2 * M_PI * 440 / rate) * 12000);
                for (int ch = 0; ch < 2; ++ch)
                    pcm.append(reinterpret_cast<const char *>(&v), 2);
            }
            auto le32 = [](quint32 x) { return QByteArray(reinterpret_cast<const char *>(&x), 4); };
            auto le16 = [](quint16 x) { return QByteArray(reinterpret_cast<const char *>(&x), 2); };
            QFile f(wav);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("RIFF" + le32(36 + pcm.size()) + "WAVEfmt " + le32(16) + le16(1) + le16(2) + le32(rate) +
                    le32(rate * 4) + le16(4) + le16(16) + "data" + le32(pcm.size()) + pcm);
        }
        const QString id = prepareImport(store, wav);
        QVERIFY(!id.isEmpty());
        QCOMPARE(store.get(id).state, QString("importing"));
        QString err;
        double last = 0;
        const double duration = importAudio(wav, store.get(id).dir, [&](double f) { last = f; }, &err);
        QVERIFY2(duration > 0, qPrintable(err));
        QVERIFY(std::abs(duration - 3.0) < 0.05);
        QCOMPARE(last, 1.0);
        QVERIFY(finishImport(store, id, duration));
        const MeetingInfo m = store.get(id);
        QCOMPARE(m.state, QString("saved"));
        QCOMPARE(m.importedFrom, QString("20261210_140302.wav"));
        QCOMPARE(m.created, QDateTime(QDate(2026, 12, 10), QTime(14, 3, 2)));
        QVERIFY(m.hasComputerAudio());
        QVERIFY(!m.hasMicrophoneAudio());
        {
            // Closed again before the meeting is removed (Windows cannot
            // delete open files).
            OggOpusReader r;
            QVERIFY(r.open(m.path(audio::Recorder::kComputerFile).toStdString(), 48000, nullptr));
            QVERIFY(std::llabs(qint64(r.length()) - 3 * 48000) < 2000);
        }
        const qint64 peaks = QFileInfo(m.path(audio::Recorder::kComputerPeaks)).size();
        QVERIFY(peaks >= 59 && peaks <= 61);

        // Not audio: nothing is left behind.
        const QString junk = tmp.filePath("junk.mp3");
        {
            QFile f(junk);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("this is not audio");
        }
        const QString bad = prepareImport(store, junk);
        QVERIFY(importAudio(junk, store.get(bad).dir, {}, &err) < 0);
        QVERIFY(!err.isEmpty());
        QVERIFY(!finishImport(store, bad, -1));
        QVERIFY(!store.get(bad).isValid());
        QVERIFY(store.remove(id, nullptr));
    }

    void trimsAMeeting()
    {
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        MeetingInfo m = store.create("Zoom", "Mic");
        m.created = QDateTime(QDate(2026, 12, 8), QTime(10, 0));
        m.duration = 300;
        m.state = "saved";
        store.save(m);
        OggOpusWriter w;
        QVERIFY(w.open(m.path(audio::Recorder::kComputerFile).toStdString(), nullptr));
        std::vector<float> sec(48000, 0.1f);
        for (int s = 0; s < 300; ++s)
            w.write(sec.data(), sec.size());
        QVERIFY(w.close());
        {
            QFile pf(m.path(audio::Recorder::kComputerPeaks));
            QVERIFY(pf.open(QIODevice::WriteOnly));
            pf.write(QByteArray(300 * 20, char(100)));
        }
        QJsonArray segs{QJsonObject{{"id", 0}, {"start", 70.0}, {"end", 80.0}, {"source", "computer"}, {"text", "Hello."}},
                        QJsonObject{{"id", 1}, {"start", 200.0}, {"end", 210.0}, {"source", "computer"}, {"text", "Bye."}}};
        QVERIFY(writeJsonFile(m.path("transcript.json"), QJsonObject{{"version", 1}, {"segments", segs}}));
        QVERIFY(writeJsonFile(m.path("notes.json"),
                              QJsonObject{{"key_points", QJsonArray{QJsonObject{{"text", "Hi"}, {"start", 70.0}}}},
                                          {"essentials", QJsonArray{QJsonObject{{"text", "x"}, {"times", QJsonArray{70.0, 200.0}}}}}}));
        QFile md(m.path("notes.md"));
        QVERIFY(md.open(QIODevice::WriteOnly));
        md.write("- Hello [1:10](afterline:t=70.00)\n");
        md.close();
        m.transcriptState = "done";
        m.notesState = "done";
        store.save(m);

        // Cut one minute of silence at each end: nothing said is lost.
        QString err;
        QVERIFY2(trimAudio(m.dir, 60, 240, {}, &err), qPrintable(err));
        bool rewrite = true;
        QVERIFY2(finishTrim(store, m.id, 60, 240, &rewrite, &err), qPrintable(err));
        QVERIFY(!rewrite);
        MeetingInfo t = store.get(m.id);
        QCOMPARE(t.duration, 180.0);
        QCOMPARE(t.created, m.created.addSecs(60));
        {
            // Closed before trimming again (Windows cannot replace open files).
            OggOpusReader r;
            QVERIFY(r.open(t.path(audio::Recorder::kComputerFile).toStdString(), 48000, nullptr));
            QVERIFY(std::abs(double(r.length()) / 48000 - 180) < 0.1);
        }
        QCOMPARE(QFileInfo(t.path(audio::Recorder::kComputerPeaks)).size(), qint64(180 * 20));
        Transcript tr;
        QVERIFY(tr.load(t.path("transcript.json")));
        QCOMPARE(tr.segments.size(), 2);
        QCOMPARE(tr.segments[0].start, 10.0);
        const QJsonObject n = readJsonFile(t.path("notes.json"));
        QCOMPARE(n["key_points"].toArray()[0].toObject()["start"].toDouble(), 10.0);
        QCOMPARE(n["essentials"].toArray()[0].toObject()["times"].toArray(), (QJsonArray{10.0, 140.0}));
        {
            QFile md2(t.path("notes.md"));
            QVERIFY(md2.open(QIODevice::ReadOnly));
            QCOMPARE(QString::fromUtf8(md2.readAll()), QString("- Hello [0:10](afterline:t=10.00)\n"));
        }

        // Cutting where someone spoke: the notes are written again.
        QVERIFY(trimAudio(t.dir, 0, 100, {}, &err));
        QVERIFY(finishTrim(store, t.id, 0, 100, &rewrite, &err));
        QVERIFY(rewrite);
        QVERIFY(!QFile::exists(t.path("notes.json")));
        QVERIFY(store.get(t.id).notesState.isEmpty());
        QVERIFY(store.remove(t.id, nullptr));
    }

    void computesTheYearRecap()
    {
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        auto add = [&](const QString &title, const QDateTime &when, double seconds, const QString &source,
                       const QString &folder, const QJsonArray &segments) -> MeetingInfo {
            MeetingInfo m = store.create(source, "Mic");
            m.title = title;
            m.created = when;
            m.duration = seconds;
            m.state = "saved";
            m.folder = folder;
            store.save(m);
            if (!writeJsonFile(m.path("transcript.json"), QJsonObject{{"version", 1}, {"segments", segments}}))
                qWarning("could not write the transcript");
            return m;
        };
        auto seg = [](int id, double a, double b, const char *src, const char *text) {
            return QJsonObject{{"id", id}, {"start", a}, {"end", b}, {"source", src}, {"text", text}};
        };
        // Two meetings on Tuesday 3 March 2026, one on Friday, one in 2025.
        add("Standup", QDateTime(QDate(2026, 3, 3), QTime(9, 0)), 900, "Zoom", "Team",
            {seg(0, 0, 60, "microphone", "So basically, um, it's done."), seg(1, 60, 240, "computer", "Great.")});
        const MeetingInfo planning =
            add("Planning", QDateTime(QDate(2026, 3, 3), QTime(14, 0)), 3600, "Zoom", "Team",
                {seg(0, 0, 120, "microphone", "I mean, literally everything, basically, works.")});
        add("Demo", QDateTime(QDate(2026, 3, 6), QTime(11, 0)), 1200, "Firefox", "",
            {seg(0, 0, 30, "computer", "Welcome.")});
        add("Old", QDateTime(QDate(2025, 12, 30), QTime(11, 0)), 5000, "Zoom", "", {});
        QVERIFY(writeJsonFile(planning.path("notes.json"),
                              QJsonObject{{"action_items", QJsonArray{
                                  QJsonObject{{"task", "Send plan"}, {"owner", "You"}, {"sources", QJsonArray{0}}},
                                  QJsonObject{{"task", "Book room"}, {"owner", "You"}, {"sources", QJsonArray{0}}}}}}));
        QVERIFY(setTaskDone(store, planning.id, "Send plan", true));

        const Recap r = computeRecap(store, 2026);
        QCOMPARE(r.meetings, 3);
        QCOMPARE(qRound(r.minutes), 95);
        QCOMPARE(r.busiestWeekday, 2);  // Tuesday
        QCOMPARE(r.longestDay, QDate(2026, 3, 3));
        QCOMPARE(qRound(r.longestDayMinutes), 75);
        QCOMPARE(r.longestMeetingTitle, QString("Planning"));
        QCOMPARE(qRound(r.youSpokeMinutes), 3);
        QCOMPARE(qRound(r.othersSpokeMinutes * 2), 7);  // 3.5 minutes
        QCOMPARE(r.fillers.first().first, QString("basically"));
        QCOMPARE(r.fillers.first().second, 2);
        QCOMPARE(r.fillerTotal, 5);  // basically x2, um, I mean, literally
        QCOMPARE(r.sources.first().first, QString("Zoom"));
        QCOMPARE(r.topFolder, QString("Team"));
        QCOMPARE(r.tasksMine, 2);
        QCOMPARE(r.tasksDone, 1);
        QVERIFY(computeRecap(store, 2024).isEmpty());
    }

    void recognisesQuestionsAboutTasks()
    {
        for (const char *q : {"What do I need to do?", "Do I have tasks for next meeting?", "my action items",
                              "What do I owe people", "any follow-ups for me?", "Who is responsible for the docs?"})
            QVERIFY2(isTaskQuestion(q), q);
        for (const char *q : {"What did we decide about the website?", "When is the launch?", "Summarize the call"})
            QVERIFY2(!isTaskQuestion(q), q);
    }

    void deletesMeetings()
    {
        MeetingStore store;
        QVERIFY(store.open(root(), db(), nullptr));
        const int before = store.list().size();
        const QString id = store.list().first().id;
        QString err;
        QVERIFY2(store.remove(id, &err), qPrintable(err));
        QCOMPARE(store.list().size(), before - 1);
        QVERIFY(!store.get(id).isValid());
        QVERIFY(!store.remove(id, &err));
    }
};

QTEST_GUILESS_MAIN(StorageTest)
#include "test_storage.moc"
