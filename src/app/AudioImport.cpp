// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "app/AudioImport.h"

#include "audio/Recorder.h"
#include "core/OggOpus.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLocale>
#include <QProcess>
#include <QStandardPaths>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(__APPLE__)
#include <AudioToolbox/AudioToolbox.h>
#endif
#if defined(_WIN32)
#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

namespace afterline {

namespace {

constexpr int kRate = 48000;
constexpr int kPeaksPerSecond = 20;

QString tr(const char *s) { return QCoreApplication::translate("AudioImport", s); }

// Receives decoded audio: mono samples at `rate`. Returns false to stop.
using Sink = std::function<bool(const float *mono, size_t count, int rate)>;

#if !defined(_WIN32)

// FFmpeg runs as a separate program: AfterLine never links its libraries,
// and any FFmpeg the system has (built with whatever codecs) works.
QString ffmpegPath()
{
    const QString env = qEnvironmentVariable("AFTERLINE_FFMPEG");
    if (!env.isEmpty())
        return env;
    return QStandardPaths::findExecutable("ffmpeg");
}

bool decodeFfmpeg(const QString &file, const Sink &sink, double *duration, QString *error)
{
    const QString ffmpeg = ffmpegPath();
    if (ffmpeg.isEmpty()) {
        *error = tr("Importing needs FFmpeg, which is not installed. Install it (for example `sudo apt install "
                    "ffmpeg` or `sudo dnf install ffmpeg-free`) and try again.");
        return false;
    }
    QProcess p;
    p.setProcessChannelMode(QProcess::SeparateChannels);
    // Mono, 48 kHz, 32-bit float on stdout; no video, no metadata.
    p.start(ffmpeg, {"-nostdin", "-hide_banner", "-nostats", "-i", file, "-vn", "-sn", "-dn", "-map", "0:a:0",
                     "-ac", "1", "-ar", QString::number(kRate), "-f", "f32le", "-"});
    if (!p.waitForStarted(10000)) {
        *error = tr("FFmpeg could not be started.");
        return false;
    }
    *duration = 0;
    QByteArray err, pending;
    static const QRegularExpression durationRe(R"(Duration:\s*(\d+):(\d\d):(\d\d(?:\.\d+)?))");
    bool stop = false;
    std::vector<float> samples;
    auto takeOutput = [&] {
        pending += p.readAllStandardOutput();
        const qsizetype usable = pending.size() - pending.size() % qsizetype(sizeof(float));
        if (usable <= 0)
            return;
        samples.resize(size_t(usable) / sizeof(float));
        std::memcpy(samples.data(), pending.constData(), size_t(usable));
        pending.remove(0, usable);
        if (!stop && !sink(samples.data(), samples.size(), kRate))
            stop = true;
    };
    while (p.state() != QProcess::NotRunning) {
        p.waitForReadyRead(500);
        err += p.readAllStandardError();
        if (*duration <= 0) {
            const auto m = durationRe.match(QString::fromUtf8(err));
            if (m.hasMatch())
                *duration = m.captured(1).toInt() * 3600 + m.captured(2).toInt() * 60 + m.captured(3).toDouble();
        }
        takeOutput();
        if (stop) {
            p.kill();
            p.waitForFinished(3000);
            break;
        }
    }
    p.waitForFinished(-1);
    err += p.readAllStandardError();
    takeOutput();
    if (stop) {
        *error = tr("Import stopped.");
        return false;
    }
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        const QString detail = QString::fromUtf8(err).trimmed().section('\n', -1);
        qWarning("Import: ffmpeg failed for %s: %s", qPrintable(file), qPrintable(detail));
        if (detail.contains("does not contain any stream") || detail.contains("matches no streams"))
            *error = tr("This file has no audio.");
        else
            *error = tr("AfterLine cannot read this file. It may be damaged, or not an audio or video file.");
        return false;
    }
    return true;
}

#if defined(__APPLE__)
// macOS decodes MP3, M4A/AAC, WAV, AIFF, FLAC, CAF and the audio of MP4 files
// itself, so importing needs nothing installed. Returns false with `opened`
// false when macOS cannot read the file at all (FFmpeg may still).
bool decodeApple(const QString &file, const Sink &sink, double *duration, QString *error, bool *opened)
{
    *opened = false;
    const QByteArray path = QFile::encodeName(file);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8 *>(path.constData()),
                                                           CFIndex(path.size()), false);
    ExtAudioFileRef af = nullptr;
    const OSStatus st = ExtAudioFileOpenURL(url, &af);
    CFRelease(url);
    if (st != noErr || !af)
        return false;
    AudioStreamBasicDescription fileFormat{};
    UInt32 size = sizeof fileFormat;
    ExtAudioFileGetProperty(af, kExtAudioFileProperty_FileDataFormat, &size, &fileFormat);
    const UInt32 channels = std::max<UInt32>(1, fileFormat.mChannelsPerFrame);
    AudioStreamBasicDescription client{};
    client.mSampleRate = kRate;
    client.mFormatID = kAudioFormatLinearPCM;
    client.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    client.mChannelsPerFrame = channels;
    client.mBitsPerChannel = 32;
    client.mBytesPerFrame = 4 * channels;
    client.mFramesPerPacket = 1;
    client.mBytesPerPacket = 4 * channels;
    if (ExtAudioFileSetProperty(af, kExtAudioFileProperty_ClientDataFormat, sizeof client, &client) != noErr) {
        ExtAudioFileDispose(af);
        return false;
    }
    *opened = true;
    SInt64 frames = 0;
    size = sizeof frames;
    ExtAudioFileGetProperty(af, kExtAudioFileProperty_FileLengthFrames, &size, &frames);
    *duration = fileFormat.mSampleRate > 0 ? double(frames) / fileFormat.mSampleRate : 0;
    constexpr UInt32 kChunk = 4800;
    std::vector<float> buf(size_t(kChunk) * channels), mono;
    bool stop = false, any = false;
    for (;;) {
        AudioBufferList list{};
        list.mNumberBuffers = 1;
        list.mBuffers[0].mNumberChannels = channels;
        list.mBuffers[0].mDataByteSize = UInt32(buf.size() * sizeof(float));
        list.mBuffers[0].mData = buf.data();
        UInt32 n = kChunk;
        if (ExtAudioFileRead(af, &n, &list) != noErr || n == 0)
            break;
        any = true;
        mono.resize(n);
        for (UInt32 i = 0; i < n; ++i) {
            float sum = 0;
            for (UInt32 c = 0; c < channels; ++c)
                sum += buf[size_t(i) * channels + c];
            mono[i] = sum / float(channels);
        }
        if (!sink(mono.data(), mono.size(), kRate)) {
            stop = true;
            break;
        }
    }
    ExtAudioFileDispose(af);
    if (stop) {
        *error = tr("Import stopped.");
        return false;
    }
    if (!any) {
        *error = tr("This file has no audio.");
        return false;
    }
    return true;
}

bool decode(const QString &file, const Sink &sink, double *duration, QString *error)
{
    bool opened = false;
    if (decodeApple(file, sink, duration, error, &opened))
        return true;
    if (opened)
        return false;  // macOS read the file but it had no audio, or the import was stopped
    if (!ffmpegPath().isEmpty())
        return decodeFfmpeg(file, sink, duration, error);
    *error = tr("macOS cannot read the audio in this file. Convert it to MP3 or M4A and import that.");
    return false;
}
#else
bool decode(const QString &file, const Sink &sink, double *duration, QString *error)
{
    return decodeFfmpeg(file, sink, duration, error);
}
#endif

#else

bool decode(const QString &file, const Sink &sink, double *duration, QString *error)
{
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_LITE))) {
        *error = tr("Windows Media Foundation is not available, so this file cannot be read.");
        if (SUCCEEDED(co))
            CoUninitialize();
        return false;
    }
    IMFSourceReader *reader = nullptr;
    IMFMediaType *want = nullptr, *got = nullptr;
    auto cleanup = [&] {
        if (got)
            got->Release();
        if (want)
            want->Release();
        if (reader)
            reader->Release();
        MFShutdown();
        if (SUCCEEDED(co))
            CoUninitialize();
    };
    const std::wstring path = QDir::toNativeSeparators(file).toStdWString();
    if (FAILED(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader))) {
        *error = tr("AfterLine cannot read this file. It may be damaged, or not an audio or video file.");
        cleanup();
        return false;
    }
    const DWORD audio = DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader->SetStreamSelection(audio, TRUE);
    // Float if the decoder offers it, else 16-bit PCM (uncompressed WAV).
    MFCreateMediaType(&want);
    want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
    bool isFloat = SUCCEEDED(reader->SetCurrentMediaType(audio, nullptr, want));
    if (!isFloat) {
        want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        want->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        if (FAILED(reader->SetCurrentMediaType(audio, nullptr, want))) {
            *error = tr("This file has no audio Windows can decode.");
            cleanup();
            return false;
        }
    }
    if (FAILED(reader->GetCurrentMediaType(audio, &got))) {
        *error = tr("This file has no audio Windows can decode.");
        cleanup();
        return false;
    }
    UINT32 channels = 1, rate = 0;
    got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
    got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    channels = std::max<UINT32>(1, channels);
    PROPVARIANT var;
    PropVariantInit(&var);
    *duration = 0;
    if (SUCCEEDED(reader->GetPresentationAttribute(DWORD(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &var)) &&
        var.vt == VT_UI8)
        *duration = double(var.uhVal.QuadPart) / 1e7;
    PropVariantClear(&var);
    std::vector<float> mono;
    bool stop = false;
    for (;;) {
        DWORD flags = 0;
        IMFSample *sample = nullptr;
        if (FAILED(reader->ReadSample(audio, 0, nullptr, &flags, nullptr, &sample)))
            break;
        if (sample) {
            IMFMediaBuffer *buf = nullptr;
            if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf))) {
                BYTE *data = nullptr;
                DWORD len = 0;
                if (SUCCEEDED(buf->Lock(&data, nullptr, &len))) {
                    const size_t bytes = isFloat ? sizeof(float) : sizeof(int16_t);
                    const size_t frames = len / bytes / channels;
                    const auto *f = reinterpret_cast<const float *>(data);
                    const auto *s16 = reinterpret_cast<const int16_t *>(data);
                    mono.resize(frames);
                    for (size_t i = 0; i < frames; ++i) {
                        float sum = 0;
                        for (UINT32 ch = 0; ch < channels; ++ch)
                            sum += isFloat ? f[i * channels + ch] : s16[i * channels + ch] / 32768.f;
                        mono[i] = sum / float(channels);
                    }
                    buf->Unlock();
                    if (!sink(mono.data(), mono.size(), int(rate)))
                        stop = true;
                }
                buf->Release();
            }
            sample->Release();
        }
        if (stop || (flags & MF_SOURCE_READERF_ENDOFSTREAM) || (flags & MF_SOURCE_READERF_ERROR))
            break;
    }
    cleanup();
    if (stop) {
        *error = tr("Import stopped.");
        return false;
    }
    return true;
}

#endif

// Streaming linear resampler to 48 kHz. Speech only needs the bandwidth
// Whisper uses (8 kHz), far below where linear interpolation loses anything.
class Resampler {
public:
    void push(const float *in, size_t n, int rate, std::vector<float> &out)
    {
        if (rate <= 0)
            return;
        if (rate != m_rate) {
            m_rate = rate;
            m_buf.clear();
            m_base = 0;
            m_pos = 0;
        }
        m_buf.insert(m_buf.end(), in, in + n);
        const double step = double(rate) / kRate;
        while (true) {
            const double local = m_pos - double(m_base);
            const auto i = size_t(local);
            if (i + 1 >= m_buf.size())
                break;
            const float f = float(local - double(i));
            out.push_back(m_buf[i] * (1.f - f) + m_buf[i + 1] * f);
            m_pos += step;
        }
        const auto drop = std::min(m_buf.size() > 0 ? m_buf.size() - 1 : 0, size_t(m_pos - double(m_base)));
        m_buf.erase(m_buf.begin(), m_buf.begin() + long(drop));
        m_base += drop;
    }

private:
    int m_rate = 0;
    std::vector<float> m_buf;
    uint64_t m_base = 0;  // absolute index of m_buf[0]
    double m_pos = 0;     // absolute input position of the next output sample
};

// A date in a phone's file name: 20261210_140302, 2026-12-10 14-03-02,
// 2026-12-10 at 14.03.
QDateTime dateFromName(const QString &name)
{
    static const QRegularExpression re(
        R"((20\d\d)[-_.]?(\d\d)[-_.]?(\d\d)[ _T-]*(?:at )?(\d\d)[-_.:h]?(\d\d)(?:[-_.:m]?(\d\d))?)");
    const auto m = re.match(name);
    if (!m.hasMatch())
        return {};
    const QDate d(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt());
    const QTime t(m.captured(4).toInt(), m.captured(5).toInt(), m.captured(6).isEmpty() ? 0 : m.captured(6).toInt());
    if (!d.isValid() || !t.isValid())
        return {};
    return QDateTime(d, t);
}

}  // namespace

bool canImportAudio()
{
#if defined(_WIN32) || defined(__APPLE__)
    return true;
#else
    return !ffmpegPath().isEmpty();
#endif
}

QStringList importExtensions()
{
    return {"mp3", "m4a", "mp4", "aac", "wav", "ogg", "opus", "flac", "webm", "mkv", "mov", "wma", "amr", "3gp"};
}

QString importFileFilter()
{
    QStringList globs;
    for (const auto &e : importExtensions())
        globs << "*." + e;
    return tr("Audio and video (%1)").arg(globs.join(' ')) + ";;" + tr("All files (*)");
}

QString prepareImport(MeetingStore &store, const QString &file)
{
    const QFileInfo fi(file);
    MeetingInfo m = store.create(tr("Imported recording"), {});
    QDateTime when = dateFromName(fi.completeBaseName());
    m.created = when.isValid() ? when : fi.lastModified();  // adjusted for the length in finishImport
    m.importedFrom = fi.fileName();
    m.title = fi.completeBaseName();
    m.titleIsAuto = true;  // the notes may name it better
    m.state = "importing";
    m.events.append(QJsonObject{{"t", 0}, {"type", "imported"}, {"message", tr("Imported from %1").arg(fi.fileName())}});
    store.save(m);
    return m.id;
}

double importAudio(const QString &file, const QString &toDir, const std::function<void(double)> &progress,
                   QString *error)
{
    OggOpusWriter::Options o;
    o.bitrate = 48000;
    o.syncSeconds = 0;
    OggOpusWriter out;
    std::string err;
    const QString audioPath = toDir + "/" + audio::Recorder::kComputerFile;
    if (!out.open(audioPath.toStdString(), o, &err)) {
        *error = QString::fromStdString(err);
        return -1;
    }
    QFile peaks(toDir + "/" + audio::Recorder::kComputerPeaks);
    if (!peaks.open(QIODevice::WriteOnly)) {
        *error = tr("Cannot write the waveform file.");
        return -1;
    }
    Resampler rs;
    std::vector<float> buf;
    QByteArray peakBytes;
    float peakAcc = 0;
    int peakCount = 0;
    constexpr int perPeak = kRate / kPeaksPerSecond;
    uint64_t written = 0;
    double total = 0;
    bool writeFailed = false;
    const Sink sink = [&](const float *mono, size_t n, int rate) {
        buf.clear();
        rs.push(mono, n, rate, buf);
        if (!buf.empty() && !out.write(buf.data(), buf.size())) {
            writeFailed = true;
            return false;
        }
        for (float s : buf) {
            peakAcc = std::max(peakAcc, std::fabs(s));
            if (++peakCount == perPeak) {
                peakBytes.append(char(std::lround(std::sqrt(std::min(1.f, peakAcc)) * 255.f)));
                peakAcc = 0;
                peakCount = 0;
            }
        }
        written += buf.size();
        if (progress && total > 0)
            progress(std::min(1.0, double(written) / kRate / total));
        return true;
    };
    const bool ok = decode(file, sink, &total, error);
    if (peakCount > 0)
        peakBytes.append(char(std::lround(std::sqrt(std::min(1.f, peakAcc)) * 255.f)));
    peaks.write(peakBytes);
    peaks.close();
    const bool closed = out.close();
    if (!ok || writeFailed || !closed) {
        if (writeFailed || !closed)
            *error = tr("Writing the imported audio failed. Is the disk full?");
        QFile::remove(audioPath);
        peaks.remove();
        return -1;
    }
    if (written < uint64_t(kRate) / 2) {
        *error = tr("This file has no audio, or less than half a second of it.");
        QFile::remove(audioPath);
        peaks.remove();
        return -1;
    }
    if (progress)
        progress(1.0);
    return double(written) / kRate;
}

bool finishImport(MeetingStore &store, const QString &meetingId, double duration)
{
    MeetingInfo m = store.get(meetingId);
    if (!m.isValid())
        return false;
    if (duration <= 0) {
        store.remove(meetingId, nullptr);
        return false;
    }
    // A file's modification time is when the recording ended; a time in the
    // file name is when it started.
    const QFileInfo fi(m.importedFrom);
    if (!dateFromName(fi.completeBaseName()).isValid())
        m.created = m.created.addMSecs(-qint64(duration * 1000));
    m.duration = duration;
    m.state = "saved";
    store.save(m);
    store.reindex(meetingId);
    return true;
}

}  // namespace afterline
