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
    QStringList ids;
    for (const MeetingInfo &m : store.list()) {
        const QDateTime local = m.created.toLocalTime();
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
        if (!m.sourceLabel.isEmpty())
            sources[m.sourceLabel]++;
        if (!m.folder.isEmpty())
            folders[m.folder]++;

        Transcript t;
        if (!m.hasTranscript() || !t.load(m.path("transcript.json")))
            continue;
        for (const auto &s : t.segments) {
            const double len = std::max(0.0, s.end - s.start) / 60.0;
            if (s.source == "microphone") {
                r.youSpokeMinutes += len;
                for (const auto &[word, n] : countFillers(s.text))
                    fillers[word] += n;
            } else {
                r.othersSpokeMinutes += len;
            }
        }
    }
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
