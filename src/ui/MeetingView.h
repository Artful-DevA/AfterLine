// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

#include "app/Application.h"
#include "app/MeetingStore.h"
#include "app/Processing.h"

#include <QTimer>
#include <QWidget>

#include <memory>

class QLabel;
class QMenu;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QSplitter;
class QTabWidget;

namespace afterline::audio {
class Player;
}

namespace afterline::ui {

class AskPanel;
class AudioView;
class NotesView;
class TranscriptView;
class Waveform;

class MeetingView : public QWidget {
    Q_OBJECT
public:
    explicit MeetingView(AppContext ctx, QWidget *parent = nullptr);
    ~MeetingView() override;
    void open(const QString &meetingId, double seekTo = -1);
    QString meetingId() const { return m_meeting.id; }
    void reload();  // after processing changed files
    void togglePlay();
    void showTab(int index);
    void exportMeeting();
    void deleteMeeting();
    // Two meetings recorded in a row: split into two at the playhead or at
    // the long quiet stretch between them.
    void splitMeeting();
    // Cut the start and/or end: drag two handles on the waveform.
    void startTrim();
    void toggleAsk();
    void findInTranscript();
    void closeMeeting();
    void rename();  // puts the cursor in the title, text selected

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

public:

Q_SIGNALS:
    void deleted(const QString &meetingId);
    void changed(const QString &meetingId);  // title, tags...
    void openMeeting(const QString &meetingId, double seconds);
    void showSettings();

private:
    void seek(double seconds, bool play = true);
    void updateBanner();
    void updatePlayer();
    void applyEchoGate(double duration);
    void startTranscription();
    void startNotes();
    void editTags();
    void fillFolderMenu(QMenu *menu);
    void updateFolderNote();
    void onProgress(const QString &id, Processing::Kind kind, double fraction, const QString &stage);

    AppContext m_ctx;
    MeetingInfo m_meeting;
    std::unique_ptr<audio::Player> m_player;
    // Speaker echo in the microphone track (core/EchoGate.h), for the meeting
    // and length it was worked out for.
    std::vector<bool> m_echoMask;
    QString m_echoFor;
    bool m_echoOn = true;
    QLineEdit *m_title;
    QLabel *m_meta;
    QPushButton *m_folderChip;
    QWidget *m_folderNote;
    QLabel *m_folderNoteText;
    QPushButton *m_folderNoteYes, *m_folderNoteNo;
    QWidget *m_banner;
    QLabel *m_bannerText;
    QProgressBar *m_bannerProgress;
    QPushButton *m_bannerAction, *m_bannerCancel, *m_bannerReport;
    // Filler words in this meeting: you and everyone else.
    QWidget *m_fillers = nullptr;
    QLabel *m_fillerSummary = nullptr, *m_fillerDetails = nullptr;
    QPushButton *m_fillerToggle = nullptr;
    void updateFillers();
    void endTrim();
    void applyTrim();
    QWidget *m_trimBar = nullptr;
    QLabel *m_trimText = nullptr;
    void finishSplitting(bool audioOk, const QString &error, double at, const QString &firstId,
                         const QString &secondId);
    QTabWidget *m_tabs;
    NotesView *m_notes;
    TranscriptView *m_transcript;
    AudioView *m_audio;
    AskPanel *m_ask;
    QSplitter *m_split;
    QWidget *m_playerBar;
    QPushButton *m_play;
    QLabel *m_time;
    Waveform *m_mini;
    QTimer m_tick;
};

}  // namespace afterline::ui
