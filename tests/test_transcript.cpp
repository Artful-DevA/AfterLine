// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Transcript model, exports, notes rendering, and the checks that keep
// invented content out of generated notes.
#include "Notes.h"  // engines/summarizer
#include "core/Export.h"
#include "core/Json.h"
#include "core/Notes.h"
#include "core/TextCleanup.h"
#include "core/Transcript.h"

#include <QJsonArray>
#include <QTemporaryDir>
#include <QtTest>

using namespace afterline;

namespace {

Transcript sample()
{
    Transcript t;
    t.language = "en";
    t.segments = {
        {0, 1.0, 3.5, "computer", "Good morning, let's review the website redesign.", 0.9, false},
        {1, 4.0, 7.0, "microphone", "I finished the mobile layout yesterday.", 0.9, false},
        {2, 8.0, 12.0, "computer", "Maria will prepare the release documentation by Friday.", 0.9, false},
        {3, 3725.5, 3729.0, "microphone", "I will send the screenshots to Maria today.", 0.9, false},
    };
    return t;
}

std::vector<notes::Line> lines()
{
    std::vector<notes::Line> out;
    for (const auto &s : sample().segments)
        out.push_back({s.id, s.start, s.source, s.text});
    return out;
}

}  // namespace

class TranscriptTest : public QObject {
    Q_OBJECT
private Q_SLOTS:
    void collapsesRecogniserLoops()
    {
        int removed = 0;
        QCOMPARE(collapseRepetition("this is ice ice ice ice ice Ice Ice Ice I will choose a color.", &removed),
                 QString("this is ice I will choose a color."));
        QCOMPARE(removed, 7);
        QCOMPARE(collapseRepetition("that's the mom, that's the mom, that's the mom, that's the mom. Okay."),
                 QString("that's the mom, Okay."));
        // Ordinary speech is left alone, including a word said three times.
        QCOMPARE(collapseRepetition("No, no, no, I said yes."), QString("No, no, no, I said yes."));
        QCOMPARE(collapseRepetition("We need to talk to Maria about the launch on Friday.", &removed),
                 QString("We need to talk to Maria about the launch on Friday."));
        QCOMPARE(removed, 0);
        QVERIFY(implausiblyFast("one two three four five six seven eight nine ten eleven twelve thirteen", 1.0));
        QVERIFY(!implausiblyFast("one two three four five six seven eight nine ten", 3.0));
        // 50 invented words squeezed into the last 0.7 s of a window (seen
        // in a live transcript); a fast but real sentence is kept.
        QVERIFY(impossiblyFast(QString("word ").repeated(50), 0.7));
        QVERIFY(!impossiblyFast("We have seven percent of the course already done, so let us keep going now.", 1.2));
        QVERIFY(!impossiblyFast("Yeah okay", 0.1));
    }

    void filesIntoExistingFoldersOnly()
    {
        const QStringList folders{"Work", "School"};
        // A known folder, matched without regard to case.
        QJsonObject r = notes::validateClassification(
            {{"folder", "work"}, {"confidence", "high"}, {"new_folder", ""}}, folders);
        QCOMPARE(r["folder"].toString(), QString("Work"));
        QVERIFY(r["confident"].toBool());
        // An invented folder is never used; a sensible suggestion is kept.
        r = notes::validateClassification({{"folder", "Clients"}, {"confidence", "high"}, {"new_folder", "acme corp"}},
                                          folders);
        QVERIFY(r["folder"].toString().isEmpty());
        QVERIFY(!r["confident"].toBool());
        QCOMPARE(r["newFolder"].toString(), QString("Acme corp"));
        // Suggestions that are dates, too long, or already exist are dropped.
        for (const char *bad : {"Meeting 12/03", "A very long folder name indeed", "school", "2026 planning"})
            QVERIFY2(notes::validateClassification({{"folder", "none"}, {"confidence", "low"}, {"new_folder", bad}},
                                                   folders)["newFolder"].toString().isEmpty(),
                     bad);
        // The grammar only allows the given folders (or none).
        const QString g = notes::classifyGrammar(folders);
        QVERIFY(g.contains("Work") && g.contains("School") && g.contains("none"));
    }

    void formatsTimes()
    {
        QCOMPARE(formatTime(65), QString("1:05"));
        QCOMPARE(formatTime(3725.5), QString("01:02:05"));
        QCOMPARE(formatTime(5, true), QString("00:00:05"));
        QCOMPARE(formatTime(-3), QString("0:00"));
    }

    void savesCorrectionsAndKeepsTheOriginal()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("transcript.json");
        Transcript t = sample();
        QVERIFY(t.save(path));
        QVERIFY(t.setText(1, "I finished the mobile layout on Monday."));
        QVERIFY(!t.setText(1, "I finished the mobile layout on Monday."));  // unchanged
        QVERIFY(t.save(path));
        Transcript back;
        QVERIFY(back.load(path));
        QCOMPARE(back.segments[1].text, QString("I finished the mobile layout on Monday."));
        QVERIFY(back.segments[1].edited);
        Transcript original;
        QVERIFY(original.load(dir.filePath("transcript.original.json")));
        QCOMPARE(original.segments[1].text, QString("I finished the mobile layout yesterday."));
    }

    void findsTheLineAtATime()
    {
        const Transcript t = sample();
        QCOMPARE(t.indexAt(0.5), -1);
        QCOMPARE(t.indexAt(4.5), 1);
        QCOMPARE(t.indexAt(9999), 3);
    }

    void exportsSubtitles()
    {
        ExportInput in;
        in.title = "Weekly";
        in.transcript = sample();
        const QString srt = exportMeeting(in, ExportFormat::Srt);
        QVERIFY(srt.startsWith("1\n00:00:01,000 --> 00:00:03,500\nOthers: Good morning"));
        QVERIFY(srt.contains("01:02:05,500 --> 01:02:09,000\nYou: I will send"));
        const QString vtt = exportMeeting(in, ExportFormat::WebVtt);
        QVERIFY(vtt.startsWith("WEBVTT\n\n00:00:01.000 --> 00:00:03.500\n<v Others>Good morning"));
        const QString md = exportMeeting(in, ExportFormat::Markdown);
        QVERIFY(md.startsWith("# Weekly"));
        QVERIFY(md.contains("**01:02:05 · You**  \nI will send"));
    }

    void rendersNotesWithTimeLinksAndSaysWhenNothingWasFound()
    {
        MeetingNotes n;
        n.data = QJsonObject{
            {"summary", "We reviewed the *redesign*."},
            {"action_items", QJsonArray{QJsonObject{{"task", "Prepare documentation"}, {"owner", "Maria"},
                                                    {"due", "Friday"}, {"start", 8.0}}}},
        };
        const QString md = notesToMarkdown(n);
        QVERIFY(md.contains("We reviewed the \\*redesign\\*."));  // model text cannot inject markup
        QVERIFY(md.contains("- [ ] Prepare documentation — **Maria** · due Friday [0:08](afterline:t=8.00)"));
        // Sections with nothing in them are left out, not shown empty.
        QVERIFY(!md.contains("Decisions"));
        QVERIFY(!md.contains("Open questions"));
        QCOMPARE(parseTimeLink("afterline:t=8.00"), 8.0);
        QCOMPARE(parseTimeLink("https://example.com"), -1.0);
        QVERIFY(!notesToMarkdown(n, false).contains("afterline:"));
        // Edited notes keep clickable times; copies and exports get plain ones.
        QCOMPARE(withoutTimeLinks("- Ship it [0:08](afterline:t=8.00) · [1:02:03](afterline:t=3723.00)\n- Done"),
                 QString("- Ship it (0:08, 1:02:03)\n- Done"));
        QCOMPARE(withoutTimeLinks("See [the doc](https://example.com)."), QString("See [the doc](https://example.com)."));
        QCOMPARE(withoutTimeLinks(notesToMarkdown(n)), notesToMarkdown(n, false));
    }

    void markedMomentsComeFirstWithWhatWasSaid()
    {
        QTemporaryDir dir;
        auto seg = [](double start, const char *text) {
            TranscriptSegment s;
            s.start = start;
            s.end = start + 8;
            s.source = "computer";
            s.text = text;
            return s;
        };
        Transcript t;
        t.segments = {seg(0, "Welcome everyone."), seg(100, "First, the budget."),
                      seg(110, "We can spend 15 dollars per user."), seg(118, "Pricing is final on Friday."),
                      seg(200, "Next topic.")};
        writeJsonFile(dir.filePath("transcript.json"), t.toJson());
        writeJsonFile(dir.filePath("notes.json"),
                      QJsonObject{{"gist", "Budget and pricing."}, {"themes", QJsonArray{QJsonObject{{"title", "Budget"}}}},
                                  {"essentials", QJsonArray{QJsonObject{{"text", "Budget set"}}}}});
        writeJsonFile(dir.filePath("marks.json"),
                      QJsonObject{{"marks", QJsonArray{QJsonObject{{"t", 125.0}, {"note", "check with Sam"}},
                                                       QJsonObject{{"t", 5.0}}}}});
        const MeetingNotes n = loadNotes(dir.filePath("notes.json"));
        const QJsonArray marks = n.data["marks"].toArray();
        QCOMPARE(marks.size(), 2);
        // The last two lines said up to the moment, and where they start.
        QCOMPARE(marks[0].toObject()["quote"].toString(), QString("We can spend 15 dollars per user. Pricing is final on Friday."));
        QCOMPARE(marks[0].toObject()["start"].toDouble(), 110.0);
        const QString md = notesToMarkdown(n, false);
        QVERIFY(md.contains("## You marked\n\n- **check with Sam** — “We can spend 15 dollars per user. Pricing is final on Friday.” (1:50)"));
        QVERIFY(md.indexOf("You marked") < md.indexOf("Essentials"));
        QVERIFY(md.contains("- “Welcome everyone.” (0:00)"));
        QVERIFY(briefNotesToMarkdown(n, false).contains("## You marked"));
        // No marks file: no section.
        QFile::remove(dir.filePath("marks.json"));
        QVERIFY(!notesToMarkdown(loadNotes(dir.filePath("notes.json")), false).contains("You marked"));
    }

    void tasksDoneDuringTheMeetingAreFound()
    {
        auto seg = [](double start, const char *src, const char *text) {
            TranscriptSegment s;
            s.start = start;
            s.end = start + 10;
            s.source = src;
            s.text = text;
            return s;
        };
        auto item = [](const char *task, const char *owner, double start) {
            return QJsonObject{{"task", task}, {"owner", owner}, {"start", start}};
        };
        Transcript t;
        t.segments = {seg(100, "microphone", "I'll send you the link to the doc."),
                      seg(110, "computer", "Great, thanks."),
                      seg(130, "microphone", "Okay, I've sent it. It's in the chat."),
                      seg(200, "microphone", "I'll book the room for Thursday."),
                      seg(210, "computer", "Maria, can you update the pricing page?"),
                      seg(220, "computer", "Sure, I'll update it tomorrow."),
                      seg(400, "microphone", "I haven't booked it yet, I'll do it after."),
                      seg(500, "computer", "Did you send the invoice?"),
                      seg(600, "microphone", "I'll email the deck. I sent the old one yesterday.")};
        MeetingNotes n;
        n.data = QJsonObject{{"action_items", QJsonArray{
            item("Send the link to the doc", "You", 100),
            item("Book the room for Thursday", "You", 200),
            item("Update the pricing page", "Maria", 210),
            item("Email the deck", "You", 600),
            item("Send the invoice", "", 500)}}};
        const QStringList done = tasksDoneDuringMeeting(n, t);
        QCOMPARE(done, QStringList{"Send the link to the doc"});

        // The other side's "done" counts for their task, not for yours.
        t.segments << seg(230, "computer", "Okay, I've updated it, it's live.") << seg(240, "microphone", "Booked it, all done.");
        const QStringList more = tasksDoneDuringMeeting(n, t);
        QVERIFY(more.contains("Update the pricing page"));
        QVERIFY(more.contains("Book the room for Thursday"));
        // Too late: more than 15 minutes after the promise.
        Transcript late;
        late.segments = {seg(100, "microphone", "I'll send the link."), seg(2000, "microphone", "I've sent it.")};
        MeetingNotes one;
        one.data = QJsonObject{{"action_items", QJsonArray{item("Send the link", "You", 100)}}};
        QVERIFY(tasksDoneDuringMeeting(one, late).isEmpty());
    }

    void synthesisKeepsCitationsAndLosesNothing()
    {
        // The merged, cited facts of a meeting.
        const QJsonObject merged{
            {"section_summaries", QJsonArray{"Pricing and the pilot were discussed."}},
            {"key_points", QJsonArray{
                QJsonObject{{"text", "Budget is 15 dollars per user per month"}, {"sources", QJsonArray{19}}, {"start", 120.0}},
                QJsonObject{{"text", "Priya owns the budget"}, {"sources", QJsonArray{18}}, {"start", 110.0}},
                QJsonObject{{"text", "Cost per seat is the CFO's main question"}, {"sources", QJsonArray{19}}, {"start", 121.0}},
                QJsonObject{{"text", "Old thin clients have 4 GB of memory"}, {"sources", QJsonArray{30}}, {"start", 200.0}},
            }},
            {"decisions", QJsonArray{}},
            {"action_items", QJsonArray{QJsonObject{{"task", "Send hardware requirements"}, {"owner", "You"},
                                                    {"due", ""}, {"sources", QJsonArray{37}}, {"start", 240.0}}}},
        };
        QHash<QString, QJsonObject> refs;
        const QString prompt = notes::synthesisUserPrompt("Brightline", merged, &refs);
        QVERIFY(prompt.contains("K1 [00:02:00] Budget is 15 dollars"));
        QVERIFY(prompt.contains("A1 [00:04:00] Send hardware requirements (owner: You)"));
        QCOMPARE(refs.size(), 5);

        const QJsonObject raw{
            {"meeting_type", "sales_call"}, {"title", "Brightline pilot"},
            {"gist", "A discovery call with Brightline about a pilot."},
            {"essentials", QJsonArray{
                QJsonObject{{"text", "Budget: $15 per user per month, owned by Priya."}, {"refs", QJsonArray{"K1", "K2"}}},
                QJsonObject{{"text", "Invented point."}, {"refs", QJsonArray{"K99"}}},  // no such fact
            }},
            {"themes", QJsonArray{
                QJsonObject{{"heading", "Budget and buying process"}, {"points", QJsonArray{
                    // Two facts saying the same thing, merged into one point.
                    QJsonObject{{"text", "Priya (CFO) will judge it on cost per seat; $15 per user per month is budgeted."},
                                {"refs", QJsonArray{"K1", "K3", "K2"}}},
                    // Says nothing the point above does not: dropped.
                    QJsonObject{{"text", "The budget is $15."}, {"refs", QJsonArray{"K1"}}}}}},
                QJsonObject{{"heading", "Empty"}, {"points", QJsonArray{}}},
            }},
        };
        const QJsonObject out = notes::validateSynthesis(raw, refs);
        QCOMPARE(out["meeting_type"].toString(), QString("sales_call"));
        QCOMPARE(out["essentials"].toArray().size(), 1);
        const QJsonObject e = out["essentials"].toArray()[0].toObject();
        QCOMPARE(e["sources"].toArray(), (QJsonArray{19, 18}));
        QCOMPARE(e["start"].toDouble(), 110.0);
        const QJsonArray themes = out["themes"].toArray();
        QCOMPARE(themes.size(), 2);  // the real one, plus what no theme covered
        QCOMPARE(themes[0].toObject()["points"].toArray().size(), 1);  // the repeat is gone
        const QJsonObject merged0 = themes[0].toObject()["points"].toArray()[0].toObject();
        QCOMPARE(merged0["times"].toArray(), (QJsonArray{110.0, 120.0, 121.0}));
        // K4 was in no theme: kept, unchanged, under "Also discussed".
        const QJsonObject rest = themes[1].toObject();
        QVERIFY(rest["rest"].toBool());
        QCOMPARE(rest["points"].toArray().size(), 1);
        QCOMPARE(rest["points"].toArray()[0].toObject()["text"].toString(), QString("Old thin clients have 4 GB of memory"));
        QCOMPARE(out["uncited_points"].toInt(), 1);
        // Intensifiers nobody said are removed; ones the facts use stay.
        const QJsonObject loud = notes::validateSynthesis(
            QJsonObject{{"gist", "A critical gap in budgeting."},
                        {"essentials", QJsonArray{QJsonObject{{"text", "Significant budget of 15 dollars."}, {"refs", QJsonArray{"K1"}}}}}},
            refs);
        QCOMPARE(loud["gist"].toString(), QString("A gap in budgeting."));
        QCOMPARE(loud["essentials"].toArray()[0].toObject()["text"].toString(), QString("Budget of 15 dollars."));
        // Fact ids written into the text are removed; the timestamps show instead.
        const QJsonObject idy = notes::validateSynthesis(
            QJsonObject{{"gist", "Feedback on the pitch (refs: K1, A1)."},
                        {"essentials", QJsonArray{
                            QJsonObject{{"text", "Reduce slides to five or fewer (refs: K1, K2)."}, {"refs", QJsonArray{"K1"}}},
                            QJsonObject{{"text", "Fix the typo [K2] in the header, refs: K2"}, {"refs", QJsonArray{"K2"}}}}}},
            refs);
        QCOMPARE(idy["gist"].toString(), QString("Feedback on the pitch."));
        QCOMPARE(idy["essentials"].toArray()[0].toObject()["text"].toString(), QString("Reduce slides to five or fewer."));
        QCOMPARE(idy["essentials"].toArray()[1].toObject()["text"].toString(), QString("Fix the typo in the header"));
        // By reference: each fact in its own words. A fact a later one
        // changed is left out, the later fact standing in its place once;
        // a "change" back in time, or to a fact about something else, is
        // not believed.
        QHash<QString, QJsonObject> plan{
            {"K1", QJsonObject{{"text", "Release on March 12th."}, {"sources", QJsonArray{2}}, {"start", 10.0}}},
            {"K2", QJsonObject{{"text", "Press kit ready for the 12th."}, {"sources", QJsonArray{3}}, {"start", 15.0}}},
            {"K3", QJsonObject{{"text", "Release moves to March 26th."}, {"sources", QJsonArray{11}}, {"start", 60.0}}},
            {"K4", QJsonObject{{"text", "Budget stays at 18,000 euros."}, {"sources", QJsonArray{14}}, {"start", 80.0}}},
            {"D1", QJsonObject{{"text", "Press kit moves to the 26th."}, {"sources", QJsonArray{12}}, {"start", 65.0}}},
            {"T1", QJsonObject{{"date", "next week"}, {"text", "Security review call."}, {"sources", QJsonArray{15}}, {"start", 90.0}}}};
        const QJsonObject byref = notes::validateSynthesis(
            QJsonObject{{"gist", "A planning call."},
                        {"essentials", QJsonArray{"K1", "K3", "K4"}},
                        {"themes", QJsonArray{QJsonObject{{"heading", "Launch"}, {"facts", QJsonArray{"K1", "K2", "K4"}}}}},
                        {"changed", QJsonArray{QJsonObject{{"old", "K1"}, {"new", "K3"}},
                                               QJsonObject{{"old", "K2"}, {"new", "D1"}},
                                               QJsonObject{{"old", "K4"}, {"new", "K1"}},
                                               QJsonObject{{"old", "K4"}, {"new", "T1"}}}}},
            plan);
        auto texts = [](const QJsonArray &points) {
            QStringList t;
            for (const auto p : points)
                t << p.toObject()["text"].toString();
            return t;
        };
        QCOMPARE(texts(byref["essentials"].toArray()),
                 (QStringList{"Release moves to March 26th.", "Budget stays at 18,000 euros."}));
        QCOMPARE(texts(byref["themes"].toArray()[0].toObject()["points"].toArray()),
                 (QStringList{"Release moves to March 26th.", "Press kit moves to the 26th.", "Budget stays at 18,000 euros."}));
        QCOMPARE(byref["themes"].toArray().size(), 1);  // nothing changed is kept as "Also discussed"
        QCOMPARE(byref["changed"].toArray().size(), 2);
        // A date from the same lines as a point in its theme says it again.
        QHash<QString, QJsonObject> dated{
            {"K1", QJsonObject{{"text", "The pilot must run by end of February."}, {"sources", QJsonArray{21, 22}}}},
            {"T1", QJsonObject{{"date", "end of February"}, {"text", "Pilot deadline."}, {"sources", QJsonArray{22}}}},
            {"T2", QJsonObject{{"date", "March"}, {"text", "Peak season."}, {"sources", QJsonArray{23}}}}};
        const QJsonArray when = notes::validateSynthesis(
            QJsonObject{{"essentials", QJsonArray{"K1"}},
                        {"themes", QJsonArray{QJsonObject{{"heading", "Timing"}, {"facts", QJsonArray{"K1", "T1", "T2"}}}}},
                        {"changed", QJsonArray{}}},
            dated)["themes"].toArray()[0].toObject()["points"].toArray();
        QCOMPARE(when.size(), 2);
        QCOMPARE(when[1].toObject()["text"].toString(), QString("March: Peak season."));
        // Line numbers written as text with ranges become the usual list;
        // a range counts for at most ten lines.
        QCOMPARE(notes::lineNumbers(QJsonValue("4, 9-11")), (QJsonArray{4, 9, 10, 11}));
        QCOMPARE(notes::lineNumbers(QJsonValue("12")), (QJsonArray{12}));
        QCOMPARE(notes::lineNumbers(QJsonValue("1-50")).size(), 10);
        QCOMPARE(notes::lineNumbers(QJsonArray{3, 5}), (QJsonArray{3, 5}));
        // Line numbers copied into a fact's text are removed.
        QCOMPARE(notes::dropLineMentions("Privacy comes first, sources: [8][9][11]"), QString("Privacy comes first"));
        QCOMPARE(notes::dropLineMentions("Ten dispatchers (lines 24-26) for three weeks."),
                 QString("Ten dispatchers for three weeks."));
        QCOMPARE(notes::dropLineMentions("Costs $15 per seat [18]."), QString("Costs $15 per seat."));
        QCOMPARE(notes::dropLineMentions("Version [2] of the plan"), QString("Version [2] of the plan"));
        QCOMPARE(notes::validateSynthesis(QJsonObject{{"meeting_type", "feedback_session"}}, refs)["meeting_type"].toString(),
                 QString("feedback_session"));
        // An unknown type is not trusted.
        QCOMPARE(notes::validateSynthesis(QJsonObject{{"meeting_type", "party"}}, refs)["meeting_type"].toString(),
                 QString("other"));
    }

    void rendersLayeredNotes()
    {
        MeetingNotes n;
        n.data = QJsonObject{
            {"version", 2}, {"meeting_type", "sales_call"}, {"gist", "Brightline wants a pilot before March."},
            {"essentials", QJsonArray{QJsonObject{{"text", "Pilot with 10 night-shift dispatchers"}, {"times", QJsonArray{60.0, 90.0}}}}},
            {"themes", QJsonArray{QJsonObject{{"heading", "Budget"}, {"points", QJsonArray{
                QJsonObject{{"text", "$15 per user per month"}, {"times", QJsonArray{120.0}}}}}}}},
            {"key_points", QJsonArray{QJsonObject{{"text", "Detail B"}, {"start", 90.0}},
                                      QJsonObject{{"text", "Detail A"}, {"start", 30.0}}}},
            {"parts", QJsonArray{QJsonObject{{"summary", "Discovery."}, {"start", 0.0}}}},
            {"action_items", QJsonArray{QJsonObject{{"task", "Send requirements"}, {"owner", "You"}, {"start", 240.0}}}},
        };
        const QString md = notesToMarkdown(n);
        QVERIFY(md.startsWith("**Sales call** · Brightline wants a pilot before March."));
        QVERIFY(md.contains("## Essentials\n\n- Pilot with 10 night-shift dispatchers [1:00](afterline:t=60.00) · [1:30](afterline:t=90.00)"));
        QVERIFY(md.contains("## Budget"));
        QVERIFY(md.contains("## Next steps"));
        QVERIFY(!md.contains("Decisions"));
        // Detailed notes in time order, and only when asked for.
        QVERIFY(md.indexOf("Detail A") < md.indexOf("Detail B"));
        QVERIFY(md.indexOf("## Essentials") < md.indexOf("## Budget"));
        QVERIFY(md.indexOf("## Next steps") < md.indexOf("## Detailed notes"));
        QVERIFY(!notesToMarkdown(n, true, {}, false).contains("Detail A"));
        // Ids a model typed into older notes are not shown.
        QJsonArray ess = n.data["essentials"].toArray();
        QJsonObject e0 = ess[0].toObject();
        e0["text"] = "Pilot with 10 dispatchers (refs: K15, A5).";
        ess[0] = e0;
        n.data["essentials"] = ess;
        QVERIFY(notesToMarkdown(n).contains("- Pilot with 10 dispatchers. [1:00]"));
    }

    void spellsNamesTheirWay()
    {
        const QStringList names{"Priya", " Northwind", "Kubernetes", "Sam", "Dana"};
        QCOMPARE(applySpellings("Pria will send it to North wind.", names), QString("Priya will send it to Northwind."));
        QCOMPARE(applySpellings("We moved to Kubernetis and Kuberntes.", names),
                 QString("We moved to Kubernetes and Kubernetes."));
        // Ordinary words and lower-case words stay; short names are not guessed.
        QCOMPARE(applySpellings("Data shows the price. Same here, pria.", names),
                 QString("Data shows the price. Same here, pria."));
        QCOMPARE(applySpellings("Dina said hi.", names), QString("Dana said hi."));
        QCOMPARE(applySpellings("Priya is here.", names), QString("Priya is here."));
        QCOMPARE(applySpellings("Pria", {}), QString("Pria"));
    }

    void briefNotesFitOneScreen()
    {
        // A long meeting: many themes, decisions and tasks.
        auto items = [](const char *prefix, int n, const char *key = "text") {
            QJsonArray a;
            for (int i = 0; i < n; ++i)
                a.append(QJsonObject{{key, QString("%1 %2").arg(prefix).arg(i)}, {"start", double(i)}});
            return a;
        };
        QJsonArray themes;
        for (int t = 0; t < 8; ++t)
            themes.append(QJsonObject{{"heading", QString("Theme %1").arg(t)}, {"points", items("Point", 6)}});
        themes.append(QJsonObject{{"heading", ""}, {"rest", true}, {"points", items("Rest", 10)}});
        MeetingNotes n;
        n.data = QJsonObject{{"gist", "A long day."}, {"essentials", items("Essential", 5)}, {"themes", themes},
                             {"decisions", items("Decision", 10)}, {"action_items", items("Task", 12, "task")},
                             {"open_questions", items("Question", 6)}, {"dates", items("Date", 3, "date")},
                             {"key_points", items("Detail", 200)}};
        int hidden = -1;
        const QString md = briefNotesToMarkdown(n, true, {}, &hidden);
        QCOMPARE(md.count("\n- "), 5 + 4 + 5 + 3 * 2 + 2);
        QVERIFY(md.contains("Theme 2") && !md.contains("Theme 3"));
        QVERIFY(!md.contains("Rest 0") && !md.contains("Detail 0") && !md.contains("Date 0"));
        // Everything left out is counted: 6 decisions, 7 tasks, 4 questions,
        // 3 dates, 3x4 theme points, 5 themes x 6 points, 10 rest.
        QCOMPARE(hidden, 6 + 7 + 4 + 3 + 12 + 30 + 10);
        // Short notes stay short.
        n.data["decisions"] = items("Decision", 2);
        QVERIFY(briefNotesToMarkdown(n).contains("Decision 1"));
    }

    void keepsNumbersTheNotesMissed()
    {
        std::vector<notes::Line> lines;
        auto add = [&](const char *src, const char *text) {
            notes::Line l;
            l.id = int(lines.size());
            l.start = 10.0 * l.id;
            l.source = src;
            l.text = text;
            lines.push_back(l);
        };
        add("computer", "We budgeted around 15 dollars per user per month for this.");
        add("computer", "Last month a missed handoff cost us a penalty of about 8,000 dollars.");
        add("computer", "About 60 percent of the machines are thin clients with 4 GB of memory.");
        add("computer", "Thanks for joining, see you next week.");
        add("microphone", "Let's do it in 2 weeks.");
        const QJsonObject n{
            {"key_points", QJsonArray{QJsonObject{{"text", "A missed handoff cost an $8000 penalty."}}}},
            {"themes", QJsonArray{QJsonObject{{"heading", "Hardware"},
                                              {"points", QJsonArray{QJsonObject{{"text", "60% use thin clients."}}}}}}},
            {"dates", QJsonArray{QJsonObject{{"date", "in 2 weeks"}, {"text", "Start"}}}},
        };
        const QJsonArray missed = notes::uncoveredFigures(lines, n);
        // The budget (15) and the memory (4 GB) were missed; the penalty,
        // the 60 % and "2 weeks" are in the notes.
        QCOMPARE(missed.size(), 2);
        QCOMPARE(missed[0].toObject()["text"].toString(), QString("We budgeted around 15 dollars per user per month for this."));
        QCOMPARE(missed[0].toObject()["sources"].toArray(), QJsonArray{0});
        QCOMPARE(missed[0].toObject()["start"].toDouble(), 0.0);
        QVERIFY(missed[1].toObject()["text"].toString().contains("4 GB"));
        // Notes that mention everything add nothing.
        QJsonObject full = n;
        full["summary"] = "Budget 15 dollars; 4 GB machines.";
        QVERIFY(notes::uncoveredFigures(lines, full).isEmpty());
    }

    void dropsNotesWithoutValidCitations()
    {
        const auto all = lines();
        std::vector<notes::Line> section(all.begin(), all.begin() + 3);
        const QJsonObject raw{
            {"summary", "Review."},
            {"key_points", QJsonArray{
                QJsonObject{{"text", "Mobile layout is done"}, {"sources", QJsonArray{1}}},
                QJsonObject{{"text", "Budget was approved"}, {"sources", QJsonArray{42}}},  // no such line
                QJsonObject{{"text", "Unsupported"}, {"sources", QJsonArray{}}},
            }},
            {"decisions", QJsonArray{}},
            {"action_items", QJsonArray{
                QJsonObject{{"task", "Prepare release documentation"}, {"owner", "Maria"}, {"due", "Friday"},
                            {"sources", QJsonArray{2}}},
                // Invented owner and deadline on a real task.
                QJsonObject{{"task", "Finish mobile layout"}, {"owner", "John"}, {"due", "next Tuesday"},
                            {"sources", QJsonArray{1, 1, 99}}},
            }},
            {"open_questions", QJsonArray{}},
            {"dates", QJsonArray{
                QJsonObject{{"date", "Friday"}, {"text", "Documentation due"}, {"sources", QJsonArray{2}}},
                QJsonObject{{"date", "June 3rd"}, {"text", "Launch"}, {"sources", QJsonArray{0}}},  // never said
            }},
        };
        notes::Stats stats;
        const QJsonObject out = notes::validateSection(raw, section, all, &stats);
        QCOMPARE(out["key_points"].toArray().size(), 1);
        QCOMPARE(out["action_items"].toArray().size(), 2);
        const QJsonObject maria = out["action_items"].toArray()[0].toObject();
        QCOMPARE(maria["owner"].toString(), QString("Maria"));
        QCOMPARE(maria["due"].toString(), QString("Friday"));
        const QJsonObject layout = out["action_items"].toArray()[1].toObject();
        QCOMPARE(layout["owner"].toString(), QString());
        QCOMPARE(layout["due"].toString(), QString());
        QCOMPARE(layout["sources"].toArray(), QJsonArray{1});  // duplicates and unknown ids removed
        QCOMPARE(out["dates"].toArray().size(), 1);
        QCOMPARE(stats.dropped, 3);
        QCOMPARE(stats.ownersCleared, 1);
        QCOMPARE(stats.datesCleared, 1);
    }

    void acceptsYouAsOwnerOnlyForTheMicrophone()
    {
        const auto all = lines();
        const QJsonObject raw{{"action_items", QJsonArray{
            QJsonObject{{"task", "Send screenshots"}, {"owner", "You"}, {"due", ""}, {"sources", QJsonArray{3}}},
            QJsonObject{{"task", "Prepare docs"}, {"owner", "You"}, {"due", ""}, {"sources", QJsonArray{2}}},
        }}};
        const QJsonObject out = notes::validateSection(raw, all, all, nullptr);
        QCOMPARE(out["action_items"].toArray()[0].toObject()["owner"].toString(), QString("You"));
        QCOMPARE(out["action_items"].toArray()[1].toObject()["owner"].toString(), QString());
    }

    void keepsOnlyOpenQuestionsTheMeetingRaised()
    {
        const std::vector<notes::Line> all = {
            {0, 0, "computer", "We launched our learning platform."},
            {1, 5, "computer", "So we'll provide a layout and you make a video based on that."},
            {2, 10, "computer", "Next we look at the budget."},
            {3, 15, "computer", "Nice weather today."},
            {4, 20, "microphone", "Who signs off on the budget?"},
            {5, 25, "computer", "Not sure yet whether legal needs to see it."},
        };
        const QJsonObject raw{{"open_questions", QJsonArray{
            QJsonObject{{"text", "Are there templates for the videos?"}, {"sources", QJsonArray{1}}},
            QJsonObject{{"text", "Who signs off on the budget?"}, {"sources", QJsonArray{4}}},
            QJsonObject{{"text", "Does legal need to review it?"}, {"sources", QJsonArray{5}}},
        }}};
        const QJsonArray out = notes::validateSection(raw, all, all, nullptr)["open_questions"].toArray();
        QCOMPARE(out.size(), 2);
        QCOMPARE(out[0].toObject()["text"].toString(), QString("Who signs off on the budget?"));
        QCOMPARE(out[1].toObject()["text"].toString(), QString("Does legal need to review it?"));
    }

    void laterPartsKnowWhatWasEstablished()
    {
        const auto words = [](const QString &t) { return int(t.split(' ', Qt::SkipEmptyParts).size()); };
        const std::vector<QJsonObject> parts = {
            QJsonObject{{"summary", "Onboarding call."},
                        {"key_points", QJsonArray{QJsonObject{{"text", "One post per week."}}}},
                        {"dates", QJsonArray{QJsonObject{{"date", "tomorrow 11 a.m. EST"},
                                                         {"text", "First global meeting (6 p.m. in Romania)"}}}}},
            QJsonObject{{"summary", "Graphics in busy weeks."},
                        {"decisions", QJsonArray{QJsonObject{{"text", "You get first priority."}}}},
                        {"key_points", QJsonArray{QJsonObject{{"text", "Graphics are easier."}}}}},
        };
        const QString all = notes::earlierInMeeting(parts, words, 1000);
        QVERIFY(all.contains("tomorrow 11 a.m. EST: First global meeting"));
        QVERIFY(all.contains("- Decided: You get first priority."));
        // Points come after, the latest first.
        QVERIFY(all.indexOf("Graphics are easier.") < all.indexOf("One post per week."));
        QVERIFY(all.indexOf("Decided") < all.indexOf("Graphics are easier."));
        // When short of room, the latest summaries, decisions and dates stay.
        const QString tight = notes::earlierInMeeting(parts, words, 12);
        QVERIFY(tight.contains("You get first priority."));
        QVERIFY(!tight.contains("Onboarding call."));
        QVERIFY(notes::earlierInMeeting({}, words, 600).isEmpty());
    }

    void keepsOnlyRealFollowUpsAsTasks()
    {
        const auto all = lines();
        const QJsonObject raw{{"action_items", QJsonArray{
            QJsonObject{{"task", "Prepare release documentation"}, {"follow_up", true}, {"owner", "Maria"},
                        {"due", "Friday"}, {"sources", QJsonArray{2}}},
            // A plan the speaker described, flagged by the model.
            QJsonObject{{"task", "Land astronauts on Mars by 2040"}, {"follow_up", false}, {"owner", ""},
                        {"due", ""}, {"sources", QJsonArray{1}}},
            // In-meeting steps, even when the model gets them wrong.
            QJsonObject{{"task", "Answer the poll"}, {"follow_up", true}, {"owner", ""}, {"due", ""},
                        {"sources", QJsonArray{1}}},
            QJsonObject{{"task", "Turn to page 5"}, {"follow_up", true}, {"owner", ""}, {"due", ""},
                        {"sources", QJsonArray{1}}},
            QJsonObject{{"task", "Type your questions in the chat"}, {"follow_up", true}, {"owner", ""},
                        {"due", ""}, {"sources", QJsonArray{1}}},
            // The ones the webinar produced.
            QJsonObject{{"task", "Answer questions typed in the chat at the end of the webinar"}, {"follow_up", true},
                        {"owner", "Meeting"}, {"due", "end of session"}, {"sources", QJsonArray{1}}},
            QJsonObject{{"task", "Complete the poll on your screen about where you're joining from"},
                        {"follow_up", true}, {"owner", ""}, {"due", ""}, {"sources", QJsonArray{1}}},
            // Mentions slides, but is a real task.
            QJsonObject{{"task", "Send the slides to the team"}, {"follow_up", true}, {"owner", ""},
                        {"due", ""}, {"sources", QJsonArray{3}}},
        }}};
        notes::Stats stats;
        const QJsonObject out = notes::validateSection(raw, all, all, &stats);
        const QJsonArray tasks = out["action_items"].toArray();
        QCOMPARE(tasks.size(), 2);
        QCOMPARE(tasks[0].toObject()["task"].toString(), QString("Prepare release documentation"));
        QCOMPARE(tasks[1].toObject()["task"].toString(), QString("Send the slides to the team"));
        QVERIFY(!tasks[0].toObject().contains("follow_up"));
        QCOMPARE(stats.notFollowUps, 6);
    }

    void mergesDuplicatesAcrossSections()
    {
        const QJsonObject a{{"summary", "A"},
                            {"decisions", QJsonArray{QJsonObject{{"text", "Keep the existing navigation"},
                                                                 {"sources", QJsonArray{3}}}}}};
        const QJsonObject b{{"summary", "B"},
                            {"decisions", QJsonArray{QJsonObject{{"text", "keep existing navigation"},
                                                                 {"sources", QJsonArray{40}}},
                                                     QJsonObject{{"text", "Launch on March 20"},
                                                                 {"sources", QJsonArray{41}}}}}};
        const QJsonObject m = notes::mergeSections({a, b});
        const QJsonArray d = m["decisions"].toArray();
        QCOMPARE(d.size(), 2);
        QCOMPARE(d[0].toObject()["sources"].toArray(), (QJsonArray{3, 40}));
        QCOMPARE(m["section_summaries"].toArray().size(), 2);
    }

    void mergesRephrasedItemsFromALongMeeting()
    {
        // Real output for one meeting split in two sections (see the release checklist).
        auto pts = [](std::initializer_list<const char *> texts, int src) {
            QJsonArray a;
            for (const char *t : texts)
                a.append(QJsonObject{{"text", t}, {"sources", QJsonArray{src}}});
            return a;
        };
        const QJsonObject a{{"key_points", pts({"Keep the existing navigation and only improve the mobile layout",
                                               "Nobody knows yet about needing a dark mode",
                                               "Open question: Whether we need a dark mode for the launch"}, 1)},
                            {"open_questions", pts({"Whether we need a dark mode for the launch"}, 2)}};
        const QJsonObject b{{"key_points", pts({"Agreed on keeping existing navigation and improving mobile layout",
                                               "Nobody knows yet whether a dark mode is needed",
                                               "Maria will prepare the release documentation by Friday"}, 40)}};
        const QJsonObject m = notes::mergeSections({a, b});
        const QJsonArray kp = m["key_points"].toArray();
        QStringList texts;
        for (const auto v : kp)
            texts << v.toObject()["text"].toString();
        QCOMPARE(kp.size(), 2);  // navigation, documentation (dark mode is the open question)
        QVERIFY(texts[0].startsWith("Keep the existing navigation"));
        QCOMPARE(kp[0].toObject()["sources"].toArray(), (QJsonArray{1, 40}));
        QVERIFY(texts[1].startsWith("Maria"));
        QCOMPARE(m["open_questions"].toArray().size(), 1);
    }

    void chunksLongMeetingsWithinBudget()
    {
        std::vector<notes::Line> many;
        for (int i = 0; i < 1000; ++i)
            many.push_back({i, i * 5.0, "computer", QString("Sentence number %1 of a very long meeting.").arg(i)});
        const auto parts = notes::chunk(many, [](const QString &s) { return int(s.size() / 4); }, 2000);
        QVERIFY(parts.size() > 3);
        size_t total = 0;
        for (const auto &p : parts) {
            int used = 0;
            for (const auto &l : p)
                used += int(notes::formatLine(l).size() / 4) + 1;
            QVERIFY(used <= 2000);
            total += p.size();
        }
        QCOMPARE(total, many.size());  // nothing lost, nothing repeated
    }

    void validatesAnswers()
    {
        const QJsonObject ok = notes::validateAnswer(
            {{"found", true}, {"answer", "Keep navigation."}, {"sources", QJsonArray{2, 7}}}, 3);
        QVERIFY(ok["found"].toBool());
        QCOMPARE(ok["sources"].toArray(), QJsonArray{2});
        const QJsonObject unsupported = notes::validateAnswer(
            {{"found", true}, {"answer", "Probably yes."}, {"sources", QJsonArray{9}}}, 3);
        QVERIFY(!unsupported["found"].toBool());
    }

    void closesTruncatedAnswers()
    {
        // Cut off in the middle of the second decision: the first stays.
        const QByteArray cut = "{\"summary\": \"Plans.\", \"key_points\": [{\"text\": \"A [b] \\\"c\\\"\", \"sources\": [1]}], "
                               "\"decisions\": [{\"text\": \"Ship\", \"sources\": [2]}, {\"text\": \"Hir";
        const QJsonObject o = QJsonDocument::fromJson(notes::closeTruncatedJson(cut)).object();
        QCOMPARE(o["summary"].toString(), QString("Plans."));
        QCOMPARE(o["key_points"].toArray().size(), 1);
        QCOMPARE(o["key_points"].toArray()[0].toObject()["text"].toString(), QString("A [b] \"c\""));
        QCOMPARE(o["decisions"].toArray().size(), 1);
        QVERIFY(!o.contains("action_items"));
        // Nothing finished yet: nothing to keep.
        QVERIFY(notes::closeTruncatedJson("{\"summary\": \"Pla").isEmpty());
    }

    void validatesCatchUp()
    {
        const QJsonArray points{
            QJsonObject{{"text", "Launch moved to May."}, {"sources", QJsonArray{2, 2, 40}}},
            QJsonObject{{"text", "Made up."}, {"sources", QJsonArray{40}}},  // no real line: dropped
            QJsonObject{{"text", "A."}, {"sources", QJsonArray{1}}},
            QJsonObject{{"text", "B."}, {"sources", QJsonArray{3}}},
            QJsonObject{{"text", "C."}, {"sources", QJsonArray{3}}}};
        const QJsonArray lines{QJsonObject{{"start", 1.0}, {"source", "computer"}, {"text", "Hi, about the budget."}},
                               QJsonObject{{"start", 5.0}, {"source", "microphone"}, {"text", "Can you check?"}},
                               QJsonObject{{"start", 9.0}, {"source", "computer"}, {"text", " Can you send it?"}}};
        const QJsonObject r = notes::validateCatchUp({{"directed", "nobody"},
                                                      {"line", 0},
                                                      {"request", "None."},
                                                      {"your_move", "N/A"},
                                                      {"now", " Budget "},
                                                      {"points", points}},
                                                     lines);
        QCOMPARE(r["now"].toString(), QString("Budget"));
        QCOMPARE(r["directed"].toString(), QString("nobody"));
        QVERIFY(r["asked_you"].toString().isEmpty());
        QVERIFY(r["your_move"].toString().isEmpty());
        QVERIFY(!r.contains("quote"));
        const QJsonArray kept = r["points"].toArray();
        QCOMPARE(kept.size(), 3);  // at most three
        QCOMPARE(kept[0].toObject()["sources"].toArray(), QJsonArray{2});
        QCOMPARE(kept[1].toObject()["text"].toString(), QString("A."));
        // Lines are numbered from 1 and say who spoke.
        const QString prompt = notes::catchUpUserPrompt(
            {QJsonObject{{"start", 65.0}, {"source", "microphone"}, {"text", "Hi  there"}},
             QJsonObject{{"start", 70.0}, {"source", "computer"}, {"text", "Can you send it?"}}});
        QVERIFY(prompt.contains("[1 00:01:05 You] Hi there"));
        QVERIFY(prompt.contains("[2 00:01:10 Others] Can you send it?"));
    }

    // Catch me up only says you were asked something with the line it was
    // said in, said by someone else; anything less is not your task.
    void catchUpNeedsEvidenceForYourTask()
    {
        const QJsonArray lines{QJsonObject{{"start", 61.0}, {"source", "computer"}, {"text", "Sam, can you  send it?"}},
                               QJsonObject{{"start", 65.0}, {"source", "microphone"}, {"text", "Can you send it?"}}};
        auto check = [&](const QJsonObject &raw) { return notes::validateCatchUpUrgent(raw, lines); };
        QJsonObject r = check({{"directed", "you"}, {"line", 1}, {"request", "Send it."}, {"your_move", "Send it."}});
        QCOMPARE(r["directed"].toString(), QString("you"));
        QCOMPARE(r["asked_you"].toString(), QString("Send it."));
        QCOMPARE(r["your_move"].toString(), QString("Send it."));
        QCOMPARE(r["quote"].toString(), QString("Sam, can you send it?"));  // the real line, not the model's words
        QCOMPARE(r["start"].toDouble(), 61.0);
        // No such line: nothing to show for it.
        r = check({{"directed", "you"}, {"line", 9}, {"request", "Send it."}});
        QCOMPARE(r["directed"].toString(), QString("nobody"));
        QVERIFY(r["request"].toString().isEmpty() && !r.contains("quote"));
        // The user's own words are not a request to the user.
        r = check({{"directed", "you"}, {"line", 2}, {"request", "Send it."}, {"your_move", "Send it."}});
        QCOMPARE(r["directed"].toString(), QString("unclear"));
        QVERIFY(r["asked_you"].toString().isEmpty() && r["your_move"].toString().isEmpty());
        // A request with no words is not shown as yours.
        r = check({{"directed", "you"}, {"line", 1}, {"request", "None"}});
        QCOMPARE(r["directed"].toString(), QString("unclear"));
        // Someone else's task: shown with its line, never as your move.
        r = check({{"directed", "someone_else"}, {"line", 1}, {"request", "Sam sends it."}, {"your_move", "Wait."}});
        QCOMPARE(r["directed"].toString(), QString("someone_else"));
        QCOMPARE(r["request"].toString(), QString("Sam sends it."));
        QVERIFY(r["asked_you"].toString().isEmpty() && r["your_move"].toString().isEmpty());
        QCOMPARE(r["line"].toInt(), 1);
        // Anything else counts as nobody.
        QCOMPARE(check({{"directed", "everyone"}, {"line", 1}})["directed"].toString(), QString("nobody"));
    }

    // A point with a number its lines do not say (here a date worked out
    // from "a week before the 18th") shows those lines word for word.
    void catchUpQuotesNumbersItCannotBackUp()
    {
        const QJsonArray lines{
            QJsonObject{{"start", 50.0}, {"source", "computer"}, {"text", "The launch moves to the 19th, not the 12th."}},
            QJsonObject{{"start", 90.0}, {"source", "computer"}, {"text", "Announcement on the 18th, and the press kit a week before."}},
            QJsonObject{{"start", 95.0}, {"source", "computer"}, {"text", "The cheaper one is about twelve hundred for the whole run."}},
            QJsonObject{{"start", 99.0}, {"source", "computer"}, {"text", "We need two thousand and five copies, 3.5 percent spare."}}};
        auto point = [](const QString &text, int line) {
            return QJsonObject{{"text", text}, {"sources", QJsonArray{line}}};
        };
        const QJsonArray kept =
            notes::validateCatchUp({{"directed", "nobody"},
                                    {"points", QJsonArray{point("Press kit on the 11th, announcement on the 18th.", 2),
                                                          point("The cheaper option costs $1,200.", 3),
                                                          point("They need 2005 copies and 3.5% spare.", 4)}}},
                                   lines)["points"]
                .toArray();
        QCOMPARE(kept.size(), 3);
        QCOMPARE(kept[0].toObject()["text"].toString(), QString("Announcement on the 18th, and the press kit a week before."));
        QVERIFY(kept[0].toObject()["quoted"].toBool());
        // Numbers said in words, or as they were said, are kept as written.
        QCOMPARE(kept[1].toObject()["text"].toString(), QString("The cheaper option costs $1,200."));
        QVERIFY(!kept[1].toObject().contains("quoted"));
        QVERIFY(!kept[2].toObject().contains("quoted"));
        // Only the lines it cites count: the 12th is said, but not in line 2.
        const QJsonObject r = notes::validateCatchUp(
            {{"points", QJsonArray{point("Press kit on the 12th.", 2), point("Launch on the 19th.", 1)}}}, lines);
        QVERIFY(r["points"].toArray()[0].toObject()["quoted"].toBool());
        QVERIFY(!r["points"].toArray()[1].toObject().contains("quoted"));
        // A point about something the lines never mention (a small model
        // copying its instructions' example) shows the lines instead; so
        // does a "now" no line is about. Points in other words still count.
        const QJsonArray jfk{
            QJsonObject{{"start", 0.0}, {"source", "computer"}, {"text", "And so my fellow Americans,"}},
            QJsonObject{{"start", 3.0}, {"source", "computer"}, {"text", "ask not what your country can do for you."}}};
        const QJsonObject copied = notes::validateCatchUp(
            {{"directed", "nobody"}, {"now", "The conversation is about discussing the budget."},
             {"points", QJsonArray{point("You ask me to confirm the budget by Friday.", 2),
                                   point("A call to Americans about their country.", 2)}}},
            jfk);
        QCOMPARE(copied["now"].toString(), QString());
        const QJsonArray cp = copied["points"].toArray();
        QCOMPARE(cp[0].toObject()["text"].toString(), QString("ask not what your country can do for you."));
        QVERIFY(cp[0].toObject()["quoted"].toBool());
        QVERIFY(!cp[1].toObject().contains("quoted"));
        QCOMPARE(notes::validateCatchUp({{"now", "Americans and their country."}}, jfk)["now"].toString(),
                 QString("Americans and their country."));
    }

    // What the notes format forces is written by the program, in the
    // model's own layout; wherever the model has a choice, nothing is forced.
    void forcesOnlyWhatTheFormatFixes()
    {
        const notes::JsonShape shape = notes::extractionShape();
        auto f = [&](const QString &t) { return notes::forcedContinuation(t, shape); };
        // Nothing until the model opens a field's name, in its own layout.
        QVERIFY(f("").isEmpty());
        QVERIFY(f("{\n  ").isEmpty());
        QCOMPARE(f("{\n  \""), QString("summary\": \""));
        QVERIFY(f("{\n  \"summary\": \"We met").isEmpty());  // writing text
        QVERIFY(f("{\n  \"summary\": \"We met.\"").isEmpty());
        QVERIFY(f("{\n  \"summary\": \"We met.\",\n  ").isEmpty());
        QCOMPARE(f("{\n  \"summary\": \"We met.\",\n  \""), QString("key_points\":"));
        const QString list = "{\n  \"summary\": \"We met.\",\n  \"key_points\": [";
        QVERIFY(f(list).isEmpty());  // a first point, or none
        QVERIFY(f(list + "\n    {").isEmpty());
        QCOMPARE(f(list + "\n    {\""), QString("text\": \""));
        QCOMPARE(f(list + "{\"text\": \"A \\\"quoted\\\" word.\", \""), QString("sources\":"));
        QVERIFY(f(list + "{\"text\": \"A.\", \"sources\": [5").isEmpty());
        QVERIFY(f(list + "{\"text\": \"A.\", \"sources\": [5]").isEmpty());  // the model closes it
        QCOMPARE(f(list + "], \""), QString("decisions\":"));
        // Tasks: a true/false field, then text again.
        const QString task = "{\"summary\": \"\", \"key_points\": [], \"decisions\": [], \"action_items\": [{\"task\": \"Go\", \"";
        QCOMPARE(f(task), QString("follow_up\":"));
        QVERIFY(f(task + "follow_up\": tru").isEmpty());
        QCOMPARE(f(task + "follow_up\": true, \""), QString("owner\": \""));
        // The end of the answer: the model closes it.
        QVERIFY(f("{\"summary\": \"\", \"key_points\": [], \"decisions\": [], \"action_items\": [], "
                  "\"open_questions\": [], \"dates\": []")
                    .isEmpty());
        // The organising answer: a theme's points are a list of their own.
        const notes::JsonShape synth = notes::synthesisShape();
        QCOMPARE(notes::forcedContinuation("{\"who\": \"A\", \"meeting_type\": \"other\",\n  \"", synth),
                 QString("title\": \""));
        QCOMPARE(notes::forcedContinuation("{\"who\": \"\", \"meeting_type\": \"other\", \"title\": \"\", \"gist\": "
                                           "\"\", \"essentials\": [], \"themes\": [{\"heading\": \"Money\", \"",
                                           synth),
                 QString("points\":"));
    }

    // With the layout fixed ("compact" experiment), the spaces, line breaks
    // and brackets between values are forced too; the model only chooses
    // values and whether a list goes on.
    void compactLayoutForcesTheLayout()
    {
        notes::JsonShape shape = notes::extractionShape();
        shape.compact = true;
        auto f = [&](const QString &t) { return notes::forcedContinuation(t, shape); };
        QVERIFY(f("").isEmpty());
        QCOMPARE(f("{"), QString("\n  \"summary\": \""));
        QCOMPARE(f("{\n "), QString(" \"summary\": \""));  // the model began it
        QVERIFY(f("{\n  \"summary\": \"We met").isEmpty());
        QCOMPARE(f("{\n  \"summary\": \"We met.\""), QString(",\n  \"key_points\": ["));
        QCOMPARE(f("{\n  \"summary\": \"We met.\","), QString("\n  \"key_points\": ["));
        const QString list = "{\n  \"summary\": \"We met.\",\n  \"key_points\": [";
        QVERIFY(f(list).isEmpty());  // a first point, or none
        QCOMPARE(f(list + "\n    {"), QString("\"text\": \""));
        QCOMPARE(f(list + "\n    {\"text\": \"A.\""), QString(", \"sources\": ["));
        QVERIFY(f(list + "\n    {\"text\": \"A.\", \"sources\": [5").isEmpty());
        QCOMPARE(f(list + "\n    {\"text\": \"A.\", \"sources\": [5]"), QString("}"));
        QVERIFY(f(list + "\n    {\"text\": \"A.\", \"sources\": [5]}").isEmpty());  // another, or the end
        QCOMPARE(f(list + "\n"), QString("    {\"text\": \""));  // a first point
        QCOMPARE(f(list + "\n    {\"text\": \"A.\", \"sources\": [5]},"), QString("\n    {\"text\": \""));
        QCOMPARE(f(list + "\n    {\"text\": \"A.\", \"sources\": [5]}\n"), QString("  ]"));
        QVERIFY(f(list + "\n    {\"text\": \"A.\", \"sources\": [5,").isEmpty());  // line numbers: the model's
        QCOMPARE(f(list + "]"), QString(",\n  \"decisions\": ["));
        const QString task = "{\n  \"summary\": \"\",\n  \"key_points\": [],\n  \"decisions\": [],\n  "
                             "\"action_items\": [\n    {\"task\": \"Go\"";
        QCOMPARE(f(task), QString(", \"follow_up\": "));
        QCOMPARE(f(task + ", \"follow_up\": true"), QString(", \"owner\": \""));
        QCOMPARE(f("{\n  \"summary\": \"\",\n  \"key_points\": [],\n  \"decisions\": [],\n  \"action_items\": [],\n  "
                   "\"open_questions\": [],\n  \"dates\": []"),
                 QString("\n}"));
        // Something the layout does not allow: nothing is forced.
        QVERIFY(f("{\n  \"summary\": \"We met.\" ").isEmpty());
    }

    // The urgent part is shown as soon as it is written, before the rest.
    void sectionLineNumbersMapBack()
    {
        std::vector<notes::Line> section = {{340, 0, "computer", "a"}, {342, 1, "computer", "b"}, {343, 2, "microphone", "c"}};
        const auto local = notes::numberedFromZero(section);
        QCOMPARE(local[0].id, 0);
        QCOMPARE(local[2].id, 2);
        QCOMPARE(local[2].text, QString("c"));
        QJsonObject raw{{"summary", "s"},
                        {"key_points", QJsonArray{QJsonObject{{"text", "x"}, {"sources", QJsonArray{0, 2, 9}}}}},
                        {"decisions", QJsonArray{QJsonObject{{"text", "y"}, {"sources", "1-2"}}}}};
        const QJsonObject out = notes::withSectionLineNumbers(raw, section);
        QCOMPARE(out["key_points"].toArray()[0].toObject()["sources"].toArray(), (QJsonArray{340, 343}));
        QCOMPARE(out["decisions"].toArray()[0].toObject()["sources"].toArray(), (QJsonArray{342, 343}));
        QCOMPARE(out["key_points"].toArray()[0].toObject()["text"].toString(), QString("x"));
    }

    void catchUpUrgentPartArrivesFirst()
    {
        const QJsonArray lines{QJsonObject{{"start", 3.0}, {"source", "computer"}, {"text", "Can you send it?"}}};
        QVERIFY(notes::catchUpUrgentSoFar("{\"directed\": \"you\", \"line\": 1, \"request\": \"Send", lines).isEmpty());
        // The word now inside the request is not the start of the next part.
        QVERIFY(notes::catchUpUrgentSoFar("{\"directed\": \"you\", \"line\": 1, \"request\": \"Say \\\"now\\\"", lines)
                    .isEmpty());
        const QJsonObject r = notes::catchUpUrgentSoFar(
            "{\"directed\": \"you\", \"line\": 1, \"request\": \"Send it.\", \"your_move\": \"\", \"now\": \"Bud", lines);
        QCOMPARE(r["directed"].toString(), QString("you"));
        QCOMPARE(r["request"].toString(), QString("Send it."));
        QCOMPARE(r["quote"].toString(), QString("Can you send it?"));
    }
};

QTEST_GUILESS_MAIN(TranscriptTest)
#include "test_transcript.moc"
