// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

#include "app/Application.h"

#include <QMainWindow>

class QLabel;
class QPushButton;
class QStackedWidget;

namespace afterline::ui {

class LibraryView;
class MeetingView;
class RecordView;
class SettingsView;
class TasksView;
class RecapView;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(AppContext ctx, QWidget *parent = nullptr);
    void showRecord();
    void showMeeting(const QString &id, double seekTo = -1);
    void showSettings();
    void showHome();
    void showTasks();
    void showRecap();
    void toggleMicrophone();
    // The Record page with this source chosen; `start` also starts recording.
    void recordFrom(const QString &sourceKey, bool start = false);
    void bringToFront();
    // True: really quit (the user confirmed or nothing is recording).
    bool confirmQuit();
    QString currentMeetingId() const;
    // Imports recordings made elsewhere (phone, exported calls) as meetings.
    void chooseImport();
    void importFiles(const QStringList &files);

Q_SIGNALS:
    void themeChanged();
    void hiddenToTray();

protected:
    void closeEvent(QCloseEvent *e) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dropEvent(QDropEvent *e) override;

private:
    void setupShortcuts();
    QWidget *buildUpdateBanner();
    void onProcessingUpdate();
    AppContext m_ctx;
    QStackedWidget *m_pages;
    QWidget *m_home;
    QPushButton *m_recapPromo = nullptr;
    QLabel *m_recapPromoTitle = nullptr;
    QWidget *m_homeSteps = nullptr;
    QLabel *m_homeIntro = nullptr;
    void updateRecapPromo();
    LibraryView *m_library;
    RecordView *m_record;
    MeetingView *m_meeting;
    SettingsView *m_settings;
    TasksView *m_tasks;
    RecapView *m_recap;
    QWidget *m_previous = nullptr;
    bool m_quitting = false;
};

}  // namespace afterline::ui
