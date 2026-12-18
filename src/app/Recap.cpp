// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "app/Recap.h"

#include "app/MeetingStore.h"
#include "app/Tasks.h"
#include "core/Transcript.h"

#include <QHash>
#include <QRegularExpression>

#include <algorithm>
#include <vector>

namespace afterline {

namespace {

template <class K>
QList<QPair<QString, int>> ranked(const QHash<K, int> &counts)
{
    QList<QPair<QString, int>> out;
    for (auto it = counts.begin(); it != counts.end(); ++it)
        if (it.value() > 0)
            out.append({it.key(), it.value()});
    std::sort(out.begin(), out.end(), [](const auto &a, const auto &b) {
        return a.second != b.second ? a.second > b.second : a.first < b.first;
    });
    return out;
}

}  // namespace

QList<QPair<QString, int>> countFillers(const QString &text, const QStringList &ownWords)
{
    // A word only counts when it is clearly padding, judged from where it
    // sits: "um"/"uh" always; others when set off by commas mid-sentence
    // ("it was, like, hard"), piled up against another filler ("so basically,
    // um,"), repeated back to back, or "Like," opening a sentence. Anywhere
    // else the word is taken to mean something (contrast, emphasis,
    // uncertainty, approximation, a transition, a question) and is not
    // counted: when in doubt, it is not a filler.
    struct Kind { QString name; QRegularExpression re; bool always; };
    static const QList<Kind> kinds = [] {
        QList<Kind> k;
        auto add = [&k](const char *name, const char *re, bool always = false) {
            k.append({name, QRegularExpression(re, QRegularExpression::CaseInsensitiveOption), always});
        };
        add("um", R"(\b(um+|umm+|erm+|ehm+)\b)", true);
        add("uh", R"(\b(uh+|uhm+|er+)\b)", true);
        // "Ah"/"eh" are also reactions ("Ah, I see"): only padding by position.
        add("ah", R"(\b(ah+|eh+)\b)");
        add("like", R"(\blike\b)");
        add("you know", R"(\byou know\b)");
        add("I mean", R"(\bI mean\b)");
        add("basically", R"(\bbasically\b)");
        add("literally", R"(\bliterally\b)");
        add("actually", R"(\bactually\b)");
        add("honestly", R"(\bhonestly\b)");
        add("kind of", R"(\b(kind|sort) of\b)");
        add("I guess", R"(\bI guess\b)");
        add("so yeah", R"(\bso,? yeah\b)");
        return k;
    }();
    struct Hit { int start, end; QString name; bool always; bool own; };
    QHash<QString, int> counts;
    static const QRegularExpression sentenceEnd(R"([.!?]+)");
    static const QRegularExpression onlyJoin(R"(^[\s,;]*$)");
    static const QRegularExpression knowNotFiller(R"(\b(do|did|does|don't|didn't|if|as|you)\s*$)",
                                                  QRegularExpression::CaseInsensitiveOption);
    // "Uh-huh", "mm-hmm", "uh-uh": a yes or a no, not hesitation, however the
    // recogniser spells it ("Uhhuh", "Uh huh", "Uh, huh", "Uh... huh",
    // "Uh-hum", "Mhm"). They become a plain "yes" before anything is counted.
    static const QRegularExpression answer(
        R"(\b(uh[-\s,.…]*huh+|uh[-\s]*hu+m*|uh[-\s]*hm+|uh-?uh|nuh[-\s]*uh|um+[-\s]*hm+|um+[-\s]*hum|m+[-\s]*hm+|hm+[-\s]*m+)\b)",
        QRegularExpression::CaseInsensitiveOption);
    const QString plain = QString(text).replace(answer, QStringLiteral("yes"));
    int from = 0;
    while (from < plain.size()) {
        const auto end = sentenceEnd.match(plain, from);
        const int stop = end.hasMatch() ? end.capturedEnd() : int(plain.size());
        const QString sentence = plain.mid(from, stop - from);
        from = stop;

        // A sentence that is only "Uh." or "Um." has nothing to put off: it is
        // a reply sound ("uh-huh" cut short by the recogniser) or trailing off.
        static const QRegularExpression onlySound(R"(^[\s,.!?…-]*((uh+|um+|hm+|mm+|ah+|er+)[\s,.!?…-]*)+$)",
                                                  QRegularExpression::CaseInsensitiveOption);
        if (onlySound.match(sentence).hasMatch())
            continue;
        QList<Hit> hits;
        for (const auto &k : kinds) {
            auto it = k.re.globalMatch(sentence);
            while (it.hasNext()) {
                const auto m = it.next();
                if (k.name == "you know" && knowNotFiller.match(sentence.left(int(m.capturedStart()))).hasMatch())
                    continue;  // "do you know", "as you know", "if you know"
                hits.append({int(m.capturedStart()), int(m.capturedEnd()), k.name, k.always, false});
            }
        }
        for (const QString &w : ownWords) {
            const QString word = w.trimmed();
            if (word.isEmpty())
                continue;
            const QRegularExpression re("\\b" + QRegularExpression::escape(word) + "\\b",
                                        QRegularExpression::CaseInsensitiveOption);
            auto it = re.globalMatch(sentence);
            while (it.hasNext()) {
                const auto m = it.next();
                hits.append({int(m.capturedStart()), int(m.capturedEnd()), word.toLower(), true, true});
            }
        }
        std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.start < b.start; });
        // Overlaps ("kind of" inside an own word, ...): keep the first.
        QList<Hit> clean;
        for (const Hit &h : hits)
            if (clean.isEmpty() || h.start >= clean.last().end)
                clean.append(h);

        auto before = [&](const Hit &h) { return sentence.left(h.start); };
        auto after = [&](const Hit &h) { return sentence.mid(h.end); };
        for (int i = 0; i < clean.size(); ++i) {
            const Hit &h = clean[i];
            bool counts_ = h.always;
            const QString pre = before(h), post = after(h);
            const bool atStart = pre.trimmed().isEmpty();
            const bool commaBefore = pre.trimmed().endsWith(',');
            const bool commaAfter = post.startsWith(',') || post.trimmed().startsWith(',');
            // "Like" before an amount is an estimate ("it took, like, five
            // minutes"), not padding.
            static const QRegularExpression amount(
                R"(^[\s,]*(\d|a few\b|a couple\b|an? (hour|minute|second|day|week|month|year|dozen|hundred|thousand)\b|half\b|(one|two|three|four|five|six|seven|eight|nine|ten|eleven|twelve|fifteen|twenty|thirty|forty|fifty|sixty|a hundred|hundreds|thousands)\b))",
                QRegularExpression::CaseInsensitiveOption);
            if (h.name == "like" && amount.match(post).hasMatch()) {
                counts_ = false;
                continue;
            }
            // Set off by commas in the middle of a sentence.
            if (!counts_ && !atStart && commaBefore && commaAfter)
                counts_ = true;
            // "Like," opening a sentence.
            if (!counts_ && atStart && h.name == "like" && commaAfter)
                counts_ = true;
            // Piled up against another filler, or repeated back to back.
            // Joined by a comma ("basically, um,"), or right next to each other
            // when one is "um"/"uh" or it is the same word twice. Not "kind of
            // like a car", which is a comparison.
            auto joined = [&](int a, int b) {
                const QString gap = sentence.mid(clean[a].end, clean[b].start - clean[a].end);
                if (!onlyJoin.match(gap).hasMatch())
                    return false;
                return gap.contains(',') || (clean[a].always && !clean[a].own) ||
                       (clean[b].always && !clean[b].own) || clean[a].name == clean[b].name;
            };
            if (!counts_ && i > 0 && joined(i - 1, i))
                counts_ = true;
            if (!counts_ && i + 1 < clean.size() && joined(i, i + 1))
                counts_ = true;
            if (counts_)
                counts[h.name]++;
        }
    }
    return ranked(counts);
}

QList<QPair<QString, int>> habitualTags(const QString &text)
{
    // A tag question ("..., right?") is a habit, not a real question, when it
    // ends sentence after sentence: a fifth of everything said, or at least 5
    // in any stretch of 40 sentences (one speaker's habit inside a long event
    // with many speakers). An occasional "Friday, right?" is a real question.
    constexpr int kWindow = 40, kInWindow = 5;
    static const QRegularExpression sentenceRe(R"([^.!?]*[.!?]+)");
    QStringList sentences;
    auto sit = sentenceRe.globalMatch(text);
    while (sit.hasNext())
        sentences << sit.next().captured(0);
    const int sentenceCount = int(sentences.size());
    struct Tag { const char *name; QRegularExpression re; };
    static const QList<Tag> tags = [] {
        QList<Tag> t;
        auto add = [&t](const char *name, const char *re) {
            t.append({name, QRegularExpression(re, QRegularExpression::CaseInsensitiveOption)});
        };
        add("right?", R"(,\s*right\s*\?+\s*$)");
        add("you know?", R"(,\s*you know\s*\?+\s*$)");
        add("yeah?", R"(,\s*yeah\s*\?+\s*$)");
        add("okay?", R"(,\s*ok(ay)?\s*\?+\s*$)");
        return t;
    }();
    QHash<QString, int> counts;
    for (const auto &tag : tags) {
        std::vector<char> hit(size_t(sentenceCount), 0);
        int n = 0;
        for (int i = 0; i < sentenceCount; ++i)
            if (tag.re.match(sentences[i]).hasMatch()) {
                hit[size_t(i)] = 1;
                ++n;
            }
        if (n < 3)
            continue;
        if (n * 5 >= sentenceCount) {
            counts[tag.name] = n;
            continue;
        }
        // Dense stretches: count each tag in any window that is a habit.
        std::vector<char> counted(size_t(sentenceCount), 0);
        int inWindow = 0;
        for (int i = 0; i < sentenceCount; ++i) {
            inWindow += hit[size_t(i)];
            if (i >= kWindow)
                inWindow -= hit[size_t(i - kWindow)];
            if (inWindow >= kInWindow)
                for (int j = std::max(0, i - kWindow + 1); j <= i; ++j)
                    counted[size_t(j)] |= hit[size_t(j)];
        }
        const int habit = int(std::count(counted.begin(), counted.end(), 1));
        if (habit > 0)
            counts[tag.name] = habit;
    }
    return ranked(counts);
}

// Each segment's text for counting fillers, with a reply sound the
// recogniser split over two segments ("Uh-" | "huh.") put back together, so
// its "uh" is not counted on its own.
QStringList fillerTexts(const Transcript &t)
{
    static const QRegularExpression tail(R"((^|[^\w])(uh+|um+|m+)[-\s,.…]*$)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression head(R"(^[-\s,.…]*(huh+|hu+m*|hm+)\b)", QRegularExpression::CaseInsensitiveOption);
    QStringList texts;
    for (const auto &s : t.segments)
        texts << s.text;
    for (int i = 0; i < texts.size(); ++i) {
        int j = i + 1;
        while (j < texts.size() && t.segments[j].source != t.segments[i].source)
            ++j;
        if (j >= texts.size())
            continue;
        const auto a = tail.match(texts[i]);
        const auto b = head.match(texts[j]);
        if (a.hasMatch() && b.hasMatch()) {
            texts[i] = texts[i].left(a.capturedStart(2)) + QStringLiteral("yes");
            texts[j] = texts[j].mid(b.capturedEnd());
        }
    }
    return texts;
}

QPair<FillerSummary, FillerSummary> meetingFillers(const Transcript &t, const QStringList &ownWords)
{
    FillerSummary you, others;
    QHash<QString, int> youWords, otherWords;
    QString youText, otherText;
    const QStringList texts = fillerTexts(t);
    for (int i = 0; i < t.segments.size(); ++i) {
        const auto &s = t.segments[i];
        const bool mine = s.source == "microphone";
        (mine ? youText : otherText) += s.text + ' ';
        FillerSummary &side = mine ? you : others;
        side.minutes += std::max(0.0, s.end - s.start) / 60.0;
        for (const auto &[word, n] : countFillers(texts[i], ownWords)) {
            (mine ? youWords : otherWords)[word] += n;
            side.total += n;
        }
    }
    // Habits that only show over the whole meeting.
    for (const auto &[tag, n] : habitualTags(youText)) {
        youWords[tag] += n;
        you.total += n;
    }
    for (const auto &[tag, n] : habitualTags(otherText)) {
        otherWords[tag] += n;
        others.total += n;
    }
    you.words = ranked(youWords);
    others.words = ranked(otherWords);
    return {you, others};
}

Recap computeRecap(const MeetingStore &store, int year, const QStringList &ownFillers)
{
    Recap r;
    r.year = year;
    QHash<int, double> weekday;
    QHash<QDate, double> perDay;
    QHash<QString, int> sources, folders, fillers, othersFillers;
    int othersFillerTotal = 0;
    double monthSpoke[12] = {}, monthFillers[12] = {};
    bool firstMeeting = true;
    QStringList ids;
    int perMonth[12] = {};
    for (const MeetingInfo &m : store.list()) {
        const QDateTime local = m.created.toLocalTime();
        if (m.state != "recording" && m.duration >= 30) {
            r.meetingsSinceFirst++;
            if (!r.firstMeetingDate.isValid() || local.date() < r.firstMeetingDate) {
                r.firstMeetingDate = local.date();
                r.firstMeetingTitle = m.title;
            }
        }
        if (local.date().year() != year || m.state == "recording" || m.duration < 30)
            continue;
        ids << m.id;
        r.meetings++;
        const double minutes = m.duration / 60.0;
        r.minutes += minutes;
        weekday[local.date().dayOfWeek()] += minutes;
        perDay[local.date()] += minutes;
        if (minutes > r.longestMeetingMinutes) {
            r.longestMeetingMinutes = minutes;
            r.longestMeetingTitle = m.title;
        }
        perMonth[local.date().month() - 1]++;
        const QTime start = local.time(), end = local.addSecs(qint64(m.duration)).time();
        if (!r.earliestStart.isValid() || start < r.earliestStart)
            r.earliestStart = start;
        if (local.addSecs(qint64(m.duration)).date() == local.date() && (!r.latestEnd.isValid() || end > r.latestEnd))
            r.latestEnd = end;
        if (!m.sourceLabel.isEmpty())
            sources[m.sourceLabel]++;
        if (!m.folder.isEmpty())
            folders[m.folder]++;

        Transcript t;
        if (!m.hasTranscript() || !t.load(m.path("transcript.json")))
            continue;
        double meetingSpoke = 0;
        int meetingFillers = 0;
        QString youText, otherText;
        const QStringList texts = fillerTexts(t);
        for (int i = 0; i < t.segments.size(); ++i) {
            const auto &s = t.segments[i];
            const double len = std::max(0.0, s.end - s.start) / 60.0;
            r.words += s.text.split(QChar(' '), Qt::SkipEmptyParts).size();
            (s.source == "microphone" ? youText : otherText) += s.text + ' ';
            if (s.source == "microphone") {
                r.youSpokeMinutes += len;
                meetingSpoke += len;
                for (const auto &[word, n] : countFillers(texts[i], ownFillers)) {
                    fillers[word] += n;
                    meetingFillers += n;
                }
            } else {
                r.othersSpokeMinutes += len;
                for (const auto &[word, n] : countFillers(texts[i], ownFillers)) {
                    othersFillers[word] += n;
                    othersFillerTotal += n;
                }
            }
        }
        for (const auto &[tag, n] : habitualTags(youText)) {
            fillers[tag] += n;
            meetingFillers += n;
        }
        for (const auto &[tag, n] : habitualTags(otherText)) {
            othersFillers[tag] += n;
            othersFillerTotal += n;
        }
        const int month = local.date().month() - 1;
        monthSpoke[month] += meetingSpoke;
        monthFillers[month] += meetingFillers;
        if (meetingSpoke >= 2) {
            const double rate = meetingFillers / meetingSpoke;
            if (firstMeeting || rate < r.cleanestRate) {
                r.cleanestRate = rate;
                r.cleanestMeeting = m.title;
            }
            if (firstMeeting || rate > r.wordiestRate) {
                r.wordiestRate = rate;
                r.wordiestMeeting = m.title;
            }
            firstMeeting = false;
        }
    }
    for (int i = 0; i < 12; ++i)
        if (perMonth[i] > r.busiestMonthMeetings) {
            r.busiestMonthMeetings = perMonth[i];
            r.busiestMonth = i + 1;
        }
    double halfSpoke[2] = {}, halfFillers[2] = {};
    for (int i = 0; i < 12; ++i) {
        r.fillerRateByMonth << (monthSpoke[i] >= 3 ? monthFillers[i] / monthSpoke[i] : -1.0);
        halfSpoke[i / 6] += monthSpoke[i];
        halfFillers[i / 6] += monthFillers[i];
    }
    if (halfSpoke[0] >= 10 && halfSpoke[1] >= 10 && halfFillers[0] > 0) {
        const double before = halfFillers[0] / halfSpoke[0], after = halfFillers[1] / halfSpoke[1];
        r.hasFillerTrend = true;
        r.fillerTrendPercent = 100.0 * (after - before) / before;
    }
    if (r.cleanestMeeting == r.wordiestMeeting)
        r.cleanestMeeting.clear(), r.wordiestMeeting.clear();
    if (r.meetings == 0)
        return r;

    double best = -1;
    for (auto it = weekday.begin(); it != weekday.end(); ++it)
        if (it.value() > best) {
            best = it.value();
            r.busiestWeekday = it.key();
        }
    for (auto it = perDay.begin(); it != perDay.end(); ++it)
        if (it.value() > r.longestDayMinutes) {
            r.longestDayMinutes = it.value();
            r.longestDay = it.key();
        }
    r.sources = ranked(sources);
    const auto topFolders = ranked(folders);
    if (!topFolders.isEmpty()) {
        r.topFolder = topFolders.first().first;
        r.topFolderMeetings = topFolders.first().second;
    }
    r.fillers = ranked(fillers);
    r.othersFillers = ranked(othersFillers);
    if (r.othersSpokeMinutes > 0.5)
        r.othersFillersPerMinute = othersFillerTotal / r.othersSpokeMinutes;
    for (const auto &f : r.fillers)
        r.fillerTotal += f.second;
    if (r.youSpokeMinutes > 0.5)
        r.fillersPerMinute = r.fillerTotal / r.youSpokeMinutes;

    for (const TaskItem &t : collectTasks(store, true, ids)) {
        r.tasksMine++;
        r.tasksDone += t.done ? 1 : 0;
    }
    return r;
}

}  // namespace afterline
