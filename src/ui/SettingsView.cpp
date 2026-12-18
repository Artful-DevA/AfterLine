// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ui/SettingsView.h"

#include "app/AudioImport.h"
#include "app/MeetingStore.h"
#include "app/ModelManager.h"
#include "app/Processing.h"
#include "app/RecordingController.h"
#include "app/Settings.h"
#include "app/UpdateChecker.h"
#include "core/Paths.h"
#include "ui/Dialogs.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QFile>
#include <QApplication>
#include <QProcess>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QRegularExpression>
#include <QLineEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStorageInfo>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

namespace afterline::ui {

ModelRow::ModelRow(AppContext ctx, const ModelSpec &spec, QButtonGroup *group, QWidget *parent)
    : QWidget(parent), m_ctx(ctx), m_spec(spec)
{
    setObjectName("ModelRow");
    setAttribute(Qt::WA_StyledBackground);
    auto *h = new QHBoxLayout(this);
    h->setContentsMargins(14, 12, 14, 12);
    m_radio = new QRadioButton;
    m_radio->setAccessibleName(tr("Use %1").arg(spec.name));
    if (group)
        group->addButton(m_radio);
    else
        m_radio->hide();
    h->addWidget(m_radio, 0, Qt::AlignTop);
    auto *v = new QVBoxLayout;
    QString title = spec.name;
    if (spec.id == recommendedModel(spec.kind))
        title += "  ·  " + tr("Recommended for this computer");
    auto *name = label(title);
    QFont f = name->font();
    f.setWeight(QFont::DemiBold);
    name->setFont(f);
    v->addWidget(name);
    v->addWidget(label(spec.description, "Muted"));
    v->addWidget(label(tr("%1 download · %2 of memory · %3 · %4")
                           .arg(formatBytes(spec.bytes), formatBytes(qint64(spec.memoryMB) * 1000 * 1000),
                                spec.license, spec.languages),
                       "Muted"));
    m_progress = new QProgressBar;
    m_progress->setRange(0, 1000);
    m_progress->setFixedHeight(6);
    v->addWidget(m_progress);
    m_status = label({}, "Muted");
    v->addWidget(m_status);
    h->addLayout(v, 1);
    m_download = new QPushButton(icon("download"), tr("Download"));
    m_cancel = new QPushButton(tr("Pause"));
    m_remove = iconButton("trash", tr("Remove %1").arg(spec.name));
    h->addWidget(m_download, 0, Qt::AlignTop);
    h->addWidget(m_cancel, 0, Qt::AlignTop);
    h->addWidget(m_remove, 0, Qt::AlignTop);

    connect(m_download, &QPushButton::clicked, this, [this] {
        QString err;
        if (!m_ctx.models->download(m_spec.id, &err))
            inform(this, tr("Cannot download"), err, Tone::Warning);
        refresh();
    });
    connect(m_cancel, &QPushButton::clicked, this, [this] { m_ctx.models->cancel(m_spec.id); });
    connect(m_remove, &QPushButton::clicked, this, [this] {
        if (confirm(this, tr("Remove %1?").arg(m_spec.name),
                    tr("%1 will be freed. Your meetings are not affected, and you can download the model again later.")
                        .arg(formatBytes(m_spec.bytes)),
                    tr("Remove"), Tone::Danger))
            m_ctx.models->remove(m_spec.id);
    });
    connect(ctx.models, &ModelManager::changed, this, &ModelRow::refresh);
    connect(ctx.models, &ModelManager::progress, this, [this](const QString &id, qint64 got, qint64 total) {
        if (id != m_spec.id)
            return;
        m_progress->setValue(total > 0 ? int(got * 1000 / total) : 0);
        m_status->setText(tr("Downloading… %1 of %2").arg(formatBytes(got), formatBytes(total)));
    });
    connect(ctx.models, &ModelManager::verifying, this, [this](const QString &id) {
        if (id == m_spec.id)
            m_status->setText(tr("Checking the download…"));
    });
    connect(ctx.models, &ModelManager::finished, this, [this](const QString &id, bool ok, const QString &err) {
        if (id != m_spec.id)
            return;
        refresh();
        if (!ok)
            m_status->setText(err);
    });
    refresh();
}

void ModelRow::refresh()
{
    const bool installed = m_spec.installed();
    const bool downloading = m_ctx.models->isDownloading(m_spec.id);
    m_download->setVisible(!installed && !downloading);
    m_cancel->setVisible(downloading);
    m_remove->setVisible(installed);
    m_progress->setVisible(downloading);
    m_radio->setEnabled(installed);
    if (installed)
        m_status->setText(tr("Installed"));
    else if (!downloading)
        m_status->setText(QFileInfo::exists(m_spec.path() + ".part") ? tr("Download paused") : tr("Not downloaded"));
}

QWidget *modelList(AppContext ctx, ModelKind kind, QWidget *parent)
{
    auto *w = new QWidget(parent);
    auto *v = new QVBoxLayout(w);
    v->setContentsMargins(0, 0, 0, 0);
    auto *group = new QButtonGroup(w);
    const QString selected = kind == ModelKind::Speech ? ctx.settings->speechModel() : ctx.settings->notesModel();
    bool anyInstalled = false;
    for (const auto &spec : modelsOfKind(kind))
        anyInstalled |= spec.installed();
    QList<QWidget *> others;
    for (const auto &spec : modelsOfKind(kind)) {
        auto *row = new ModelRow(ctx, spec, group, w);
        row->radio()->setChecked(spec.id == selected);
        QObject::connect(row->radio(), &QRadioButton::toggled, w, [ctx, kind, id = spec.id](bool on) {
            if (!on)
                return;
            if (kind == ModelKind::Speech)
                ctx.settings->setSpeechModel(id);
            else
                ctx.settings->setNotesModel(id);
        });
        if (spec.id == selected || !anyInstalled)
            v->addWidget(row);
        else
            others << row;
    }
    // Only the model in use is shown; the others wait behind a link.
    if (!others.isEmpty()) {
        auto *more = new QWidget(w);
        auto *mv = new QVBoxLayout(more);
        mv->setContentsMargins(0, 0, 0, 0);
        for (auto *row : others)
            mv->addWidget(row);
        more->hide();
        auto *link = new QPushButton(QObject::tr("Other models (%1)").arg(others.size()), w);
        link->setObjectName("LinkButton");
        link->setCursor(Qt::PointingHandCursor);
        QObject::connect(link, &QPushButton::clicked, w, [more, link, n = others.size()] {
            more->setVisible(!more->isVisible());
            link->setText(more->isVisible() ? QObject::tr("Hide other models")
                                            : QObject::tr("Other models (%1)").arg(n));
        });
        v->addWidget(link, 0, Qt::AlignLeft);
        v->addWidget(more);
    }
    return w;
}

// ---------------------------------------------------------------------------

SettingsView::SettingsView(AppContext ctx, QWidget *parent) : QWidget(parent), m_ctx(ctx)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);
    auto *page = new QWidget;
    scroll->setWidget(page);
    auto *center = new QHBoxLayout(page);
    auto *content = new QWidget;
    content->setMaximumWidth(760);
    center->addStretch();
    center->addWidget(content, 10);
    center->addStretch();
    auto *root = new QVBoxLayout(content);
    root->setContentsMargins(24, 28, 24, 40);
    root->setSpacing(14);
    QVBoxLayout *v = root;

    auto *head = new QHBoxLayout;
    head->addWidget(label(tr("Settings"), "PageTitle"), 1);
    auto *close = new QPushButton(tr("Done"));
    connect(close, &QPushButton::clicked, this, &SettingsView::closeRequested);
    head->addWidget(close);
    v->addLayout(head);

    // Each section is a card; what follows a section() call goes into it.
    auto section = [&](const QString &title, const QString &help = {}) {
        auto *card = new QWidget;
        card->setObjectName("Card");
        card->setAttribute(Qt::WA_StyledBackground);
        root->addWidget(card);
        v = new QVBoxLayout(card);
        v->setContentsMargins(22, 18, 22, 20);
        v->setSpacing(10);
        v->addWidget(label(title, "SectionTitle"));
        if (!help.isEmpty())
            v->addWidget(label(help, "Muted"));
        v->addSpacing(4);
    };
    auto toggle = [&](const QString &text, bool on, auto setter) {
        auto *t = new ToggleSwitch(text);
        t->setChecked(on);
        connect(t, &QCheckBox::toggled, this, [this, setter](bool value) { (m_ctx.settings->*setter)(value); });
        v->addWidget(t);
        return t;
    };

    // Explanations live in tooltips: the page shows what you can change.
    auto explain = [](QWidget *w, const QString &text) {
        w->setToolTip(text);
        w->setWhatsThis(text);
    };

    // General
    section(tr("General"));
    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto *theme = new QComboBox;
    theme->addItem(tr("Follow the system"), "system");
    theme->addItem(tr("Light"), "light");
    theme->addItem(tr("Dark"), "dark");
    theme->setCurrentIndex(std::max(0, theme->findData(ctx.settings->theme())));
    form->addRow(tr("Appearance"), theme);
    connect(theme, &QComboBox::currentIndexChanged, this, [this, theme] {
        m_ctx.settings->setTheme(theme->currentData().toString());
        Q_EMIT themeChanged();
    });
    v->addLayout(form);
    explain(toggle(tr("Suggest recording when a call starts"), ctx.settings->suggestRecording(),
                   &Settings::setSuggestRecording),
            tr("When Zoom, Teams, Slack, Discord or a browser starts using your microphone, AfterLine asks whether "
               "to record. It never records on its own."));
    explain(toggle(tr("Stop recording when the call ends"), ctx.settings->autoStopWhenCallEnds(),
                   &Settings::setAutoStopWhenCallEnds),
            tr("When the meeting app stops using your microphone (you left the call) or is closed, or when "
               "nothing has been heard for 5 minutes (10 while a call app still has your microphone), AfterLine "
               "counts down, then stops and saves. You can keep recording instead."));
    toggle(tr("Keep running in the system tray when the window is closed"), ctx.settings->closeToTray(),
           &Settings::setCloseToTray);
    if (!UpdateChecker::managedElsewhere())
        explain(toggle(tr("Tell me when a new version is out"), ctx.settings->checkForUpdates(),
                       &Settings::setCheckForUpdates),
                tr("Once a day AfterLine asks GitHub for the latest version number. Nothing about you or your "
                   "meetings is sent."));

    // Transcription
    section(tr("Transcription"), tr("Runs on this computer. No internet needed once a model is downloaded."));
    auto *tf = new QFormLayout;
    tf->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto *lang = new QComboBox;
    for (const auto &code : Settings::supportedLanguages())
        lang->addItem(Settings::languageName(code), code);
    lang->setCurrentIndex(std::max(0, lang->findData(ctx.settings->language())));
    connect(lang, &QComboBox::currentIndexChanged, this,
            [this, lang] { m_ctx.settings->setLanguage(lang->currentData().toString()); });
    tf->addRow(tr("Meeting language"), lang);
    // Names and terms spelled the person's way.
    auto *words = new QLineEdit(ctx.settings->vocabulary().join(", "));
    words->setPlaceholderText(tr("People, companies, products: Priya, Northwind…"));
    words->setClearButtonEnabled(true);
    explain(words, tr("People, companies and products, separated by commas. New transcripts and notes spell them "
                      "this way."));
    connect(words, &QLineEdit::editingFinished, this, [this, words] {
        QStringList list;
        for (const QString &w : words->text().split(QRegularExpression("[,;\\n]"), Qt::SkipEmptyParts))
            if (!w.simplified().isEmpty() && !list.contains(w.simplified(), Qt::CaseInsensitive))
                list << w.simplified();
        m_ctx.settings->setVocabulary(list);
    });
    tf->addRow(tr("Names and words"), words);
    v->addLayout(tf);
    explain(toggle(tr("Show a live transcript while recording"), ctx.settings->liveTranscript(),
                   &Settings::setLiveTranscript),
            tr("Written quickly as people speak, using a little of the processor. The careful transcript is still "
               "made from the whole recording when it ends."));
    toggle(tr("Transcribe automatically when a recording ends"), ctx.settings->autoTranscribe(),
           &Settings::setAutoTranscribe);
    v->addSpacing(4);
    v->addWidget(modelList(ctx, ModelKind::Speech));

    // Notes
    section(tr("Notes"), tr("Written on this computer. Every item links to the moment it was said."));
    toggle(tr("Write notes automatically after transcription"), ctx.settings->autoNotes(), &Settings::setAutoNotes);
    explain(toggle(tr("File new meetings into folders automatically"), ctx.settings->autoOrganize(),
                   &Settings::setAutoOrganize),
            tr("After the notes, AfterLine puts the meeting in one of your folders when the match is clear (you "
               "can undo it), or suggests a new folder."));
    v->addSpacing(4);
    v->addWidget(modelList(ctx, ModelKind::Notes));

    // Your meetings: where they are, bringing more in, the year recap.
    section(tr("Your meetings"), tr("Plain files on this computer. No account, no uploads, no telemetry."));
    qint64 used = 0;
    int meetingCount = 0;
    QDirIterator it(meetingsDir(), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        used += it.fileInfo().size();
        meetingCount += it.fileName() == "meeting.json";
    }
    auto *pathRow = new QWidget;
    pathRow->setObjectName("ModelRow");
    pathRow->setAttribute(Qt::WA_StyledBackground);
    auto *pr = new QHBoxLayout(pathRow);
    pr->setContentsMargins(14, 10, 10, 10);
    auto *folderIcon = new QLabel;
    folderIcon->setPixmap(icon("folder", Theme::color(Token::Accent)).pixmap(22, 22));
    pr->addWidget(folderIcon, 0, Qt::AlignTop);
    auto *pv = new QVBoxLayout;
    auto *pathLabel = label(QDir::toNativeSeparators(meetingsDir()));
    QFont pathFont = pathLabel->font();
    pathFont.setWeight(QFont::DemiBold);
    pathLabel->setFont(pathFont);
    pv->addWidget(pathLabel);
    pv->addWidget(label(tr("%1 meetings · %2 used · %3 free on this disk")
                            .arg(meetingCount)
                            .arg(formatBytes(used), formatBytes(QStorageInfo(meetingsDir()).bytesAvailable())),
                        "Muted"));
    pr->addLayout(pv, 1);
    explain(pathRow, tr("Each meeting is a folder with its audio, transcript and notes, in plain files you can back "
                        "up or sync. Recordings are not encrypted by AfterLine; use your system's disk encryption "
                        "if this computer is shared or could be lost."));
    auto *open = new QPushButton(icon("folder"), tr("Open"));
    connect(open, &QPushButton::clicked, this, [] { QDesktopServices::openUrl(QUrl::fromLocalFile(meetingsDir())); });
    auto *change = new QPushButton(tr("Change…"));
    connect(change, &QPushButton::clicked, this, &SettingsView::changeStorage);
    pr->addWidget(open, 0, Qt::AlignTop);
    pr->addWidget(change, 0, Qt::AlignTop);
    v->addWidget(pathRow);
    auto *mr = new QHBoxLayout;
    mr->setSpacing(8);
    auto *importButton = new QPushButton(icon("upload", Theme::color(Token::Text)), tr("Import recordings…"));
    importButton->setCursor(Qt::PointingHandCursor);
    importButton->setEnabled(canImportAudio());
    explain(importButton, canImportAudio()
                              ? tr("MP3, M4A, MP4, WAV and other audio or video files, transcribed and noted like "
                                   "any meeting. The originals are not changed. You can also drag files onto the "
                                   "window.")
                              : tr("This build of AfterLine was made without FFmpeg, so it cannot import files."));
    connect(importButton, &QPushButton::clicked, this, &SettingsView::importRequested);
    auto *recap = new QPushButton(icon("sparkles", Theme::color(Token::Accent)), tr("Your year in meetings"));
    recap->setCursor(Qt::PointingHandCursor);
    connect(recap, &QPushButton::clicked, this, &SettingsView::recapRequested);
    mr->addWidget(importButton);
    mr->addWidget(recap);
    mr->addStretch();
    v->addLayout(mr);

    // Help
    section(tr("Help and feedback"), tr("AfterLine is made by one person, and every report helps."));
    auto *fb = new QHBoxLayout;
    fb->setSpacing(8);
    auto *bug = new QPushButton(icon("alert", Theme::color(Token::Text)), tr("Report a problem"));
    auto *idea = new QPushButton(icon("bulb", Theme::color(Token::Text)), tr("Suggest an idea"));
    auto *logs = new QPushButton(icon("folder", Theme::color(Token::Text)), tr("Open logs folder"));
    for (auto *b : {bug, idea, logs}) {
        b->setCursor(Qt::PointingHandCursor);
        fb->addWidget(b);
    }
    fb->addStretch();
    v->addLayout(fb);
    connect(bug, &QPushButton::clicked, this, [this] { reportProblem(this, m_ctx, false); });
    connect(idea, &QPushButton::clicked, this, [this] { reportProblem(this, m_ctx, true); });
    connect(logs, &QPushButton::clicked, this,
            [] { QDesktopServices::openUrl(QUrl::fromLocalFile(logsDir())); });

    // Advanced: closed until asked for.
    auto *advLink = new QPushButton(tr("Show advanced settings"));
    advLink->setObjectName("LinkButton");
    advLink->setCursor(Qt::PointingHandCursor);
    root->addWidget(advLink, 0, Qt::AlignLeft);
    section(tr("Advanced"));
    QWidget *advCard = v->parentWidget();
    advCard->hide();
    connect(advLink, &QPushButton::clicked, this, [advLink, advCard] {
        advCard->setVisible(!advCard->isVisible());
        advLink->setText(advCard->isVisible() ? tr("Hide advanced settings") : tr("Show advanced settings"));
    });
    auto *af = new QFormLayout;
    af->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    auto *quality = new QComboBox;
    quality->addItem(tr("Fast"), "fast");
    quality->addItem(tr("Balanced"), "balanced");
    quality->addItem(tr("Accurate (slower)"), "accurate");
    quality->setCurrentIndex(std::max(0, quality->findData(ctx.settings->quality())));
    connect(quality, &QComboBox::currentIndexChanged, this,
            [this, quality] { m_ctx.settings->setQuality(quality->currentData().toString()); });
    af->addRow(tr("Decoding"), quality);
    auto *threads = new QSpinBox;
    threads->setRange(0, std::max(1, QThread::idealThreadCount()));
    threads->setSpecialValueText(tr("Automatic"));
    threads->setValue(ctx.settings->threads());
    explain(threads, tr("Processing runs at low priority, and the full transcript and notes wait until a recording "
                        "ends, so your call keeps the computer's full attention."));
    connect(threads, &QSpinBox::valueChanged, this, [this](int n) { m_ctx.settings->setThreads(n); });
    af->addRow(tr("Processor threads"), threads);
    auto *own = new QLineEdit(ctx.settings->ownFillerWords().join(", "));
    own->setPlaceholderText(tr("e.g. bro, lowkey, at the end of the day"));
    explain(own, tr("Words or phrases you know you overuse, separated by commas. They count every time you say "
                    "them. Built-in filler words only count when they are padding (“it was, like, hard”), not when "
                    "they mean something (“I like it”)."));
    connect(own, &QLineEdit::editingFinished, this, [this, own] {
        QStringList words;
        for (const QString &w : own->text().split(',', Qt::SkipEmptyParts))
            if (!w.trimmed().isEmpty() && !words.contains(w.trimmed(), Qt::CaseInsensitive))
                words << w.trimmed();
        m_ctx.settings->setOwnFillerWords(words);
        own->setText(words.join(", "));
    });
    af->addRow(tr("Your filler words"), own);
    v->addLayout(af);
#ifndef Q_OS_MACOS
    explain(toggle(tr("Use the graphics card"), ctx.settings->useGpu(), &Settings::setUseGpu),
            tr("Transcripts and notes are made much faster on the graphics card (NVIDIA, AMD or Intel, including "
               "graphics built into the processor), with the same models and the same results. If the card "
               "fails, the processor takes over. Turn this off if a game slows down while AfterLine works."));
#endif
    auto *import = new QPushButton(icon("file"), tr("Import a model file…"));
    import->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    explain(import, tr("For computers without internet: download the model files on another computer (the links "
                       "are on the AfterLine website), copy them over, and import them here. AfterLine checks each "
                       "file before using it."));
    auto *importStatus = label({}, "Muted");
    connect(import, &QPushButton::clicked, this, [this, importStatus] {
        const QString path = QFileDialog::getOpenFileName(this, tr("Import a model file"), {},
                                                          tr("Model files (*.bin *.gguf)"));
        if (path.isEmpty())
            return;
        importStatus->setText(tr("Checking the file…"));
        m_ctx.models->importFile(path);
    });
    connect(ctx.models, &ModelManager::imported, this,
            [importStatus](const QString &, bool, const QString &msg) { importStatus->setText(msg); });
    v->addWidget(import);
    v->addWidget(importStatus);

    section(tr("About"));
    v->addWidget(label(tr("AfterLine %1 · Private meeting notes.<br>Free during the beta. Source available under the PolyForm Noncommercial licence. Built with "
                          "Qt, PipeWire, Opus, SQLite, whisper.cpp and llama.cpp; see the third-party notices "
                          "installed with the application.<br><a href='https://afterline-linux.netlify.app'>Website</a>"
                          " · <a href='https://github.com/Artful-DevA/AfterLine'>Source code and issues</a>")
                           .arg(AFTERLINE_VERSION)));
    for (auto *l : content->findChildren<QLabel *>())
        if (l->text().contains("<a ")) {
            l->setOpenExternalLinks(true);
            l->setTextFormat(Qt::RichText);
        }
    root->addStretch();
}

void SettingsView::changeStorage()
{
    if (m_ctx.recording->recording() || m_ctx.processing->busy()) {
        inform(this, tr("Not right now"),
               tr("Wait until the recording and any transcription or notes in progress have finished, then try "
                  "again."),
               Tone::Info, "clock");
        return;
    }
    const QString picked = QFileDialog::getExistingDirectory(this, tr("Choose where to save recordings"),
                                                             QDir::homePath());
    if (picked.isEmpty())
        return;
    // An empty folder is used as it is; otherwise AfterLine makes its own
    // folder inside it, so your other files are never mixed in.
    QString target = QDir::cleanPath(picked);
    if (!QDir(target).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot) &&
        !QFileInfo::exists(target + "/folders.json"))
        target += "/AfterLine Meetings";
    const QString current = QDir::cleanPath(meetingsDir());
    if (target == current)
        return;
    if (target.startsWith(current + "/")) {
        inform(this, tr("Choose another folder"), tr("The new folder cannot be inside the current one."),
               Tone::Warning);
        return;
    }
    QDir().mkpath(target);
    const QFileInfo ti(target);
    if (!ti.isDir() || !ti.isWritable()) {
        inform(this, tr("Cannot save there"), tr("AfterLine cannot write to %1.").arg(target), Tone::Warning);
        return;
    }
    qint64 needed = 0;
    QDirIterator it(current, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        needed += it.fileInfo().size();
    }
    if (QStorageInfo(target).bytesAvailable() < needed + 200 * 1024 * 1024) {
        inform(this, tr("Not enough space"),
               tr("Your meetings need %1, and the new place has %2 free.")
                   .arg(formatBytes(needed), formatBytes(QStorageInfo(target).bytesAvailable())),
               Tone::Warning);
        return;
    }
    if (!confirm(this, tr("Move your meetings?"),
                 tr("Your meetings (%1) will be moved to:\n%2\n\nNew recordings will be saved there too. AfterLine "
                    "restarts when the move is done.")
                     .arg(formatBytes(needed), QDir::toNativeSeparators(target)),
                 tr("Move and restart"), Tone::Neutral, "folder"))
        return;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString error;
    // Copy everything first; remove the originals only once all of it is in
    // the new place, so an interrupted move never loses a meeting.
    bool ok = true;
    QDirIterator files(current, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    QStringList copied;
    while (ok && files.hasNext()) {
        const QString src = files.next();
        const QString rel = QDir(current).relativeFilePath(src);
        const QString dst = target + "/" + rel;
        QDir().mkpath(QFileInfo(dst).absolutePath());
        if (QFileInfo::exists(dst) || !QFile::copy(src, dst)) {
            ok = false;
            error = tr("Could not copy %1.").arg(rel);
        } else {
            copied << dst;
        }
    }
    if (!ok) {
        for (const auto &c : copied)
            QFile::remove(c);
        QApplication::restoreOverrideCursor();
        inform(this, tr("The meetings were not moved"), error + " " + tr("Nothing was changed."), Tone::Warning);
        return;
    }
    m_ctx.settings->setMeetingsDir(target == defaultMeetingsDir() ? QString() : target);
    QDir(current).removeRecursively();
    // The search index is rebuilt from the folders in their new place.
    QFile::remove(databasePath());
    QFile::remove(databasePath() + "-wal");
    QFile::remove(databasePath() + "-shm");
    QApplication::restoreOverrideCursor();
    // Start again once this instance has exited (one AfterLine at a time).
    QProcess::startDetached("/bin/sh", {"-c", "sleep 1; exec \"$0\"", QCoreApplication::applicationFilePath()});
    QCoreApplication::quit();
}

}  // namespace afterline::ui
