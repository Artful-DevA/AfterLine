// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

#include "app/Application.h"
#include "app/RecordingController.h"

#include <QTimer>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QStackedWidget;
class QTextBrowser;
class QTimer;

namespace afterline::ui {

class LevelMeter;
class RecordingDot;

class RecordView : public QWidget {
    Q_OBJECT
public:
    explicit RecordView(AppContext ctx, QWidget *parent = nullptr);
    void startOrStop();  // Ctrl+R
    void togglePause();
    void toggleMicrophone();
    // "Mark this moment": the button, Ctrl+M and the tray menu.
    void markMoment();
    // "Catch me up": the button, Ctrl+K. What is going on in the last few
    // minutes of the live transcript, and whether you were asked something.
    void catchUp();
    void activate();     // page shown
    void deactivate();   // page hidden
    void preselectSource(const QString &key);  // e.g. the call app that just started

Q_SIGNALS:
    void stopped(const QString &meetingId);

private:
    void reloadSources();
    void updateDetail();
    void updatePreview();
    void start();
    void showRecording(bool recording);
    void tick();
    void showWarning(const QString &title, const QString &message);
    QWidget *buildIdle();
    QWidget *buildRecording();
    void setTesting(bool on);
    void renderLive();
    void updateLiveState();

    AppContext m_ctx;
    QStackedWidget *m_stack;
    // Idle
    QComboBox *m_source;
    QLabel *m_sourceDetail;
    QCheckBox *m_includeMic;
    QComboBox *m_mic;
    LevelMeter *m_previewMeter;
    QPushButton *m_test;
    QCheckBox *m_liveToggle;
    QTimer m_testTimeout;
    bool m_testing = false;
    QLabel *m_audioProblem;
    QPushButton *m_start;
    // Recording
    RecordingDot *m_dot;
    QLabel *m_state;
    QLineEdit *m_title;
    QLabel *m_timer;
    QLabel *m_computerLabel, *m_computerState, *m_micLabel, *m_micState;
    QWidget *m_micRow;
    QPushButton *m_micButton = nullptr;
    void updateMicButton();
    LevelMeter *m_computerMeter, *m_micMeter;
    QWidget *m_warning;
    QLabel *m_warningTitle, *m_warningText;
    // "The call ended: stopping in 30 s" with Keep recording.
    QWidget *m_autoStop = nullptr;
    QLabel *m_autoStopText = nullptr;
    QString m_autoStopApp;
    QElapsedTimer m_autoStopSince;
    int m_autoStopSeconds = 0;
    QPushButton *m_pause, *m_stop;
    QPushButton *m_mark = nullptr;
    QWidget *m_markRow = nullptr;  // shown for a few seconds after marking
    QLabel *m_markLabel = nullptr;
    QLineEdit *m_markNote = nullptr;
    QTimer *m_markTimer = nullptr;
    int m_markIndex = -1;
    void closeMarkNote();
    // Live transcript
    QTextBrowser *m_live;
    QCheckBox *m_liveSwitch;
    QLabel *m_liveStatus;
    QString m_partial, m_partialSource;
    // Catch me up
    QPushButton *m_catchUpButton = nullptr;
    QWidget *m_catchUp = nullptr;
    QLabel *m_catchUpBody = nullptr;
    QLineEdit *m_catchUpAsk = nullptr;
    QString m_catchUpRequest;  // pending request id
    QJsonArray m_catchUpLines;  // what the pending request was given
    QElapsedTimer m_catchUpSince;
    QTimer m_catchUpDots;
    void askCatchUp(const QString &question);
    void closeCatchUp();
    void showCatchUpAnswer(const QString &requestId, const QJsonObject &answer, const QString &error);
    void setCatchUpText(const QString &html);
    void showCatchUpProgress();
    bool m_catchUpQuestion = false;
    QString m_catchUpLatest;  // the newest lines, shown the moment you press
    QString m_catchUpUrgent;  // whether you were asked something, once known
    void showCatchUpUrgent(const QString &requestId, const QJsonObject &urgent);
    QString catchUpUrgentHtml(const QJsonObject &urgent) const;
    QTimer m_timerTick;
    bool m_active = false;
    QString m_preselect;
};

}  // namespace afterline::ui
