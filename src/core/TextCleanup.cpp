// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "core/TextCleanup.h"

#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace afterline {

QString collapseRepetition(const QString &text, int *removedWords)
{
    QStringList words = text.split(QRegularExpression(R"(\s+)"), Qt::SkipEmptyParts);
    auto key = [](const QString &w) {
        QString k = w.toLower();
        k.remove(QRegularExpression(R"([^\p{L}\p{N}']+)"));
        return k;
    };
    int removed = 0;
    bool changed = true;
    while (changed) {
        changed = false;
        for (int n = 1; n <= 8 && !changed; ++n) {
            for (int i = 0; i + 3 * n <= int(words.size()) && !changed; ++i) {
                int reps = 1;
                while (i + (reps + 1) * n <= int(words.size())) {
                    bool same = true;
                    for (int k = 0; k < n && same; ++k)
                        same = key(words[i + k]) == key(words[i + reps * n + k]) && !key(words[i + k]).isEmpty();
                    if (!same)
                        break;
                    ++reps;
                }
                // A word said three times can be real speech ("no, no, no").
                if (reps >= (n == 1 ? 4 : 3)) {
                    words.erase(words.begin() + i + n, words.begin() + i + reps * n);
                    removed += (reps - 1) * n;
                    changed = true;
                }
            }
        }
    }
    if (removedWords)
        *removedWords = removed;
    return words.join(' ');
}

bool implausiblyFast(const QString &text, double seconds)
{
    const int words = int(text.split(' ', Qt::SkipEmptyParts).size());
    return words > 8 && words > std::max(1.0, seconds) * 6.5;
}

bool impossiblyFast(const QString &text, double seconds)
{
    const int words = int(text.split(' ', Qt::SkipEmptyParts).size());
    return words > 12 && words > std::max(1.0, seconds) * 15;
}

namespace {

int editDistance(const QString &a, const QString &b, int limit)
{
    if (std::abs(int(a.size()) - int(b.size())) > limit)
        return limit + 1;
    std::vector<int> prev(size_t(b.size()) + 1), cur(prev.size());
    for (int j = 0; j <= b.size(); ++j)
        prev[size_t(j)] = j;
    for (int i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        for (int j = 1; j <= b.size(); ++j)
            cur[size_t(j)] = std::min({prev[size_t(j)] + 1, cur[size_t(j - 1)] + 1,
                                       prev[size_t(j - 1)] + (a[i - 1] == b[j - 1] ? 0 : 1)});
        std::swap(prev, cur);
    }
    return prev[size_t(b.size())];
}

}  // namespace

QString applySpellings(const QString &text, const QStringList &names)
{
    if (names.isEmpty() || text.isEmpty())
        return text;
    static const QRegularExpression word(R"([\p{L}][\p{L}'’-]*)");
    QString out = text;
    for (const QString &raw : names) {
        const QString name = raw.simplified();
        // One word, at least 4 letters: multi-word names are passed to the
        // models as a hint only.
        if (name.size() < 4 || name.contains(' '))
            continue;
        const QString lower = name.toLower();
        const int limit = name.size() >= 7 ? 2 : 1;
        // Collect the words first, then replace from the end.
        struct Hit { qsizetype from, length; };
        std::vector<Hit> hits;
        std::vector<std::pair<qsizetype, qsizetype>> words;
        for (auto it = word.globalMatch(out); it.hasNext();) {
            const auto m = it.next();
            words.push_back({m.capturedStart(), m.capturedLength()});
        }
        for (size_t i = 0; i < words.size(); ++i) {
            const QString w = out.mid(words[i].first, words[i].second);
            if (!w[0].isUpper() || w.toLower()[0] != lower[0])
                continue;
            // "North wind": two words that make the name.
            if (i + 1 < words.size() && words[i + 1].first == words[i].first + words[i].second + 1 &&
                out[words[i].first + words[i].second] == ' ') {
                const QString joined = (w + out.mid(words[i + 1].first, words[i + 1].second)).toLower();
                if (joined == lower) {
                    hits.push_back({words[i].first, words[i + 1].first + words[i + 1].second - words[i].first});
                    ++i;
                    continue;
                }
            }
            if (w == name)
                continue;
            // Ordinary words are never "corrected" into names.
            static const QSet<QString> common = {
                QStringLiteral("about"), QStringLiteral("above"), QStringLiteral("after"),
                QStringLiteral("again"), QStringLiteral("also"), QStringLiteral("always"),
                QStringLiteral("another"), QStringLiteral("answer"), QStringLiteral("anything"),
                QStringLiteral("around"), QStringLiteral("back"), QStringLiteral("been"),
                QStringLiteral("before"), QStringLiteral("being"), QStringLiteral("below"),
                QStringLiteral("best"), QStringLiteral("better"), QStringLiteral("between"),
                QStringLiteral("both"), QStringLiteral("bring"), QStringLiteral("build"),
                QStringLiteral("call"), QStringLiteral("came"), QStringLiteral("come"),
                QStringLiteral("could"), QStringLiteral("data"), QStringLiteral("date"),
                QStringLiteral("days"), QStringLiteral("does"), QStringLiteral("doing"),
                QStringLiteral("done"), QStringLiteral("down"), QStringLiteral("each"),
                QStringLiteral("even"), QStringLiteral("ever"), QStringLiteral("every"),
                QStringLiteral("fact"), QStringLiteral("feel"), QStringLiteral("find"),
                QStringLiteral("first"), QStringLiteral("from"), QStringLiteral("gave"),
                QStringLiteral("give"), QStringLiteral("goes"), QStringLiteral("going"),
                QStringLiteral("good"), QStringLiteral("great"), QStringLiteral("hand"),
                QStringLiteral("have"), QStringLiteral("head"), QStringLiteral("hear"),
                QStringLiteral("help"), QStringLiteral("here"), QStringLiteral("high"),
                QStringLiteral("hold"), QStringLiteral("home"), QStringLiteral("hope"),
                QStringLiteral("idea"), QStringLiteral("into"), QStringLiteral("just"),
                QStringLiteral("keep"), QStringLiteral("kind"), QStringLiteral("know"),
                QStringLiteral("last"), QStringLiteral("late"), QStringLiteral("later"),
                QStringLiteral("learn"), QStringLiteral("left"), QStringLiteral("less"),
                QStringLiteral("life"), QStringLiteral("like"), QStringLiteral("line"),
                QStringLiteral("list"), QStringLiteral("little"), QStringLiteral("live"),
                QStringLiteral("long"), QStringLiteral("look"), QStringLiteral("made"),
                QStringLiteral("make"), QStringLiteral("many"), QStringLiteral("mark"),
                QStringLiteral("mean"), QStringLiteral("meet"), QStringLiteral("might"),
                QStringLiteral("mind"), QStringLiteral("more"), QStringLiteral("most"),
                QStringLiteral("move"), QStringLiteral("much"), QStringLiteral("must"),
                QStringLiteral("name"), QStringLiteral("near"), QStringLiteral("need"),
                QStringLiteral("never"), QStringLiteral("next"), QStringLiteral("nice"),
                QStringLiteral("note"), QStringLiteral("okay"), QStringLiteral("once"),
                QStringLiteral("only"), QStringLiteral("open"), QStringLiteral("other"),
                QStringLiteral("over"), QStringLiteral("part"), QStringLiteral("people"),
                QStringLiteral("place"), QStringLiteral("plan"), QStringLiteral("point"),
                QStringLiteral("price"), QStringLiteral("pretty"), QStringLiteral("print"),
                QStringLiteral("problem"), QStringLiteral("product"), QStringLiteral("pull"),
                QStringLiteral("push"), QStringLiteral("quite"), QStringLiteral("rate"),
                QStringLiteral("read"), QStringLiteral("ready"), QStringLiteral("real"),
                QStringLiteral("really"), QStringLiteral("right"), QStringLiteral("said"),
                QStringLiteral("same"), QStringLiteral("says"), QStringLiteral("seem"),
                QStringLiteral("send"), QStringLiteral("sent"), QStringLiteral("show"),
                QStringLiteral("side"), QStringLiteral("since"), QStringLiteral("some"),
                QStringLiteral("soon"), QStringLiteral("sort"), QStringLiteral("start"),
                QStringLiteral("still"), QStringLiteral("stop"), QStringLiteral("sure"),
                QStringLiteral("take"), QStringLiteral("talk"), QStringLiteral("team"),
                QStringLiteral("tell"), QStringLiteral("than"), QStringLiteral("thank"),
                QStringLiteral("that"), QStringLiteral("them"), QStringLiteral("then"),
                QStringLiteral("there"), QStringLiteral("these"), QStringLiteral("they"),
                QStringLiteral("thing"), QStringLiteral("think"), QStringLiteral("this"),
                QStringLiteral("those"), QStringLiteral("though"), QStringLiteral("time"),
                QStringLiteral("today"), QStringLiteral("told"), QStringLiteral("took"),
                QStringLiteral("true"), QStringLiteral("trust"), QStringLiteral("turn"),
                QStringLiteral("under"), QStringLiteral("until"), QStringLiteral("upon"),
                QStringLiteral("very"), QStringLiteral("wait"), QStringLiteral("want"),
                QStringLiteral("week"), QStringLiteral("well"), QStringLiteral("went"),
                QStringLiteral("were"), QStringLiteral("what"), QStringLiteral("when"),
                QStringLiteral("where"), QStringLiteral("which"), QStringLiteral("while"),
                QStringLiteral("will"), QStringLiteral("wind"), QStringLiteral("wish"),
                QStringLiteral("with"), QStringLiteral("without"), QStringLiteral("word"),
                QStringLiteral("words"), QStringLiteral("work"), QStringLiteral("world"),
                QStringLiteral("would"), QStringLiteral("write"), QStringLiteral("yeah"),
                QStringLiteral("year"), QStringLiteral("years"), QStringLiteral("your"),
                QStringLiteral("north"), QStringLiteral("south"), QStringLiteral("east"),
                QStringLiteral("west")};
            if (common.contains(w.toLower()))
                continue;
            if (w.size() >= 4 && editDistance(w.toLower(), lower, limit) <= limit)
                hits.push_back({words[i].first, words[i].second});
        }
        for (auto h = hits.rbegin(); h != hits.rend(); ++h)
            out.replace(h->from, h->length, name);
    }
    return out;
}

}  // namespace afterline
