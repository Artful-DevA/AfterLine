// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "app/MeetingSplit.h"

#include "app/MeetingStore.h"
#include "audio/Recorder.h"
#include "core/Json.h"
#include "core/OggOpus.h"
#include "core/Transcript.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QLocale>
#include <functional>
#include <QRegularExpression>

#include <algorithm>
#include <vector>

namespace afterline {

namespace {

constexpr int kRate = 48000;
constexpr int kPeaksPerSecond = 20;

QByteArray readAll(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool writeAll(const QString &path, const QByteArray &data)
{
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(data) == data.size();
}

}  // namespace

double suggestSplitPoint(const MeetingInfo &m)
{
    const QByteArray a = readAll(m.path(audio::Recorder::kComputerPeaks));
    const QByteArray b = readAll(m.path(audio::Recorder::kMicrophonePeaks));
    const int n = std::max(a.size(), b.size());
    if (n < kPeaksPerSecond * 60 * 4)
        return -1;  // under four minutes: nothing to split
    // Quiet: well below speech on both tracks (peaks are sqrt-scaled 0..255).
    constexpr int kQuiet = 40;
    const int edge = std::min(n / 5, kPeaksPerSecond * 300);  // not in the first/last 5 min (or 20%)
    int bestStart = -1, bestLen = 0, runStart = -1;
    for (int i = 0; i <= n; ++i) {
        const int va = i < a.size() ? uchar(a[i]) : 0;
        const int vb = i < b.size() ? uchar(b[i]) : 0;
        const bool quiet = i < n && std::max(va, vb) < kQuiet;
        if (quiet && runStart < 0)
            runStart = i;
        if (!quiet && runStart >= 0) {
            const int len = i - runStart;
            const int mid = runStart + len / 2;
            if (len > bestLen && mid > edge && mid < n - edge) {
                bestLen = len;
                bestStart = runStart;
            }
            runStart = -1;
        }
    }
    if (bestLen < kPeaksPerSecond * 60)
        return -1;
    return (bestStart + bestLen / 2.0) / kPeaksPerSecond;
}

bool splitAudio(const QString &fromDir, const QString &toDir, double at, const std::function<void(double)> &progress,
                QString *error)
{
    struct Track { const char *audio; const char *peaks; int bitrate; };
    const Track tracks[] = {{audio::Recorder::kComputerFile, audio::Recorder::kComputerPeaks, 48000},
                            {audio::Recorder::kMicrophoneFile, audio::Recorder::kMicrophonePeaks, 32000}};
    const uint64_t cut = uint64_t(std::max(0.0, at) * kRate);
    for (int ti = 0; ti < 2; ++ti) {
        const Track &t = tracks[ti];
        const QString src = fromDir + "/" + t.audio;
        if (!QFile::exists(src))
            continue;
        std::string err;
        OggOpusReader in;
        if (!in.open(src.toStdString(), kRate, &err)) {
            if (error)
                *error = QString::fromStdString(err);
            return false;
        }
        const uint64_t total = std::max<uint64_t>(1, in.length());
        OggOpusWriter::Options o;
        o.bitrate = t.bitrate;
        o.syncSeconds = 0;
        OggOpusWriter first, second;
        const QString firstTmp = src + ".part";
        if (!first.open(firstTmp.toStdString(), o, &err) || !second.open((toDir + "/" + t.audio).toStdString(), o, &err)) {
            if (error)
                *error = QString::fromStdString(err);
            return false;
        }
        std::vector<float> buf(static_cast<size_t>(kRate));
        uint64_t pos = 0;
        size_t got;
        while ((got = in.read(buf.data(), buf.size())) > 0) {
            size_t k = 0;
            if (pos < cut) {
                k = size_t(std::min<uint64_t>(got, cut - pos));
                first.write(buf.data(), k);
            }
            if (k < got)
                second.write(buf.data() + k, got - k);
            pos += got;
            if (progress)
                progress((ti + double(pos) / double(total)) / 2.0);
        }
        if (!first.close() || !second.close()) {
            if (error)
                *error = QStringLiteral("Writing the split audio failed");
            QFile::remove(firstTmp);
            return false;
        }
        in.close();  // Windows cannot replace a file that is still open
        QFile::remove(src);
        if (!QFile::rename(firstTmp, src)) {
            if (error)
                *error = QStringLiteral("Could not replace %1").arg(src);
            return false;
        }
        // The waveform overview: 20 values per second, cut the same way.
        const QByteArray peaks = readAll(fromDir + "/" + t.peaks);
        const int p = std::min<int>(peaks.size(), int(at * kPeaksPerSecond));
        writeAll(fromDir + "/" + t.peaks, peaks.left(p));
        writeAll(toDir + "/" + t.peaks, peaks.mid(p));
    }
    return true;
}

QString prepareSplit(MeetingStore &store, const QString &meetingId, double at)
{
    const MeetingInfo m = store.get(meetingId);
    if (!m.isValid() || at <= 1 || at >= m.duration - 1)
        return {};
    MeetingInfo second = store.create(m.sourceLabel, m.microphoneLabel);
    second.created = m.created.addMSecs(qint64(at * 1000));
    second.title = m.titleIsAuto ? QObject::tr("Meeting, %1").arg(QLocale().toString(second.created.toLocalTime(),
                                                                                      "d MMMM yyyy, HH:mm"))
                                 : QObject::tr("%1 (part 2)").arg(m.title);
    second.titleIsAuto = m.titleIsAuto;
    second.duration = m.duration - at;
    second.state = "splitting";
    second.language = m.language;
    second.folder = m.folder;
    second.tags = m.tags;
    store.save(second);
    return second.id;
}

bool finishSplit(MeetingStore &store, const QString &meetingId, const QString &secondId, double at, QString *error)
{
    MeetingInfo first = store.get(meetingId);
    MeetingInfo second = store.get(secondId);
    if (!first.isValid() || !second.isValid()) {
        if (error)
            *error = QStringLiteral("The meeting is gone");
        return false;
    }
    // Transcript: each line goes with the part it starts in; part two's
    // times start again at zero.
    Transcript t;
    if (first.hasTranscript() && t.load(first.path("transcript.json"))) {
        Transcript a = t, b = t;
        a.segments.clear();
        b.segments.clear();
        for (auto s : t.segments) {
            if (s.start < at) {
                a.segments.push_back(s);
            } else {
                s.start -= at;
                s.end -= at;
                b.segments.push_back(s);
            }
        }
        writeJsonFile(first.path("transcript.json"), a.toJson());
        writeJsonFile(second.path("transcript.json"), b.toJson());
        second.transcriptState = first.transcriptState;
    }
    // Marked moments go with the part they are in.
    const QJsonArray marks = readJsonFile(first.path("marks.json"))["marks"].toArray();
    if (!marks.isEmpty()) {
        QJsonArray a, b;
        for (const auto v : marks) {
            QJsonObject mk = v.toObject();
            const double mt = mk["t"].toDouble();
            if (mt < at) {
                a << mk;
            } else {
                mk["t"] = mt - at;
                b << mk;
            }
        }
        writeJsonFile(first.path("marks.json"), QJsonObject{{"marks", a}});
        if (!b.isEmpty())
            writeJsonFile(second.path("marks.json"), QJsonObject{{"marks", b}});
    }
    // The notes covered both meetings: they are written again for each.
    for (const char *f : {"notes.json", "notes.md", "tasks.json", "transcript.original.json", "live-transcript.json"})
        QFile::remove(first.path(f));
    first.notesState.clear();
    second.notesState.clear();
    // History: each part keeps its own events.
    QJsonArray mine, theirs;
    for (const auto v : first.events) {
        QJsonObject e = v.toObject();
        const double et = e["t"].toDouble();
        if (et < at) {
            mine.append(e);
        } else {
            e["t"] = et - at;
            theirs.append(e);
        }
    }
    first.events = mine;
    second.events = theirs;
    const QString at_ = QString("%1:%2").arg(int(at) / 60).arg(int(at) % 60, 2, 10, QChar('0'));
    store.addEvent(first, at, "split", QObject::tr("Split here: the rest is now its own meeting"));
    store.addEvent(second, 0, "split", QObject::tr("Split from “%1” at %2").arg(first.title, at_));
    first.duration = at;
    second.state = "saved";
    store.save(first);
    store.save(second);
    store.reindex(first.id);
    store.reindex(second.id);
    return true;
}

bool trimAudio(const QString &dir, double start, double end, const std::function<void(double)> &progress,
               QString *error)
{
    struct Track { const char *audio; const char *peaks; int bitrate; };
    const Track tracks[] = {{audio::Recorder::kComputerFile, audio::Recorder::kComputerPeaks, 48000},
                            {audio::Recorder::kMicrophoneFile, audio::Recorder::kMicrophonePeaks, 32000}};
    const uint64_t from = uint64_t(std::max(0.0, start) * kRate), to = uint64_t(std::max(start, end) * kRate);
    for (int ti = 0; ti < 2; ++ti) {
        const Track &t = tracks[ti];
        const QString src = dir + "/" + t.audio;
        if (!QFile::exists(src))
            continue;
        std::string err;
        OggOpusReader in;
        if (!in.open(src.toStdString(), kRate, &err)) {
            if (error)
                *error = QString::fromStdString(err);
            return false;
        }
        const uint64_t total = std::max<uint64_t>(1, in.length());
        OggOpusWriter::Options o;
        o.bitrate = t.bitrate;
        o.syncSeconds = 0;
        OggOpusWriter keep;
        const QString tmp = src + ".part";
        if (!keep.open(tmp.toStdString(), o, &err)) {
            if (error)
                *error = QString::fromStdString(err);
            return false;
        }
        in.seek(from);
        std::vector<float> buf(static_cast<size_t>(kRate));
        uint64_t pos = from;
        size_t got;
        while (pos < to && (got = in.read(buf.data(), size_t(std::min<uint64_t>(buf.size(), to - pos)))) > 0) {
            keep.write(buf.data(), got);
            pos += got;
            if (progress)
                progress((ti + double(pos) / double(total)) / 2.0);
        }
        if (!keep.close()) {
            QFile::remove(tmp);
            if (error)
                *error = QStringLiteral("Writing the trimmed audio failed");
            return false;
        }
        in.close();  // Windows cannot replace a file that is still open
        QFile::remove(src);
        if (!QFile::rename(tmp, src)) {
            if (error)
                *error = QStringLiteral("Could not replace %1").arg(src);
            return false;
        }
        const QByteArray peaks = readAll(dir + "/" + t.peaks);
        const int a = std::min<int>(peaks.size(), int(start * kPeaksPerSecond));
        const int b = std::min<int>(peaks.size(), int(end * kPeaksPerSecond));
        writeAll(dir + "/" + t.peaks, peaks.mid(a, std::max(0, b - a)));
    }
    return true;
}

void shiftNoteTimes(QJsonObject &notes, double offset)
{
    std::function<QJsonValue(const QJsonValue &)> shift = [&](const QJsonValue &v) -> QJsonValue {
        if (v.isArray()) {
            QJsonArray a;
            for (const auto x : v.toArray())
                a.append(shift(x));
            return a;
        }
        if (!v.isObject())
            return v;
        QJsonObject o = v.toObject();
        for (auto it = o.begin(); it != o.end(); ++it) {
            if (it.key() == "start" && it.value().isDouble()) {
                const double t = it.value().toDouble();
                it.value() = t >= 0 ? std::max(0.0, t - offset) : t;
            } else if (it.key() == "times" && it.value().isArray()) {
                QJsonArray ts;
                for (const auto x : it.value().toArray())
                    ts.append(std::max(0.0, x.toDouble() - offset));
                it.value() = ts;
            } else {
                it.value() = shift(it.value());
            }
        }
        return o;
    };
    notes = shift(notes).toObject();
}

QString shiftTimeLinks(const QString &markdown, double offset)
{
    static const QRegularExpression link(R"(\[(\d+:\d{2}(?::\d{2})?)\]\(afterline:t=([\d.]+)\))");
    QString out;
    int last = 0;
    auto it = link.globalMatch(markdown);
    while (it.hasNext()) {
        const auto m = it.next();
        out += markdown.mid(last, m.capturedStart() - last);
        const double t = std::max(0.0, m.captured(2).toDouble() - offset);
        const int s = int(t);
        const QString label = s >= 3600 ? QString("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QChar('0')).arg(s % 60, 2, 10, QChar('0'))
                                        : QString("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
        out += QString("[%1](afterline:t=%2)").arg(label).arg(t, 0, 'f', 2);
        last = m.capturedEnd();
    }
    return out + markdown.mid(last);
}

bool finishTrim(MeetingStore &store, const QString &meetingId, double start, double end, bool *notesRewrite,
                QString *error)
{
    MeetingInfo m = store.get(meetingId);
    if (!m.isValid()) {
        if (error)
            *error = QStringLiteral("The meeting is gone");
        return false;
    }
    bool linesCut = false;
    Transcript t;
    if (m.hasTranscript() && t.load(m.path("transcript.json"))) {
        Transcript kept = t;
        kept.segments.clear();
        for (auto s : t.segments) {
            if (s.start >= start && s.start < end) {
                s.start -= start;
                s.end = std::min(s.end, end) - start;
                kept.segments.push_back(s);
            } else {
                linesCut = true;
            }
        }
        writeJsonFile(m.path("transcript.json"), kept.toJson());
    }
    QFile::remove(m.path("transcript.original.json"));
    QFile::remove(m.path("live-transcript.json"));
    if (linesCut) {
        // What was said changed: the notes are written again.
        for (const char *f : {"notes.json", "notes.md", "tasks.json"})
            QFile::remove(m.path(f));
        m.notesState.clear();
    } else {
        // Only silence or nothing said was cut: the notes stay, their times move.
        if (QFile::exists(m.path("notes.json"))) {
            QJsonObject n = readJsonFile(m.path("notes.json"));
            shiftNoteTimes(n, start);
            writeJsonFile(m.path("notes.json"), n);
        }
        QFile md(m.path("notes.md"));
        if (md.open(QIODevice::ReadOnly)) {
            const QString text = QString::fromUtf8(md.readAll());
            md.close();
            writeAll(m.path("notes.md"), shiftTimeLinks(text, start).toUtf8());
        }
    }
    // Marked moments in the part kept move with it; the others go.
    const QJsonArray marks = readJsonFile(m.path("marks.json"))["marks"].toArray();
    if (!marks.isEmpty()) {
        QJsonArray kept;
        for (const auto v : marks) {
            QJsonObject mk = v.toObject();
            const double mt = mk["t"].toDouble();
            if (mt >= start && mt <= end) {
                mk["t"] = mt - start;
                kept << mk;
            }
        }
        writeJsonFile(m.path("marks.json"), QJsonObject{{"marks", kept}});
    }
    QJsonArray events;
    for (const auto v : m.events) {
        QJsonObject e = v.toObject();
        const double et = e["t"].toDouble();
        if (et >= start && et <= end) {
            e["t"] = et - start;
            events.append(e);
        }
    }
    m.events = events;
    m.created = m.created.addMSecs(qint64(start * 1000));
    m.duration = end - start;
    const auto fmt = [](double s) { return QString("%1:%2").arg(int(s) / 60).arg(int(s) % 60, 2, 10, QChar('0')); };
    store.addEvent(m, 0, "trimmed", QObject::tr("Trimmed: kept %1 to %2 of the original").arg(fmt(start), fmt(end)));
    store.save(m);
    store.reindex(m.id);
    if (notesRewrite)
        *notesRewrite = linesCut;
    return true;
}

}  // namespace afterline
