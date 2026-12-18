// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

#include <QSettings>
#include <QString>

namespace afterline {

// Typed access to ~/.config/AfterLine/AfterLine.conf.
class Settings {
public:
    QString speechModel() const;
    void setSpeechModel(const QString &id);
    QString notesModel() const;
    void setNotesModel(const QString &id);
    // "auto" or an ISO 639-1 code. Defaults to the desktop language when
    // supported: telling the recogniser the language is far more reliable
    // than letting it guess from the first seconds.
    QString language() const;
    void setLanguage(const QString &code);
    bool autoTranscribe() const;
    void setAutoTranscribe(bool on);
    bool autoNotes() const;
    void setAutoNotes(bool on);
    // Names and terms the speech recogniser should spell the way the person
    // does ("Priya", "Kubernetes"): a hint to the recogniser and the notes.
    QStringList vocabulary() const;
    void setVocabulary(const QStringList &words);
    // The list as one line for the engines ("Priya, Kubernetes"), kept short
    // enough for the recogniser's prompt.
    QString vocabularyLine() const;
    QString quality() const;  // fast | balanced | accurate
    void setQuality(const QString &q);
    int threads() const;      // 0 = automatic
    void setThreads(int n);
    // Transcripts and notes on a graphics card when there is one (Vulkan;
    // on a Mac the GPU is always used).
    bool useGpu() const;
    void setUseGpu(bool on);
    // What the engines last ran on: a graphics card's name, or empty for the
    // processor. For problem reports.
    QString lastDevice() const;
    void setLastDevice(const QString &name);
    QString theme() const;    // system | light | dark
    void setTheme(const QString &t);
    bool autoOrganize() const;  // file new meetings into folders with AI
    void setAutoOrganize(bool on);
    bool suggestRecording() const;  // offer to record when a call starts
    void setSuggestRecording(bool on);
    bool liveTranscript() const;  // preliminary transcript while recording
    void setLiveTranscript(bool on);
    bool checkForUpdates() const;  // once a day, the latest version number from GitHub
    void setCheckForUpdates(bool on);
    QString skippedVersion() const;
    void setSkippedVersion(const QString &v);
    // Words the person counts as their own filler words (year recap).
    QStringList ownFillerWords() const;
    void setOwnFillerWords(const QStringList &words);
    QString lastImportDir() const;
    void setLastImportDir(const QString &dir);
    bool autoStopWhenCallEnds() const;  // stop recording when the call ends
    void setAutoStopWhenCallEnds(bool on);
    bool closeToTray() const;
    void setCloseToTray(bool on);
    bool includeMicrophone() const;
    void setIncludeMicrophone(bool on);
    QString lastSource() const;
    void setLastSource(const QString &key);
    QString lastMicrophone() const;
    void setLastMicrophone(const QString &key);
    bool setupDone() const;
    void setSetupDone(bool done);
    QString meetingsDir() const;  // empty: the default place
    void setMeetingsDir(const QString &dir);
    QByteArray windowGeometry() const;
    void setWindowGeometry(const QByteArray &g);

    static QStringList supportedLanguages();  // codes offered in the UI
    static QString languageName(const QString &code);

private:
    mutable QSettings m_s{"AfterLine", "AfterLine"};
};

}  // namespace afterline
