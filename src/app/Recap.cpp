// SPDX-License-Identifier: MIT
#include "app/Recap.h"

#include "app/MeetingStore.h"
#include "app/Tasks.h"
#include "core/Transcript.h"

#include <QHash>
#include <QRegularExpression>

#include <algorithm>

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

QList<QPair<QString, int>> countFillers(const QString &text)
{
    // Speech recognition drops many "um"s and "uh"s, but keeps these. "like"
    // only counts where it is clearly filler ("it was, like, huge"; "like,
    // honestly"), not "I like it" or "looks like rain".
    static const QList<QPair<QString, QRegularExpression>> patterns = [] {
        QList<QPair<QString, QRegularExpression>> p;
        auto add = [&p](const char *name, const char *re) {
            p.append({name, QRegularExpression(re, QRegularExpression::CaseInsensitiveOption)});
        };
        add("um", R"(\b(um+|umm+|erm+)\b)");
        add("uh", R"(\b(uh+|uhm+|er)\b)");
        add("like", R"((^|[,.!?]\s*)like\s*,|,\s*like\s*,|\b(was|is|it's|just|so|and)\s+like\b(?!\s+(a|an|the|this|that|it|to)\b))");
        add("you know", R"(\byou know\b(?!\s+(what|how|why|where|when|who|that|if|the|it)\b))");
        add("I mean", R"(\bI mean\b)");
        add("basically", R"(\bbasically\b)");
        add("literally", R"(\bliterally\b)");
        add("actually", R"(\bactually\b)");
        add("kind of", R"(\b(kind|sort) of\b(?=\s*[,.]|\s+(like|just|really)\b))");
        add("so yeah", R"(\bso,? yeah\b)");
        add("honestly", R"(\bhonestly\b)");
        add("okay so", R"(\bok(ay)?,? so\b)");
        add("I guess", R"(\bI guess\b)");
        add("right?", R"(\bright\?)");
        add("well", R"((^|[.!?]\s+)well,)");
        return p;
    }();
    QHash<QString, int> counts;
    for (const auto &[name, re] : patterns) {
        auto it = re.globalMatch(text);
        while (it.hasNext()) {
            it.next();
            counts[name]++;
        }
    }
    return ranked(counts);
}

Recap computeRecap(const MeetingStore &store, int year)
{
    Recap r;
    r.year = year;
    QHash<int, double> weekday;
    QHash<QDate, double> perDay;
    QHash<QString, int> sources, folders, fillers;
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
        for (const auto &s : t.segments) {
            const double len = std::max(0.0, s.end - s.start) / 60.0;
            r.words += s.text.split(QChar(' '), Qt::SkipEmptyParts).size();
            if (s.source == "microphone") {
                r.youSpokeMinutes += len;
                meetingSpoke += len;
                for (const auto &[word, n] : countFillers(s.text)) {
                    fillers[word] += n;
                    meetingFillers += n;
                }
            } else {
                r.othersSpokeMinutes += len;
            }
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
