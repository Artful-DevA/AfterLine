// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ui/MainWindow.h"

#include "app/AudioImport.h"
#include "app/MeetingStore.h"
#include "app/ModelCatalog.h"
#include "app/ModelManager.h"
#include "app/Processing.h"
#include "app/RecordingController.h"
#include "app/Settings.h"
#include "app/UpdateChecker.h"
#include "core/Transcript.h"
#include "ui/Dialogs.h"
#include "ui/Icons.h"
#include "ui/LibraryView.h"
#include "ui/MeetingView.h"
#include "ui/RecordView.h"
#include "ui/SettingsView.h"
#include "ui/TasksView.h"
#include "ui/RecapView.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"

#include <memory>
#include <QApplication>
#include <QDate>
#include <QDesktopServices>
#include <QUrl>
#include <QCloseEvent>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QMimeData>
#include <QPointer>
#include <QProgressDialog>
#include <QStandardPaths>
#include <thread>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QVBoxLayout>

namespace afterline::ui {

QWidget *MainWindow::buildUpdateBanner()
{
    // A new version is out: a slim bar above every page until it is
    // downloaded or dismissed (dismissing skips that version).
    auto *outer = new QWidget;
    auto *ov = new QVBoxLayout(outer);
    ov->setContentsMargins(16, 12, 16, 0);
    auto *bar = new QWidget;
    bar->setObjectName("Banner");
    bar->setAttribute(Qt::WA_StyledBackground);
    auto *h = new QHBoxLayout(bar);
    h->setContentsMargins(14, 8, 8, 8);
    h->setSpacing(10);
    auto *ic = new QLabel;
    ic->setPixmap(icon("rocket", Theme::color(Token::Accent)).pixmap(18, 18));
    h->addWidget(ic);
    auto *text = label({});
    text->setTextFormat(Qt::RichText);
    h->addWidget(text, 1);
    auto *whatsNew = new QPushButton(tr("What's new"));
    whatsNew->setObjectName("SmallButton");
    whatsNew->setCursor(Qt::PointingHandCursor);
    auto *download = new QPushButton(icon("download", Theme::color(Token::OnAccent)), tr("Download"));
    download->setObjectName("Primary");
    download->setCursor(Qt::PointingHandCursor);
    auto *close = new QPushButton(icon("close", Theme::color(Token::Muted)), {});
    close->setObjectName("SmallButton");
    close->setFlat(true);
    close->setToolTip(tr("Not now (skip this version)"));
    close->setCursor(Qt::PointingHandCursor);
    h->addWidget(whatsNew);
    h->addWidget(download);
    h->addWidget(close);
    ov->addWidget(bar);

    UpdateChecker *updates = m_ctx.updates;
    auto refresh = [outer, text, updates] {
        const QString v = updates ? updates->available() : QString();
        outer->setVisible(!v.isEmpty());
        if (!v.isEmpty())
            text->setText(tr("<b>AfterLine %1 is out.</b> You have %2.").arg(v, AFTERLINE_VERSION));
    };
    refresh();
    if (updates) {
        connect(updates, &UpdateChecker::availableChanged, outer, refresh);
        connect(close, &QPushButton::clicked, updates, &UpdateChecker::skip);
        connect(whatsNew, &QPushButton::clicked, this, [updates] {
            QDesktopServices::openUrl(
                QUrl("https://github.com/Artful-DevA/AfterLine/releases/tag/v" + updates->available()));
        });
    }
    connect(download, &QPushButton::clicked, this,
            [] { QDesktopServices::openUrl(QUrl("https://afterline-linux.netlify.app/#download")); });
    return outer;
}

MainWindow::MainWindow(AppContext ctx, QWidget *parent) : QMainWindow(parent), m_ctx(ctx)
{
    setWindowTitle("AfterLine");
    setWindowIcon(QIcon(":/icons/afterline.svg"));
    setMinimumSize(900, 600);
    resize(1200, 780);
    if (!ctx.settings->windowGeometry().isEmpty())
        restoreGeometry(ctx.settings->windowGeometry());

    auto *split = new QSplitter;
    split->setHandleWidth(1);
    split->setChildrenCollapsible(false);
    m_library = new LibraryView(ctx);
    split->addWidget(m_library);
    m_pages = new QStackedWidget;
    auto *right = new QWidget;
    auto *rv = new QVBoxLayout(right);
    rv->setContentsMargins(0, 0, 0, 0);
    rv->setSpacing(0);
    rv->addWidget(buildUpdateBanner());
    rv->addWidget(m_pages, 1);
    split->addWidget(right);
    split->setStretchFactor(1, 1);
    split->setSizes({300, 900});
    setCentralWidget(split);

    // Home: empty state that invites a recording.
    m_home = new QWidget;
    auto *homeLayout = new QGridLayout(m_home);
    auto *box = new QWidget;
    box->setMaximumWidth(640);
    box->setMinimumWidth(540);
    auto *hv = new QVBoxLayout(box);
    hv->setSpacing(10);
    auto *logo = new QLabel;
    logo->setPixmap(QIcon(":/icons/afterline.svg").pixmap(68, 68));
    logo->setAlignment(Qt::AlignCenter);
    hv->addWidget(logo);
    hv->addSpacing(6);
    auto *t = label(tr("Be in the meeting, not in your notes."), "PageTitle");
    t->setAlignment(Qt::AlignCenter);
    hv->addWidget(t);
    auto *sub = label(tr("Record a meeting and AfterLine writes the transcript and notes, privately, on this computer."),
                      "Muted");
    m_homeIntro = sub;
    sub->setAlignment(Qt::AlignCenter);
    hv->addWidget(sub);
    auto *start = new QPushButton(icon("record", Theme::color(Token::OnAccent)), tr("Start a recording"));
    start->setObjectName("RecordButton");
    start->setCursor(Qt::PointingHandCursor);
    auto *sr = new QHBoxLayout;
    sr->addStretch();
    sr->addWidget(start);
    sr->addStretch();
    hv->addSpacing(12);
    hv->addLayout(sr);
    auto *hint = label(tr("or press Ctrl+R"), "Muted");
    hint->setAlignment(Qt::AlignCenter);
    hv->addWidget(hint);
    hv->addSpacing(26);
    // The three tip cards explain the app before the first meeting; after that they are clutter.
    m_homeSteps = new QWidget;
    auto *steps = new QHBoxLayout(m_homeSteps);
    steps->setContentsMargins(0, 0, 0, 0);
    steps->setSpacing(12);
    const QList<std::tuple<QString, QString, QString>> stepList = {
        {"record", tr("Record"), tr("Any app or the whole computer, with your microphone on its own track.")},
        {"transcript", tr("Transcribe"), tr("Live while you talk, then a careful transcript when you stop.")},
        {"notes", tr("Notes"), tr("Summary, decisions and action items, each linked to the moment it was said.")},
    };
    for (const auto &[ic, title, text] : stepList) {
        auto *c = new QWidget;
        c->setObjectName("Card");
        c->setAttribute(Qt::WA_StyledBackground);
        auto *cv = new QVBoxLayout(c);
        cv->setContentsMargins(16, 14, 16, 16);
        cv->setSpacing(6);
        auto *i = new QLabel;
        i->setPixmap(icon(ic, Theme::color(Token::Accent)).pixmap(20, 20));
        cv->addWidget(i);
        cv->addWidget(label(title, "SectionTitle"));
        cv->addWidget(label(text, "Muted"));
        cv->addStretch();
        steps->addWidget(c, 1);
    }
    hv->addWidget(m_homeSteps);
    // December and January: the year recap, one click away.
    hv->addSpacing(14);
    m_recapPromo = new QPushButton;
    m_recapPromo->setObjectName("RecapPromo");
    m_recapPromo->setCursor(Qt::PointingHandCursor);
    m_recapPromo->setAccessibleName(tr("Open your year recap"));
    {
        auto *row = new QHBoxLayout(m_recapPromo);
        row->setContentsMargins(22, 16, 18, 16);
        row->setSpacing(16);
        auto *spark = new QLabel;
        spark->setPixmap(icon("sparkles", Theme::color(Token::OnAccent)).pixmap(30, 30));
        auto *text = new QVBoxLayout;
        text->setSpacing(2);
        m_recapPromoTitle = new QLabel;
        m_recapPromoTitle->setObjectName("RecapPromoTitle");
        QFont serif(recapSerifFamily());
        serif.setPixelSize(26);
        m_recapPromoTitle->setFont(serif);
        auto *sub = new QLabel(tr("Hours, words, your filler words, talking vs listening and more."));
        sub->setObjectName("RecapPromoText");
        sub->setWordWrap(true);
        text->addWidget(m_recapPromoTitle);
        text->addWidget(sub);
        auto *pill = new QLabel(tr("See your year →"));
        pill->setObjectName("RecapPromoPill");
        for (QWidget *w : {static_cast<QWidget *>(spark), static_cast<QWidget *>(m_recapPromoTitle),
                           static_cast<QWidget *>(sub), static_cast<QWidget *>(pill)})
            w->setAttribute(Qt::WA_TransparentForMouseEvents);
        row->addWidget(spark, 0, Qt::AlignVCenter);
        row->addLayout(text, 1);
        row->addWidget(pill, 0, Qt::AlignVCenter);
        // A button does not grow with its layout on its own.
        m_recapPromo->setMinimumHeight(row->sizeHint().height() + 12);
        m_recapPromo->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    }
    m_recapPromo->hide();
    connect(m_recapPromo, &QPushButton::clicked, this, &MainWindow::showRecap);
    hv->addWidget(m_recapPromo);
    homeLayout->addWidget(box, 0, 0, Qt::AlignCenter);
    connect(start, &QPushButton::clicked, this, &MainWindow::showRecord);

    m_record = new RecordView(ctx);
    m_meeting = new MeetingView(ctx);
    m_settings = new SettingsView(ctx);
    m_tasks = new TasksView(ctx);
    m_recap = new RecapView(ctx);
    m_pages->addWidget(m_recap);
    connect(m_recap, &RecapView::closeRequested, this, &MainWindow::showHome);
    for (QWidget *w : {m_home, static_cast<QWidget *>(m_record), static_cast<QWidget *>(m_meeting),
                       static_cast<QWidget *>(m_settings), static_cast<QWidget *>(m_tasks)})
        m_pages->addWidget(w);

    connect(m_library, &LibraryView::recordClicked, this, &MainWindow::showRecord);
    connect(m_library, &LibraryView::settingsClicked, this, &MainWindow::showSettings);
    connect(m_library, &LibraryView::openMeeting, this, &MainWindow::showMeeting);
    connect(m_library, &LibraryView::tasksClicked, this, &MainWindow::showTasks);
    connect(m_settings, &SettingsView::recapRequested, this, &MainWindow::showRecap);
    connect(m_settings, &SettingsView::importRequested, this, &MainWindow::chooseImport);
    setAcceptDrops(canImportAudio());
    connect(m_library, &LibraryView::meetingRenamed, this, [this](const QString &id) {
        if (m_pages->currentWidget() == m_meeting && m_meeting->meetingId() == id)
            m_meeting->reload();
    });
    connect(m_library, &LibraryView::foldersChanged, this, [this] {
        if (m_pages->currentWidget() == m_meeting)
            m_meeting->reload();
    });
    connect(m_library, &LibraryView::organizeRequested, this, [this] {
        const ModelSpec *notes = findModel(m_ctx.settings->notesModel());
        if (!notes || !notes->installed()) {
            inform(this, tr("Organizing needs the notes model"),
                   tr("AfterLine files meetings into folders using the same model that writes the notes. Download it "
                      "in Settings → AI models."),
                   Tone::Info, "sparkles");
            return;
        }
        const int n = m_ctx.processing->organizeAll();
        inform(this, n ? tr("Organizing your meetings") : tr("Nothing to organize"),
               n ? (n == 1 ? tr("AfterLine is reading 1 meeting and will file it into one of your folders, or "
                                "suggest a new folder for it.")
                           : tr("AfterLine is reading %1 meetings and will file each one into one of your folders, "
                                "or suggest a new folder. Meetings it is unsure about are left where they are.")
                                 .arg(n))
                 : tr("Every meeting with notes is already in a folder."),
               Tone::Info, "sparkles");
    });
    connect(ctx.processing, &Processing::organized, this, [this](const QString &id) {
        m_library->refresh();
        if (m_pages->currentWidget() == m_meeting && m_meeting->meetingId() == id)
            m_meeting->reload();
    });
    connect(m_tasks, &TasksView::openMeeting, this, [this](const QString &id, double t) { showMeeting(id, t); });
    connect(m_tasks, &TasksView::changed, m_library, &LibraryView::refresh);
    connect(m_record, &RecordView::stopped, this, [this](const QString &id) {
        m_library->refresh();
        showMeeting(id);
    });
    connect(m_meeting, &MeetingView::deleted, this, [this] {
        m_library->refresh();
        showHome();
    });
    connect(m_meeting, &MeetingView::changed, m_library, &LibraryView::refresh);
    connect(m_meeting, &MeetingView::openMeeting, this, &MainWindow::showMeeting);
    connect(m_meeting, &MeetingView::showSettings, this, &MainWindow::showSettings);
    connect(m_settings, &SettingsView::themeChanged, this, &MainWindow::themeChanged);
    connect(m_settings, &SettingsView::closeRequested, this, [this] {
        if (m_previous && m_previous != m_settings) {
            m_pages->setCurrentWidget(m_previous);
            if (m_previous == m_meeting)
                m_meeting->reload();
        } else {
            showHome();
        }
    });
    connect(m_pages, &QStackedWidget::currentChanged, this, [this] {
        if (m_pages->currentWidget() == m_record)
            m_record->activate();
        else
            m_record->deactivate();
    });

    connect(ctx.recording, &RecordingController::recordingStarted, this, [this] {
        m_library->refresh();
        setWindowTitle(tr("● Recording — AfterLine"));
    });
    connect(ctx.recording, &RecordingController::recordingStopped, this, [this] {
        m_library->setRecording(false, {});
        setWindowTitle("AfterLine");
    });
    connect(ctx.recording, &RecordingController::statusChanged, this, [this] {
        const QString time = formatTime(m_ctx.recording->elapsed());
        m_library->setRecording(true, time);
        setWindowTitle(tr("● Recording %1 — AfterLine").arg(time));
    });
    auto liveId = std::make_shared<QString>();
    connect(ctx.processing, &Processing::progress, this,
            [this, liveId](const QString &id, Processing::Kind kind, double f, const QString &) {
                if (kind == Processing::Kind::Ask || kind == Processing::Kind::Organize)
                    return;
                *liveId = id;
                m_library->setLiveStatus(id, (kind == Processing::Kind::Transcript ? tr("Transcribing %1%")
                                                                                   : tr("Notes %1%"))
                                                 .arg(int(f * 100)));
            });
    connect(ctx.processing, &Processing::finished, this,
            [this](const QString &id, Processing::Kind, bool, const QString &) {
                m_library->setLiveStatus(id, {});
                m_library->refresh();
            });
    connect(ctx.processing, &Processing::queueChanged, this, [this, liveId] {
        // Work moved back in line (another meeting went first) shows as waiting.
        if (!liveId->isEmpty() &&
            !(m_ctx.processing->busy() && m_ctx.processing->currentMeetingId() == *liveId)) {
            m_library->setLiveStatus(*liveId, {});
            liveId->clear();
        }
        m_library->refresh();
    });

    // Downloads in the sidebar footer.
    auto updateDownloads = [this] {
        QString text;
        int percent = -1;
        for (const auto &spec : modelCatalog())
            if (m_ctx.models->isDownloading(spec.id) && spec.kind != ModelKind::SpeechDetector) {
                text = tr("Downloading %1…").arg(spec.name);
                percent = 0;
            }
        m_library->setDownloadStatus(text, percent);
    };
    connect(ctx.models, &ModelManager::changed, this, updateDownloads);
    connect(ctx.models, &ModelManager::progress, this, [this](const QString &id, qint64 got, qint64 total) {
        const ModelSpec *s = findModel(id);
        if (s && s->kind != ModelKind::SpeechDetector && total > 0)
            m_library->setDownloadStatus(tr("Downloading %1 · %2 of %3").arg(s->name, formatBytes(got), formatBytes(total)),
                                         int(got * 100 / total));
    });
    connect(ctx.models, &ModelManager::finished, this, [this, updateDownloads](const QString &id, bool ok, const QString &err) {
        updateDownloads();
        const ModelSpec *s = findModel(id);
        if (!ok && s && s->kind != ModelKind::SpeechDetector && !err.contains(tr("paused")))
            inform(this, tr("Download problem"), tr("%1: %2").arg(s->name, err), Tone::Warning);
        if (ok && m_pages->currentWidget() == m_meeting)
            m_meeting->reload();
    });

    setupShortcuts();
    showHome();
}

void MainWindow::setupShortcuts()
{
    auto add = [this](const QKeySequence &k, auto fn) {
        auto *s = new QShortcut(k, this);
        s->setContext(Qt::ApplicationShortcut);
        connect(s, &QShortcut::activated, this, fn);
    };
    add(QKeySequence(Qt::CTRL | Qt::Key_R), [this] {
        if (m_ctx.recording->recording()) {
            m_ctx.recording->stop();
        } else if (m_pages->currentWidget() == m_record) {
            m_record->startOrStop();
        } else {
            showRecord();
        }
    });
    add(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_P), [this] { m_record->togglePause(); });
    add(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_M), [this] { m_record->toggleMicrophone(); });
    add(QKeySequence(Qt::CTRL | Qt::Key_M), [this] { m_record->markMoment(); });
    add(QKeySequence(Qt::CTRL | Qt::Key_F), [this] {
        if (m_pages->currentWidget() == m_meeting)
            m_meeting->findInTranscript();
        else
            m_library->focusSearch();
    });
    add(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F), [this] { m_library->focusSearch(); });
    add(QKeySequence(Qt::CTRL | Qt::Key_Comma), [this] { showSettings(); });
    add(QKeySequence(Qt::CTRL | Qt::Key_E), [this] {
        if (m_pages->currentWidget() == m_meeting)
            m_meeting->exportMeeting();
    });
    add(QKeySequence(Qt::CTRL | Qt::Key_K), [this] {
        if (m_pages->currentWidget() == m_meeting)
            m_meeting->toggleAsk();
        else if (m_pages->currentWidget() == m_record && m_ctx.recording->recording())
            m_record->catchUp();
    });
    for (int i = 0; i < 3; ++i)
        add(QKeySequence(Qt::CTRL | Qt::Key(Qt::Key_1 + i)), [this, i] {
            if (m_pages->currentWidget() == m_meeting)
                m_meeting->showTab(i);
        });
    // Space plays/pauses unless typing.
    auto *space = new QShortcut(QKeySequence(Qt::Key_Space), m_meeting);
    space->setContext(Qt::WidgetWithChildrenShortcut);
    connect(space, &QShortcut::activated, this, [this] {
        QWidget *f = QApplication::focusWidget();
        if (qobject_cast<QLineEdit *>(f) || qobject_cast<QPlainTextEdit *>(f))
            return;
        m_meeting->togglePlay();
    });
    add(QKeySequence::Quit, [this] {
        if (confirmQuit()) {
            m_quitting = true;
            qApp->quit();
        }
    });
}

void MainWindow::showRecord()
{
    m_library->select({});
    m_pages->setCurrentWidget(m_record);
}

void MainWindow::showMeeting(const QString &id, double seekTo)
{
    if (id.isEmpty())
        return;
    if (m_ctx.recording->recording() && id == m_ctx.recording->meetingId()) {
        showRecord();
        return;
    }
    m_library->select(id);
    m_meeting->open(id, seekTo);
    m_pages->setCurrentWidget(m_meeting);
}

void MainWindow::recordFrom(const QString &sourceKey, bool start)
{
    showRecord();
    m_record->preselectSource(sourceKey);
    if (start && !m_ctx.recording->recording())
        m_record->startOrStop();
}

void MainWindow::updateRecapPromo()
{
    const QDate today = QDate::currentDate();
    bool show = false;
    const int year = RecapView::defaultYear();
    if (today.month() == 12 || today.month() == 1) {
        int inYear = 0;
        for (const auto &m : m_ctx.store->list())
            inYear += m.created.toLocalTime().date().year() == year;
        show = inYear >= 3;
    }
    const bool fresh = m_ctx.store->list().isEmpty();
    m_homeSteps->setVisible(fresh);
    m_homeIntro->setVisible(fresh);
    m_recapPromoTitle->setText(tr("Your %1, written down").arg(year));
    m_recapPromo->setVisible(show);
}

void MainWindow::toggleMicrophone() { m_record->toggleMicrophone(); }

void MainWindow::showRecap()
{
    m_library->select({});
    m_recap->showYear(RecapView::defaultYear());
    m_pages->setCurrentWidget(m_recap);
}

void MainWindow::showTasks()
{
    m_library->select({});
    m_tasks->reload();
    m_pages->setCurrentWidget(m_tasks);
}

void MainWindow::showSettings()
{
    if (m_pages->currentWidget() != m_settings)
        m_previous = m_pages->currentWidget();
    m_pages->setCurrentWidget(m_settings);
}

void MainWindow::showHome()
{
    if (m_ctx.recording->recording()) {
        showRecord();
        return;
    }
    m_meeting->closeMeeting();
    m_library->select({});
    updateRecapPromo();
    m_pages->setCurrentWidget(m_home);
}

QString MainWindow::currentMeetingId() const
{
    return m_pages->currentWidget() == m_meeting ? m_meeting->meetingId() : QString();
}

void MainWindow::bringToFront()
{
    show();
    setWindowState((windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    raise();
    activateWindow();
}

bool MainWindow::confirmQuit()
{
    if (!m_ctx.recording->recording())
        return true;
    if (!confirm(this, tr("A recording is in progress"), tr("Stop and save the recording before quitting?"),
                 tr("Stop, save and quit"), Tone::Warning, "record"))
        return false;
    m_ctx.recording->stop();
    return true;
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    m_ctx.settings->setWindowGeometry(saveGeometry());
    if (m_quitting) {
        e->accept();
        return;
    }
    // Closing the window must never silently drop a recording: keep running
    // in the tray, or ask.
    const bool tray = QSystemTrayIcon::isSystemTrayAvailable();
    if (tray && (m_ctx.settings->closeToTray() || m_ctx.recording->recording())) {
        hide();
        e->ignore();
        Q_EMIT hiddenToTray();
        return;
    }
    if (!confirmQuit()) {
        e->ignore();
        return;
    }
    m_quitting = true;
    e->accept();
    qApp->quit();
}

namespace {
QStringList importableFiles(const QMimeData *mime)
{
    QStringList files;
    if (!mime || !mime->hasUrls())
        return files;
    const QStringList ext = importExtensions();
    for (const QUrl &u : mime->urls())
        if (u.isLocalFile() && ext.contains(QFileInfo(u.toLocalFile()).suffix().toLower()))
            files << u.toLocalFile();
    return files;
}
}  // namespace

void MainWindow::dragEnterEvent(QDragEnterEvent *e)
{
    if (!importableFiles(e->mimeData()).isEmpty())
        e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *e)
{
    const QStringList files = importableFiles(e->mimeData());
    if (files.isEmpty())
        return;
    e->acceptProposedAction();
    importFiles(files);
}

void MainWindow::chooseImport()
{
    if (!canImportAudio()) {
        inform(this, tr("Import is not available"),
               tr("This build of AfterLine was made without FFmpeg, so it cannot read audio or video files."),
               Tone::Warning, "upload");
        return;
    }
    QString dir = m_ctx.settings->lastImportDir();
    if (dir.isEmpty() || !QFileInfo::exists(dir))
        dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    const QStringList files =
        QFileDialog::getOpenFileNames(this, tr("Import recordings"), dir, importFileFilter());
    if (files.isEmpty())
        return;
    m_ctx.settings->setLastImportDir(QFileInfo(files.first()).absolutePath());
    importFiles(files);
}

void MainWindow::importFiles(const QStringList &files)
{
    if (files.isEmpty())
        return;
    // Create the meetings first (on this thread), then decode them one by one.
    QVector<QPair<QString, QString>> jobs;  // meeting id, file
    for (const QString &f : files)
        jobs.append({prepareImport(*m_ctx.store, f), f});
    QVector<QPair<QString, QString>> dirs;  // file, meeting dir
    for (const auto &j : jobs)
        dirs.append({j.second, m_ctx.store->get(j.first).dir});
    m_library->refresh();

    auto *wait = new QProgressDialog(tr("Importing…"), QString(), 0, 1000, this);
    wait->setWindowTitle(tr("Importing recordings"));
    wait->setWindowModality(Qt::WindowModal);
    wait->setMinimumDuration(0);
    wait->setValue(0);
    QPointer<MainWindow> self(this);
    QPointer<QProgressDialog> dlg(wait);
    std::thread([self, dlg, jobs, dirs] {
        const int n = jobs.size();
        for (int i = 0; i < n; ++i) {
            const QString name = QFileInfo(dirs[i].first).fileName();
            QMetaObject::invokeMethod(qApp, [dlg, i, n, name] {
                if (dlg)
                    dlg->setLabelText(n > 1 ? tr("Importing %1 (%2 of %3)…").arg(name).arg(i + 1).arg(n)
                                            : tr("Importing %1…").arg(name));
            });
            QString error;
            const double duration = importAudio(dirs[i].first, dirs[i].second, [dlg, i, n](double f) {
                QMetaObject::invokeMethod(qApp, [dlg, i, n, f] {
                    if (dlg)
                        dlg->setValue(int((i + f) / n * 1000));
                });
            }, &error);
            const QString id = jobs[i].first;
            QMetaObject::invokeMethod(qApp, [self, id, duration, error, name, last = i == n - 1, dlg] {
                if (!self)
                    return;
                if (!finishImport(*self->m_ctx.store, id, duration)) {
                    self->m_library->refresh();
                    inform(self, tr("Could not import %1").arg(name),
                           error.isEmpty() ? tr("The file could not be read.") : error, Tone::Warning, "upload");
                } else {
                    QString err;
                    if (!self->m_ctx.processing->transcribeAndWriteNotes(id, &err) && last)
                        inform(self, tr("Imported, not transcribed yet"), err, Tone::Info, "transcript");
                    self->m_library->refresh();
                    self->showMeeting(id);
                }
                if (last && dlg)
                    dlg->deleteLater();
            });
        }
    }).detach();
}

}  // namespace afterline::ui
