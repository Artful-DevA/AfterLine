// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "core/Notes.h"

#include "core/Json.h"
#include "core/Transcript.h"

#include <QDir>
#include <QFileInfo>

#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>

#include <algorithm>

namespace afterline {

namespace {

QString tr(const char *s) { return QCoreApplication::translate("Notes", s); }

QString stamp(const QJsonObject &item, bool links)
{
    const double t = item["start"].toDouble(-1);
    if (t < 0)
        return {};
    return links ? QString(" [%1](%2)").arg(formatTime(t), timeLink(t)) : QString(" (%1)").arg(formatTime(t));
}

QString escape(QString s)
{
    // Keep model text from turning into Markdown structure.
    s.replace('\\', "\\\\");
    for (const char *c : {"*", "_", "`", "[", "]", "#"})
        s.replace(c, QString("\\") + c);
    return s.simplified();
}

}  // namespace

int MeetingNotes::actionItemCount() const { return data["action_items"].toArray().size(); }

MeetingNotes loadNotes(const QString &path)
{
    MeetingNotes n{readJsonFile(path)};
    // Moments marked while recording live next to the notes (marks.json);
    // each gets what was said just before it, from the transcript.
    const QDir dir = QFileInfo(path).dir();
    const QJsonArray marks = readJsonFile(dir.filePath("marks.json"))["marks"].toArray();
    if (!n.isEmpty() && !marks.isEmpty()) {
        Transcript t;
        t.load(dir.filePath("transcript.json"));
        n.data["marks"] = quoteMarks(marks, t);
    }
    return n;
}

QJsonArray quoteMarks(const QJsonArray &marks, const Transcript &transcript)
{
    QJsonArray out;
    for (const auto v : marks) {
        QJsonObject m = v.toObject();
        const double at = m["t"].toDouble();
        // You press it right after hearing something: the last line or two
        // said up to then (started at most 25 s before).
        QVector<const TranscriptSegment *> near;
        for (const auto &s : transcript.segments)
            if (s.start <= at + 2 && s.end >= at - 25)
                near << &s;
        if (near.size() > 2)
            near = near.mid(near.size() - 2);
        QStringList said;
        for (const auto *s : near)
            said << s->text.trimmed();
        const double from = near.isEmpty() ? at : near.first()->start;
        QString quote = said.join(' ').simplified();
        if (quote.size() > 240)
            quote = "…" + quote.right(239).section(' ', 1);
        m["quote"] = quote;
        m["start"] = from;
        out << m;
    }
    return out;
}

QString timeLink(double seconds) { return QString("afterline:t=%1").arg(seconds, 0, 'f', 2); }

double parseTimeLink(const QString &url)
{
    if (!url.startsWith("afterline:t="))
        return -1;
    bool ok = false;
    const double t = url.mid(12).toDouble(&ok);
    return ok ? t : -1;
}

QString withoutTimeLinks(const QString &markdown)
{
    static const QRegularExpression link(R"(\[([^\]]*)\]\(afterline:t=[0-9.]+\))");
    static const QRegularExpression run(
        R"(\[[^\]]*\]\(afterline:t=[0-9.]+\)(\s*·\s*\[[^\]]*\]\(afterline:t=[0-9.]+\))*)");
    QString out;
    int from = 0;
    for (auto it = run.globalMatch(markdown); it.hasNext();) {
        const auto m = it.next();
        QStringList times;
        for (auto l = link.globalMatch(m.captured(0)); l.hasNext();)
            times << l.next().captured(1);
        out += markdown.mid(from, m.capturedStart() - from) + "(" + times.join(", ") + ")";
        from = int(m.capturedEnd());
    }
    return out + markdown.mid(from);
}

QSet<QString> loadDoneTasks(const QString &path)
{
    QSet<QString> done;
    for (const auto v : readJsonFile(path)["done"].toArray())
        done.insert(v.toString());
    return done;
}

bool saveDoneTasks(const QString &path, const QSet<QString> &done)
{
    QStringList list(done.begin(), done.end());
    list.sort();
    QJsonObject o = readJsonFile(path);  // keeps what else is kept there
    o["done"] = QJsonArray::fromStringList(list);
    return writeJsonFile(path, o);
}

QStringList tasksDoneDuringMeeting(const MeetingNotes &notes, const Transcript &transcript)
{
    using RE = QRegularExpression;
    const auto ci = RE::CaseInsensitiveOption;
    // What kind of task it is, and how its completion is said out loud.
    static const RE sendTask(R"(\b(send|e-?mail|share|forward|post|drop|paste|message|text|dm|link)\b)", ci);
    static const RE bookTask(R"(\b(book|schedule|set up|invite|calendar|reserve)\b)", ci);
    static const RE makeTask(R"(\b(add|create|update|fix|upload|change|edit|write|make|put|move|rename|assign|file)\b)", ci);
    static const QString who = R"(\b(i|i've|i have|we|we've|we have|just|already)\s+(just\s+|already\s+)?)";
    static const RE sendDone(who + R"((sent|shared|posted|dropped|e-?mailed|forwarded|pasted|messaged|texted)\b|)"
                             R"(\b(it'?s|that'?s|they'?re|the link'?s|link is)\s+(now\s+)?in (the|your) (chat|inbox|email)\b|)"
                             R"(\bcheck (the chat|your (e-?mail|inbox|messages|dms?))\b)", ci);
    static const RE bookDone(who + R"((booked|scheduled|invited|reserved|sent (you )?(the|an) invite|set (it|that) up)\b|)"
                             R"(\b(it'?s|that'?s)\s+(now\s+)?(in|on) (the|your) calendar\b)", ci);
    static const RE makeDone(who + R"((added|created|updated|fixed|uploaded|changed|edited|written|made|put|moved|renamed|assigned|filed)\b)", ci);
    static const RE anyDone(R"(\b(all done|that'?s done|it'?s done|done and done)\b|^\W*done\W*$)", ci);
    // Not a completion: a negation, or something done before the meeting.
    static const RE notDone(R"(\b(not|never)\b|n't\b|\b(yesterday|last (week|night|time|month)|earlier today|this morning|before the (call|meeting))\b)", ci);
    static const RE promise(R"(\b(i'?ll|i will|we'?ll|we will|let me|i can|i'?m going to|i'?m gonna|going to|will do)\b)", ci);
    static const RE sentenceEnd(R"((?<=[.!?])\s+)");

    bool hasMic = false;
    for (const auto &s : transcript.segments)
        hasMic |= s.source == "microphone";
    QStringList out;
    for (const auto v : notes.data["action_items"].toArray()) {
        const QJsonObject o = v.toObject();
        const QString task = o["task"].toString();
        const double start = o["start"].toDouble(-1);
        if (task.isEmpty() || start < 0)
            continue;
        QList<const RE *> done{&anyDone};
        if (sendTask.match(task).hasMatch())
            done << &sendDone;
        if (bookTask.match(task).hasMatch())
            done << &bookDone;
        if (makeTask.match(task).hasMatch())
            done << &makeDone;
        // Whose words count: the owner's side of the call.
        const QString owner = o["owner"].toString();
        const bool you = owner.compare("You", Qt::CaseInsensitive) == 0;
        bool found = false;
        for (const auto &s : transcript.segments) {
            if (found || s.end <= start || s.start > start + 15 * 60)
                continue;
            if (hasMic && !owner.isEmpty() && (s.source == "microphone") != you)
                continue;
            QStringList sentences = s.text.split(sentenceEnd, Qt::SkipEmptyParts);
            // In the segment where it was promised, only what comes after the promise.
            if (s.start <= start) {
                int i = 0;
                while (i < sentences.size() && !promise.match(sentences[i]).hasMatch())
                    ++i;
                sentences = sentences.mid(i + 1);
            }
            for (const QString &sentence : sentences) {
                if (sentence.trimmed().endsWith('?') || notDone.match(sentence).hasMatch() ||
                    promise.match(sentence).hasMatch())
                    continue;
                for (const RE *re : done)
                    found |= re->match(sentence).hasMatch();
                if (found)
                    break;
            }
        }
        if (found)
            out << task;
    }
    return out;
}

QString meetingTypeName(const QString &type)
{
    static const QHash<QString, const char *> names = {
        {"team_meeting", "Team meeting"}, {"one_on_one", "One-on-one"}, {"planning", "Planning"},
        {"status_update", "Status update"}, {"feedback_session", "Feedback session"}, {"sales_call", "Sales call"}, {"customer_call", "Customer call"},
        {"interview", "Interview"}, {"workshop", "Workshop"}, {"brainstorm", "Brainstorm"},
        {"lecture", "Lecture"}, {"webinar", "Webinar"},
    };
    const char *n = names.value(type, nullptr);
    return n ? tr(n) : QString();
}

int detailedPointCount(const MeetingNotes &notes) { return notes.data["key_points"].toArray().size(); }

namespace {

// Notes written by 0.2.5 can contain fact ids the model typed into the text
// ("(refs: K15, A5)"); they are not shown.
QString withoutIds(const QString &text)
{
    static const QRegularExpression ids(
        R"(\s*[\(\[]\s*(?:(?:refs?|ids?|sources?|see)\s*:?\s*)?[KDAQT]\d{1,3}(?:\s*[,;/&]\s*(?:and\s+)?[KDAQT]\d{1,3})*\s*[\)\]])"
        R"(|\s*\b(?:refs?|sources?)\s*:\s*[KDAQT]\d{1,3}(?:\s*[,;/]\s*[KDAQT]\d{1,3})*)",
        QRegularExpression::CaseInsensitiveOption);
    QString t = text;
    t.remove(ids);
    return t.trimmed();
}

// " [1:20](…) · [4:05](…)" for every moment a point comes from (at most 3).
QString stamps(const QJsonObject &item, bool links)
{
    QJsonArray times = item["times"].toArray();
    if (times.isEmpty())
        return stamp(item, links);
    QStringList out;
    for (int i = 0; i < times.size() && i < 3; ++i) {
        const double t = times[i].toDouble(-1);
        if (t >= 0)
            out << (links ? QString("[%1](%2)").arg(formatTime(t), timeLink(t)) : formatTime(t));
    }
    if (out.isEmpty())
        return {};
    return links ? " " + out.join(" · ") : " (" + out.join(", ") + ")";
}

QString taskLine(const QJsonObject &o, bool links, const QSet<QString> &done)
{
    QString s = (done.contains(o["task"].toString()) ? "- [x] " : "- [ ] ") + escape(o["task"].toString());
    QString owner = o["owner"].toString();
    if (owner.compare("you", Qt::CaseInsensitive) == 0)
        owner = tr("You");
    const QString due = o["due"].toString();
    if (!owner.isEmpty())
        s += " — **" + escape(owner) + "**";
    if (!due.isEmpty())
        s += " · " + tr("due") + " " + escape(due);
    return s + stamp(o, links);
}

// Decisions, next steps, open questions and dates: only those that exist.
void appendStructured(QString &md, const QJsonObject &d, bool links, const QSet<QString> &done, bool showEmpty)
{
    auto section = [&](const char *key, const QString &title, const QString &none, auto line) {
        const QJsonArray items = d[key].toArray();
        if (items.isEmpty() && !showEmpty)
            return;
        md += "## " + title + "\n\n";
        if (items.isEmpty()) {
            md += "_" + none + "_\n\n";
            return;
        }
        for (const auto v : items)
            md += line(v.toObject()) + "\n";
        md += "\n";
    };
    section("decisions", tr("Decisions"), tr("No decisions were recorded."),
            [&](const QJsonObject &o) { return "- " + escape(o["text"].toString()) + stamp(o, links); });
    section("action_items", showEmpty ? tr("Action items") : tr("Next steps"), tr("No action items were mentioned."),
            [&](const QJsonObject &o) { return taskLine(o, links, done); });
    section("open_questions", tr("Open questions"), tr("None."),
            [&](const QJsonObject &o) { return "- " + escape(o["text"].toString()) + stamp(o, links); });
    section("dates", tr("Important dates"), tr("No dates were mentioned."), [&](const QJsonObject &o) {
        QString s = "- **" + escape(o["date"].toString()) + "**";
        if (!o["text"].toString().isEmpty())
            s += " — " + escape(o["text"].toString());
        return s + stamp(o, links);
    });
}

}  // namespace

QString detailedNotesMarkdown(const MeetingNotes &notes, bool links)
{
    const QJsonObject &d = notes.data;
    QString md = "## " + tr("Detailed notes") + "\n\n";
    QJsonArray points = d["key_points"].toArray();
    QList<QJsonObject> sorted;
    for (const auto v : points)
        sorted << v.toObject();
    std::stable_sort(sorted.begin(), sorted.end(), [](const QJsonObject &a, const QJsonObject &b) {
        return a["start"].toDouble(-1) < b["start"].toDouble(-1);
    });
    const QJsonArray parts = d["parts"].toArray();
    int next = 0;
    for (int i = 0; i < parts.size(); ++i) {
        const QJsonObject part = parts[i].toObject();
        const double end = i + 1 < parts.size() ? parts[i + 1].toObject()["start"].toDouble() : 1e12;
        if (parts.size() > 1)
            md += "### " + tr("From %1").arg(formatTime(part["start"].toDouble())) + "\n\n";
        if (!part["summary"].toString().isEmpty())
            md += "_" + escape(part["summary"].toString()) + "_\n\n";
        for (; next < sorted.size() && sorted[next]["start"].toDouble(-1) < end; ++next)
            md += "- " + escape(sorted[next]["text"].toString()) + stamp(sorted[next], links) + "\n";
        md += "\n";
    }
    for (; next < sorted.size(); ++next)
        md += "- " + escape(sorted[next]["text"].toString()) + stamp(sorted[next], links) + "\n";
    return md;
}

// "You marked": the moments marked while recording, first after the gist,
// each with your note and what was said.
static QString marksSection(const QJsonObject &d, bool links)
{
    const QJsonArray marks = d["marks"].toArray();
    if (marks.isEmpty())
        return {};
    QString md = "## " + tr("You marked") + "\n\n";
    for (const auto v : marks) {
        const QJsonObject m = v.toObject();
        const QString note = m["note"].toString().trimmed();
        const QString quote = m["quote"].toString();
        QStringList parts;
        if (!note.isEmpty())
            parts << "**" + escape(note) + "**";
        if (!quote.isEmpty())
            parts << "“" + escape(quote) + "”";
        if (parts.isEmpty())
            parts << tr("A moment you marked");
        const double t = m["start"].toDouble(m["t"].toDouble());
        md += "- " + parts.join(" — ") +
              (links ? QString(" [%1](%2)").arg(formatTime(t), timeLink(t)) : QString(" (%1)").arg(formatTime(t))) + "\n";
    }
    return md + "\n";
}

QString briefNotesToMarkdown(const MeetingNotes &notes, bool links, const QSet<QString> &done, int *hidden)
{
    const QJsonObject &d = notes.data;
    int left = 0;
    QString md;
    // A list, at most `cap` items; the rest counted as left out.
    auto list = [&](const QJsonArray &items, int cap, auto line) {
        QString out;
        for (int i = 0; i < items.size(); ++i) {
            if (i >= cap) {
                left += int(items.size()) - cap;
                break;
            }
            out += line(items[i].toObject()) + "\n";
        }
        return out;
    };
    auto plain = [&](const QJsonObject &o) {
        return "- " + escape(withoutIds(o["text"].toString())) + stamps(o, links);
    };
    auto section = [&](const QString &title, const QJsonArray &items, int cap, auto line) {
        if (items.isEmpty())
            return;
        md += "## " + title + "\n\n" + list(items, cap, line) + "\n";
    };

    const QJsonArray themes = d["themes"].toArray();
    const QString type = meetingTypeName(d["meeting_type"].toString());
    const QString gist = withoutIds(d["gist"].toString(d["summary"].toString()));
    if (!gist.isEmpty())
        md += (type.isEmpty() || themes.isEmpty() ? QString() : "**" + type + "** · ") + escape(gist) + "\n\n";
    md += marksSection(d, links);
    if (!themes.isEmpty())
        section(tr("Essentials"), d["essentials"].toArray(), 5, plain);
    section(tr("Decisions"), d["decisions"].toArray(), 4, plain);
    section(tr("Next steps"), d["action_items"].toArray(), 5,
            [&](const QJsonObject &o) { return taskLine(o, links, done); });
    if (!themes.isEmpty()) {
        // A few points per theme; "Also discussed" and stray figures stay in
        // the full notes.
        int shown = 0;
        for (const auto v : themes) {
            const QJsonObject t = v.toObject();
            const QJsonArray points = t["points"].toArray();
            if (t["rest"].toBool() || t["figures"].toBool() || shown >= 3) {
                left += int(points.size());
                continue;
            }
            ++shown;
            section(escape(t["heading"].toString()), points, 2, plain);
        }
    } else {
        // Notes from before the synthesis pass: the most important points.
        section(tr("Key points"), d["key_points"].toArray(), 6, plain);
    }
    section(tr("Open questions"), d["open_questions"].toArray(), 2, plain);
    // Dates are in the full notes (the ones that matter are usually in the
    // essentials and next steps already).
    left += int(d["dates"].toArray().size());
    if (hidden)
        *hidden = left;
    return md;
}

QString notesToMarkdown(const MeetingNotes &notes, bool links, const QSet<QString> &done, bool details)
{
    const QJsonObject &d = notes.data;
    QString md;
    const QJsonArray themes = d["themes"].toArray();
    if (themes.isEmpty()) {
        // Notes from before the synthesis pass.
        md += "## " + tr("Summary") + "\n\n";
        md += d["summary"].toString().isEmpty() ? "_" + tr("No summary.") + "_\n\n" : escape(d["summary"].toString()) + "\n\n";
        md += marksSection(d, links);
        const QJsonArray points = d["key_points"].toArray();
        if (!points.isEmpty()) {
            md += "## " + tr("Key points") + "\n\n";
            for (const auto v : points)
                md += "- " + escape(v.toObject()["text"].toString()) + stamp(v.toObject(), links) + "\n";
            md += "\n";
        }
        appendStructured(md, d, links, done, false);
        return md;
    }

    // 1. In 30 seconds: what this was and what is worth remembering.
    const QString type = meetingTypeName(d["meeting_type"].toString());
    const QString gist = withoutIds(d["gist"].toString(d["summary"].toString()));
    if (!gist.isEmpty())
        md += (type.isEmpty() ? QString() : "**" + type + "** · ") + escape(gist) + "\n\n";
    md += marksSection(d, links);
    const QJsonArray essentials = d["essentials"].toArray();
    if (!essentials.isEmpty()) {
        md += "## " + tr("Essentials") + "\n\n";
        for (const auto v : essentials)
            md += "- " + escape(withoutIds(v.toObject()["text"].toString())) + stamps(v.toObject(), links) + "\n";
        md += "\n";
    }

    // 2. The notes, by theme.
    for (const auto v : themes) {
        const QJsonObject t = v.toObject();
        const QString heading = t["rest"].toBool()      ? tr("Also discussed")
                                : t["figures"].toBool() ? tr("Other figures mentioned")
                                                        : t["heading"].toString();
        md += "## " + escape(heading) + "\n\n";
        for (const auto p : t["points"].toArray())
            md += "- " + escape(withoutIds(p.toObject()["text"].toString())) + stamps(p.toObject(), links) + "\n";
        md += "\n";
    }
    appendStructured(md, d, links, done, false);

    // 3. Everything, in order, with timestamps.
    if (details)
        md += detailedNotesMarkdown(notes, links);
    return md;
}

}  // namespace afterline
