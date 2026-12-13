// SPDX-License-Identifier: MIT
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

}  // namespace afterline
