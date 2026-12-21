// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ui/RecordView.h"

#include "app/LiveTranscriber.h"
#include "app/MeetingStore.h"
#include "app/Processing.h"
#include "app/Settings.h"
#include "core/Transcript.h"
#include "ui/Dialogs.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"

#include <cmath>

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QTextBrowser>
#include <QStackedWidget>
#include <QUuid>
#include <QVBoxLayout>

namespace afterline::ui {

using audio::CaptureStream;

namespace {
// How far back Catch me up looks (measured with bench/catchup).
constexpr double kCatchUpSeconds = 60;

QWidget *card(QWidget *parent = nullptr)
{
    auto *w = new QWidget(parent);
    w->setObjectName("Card");
    w->setAttribute(Qt::WA_StyledBackground);
    return w;
}
}  // namespace

RecordView::RecordView(AppContext ctx, QWidget *parent) : QWidget(parent), m_ctx(ctx)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(36, 28, 36, 28);
    m_stack = new QStackedWidget;
    // The setup page is a centred column; the recording page uses the width.
    auto *idleHolder = new QWidget;
    auto *ih = new QHBoxLayout(idleHolder);
    ih->setContentsMargins(0, 0, 0, 0);
    auto *idle = buildIdle();
    idle->setMaximumWidth(660);
    ih->addStretch(1);
    ih->addWidget(idle, 6);
    ih->addStretch(1);
    auto *idleScroll = new QScrollArea;
    idleScroll->setWidget(idleHolder);
    idleScroll->setWidgetResizable(true);
    idleScroll->setFrameShape(QFrame::NoFrame);
    idleScroll->setStyleSheet("QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }");
    m_stack->addWidget(idleScroll);
    m_stack->addWidget(buildRecording());
    outer->addWidget(m_stack);

    m_timerTick.setInterval(100);
    connect(&m_timerTick, &QTimer::timeout, this, &RecordView::tick);
    m_testTimeout.setSingleShot(true);
    m_testTimeout.setInterval(30000);
    connect(&m_testTimeout, &QTimer::timeout, this, [this] { setTesting(false); });
    connect(ctx.recording, &RecordingController::sourcesChanged, this, &RecordView::reloadSources);
    connect(ctx.recording, &RecordingController::warning, this, &RecordView::showWarning);
    connect(ctx.recording, &RecordingController::warningCleared, this, [this] { m_warning->hide(); });
    connect(ctx.recording, &RecordingController::autoStopPending, this, [this](const QString &app, int seconds) {
        m_autoStopApp = app;
        m_autoStopSeconds = seconds;
        m_autoStopSince.start();
        m_autoStop->show();
        tick();
    });
    connect(ctx.recording, &RecordingController::autoStopCancelled, this, [this] { m_autoStop->hide(); });
    connect(ctx.recording, &RecordingController::recordingStopped, this, [this](const QString &id) {
        m_autoStop->hide();
        showRecording(false);
        Q_EMIT stopped(id);
    });
    connect(ctx.recording, &RecordingController::recordingStarted, this, [this] { showRecording(true); });
    connect(ctx.recording, &RecordingController::pausedChanged, this, [this](bool paused) {
        m_pause->setText(paused ? tr("Resume") : tr("Pause"));
        m_pause->setIcon(icon(paused ? "record" : "pause"));
        m_dot->setPaused(paused);
        m_state->setText(paused ? tr("PAUSED · NOTHING IS BEING RECORDED") : tr("RECORDING"));
        if (!paused)
            updateMicButton();
    });
    connect(ctx.live, &LiveTranscriber::lineAdded, this, [this](const LiveLine &l) {
        if (l.source == m_partialSource)
            m_partial.clear();
        renderLive();
    });
    connect(ctx.live, &LiveTranscriber::linesChanged, this, &RecordView::renderLive);
    connect(ctx.live, &LiveTranscriber::partial, this, [this](const QString &source, const QString &text) {
        m_partial = text;
        m_partialSource = source;
        renderLive();
    });
    connect(ctx.live, &LiveTranscriber::stateChanged, this, &RecordView::updateLiveState);
    reloadSources();
    showRecording(ctx.recording->recording());
}

namespace {
// A section header inside a card: tinted icon tile, title and a muted line.
QWidget *sectionHeader(const QString &iconName, const QString &title, const QString &subtitle, QWidget *trailing = nullptr)
{
    auto *w = new QWidget;
    auto *h = new QHBoxLayout(w);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(12);
    auto *tile = new QLabel;
    tile->setFixedSize(38, 38);
    tile->setAlignment(Qt::AlignCenter);
    tile->setPixmap(icon(iconName, Theme::color(Token::Accent)).pixmap(20, 20));
    tile->setStyleSheet(QString("background: %1; border-radius: 10px;").arg(Theme::hex(Token::AccentSoft)));
    h->addWidget(tile, 0, Qt::AlignTop);
    auto *t = new QVBoxLayout;
    t->setSpacing(1);
    t->addWidget(label(title, "SectionTitle"));
    t->addWidget(label(subtitle, "Muted"));
    h->addLayout(t, 1);
    if (trailing)
        h->addWidget(trailing, 0, Qt::AlignVCenter);
    return w;
}
}  // namespace

QWidget *RecordView::buildIdle()
{
    auto *page = new QWidget;
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(0, 12, 0, 12);
    v->setSpacing(14);
    v->addStretch(1);
    v->addWidget(label(tr("NEW RECORDING"), "Eyebrow"));
    v->addWidget(label(tr("What should AfterLine record?"), "PageTitle"));
    v->addWidget(label(tr("Everything stays on this computer: the audio, the transcript and the notes."), "Muted"));
    v->addSpacing(4);

    m_audioProblem = label({}, "ErrorText");
    m_audioProblem->hide();
    v->addWidget(m_audioProblem);

    // Call audio
    auto *c = card();
    auto *g = new QVBoxLayout(c);
    g->setContentsMargins(20, 18, 20, 18);
    g->setSpacing(12);
    g->addWidget(sectionHeader("computer", tr("Call audio"), tr("What the other people in the meeting say.")));
    auto *row = new QHBoxLayout;
    row->setSpacing(8);
    m_source = new QComboBox;
    m_source->setIconSize({20, 20});
    m_source->setItemDelegate(new TwoLineDelegate(m_source));
    m_source->setAccessibleName(tr("Record audio from"));
    m_source->setMinimumContentsLength(20);
    m_source->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_source->setMinimumHeight(40);
    m_source->setMaxVisibleItems(12);
    row->addWidget(m_source, 1);
    auto *refresh = iconButton("refresh", tr("Look for applications and devices again"));
    refresh->setFixedSize(40, 40);
    connect(refresh, &QPushButton::clicked, this, &RecordView::reloadSources);
    row->addWidget(refresh);
    g->addLayout(row);
    m_sourceDetail = label({}, "Muted");
    g->addWidget(m_sourceDetail);
    v->addWidget(c);

    // Microphone
    auto *mc = card();
    auto *mg = new QVBoxLayout(mc);
    mg->setContentsMargins(20, 18, 20, 18);
    mg->setSpacing(12);
    m_includeMic = new ToggleSwitch({});
    m_includeMic->setAccessibleName(tr("Include my microphone"));
    m_includeMic->setChecked(m_ctx.settings->includeMicrophone());
    m_includeMic->setFixedWidth(44);
    mg->addWidget(sectionHeader("mic", tr("Your microphone"),
                                tr("Recorded on its own track, so the transcript can tell your words from the "
                                   "call's. When this is off, AfterLine never opens the microphone. You can also turn it "
                                   "off and on during the recording."),
                                m_includeMic));
    m_mic = new QComboBox;
    m_mic->setAccessibleName(tr("Microphone"));
    m_mic->setItemDelegate(new TwoLineDelegate(m_mic));
    m_mic->setMinimumHeight(40);
    mg->addWidget(m_mic);
    auto *meterRow = new QHBoxLayout;
    meterRow->setSpacing(12);
    m_test = new QPushButton(icon("mic"), tr("Test"));
    m_test->setToolTip(tr("Listen to the microphone for a moment, to check that it works"));
    m_test->setCursor(Qt::PointingHandCursor);
    meterRow->addWidget(m_test);
    m_previewMeter = new LevelMeter;
    m_previewMeter->setToolTip(tr("Speak to check that the microphone works"));
    m_previewMeter->setActive(false);
    meterRow->addWidget(m_previewMeter, 1);
    mg->addLayout(meterRow);
    v->addWidget(mc);

    // Live transcript
    auto *lc = card();
    auto *lg = new QVBoxLayout(lc);
    lg->setContentsMargins(20, 16, 20, 16);
    m_liveToggle = new ToggleSwitch({});
    m_liveToggle->setAccessibleName(tr("Show a live transcript while recording"));
    m_liveToggle->setChecked(m_ctx.settings->liveTranscript());
    m_liveToggle->setFixedWidth(44);
    lg->addWidget(sectionHeader("transcript", tr("Live transcript"),
                                tr("See what is said while you record. A careful transcript and notes are made "
                                   "when you stop."),
                                m_liveToggle));
    v->addWidget(lc);

    m_start = new QPushButton(icon("record", Theme::color(Token::OnAccent)), tr("Start recording"));
    m_start->setObjectName("RecordButton");
    m_start->setIconSize({18, 18});
    m_start->setCursor(Qt::PointingHandCursor);
    m_start->setToolTip(tr("Start recording (Ctrl+R)"));
    auto *startRow = new QHBoxLayout;
    startRow->addStretch();
    startRow->addWidget(m_start);
    startRow->addStretch();
    v->addSpacing(8);
    v->addLayout(startRow);
    auto *consent = label(tr("Make sure everyone in the conversation knows it is being recorded, and has agreed "
                             "where the law requires it."),
                          "Muted");
    consent->setAlignment(Qt::AlignCenter);
    v->addWidget(consent);
    v->addStretch(2);

    connect(m_start, &QPushButton::clicked, this, &RecordView::start);
    connect(m_source, &QComboBox::currentIndexChanged, this, &RecordView::updateDetail);
    connect(m_includeMic, &QCheckBox::toggled, this, [this](bool on) {
        m_ctx.settings->setIncludeMicrophone(on);
        m_mic->setEnabled(on);
        m_test->setEnabled(on);
        if (!on)
            setTesting(false);
    });
    connect(m_liveToggle, &QCheckBox::toggled, this, [this](bool on) { m_ctx.settings->setLiveTranscript(on); });
    connect(m_test, &QPushButton::clicked, this, [this] { setTesting(!m_testing); });
    connect(m_mic, &QComboBox::currentIndexChanged, this, &RecordView::updatePreview);
    return page;
}

void RecordView::markMoment()
{
    if (m_markRow->isVisible())
        closeMarkNote();  // keep what was typed for the previous mark
    const int index = m_ctx.recording->addMark();
    if (index < 0)
        return;
    m_markIndex = index;
    m_markLabel->setText(tr("Marked at %1").arg(formatTime(m_ctx.recording->elapsed())));
    m_markNote->clear();
    m_markRow->show();
    m_markTimer->start();
}

void RecordView::closeMarkNote()
{
    m_markTimer->stop();
    if (m_markIndex >= 0 && !m_markNote->text().trimmed().isEmpty())
        m_ctx.recording->setMarkNote(m_markIndex, m_markNote->text());
    m_markIndex = -1;
    m_markNote->clear();
    m_markRow->hide();
}

QWidget *RecordView::buildRecording()
{
    auto *page = new QWidget;
    auto *v = new QVBoxLayout(page);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(16);

    // Header: status, title, controls.
    auto *top = new QHBoxLayout;
    top->setSpacing(10);
    m_dot = new RecordingDot;
    top->addWidget(m_dot);
    m_state = label(tr("RECORDING"), "Eyebrow");
    m_state->setAccessibleName(tr("Recording status"));
    top->addWidget(m_state, 1);
    m_pause = new QPushButton(icon("pause"), tr("Pause"));
    m_pause->setObjectName("PauseButton");
    m_pause->setToolTip(tr("Pause (Ctrl+Shift+P)"));
    m_micButton = new QPushButton;
    m_micButton->setObjectName("PauseButton");
    m_stop = new QPushButton(icon("stop", QColor(Qt::white)), tr("Stop and save"));
    m_stop->setObjectName("StopButton");
    m_stop->setToolTip(tr("Stop and save (Ctrl+R)"));
    m_mark = new QPushButton(icon("flag"), tr("Mark"));
    m_mark->setObjectName("PauseButton");
    m_mark->setToolTip(tr("Mark this moment (Ctrl+M). It goes at the top of the notes, with what was just said."));
    m_mark->setAccessibleName(tr("Mark this moment"));
    for (auto *b : {m_pause, m_stop, m_micButton, m_mark})
        b->setCursor(Qt::PointingHandCursor);
    top->addWidget(m_mark);
    top->addWidget(m_micButton);
    top->addWidget(m_pause);
    top->addWidget(m_stop);
    v->addLayout(top);

    // After marking: a short, optional note, then it goes away by itself.
    m_markRow = new QWidget;
    auto *mr = new QHBoxLayout(m_markRow);
    mr->setContentsMargins(0, 0, 0, 0);
    mr->setSpacing(10);
    m_markLabel = label({}, "Muted");
    mr->addWidget(m_markLabel);
    m_markNote = new QLineEdit;
    m_markNote->setPlaceholderText(tr("Add a note (optional), then Enter"));
    m_markNote->setAccessibleName(tr("Note for the marked moment"));
    m_markNote->setMaxLength(200);
    mr->addWidget(m_markNote, 1);
    m_markRow->hide();
    v->addWidget(m_markRow);
    m_markTimer = new QTimer(this);
    m_markTimer->setSingleShot(true);
    m_markTimer->setInterval(8000);
    connect(m_markTimer, &QTimer::timeout, this, &RecordView::closeMarkNote);
    connect(m_markNote, &QLineEdit::textEdited, m_markTimer, qOverload<>(&QTimer::start));
    connect(m_markNote, &QLineEdit::returnPressed, this, &RecordView::closeMarkNote);
    connect(m_mark, &QPushButton::clicked, this, &RecordView::markMoment);
    // Marks from here, Ctrl+M or the tray menu: the button counts them.
    connect(m_ctx.recording, &RecordingController::marked, this,
            [this] { m_mark->setText(tr("Mark (%1)").arg(m_ctx.recording->markCount())); });

    m_title = new QLineEdit;
    m_title->setObjectName("TitleEdit");
    m_title->setAccessibleName(tr("Meeting title"));
    m_title->setPlaceholderText(tr("Meeting title"));
    v->addWidget(m_title);
    connect(m_title, &QLineEdit::editingFinished, this, [this] {
        MeetingInfo m = m_ctx.store->get(m_ctx.recording->meetingId());
        const QString t = m_title->text().trimmed();
        if (m.isValid() && !t.isEmpty() && t != m.title) {
            m.title = t;
            m.titleIsAuto = false;
            m_ctx.store->save(m);
        }
    });

    auto *columns = new QHBoxLayout;
    columns->setSpacing(16);

    // Left: time and the two tracks.
    auto *left = new QVBoxLayout;
    left->setSpacing(12);
    auto *c = card();
    // A fixed width: status texts of different lengths must not shift the
    // layout or squeeze the device names.
    c->setFixedWidth(330);
    auto *g = new QGridLayout(c);
    g->setContentsMargins(20, 16, 20, 20);
    g->setHorizontalSpacing(10);
    g->setVerticalSpacing(6);
    m_timer = label("0:00", "Timer");
    m_timer->setAccessibleName(tr("Recording duration"));
    g->addWidget(m_timer, 0, 0, 1, 3);
    g->addWidget(hline(), 1, 0, 1, 3);
    g->setRowMinimumHeight(1, 14);
    // Each track: icon, name, and its state on the line below; then the meter.
    auto addTrack = [&](int row, const QString &iconName, QLabel *&name, QLabel *&state, LevelMeter *&meter) {
        auto *ic = new QLabel;
        ic->setPixmap(icon(iconName, Theme::color(Token::Muted)).pixmap(18, 18));
        g->addWidget(ic, row, 0, Qt::AlignTop);
        auto *text = new QVBoxLayout;
        text->setSpacing(0);
        name = new QLabel;
        QFont f = name->font();
        f.setWeight(QFont::DemiBold);
        name->setFont(f);
        name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        text->addWidget(name);
        state = label({}, "Muted");
        state->setWordWrap(false);
        state->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        text->addWidget(state);
        g->addLayout(text, row, 1, 1, 2);
        meter = new LevelMeter;
        g->addWidget(meter, row + 1, 0, 1, 3);
        g->setRowMinimumHeight(row + 2, 10);
    };
    addTrack(2, "computer", m_computerLabel, m_computerState, m_computerMeter);
    addTrack(5, "mic", m_micLabel, m_micState, m_micMeter);
    m_micRow = c;
    g->setColumnStretch(1, 1);
    left->addWidget(c);

    m_warning = new QWidget;
    m_warning->setObjectName("WarningBanner");
    m_warning->setAttribute(Qt::WA_StyledBackground);
    m_warning->setFixedWidth(330);
    auto *wl = new QHBoxLayout(m_warning);
    wl->setContentsMargins(14, 12, 8, 12);
    auto *wi = new QLabel;
    wi->setPixmap(icon("alert", Theme::color(Token::Warning)).pixmap(20, 20));
    wl->addWidget(wi, 0, Qt::AlignTop);
    auto *wt = new QVBoxLayout;
    m_warningTitle = label({}, "SectionTitle");
    m_warningText = label({});
    wt->addWidget(m_warningTitle);
    wt->addWidget(m_warningText);
    wl->addLayout(wt, 1);
    auto *close = iconButton("close", tr("Dismiss"));
    connect(close, &QPushButton::clicked, m_warning, &QWidget::hide);
    wl->addWidget(close, 0, Qt::AlignTop);
    m_warning->hide();
    left->addWidget(m_warning);

    // The call seems to be over: stopping soon, unless the person says no.
    m_autoStop = new QWidget;
    m_autoStop->setObjectName("Banner");
    m_autoStop->setAttribute(Qt::WA_StyledBackground);
    m_autoStop->setFixedWidth(330);
    {
        auto *al = new QVBoxLayout(m_autoStop);
        al->setContentsMargins(14, 12, 14, 12);
        al->setSpacing(8);
        m_autoStopText = label({});
        m_autoStopText->setWordWrap(true);
        al->addWidget(m_autoStopText);
        auto *keep = new QPushButton(tr("Keep recording"));
        keep->setObjectName("Primary");
        keep->setCursor(Qt::PointingHandCursor);
        connect(keep, &QPushButton::clicked, this, [this] { m_ctx.recording->keepRecording(); });
        auto *stopNow = new QPushButton(tr("Stop now"));
        stopNow->setCursor(Qt::PointingHandCursor);
        connect(stopNow, &QPushButton::clicked, this, [this] { m_ctx.recording->stop(); });
        auto *row = new QHBoxLayout;
        row->addWidget(keep);
        row->addWidget(stopNow);
        row->addStretch();
        al->addLayout(row);
    }
    m_autoStop->hide();
    left->addWidget(m_autoStop);
    auto *safe = label(tr("Audio is written to disk continuously. Closing the window keeps recording in the "
                          "background."),
                       "Muted");
    safe->setFixedWidth(330);
    left->addWidget(safe);
    left->addStretch();
    columns->addLayout(left);

    // Right: live transcript.
    auto *lc = card();
    auto *lv = new QVBoxLayout(lc);
    lv->setContentsMargins(20, 16, 8, 12);
    lv->setSpacing(8);
    auto *lh = new QHBoxLayout;
    lh->addWidget(label(tr("Live transcript"), "SectionTitle"));
    auto *pill = new QLabel(tr("PRELIMINARY"));
    pill->setObjectName("Pill");
    pill->setToolTip(tr("Written quickly while you record. The final transcript is made from the whole recording "
                        "when you stop, and is more accurate."));
    lh->addWidget(pill);
    lh->addStretch();
    m_catchUpButton = new QPushButton(icon("sparkles"), tr("Catch me up"));
    m_catchUpButton->setObjectName("SmallButton");
    m_catchUpButton->setToolTip(tr("Zoned out? What is going on in the last minute, and whether someone asked you "
                                   "something (Ctrl+K)"));
    m_catchUpButton->setCursor(Qt::PointingHandCursor);
    lh->addWidget(m_catchUpButton);
    lh->addSpacing(8);
    connect(m_catchUpButton, &QPushButton::clicked, this, &RecordView::catchUp);
    // Turn the live transcript off (or on) in the middle of a call; the
    // choice is remembered for the next recordings too.
    m_liveSwitch = new ToggleSwitch({});
    m_liveSwitch->setAccessibleName(tr("Live transcript on or off"));
    m_liveSwitch->setToolTip(tr("Turn the live transcript off to keep your computer quiet. The full transcript is "
                                "still made when you stop."));
    m_liveSwitch->setFixedWidth(44);
    lh->addWidget(m_liveSwitch);
    lh->addSpacing(12);
    lv->addLayout(lh);
    connect(m_liveSwitch, &QCheckBox::toggled, this, [this](bool on) {
        m_ctx.settings->setLiveTranscript(on);
        m_liveToggle->setChecked(on);
        if (!on) {
            m_ctx.live->stop();
            m_partial.clear();
        } else if (m_ctx.recording->recording() && !m_ctx.live->running()) {
            m_ctx.live->start(m_ctx.recording->meetingId());
        }
        m_live->setVisible(on);
        updateLiveState();
    });
    // The catch-up card sits above the transcript until closed.
    m_catchUp = new QWidget;
    m_catchUp->setObjectName("AnswerBubble");
    m_catchUp->setAttribute(Qt::WA_StyledBackground);
    {
        auto *cv = new QVBoxLayout(m_catchUp);
        cv->setContentsMargins(14, 10, 10, 12);
        cv->setSpacing(8);
        auto *ch = new QHBoxLayout;
        auto *eyebrow = new QLabel(tr("CATCH ME UP"));
        eyebrow->setObjectName("Eyebrow");
        ch->addWidget(eyebrow);
        ch->addStretch();
        auto *close = new QPushButton(icon("close"), {});
        close->setFlat(true);
        close->setToolTip(tr("Close (Esc)"));
        close->setAccessibleName(tr("Close catch-up"));
        close->setCursor(Qt::PointingHandCursor);
        ch->addWidget(close);
        cv->addLayout(ch);
        m_catchUpBody = new QLabel;
        m_catchUpBody->setObjectName("AnswerBubbleText");
        m_catchUpBody->setWordWrap(true);
        m_catchUpBody->setTextFormat(Qt::RichText);
        m_catchUpBody->setTextInteractionFlags(Qt::TextSelectableByMouse);
        m_catchUpBody->setMinimumWidth(1);
        m_catchUpBody->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        cv->addWidget(m_catchUpBody);
        m_catchUpAsk = new QLineEdit;
        m_catchUpAsk->setPlaceholderText(tr("Ask about this meeting so far…"));
        m_catchUpAsk->setAccessibleName(tr("Question about this meeting so far"));
        cv->addWidget(m_catchUpAsk);
        connect(close, &QPushButton::clicked, this, &RecordView::closeCatchUp);
        connect(m_catchUpAsk, &QLineEdit::returnPressed, this, [this] {
            const QString q = m_catchUpAsk->text().trimmed();
            if (!q.isEmpty() && m_catchUpRequest.isEmpty())
                askCatchUp(q);
        });
        auto *esc = new QShortcut(QKeySequence(Qt::Key_Escape), m_catchUp);
        esc->setContext(Qt::WidgetWithChildrenShortcut);
        connect(esc, &QShortcut::activated, this, &RecordView::closeCatchUp);
    }
    m_catchUp->hide();
    lv->addWidget(m_catchUp);
    m_catchUpDots.setInterval(400);
    connect(&m_catchUpDots, &QTimer::timeout, this, &RecordView::showCatchUpProgress);
    connect(m_ctx.processing, &Processing::answerReady, this, &RecordView::showCatchUpAnswer);
    connect(m_ctx.processing, &Processing::catchUpUrgent, this, &RecordView::showCatchUpUrgent);

    m_live = new QTextBrowser;
    m_live->setOpenLinks(false);
    m_live->setFrameShape(QFrame::NoFrame);
    m_live->setStyleSheet("QTextBrowser { background: transparent; }");
    lv->addWidget(m_live, 1);
    m_liveStatus = label({}, "Muted");
    lv->addWidget(m_liveStatus);
    columns->addWidget(lc, 1);
    v->addLayout(columns, 1);

    connect(m_pause, &QPushButton::clicked, this, &RecordView::togglePause);
    connect(m_micButton, &QPushButton::clicked, this, &RecordView::toggleMicrophone);
    connect(m_ctx.recording, &RecordingController::microphoneChanged, this, &RecordView::updateMicButton);
    connect(m_stop, &QPushButton::clicked, this, [this] { m_ctx.recording->stop(); });
    return page;
}

void RecordView::catchUp()
{
    if (!m_ctx.recording->recording())
        return;
    if (m_catchUp->isVisible() && m_catchUpRequest.isEmpty() && m_catchUpAsk->text().isEmpty() &&
        m_catchUpBody->text().contains("<b>")) {
        closeCatchUp();  // the shortcut toggles a shown summary
        return;
    }
    m_catchUpAsk->clear();
    askCatchUp({});
}

void RecordView::askCatchUp(const QString &question)
{
    m_catchUp->show();
    if (!m_catchUpRequest.isEmpty())
        return;  // one at a time
    const auto &all = m_ctx.live->lines();
    QString why;
    if (!m_ctx.settings->liveTranscript())
        why = tr("Catch me up reads the live transcript, which is off. Turn it on with the switch above; it "
                 "can only catch you up on what is said from then on.");
    else if (all.size() < 3)
        why = tr("Not enough has been said yet. Catch me up reads the live transcript, so try again in a "
                 "minute.");
    if (!why.isEmpty()) {
        setCatchUpText(why);
        return;
    }
    // The button looks at the last minute: in bench/catchup it found who was
    // asked what more often than 30 seconds or 2 minutes, and answers sooner
    // than 2 minutes. A question
    // looks at as much of the meeting as fits (newest first, about 16,000
    // characters).
    QVector<LiveLine> picked;
    int chars = 0;
    const double since = all.last().end - kCatchUpSeconds;
    for (int i = int(all.size()) - 1; i >= 0; --i) {
        if (question.isEmpty() ? all[i].end < since : chars + all[i].text.size() > 16000)
            break;
        chars += int(all[i].text.size()) + 20;
        picked.prepend(all[i]);
    }
    QJsonArray lines;
    for (const auto &l : picked)
        lines.append(QJsonObject{{"start", l.start}, {"source", l.source}, {"text", l.text}});
    m_catchUpLines = lines;
    m_catchUpRequest = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString error;
    if (!m_ctx.processing->catchUp(m_catchUpRequest, lines, question, &error)) {
        m_catchUpRequest.clear();
        setCatchUpText(error.toHtmlEscaped());
        return;
    }
    m_catchUpAsk->setEnabled(false);
    m_catchUpButton->setEnabled(false);
    m_catchUpSince.start();
    m_catchUpDots.start();
    m_catchUpQuestion = !question.isEmpty();
    m_catchUpUrgent.clear();
    m_catchUpLatest.clear();
    if (!m_catchUpQuestion) {
        // The newest lines straight away, while the rest is worked out.
        const QString muted = Theme::hex(Token::Muted);
        // What the transcript has not caught up with is not in the answer either.
        const double behind = m_ctx.live->behindSeconds();
        const QString freshness =
            behind >= 5 ? " · " + tr("transcript about %1 s behind").arg(std::lround(behind))
                        : QString();
        m_catchUpLatest = QString("<p style='margin:8px 0 4px 0; color:%1'>%2%3</p>")
                              .arg(muted, tr("Latest conversation"), freshness);
        for (qsizetype i = std::max<qsizetype>(0, picked.size() - 3); i < picked.size(); ++i) {
            const LiveLine &l = picked[i];
            const QString color =
                Theme::hex(l.source == "microphone" ? Token::TrackMicrophone : Token::TrackComputer);
            m_catchUpLatest += QString("<p style='margin:0 0 4px 0'><span style='color:%1; font-weight:600'>%2</span>"
                                       " <span style='color:%3'>%4</span> %5</p>")
                                   .arg(color, speakerName(l.source).toHtmlEscaped(), muted, formatTime(l.start),
                                        l.text.toHtmlEscaped());
        }
    }
    showCatchUpProgress();
}

void RecordView::closeCatchUp()
{
    if (!m_catchUpRequest.isEmpty())
        m_ctx.processing->cancelAsk(m_catchUpRequest);
    m_catchUpRequest.clear();
    m_catchUpDots.stop();
    m_catchUpAsk->setEnabled(true);
    m_catchUpAsk->clear();
    m_catchUpButton->setEnabled(true);
    m_catchUp->hide();
}

void RecordView::setCatchUpText(const QString &html) { m_catchUpBody->setText(html); }

void RecordView::showCatchUpProgress()
{
    const int dots = 1 + int(m_catchUpSince.elapsed() / 400) % 3;
    if (!m_catchUpUrgent.isEmpty()) {
        setCatchUpText(m_catchUpUrgent + "<p style='margin:0; color:" + Theme::hex(Token::Muted) + "'>" +
                       tr("Preparing the remaining context") + QString(".").repeated(dots) + "</p>" + m_catchUpLatest);
        return;
    }
    QString text = (m_catchUpQuestion ? tr("Looking through the meeting so far")
                                      : tr("Checking whether you were asked anything")) +
                   QString(".").repeated(dots);
    // Measured: about a minute on a 4-core processor without a graphics card.
    if (m_catchUpSince.elapsed() > 15000)
        text += "<br><span style='color:" + Theme::hex(Token::Muted) + "'>" +
                tr("This can take a minute on computers without a fast graphics card. The recording keeps going.") +
                "</span>";
    setCatchUpText(text + m_catchUpLatest);
}

QString RecordView::catchUpUrgentHtml(const QJsonObject &urgent) const
{
    const QString muted = Theme::hex(Token::Muted);
    const QString directed = urgent["directed"].toString();
    const QString request = urgent["request"].toString().toHtmlEscaped();
    auto para = [](const QString &html) { return "<p style='margin:0 0 6px 0'>" + html + "</p>"; };
    // Where it was said, word for word, so you can check it yourself.
    const QString source = urgent.contains("quote")
                               ? para(QString("<span style='color:%1'>%2 · “%3”</span>")
                                          .arg(muted, formatTime(urgent["start"].toDouble()),
                                               urgent["quote"].toString().toHtmlEscaped()))
                               : QString();
    if (directed == "you") {
        QString html = para(QString("<b style='color:%1'>%2</b><br>%3")
                                .arg(Theme::hex(Token::Accent), tr("What you were asked"), request)) +
                       source;
        if (!urgent["your_move"].toString().isEmpty())
            html += para("<b>" + tr("Your move:") + "</b> " + urgent["your_move"].toString().toHtmlEscaped());
        return html;
    }
    if (directed == "someone_else")
        return para(QString("<span style='color:%1'>%2</span><br>%3")
                        .arg(muted, tr("No direct request to you identified. A request to someone else:"), request)) +
               source;
    if (directed == "unclear")
        return para(QString("<b>%1</b><br>%2")
                        .arg(tr("A request, but it isn't clear who it is for:"), request)) +
               source;
    // The model can miss a request, so this never says there was none.
    return para(QString("<span style='color:%1'>%2</span>")
                    .arg(muted, tr("No direct request identified in the last %1 seconds.").arg(int(kCatchUpSeconds))));
}

void RecordView::showCatchUpUrgent(const QString &requestId, const QJsonObject &urgent)
{
    if (requestId != m_catchUpRequest || m_catchUpQuestion)
        return;
    m_catchUpUrgent = catchUpUrgentHtml(urgent);
    showCatchUpProgress();
}

void RecordView::showCatchUpAnswer(const QString &requestId, const QJsonObject &answer, const QString &error)
{
    if (requestId != m_catchUpRequest)
        return;  // someone else's question, or closed
    m_catchUpRequest.clear();
    m_catchUpDots.stop();
    m_catchUpAsk->setEnabled(true);
    m_catchUpButton->setEnabled(true);
    if (!error.isEmpty()) {
        setCatchUpText(error.toHtmlEscaped());
        return;
    }
    const QString muted = Theme::hex(Token::Muted);
    // Line numbers → times, so you can find the moment in the transcript below.
    auto times = [&](const QJsonArray &sources) {
        QStringList out;
        for (const auto s : sources) {
            const int n = s.toInt() - 1;
            if (n >= 0 && n < m_catchUpLines.size()) {
                const QString t = formatTime(m_catchUpLines[n].toObject()["start"].toDouble());
                if (!out.contains(t))
                    out << t;
            }
        }
        return out.isEmpty() ? QString()
                             : QString(" <span style='color:%1'>· %2</span>").arg(muted, out.join(", "));
    };
    QString html;
    if (answer.contains("answer")) {
        html = QString("<span style='color:%1'>%2</span><br>%3%4")
                   .arg(muted, answer["question"].toString().toHtmlEscaped(),
                        answer["answer"].toString().toHtmlEscaped(), times(answer["sources"].toArray()));
        m_catchUpAsk->clear();
    } else {
        auto line = [](const QString &label, const QString &text, const QString &color = {}) {
            const QString t = text.toHtmlEscaped();
            return QString("<p style='margin:0 0 6px 0'><b%1>%2</b> %3</p>")
                .arg(color.isEmpty() ? QString() : " style='color:" + color + "'", label, t);
        };
        html = catchUpUrgentHtml(answer);
        if (!answer["now"].toString().isEmpty())
            html += line(tr("Now:"), answer["now"].toString());
        const QJsonArray points = answer["points"].toArray();
        if (!points.isEmpty()) {
            html += "<ul style='margin:0 0 0 -24px'>";
            for (const auto v : points) {
                const QJsonObject p = v.toObject();
                // Word for word from the transcript when a number in the
                // summary could not be checked against it.
                const QString text = p["quoted"].toBool() ? "“" + p["text"].toString().toHtmlEscaped() + "”"
                                                          : p["text"].toString().toHtmlEscaped();
                html += "<li>" + text + times(p["sources"].toArray()) + "</li>";
            }
            html += "</ul>";
        }
    }
    setCatchUpText(html);
}

void RecordView::updateLiveState()
{
    const QString why = m_ctx.live->unavailableReason();
    if (!m_ctx.settings->liveTranscript())
        m_liveStatus->setText(tr("Live transcript is off, so your computer stays quiet. The full transcript is made "
                                 "when you stop recording."));
    else if (m_ctx.live->ready())
        m_liveStatus->setText(m_ctx.live->lines().isEmpty() ? tr("Listening. Sentences appear a few seconds after "
                                                                 "they are spoken.")
                                                            : QString());
    else if (m_ctx.live->running())
        m_liveStatus->setText(tr("Loading the speech recognition model…"));
    else if (!why.isEmpty())
        m_liveStatus->setText(why);
    else
        m_liveStatus->setText(tr("Live transcript stopped. The full transcript is made when you stop recording."));
    m_liveStatus->setVisible(!m_liveStatus->text().isEmpty());
}

void RecordView::renderLive()
{
    auto *bar = m_live->verticalScrollBar();
    const bool atEnd = bar->value() >= bar->maximum() - 8;
    const QString muted = Theme::hex(Token::Muted);
    QString html = "<style>p { margin: 0 0 12px 0; line-height: 140%; }</style>";
    // Consecutive sentences from the same side form one paragraph.
    const auto &lines = m_ctx.live->lines();
    for (int i = 0; i < lines.size(); ++i) {
        const LiveLine &l = lines[i];
        const bool mic = l.source == "microphone";
        const QString who = speakerName(l.source);
        const QString color = Theme::hex(mic ? Token::TrackMicrophone : Token::TrackComputer);
        QString text = l.text.toHtmlEscaped();
        while (i + 1 < lines.size() && lines[i + 1].source == l.source && lines[i + 1].start - lines[i].end < 4.0)
            text += " " + lines[++i].text.toHtmlEscaped();
        html += QString("<p><span style='color:%1; font-weight:600'>%2</span>"
                        "&nbsp;&nbsp;<span style='color:%3'>%4</span><br>%5</p>")
                    .arg(color, who.toHtmlEscaped(), muted, formatTime(l.start), text);
    }
    if (!m_partial.isEmpty())
        html += QString("<p style='color:%1'><i>%2…</i></p>").arg(muted, m_partial.toHtmlEscaped());
    m_live->setHtml(html);
    if (atEnd)
        bar->setValue(bar->maximum());
    updateLiveState();
}

void RecordView::setTesting(bool on)
{
    m_testing = on && m_includeMic->isChecked();
    m_test->setText(m_testing ? tr("Stop test") : tr("Test"));
    if (m_testing)
        m_testTimeout.start();
    else
        m_testTimeout.stop();
    updatePreview();
}

void RecordView::preselectSource(const QString &key)
{
    m_preselect = key;
    reloadSources();
}

void RecordView::reloadSources()
{
    QString keepSource = m_source->currentData().toString().isEmpty() ? m_ctx.settings->lastSource()
                                                                       : m_source->currentData().toString();
    if (!m_preselect.isEmpty()) {
        keepSource = m_preselect;
        m_preselect.clear();
    }
    const QString keepMic = m_mic->currentData().toString().isEmpty() ? m_ctx.settings->lastMicrophone()
                                                                       : m_mic->currentData().toString();
    {
        QSignalBlocker b1(m_source), b2(m_mic);
        m_source->clear();
        bool separatorAdded = false, outputsAdded = false;
        for (const auto &o : m_ctx.recording->computerSources()) {
            if (o.kind == CaptureStream::Kind::Application && !separatorAdded) {
                m_source->insertSeparator(m_source->count());
                separatorAdded = true;
            }
            if (o.kind == CaptureStream::Kind::OutputDevice && !outputsAdded) {
                m_source->insertSeparator(m_source->count());
                outputsAdded = true;
            }
            QString text = o.label;
            if (o.kind == CaptureStream::Kind::OutputDevice)
                text = tr("Output: %1").arg(o.label);
            m_source->addItem(appIcon(o.icon), text, o.key);
            m_source->setItemData(m_source->count() - 1, o.detail, Qt::ToolTipRole);
            m_source->setItemData(m_source->count() - 1, o.detail, Qt::UserRole + 1);
        }
        int i = m_source->findData(keepSource);
        m_source->setCurrentIndex(i >= 0 ? i : 0);
        m_mic->clear();
        for (const auto &o : m_ctx.recording->microphoneSources()) {
            m_mic->addItem(icon("mic"), o.label, o.key);
            if (o.detail != o.label)
                m_mic->setItemData(m_mic->count() - 1, o.detail, Qt::UserRole + 1);
        }
        i = m_mic->findData(keepMic);
        m_mic->setCurrentIndex(i >= 0 ? i : 0);
    }
    m_mic->setEnabled(m_includeMic->isChecked());
    m_test->setEnabled(m_includeMic->isChecked());
    const bool ok = m_ctx.recording->audioAvailable();
    m_audioProblem->setVisible(!ok);
    m_audioProblem->setText(m_ctx.recording->audioError());
    m_start->setEnabled(ok);
    updateDetail();
    updatePreview();
}

void RecordView::updateDetail()
{
    const QString key = m_source->currentData().toString();
    QString detail = m_source->currentData(Qt::UserRole + 1).toString();
    if (key == "default")
        detail = tr("Everything you hear, from every application. Notification sounds and music playing at the "
                    "same time will be recorded too; choose a single application to avoid that.");
    else if (key.startsWith("app:"))
        detail += (detail.isEmpty() ? QString() : QString(" ")) +
                  tr("Only this application's audio is recorded, even if it restarts its audio during the call.");
    m_sourceDetail->setText(detail);
}

void RecordView::updatePreview()
{
    if (!m_active || !m_testing || m_ctx.recording->recording() || !m_includeMic->isChecked()) {
        m_ctx.recording->stopMicrophonePreview();
        m_previewMeter->setActive(false);
        return;
    }
    const QString key = m_mic->currentData().toString();
    for (const auto &o : m_ctx.recording->microphoneSources())
        if (o.key == key) {
            m_ctx.recording->startMicrophonePreview(o);
            m_previewMeter->setActive(true);
            m_timerTick.start();
            return;
        }
}

void RecordView::activate()
{
    m_active = true;
    reloadSources();
    m_timerTick.start();
}

void RecordView::deactivate()
{
    m_active = false;
    m_testing = false;
    m_test->setText(tr("Test"));
    m_ctx.recording->stopMicrophonePreview();
    if (!m_ctx.recording->recording())
        m_timerTick.stop();
}

void RecordView::start()
{
    const QString key = m_source->currentData().toString();
    SourceOption computer;
    bool found = false;
    for (const auto &o : m_ctx.recording->computerSources())
        if (o.key == key) {
            computer = o;
            found = true;
        }
    if (!found) {
        inform(this, tr("Source not available"), tr("The selected source is no longer available. Choose another one."),
               Tone::Warning);
        reloadSources();
        return;
    }
    SourceOption mic;
    bool withMic = false;
    if (m_includeMic->isChecked()) {
        for (const auto &o : m_ctx.recording->microphoneSources())
            if (o.key == m_mic->currentData().toString()) {
                mic = o;
                withMic = true;
            }
    }
    m_ctx.settings->setLastSource(computer.key);
    if (withMic)
        m_ctx.settings->setLastMicrophone(mic.key);
    QString error;
    if (!m_ctx.recording->start(computer, withMic ? &mic : nullptr, &error)) {
        inform(this, tr("Could not start recording"), error, Tone::Warning);
        reloadSources();
    }
}

void RecordView::startOrStop()
{
    if (m_ctx.recording->recording())
        m_ctx.recording->stop();
    else if (m_start->isEnabled())
        start();
}

void RecordView::togglePause()
{
    if (!m_ctx.recording->recording())
        return;
    if (m_ctx.recording->paused())
        m_ctx.recording->resume();
    else
        m_ctx.recording->pause();
}

void RecordView::toggleMicrophone()
{
    if (!m_ctx.recording->recording())
        return;
    const bool on = !m_ctx.recording->microphoneOn();
    // A recording that started without the microphone uses the one chosen on
    // the Record page.
    SourceOption chosen;
    bool found = false;
    const QString key = m_mic->currentData().toString();
    for (const auto &o : m_ctx.recording->microphoneSources())
        if (!found && (o.key == key || key.isEmpty())) {
            chosen = o;
            found = true;
        }
    QString error;
    if (!m_ctx.recording->setMicrophoneOn(on, found ? &chosen : nullptr, &error))
        showWarning(tr("The microphone could not be turned on"), error);
    if (on && found && m_micLabel->text() == tr("Microphone off"))
        m_micLabel->setText(chosen.label);
    updateMicButton();
}

void RecordView::updateMicButton()
{
    if (!m_micButton)
        return;
    const bool on = m_ctx.recording->microphoneOn();
    m_micButton->setText(on ? tr("Mic on") : tr("Mic off"));
    m_micButton->setIcon(icon(on ? "mic" : "mic-off", on ? Theme::color(Token::Text) : Theme::color(Token::Danger)));
    m_micButton->setToolTip(on ? tr("Turn your microphone off, for a side conversation the recording should not "
                                    "hear (Ctrl+Shift+M)")
                               : tr("Turn your microphone back on (Ctrl+Shift+M)"));
    m_micMeter->setActive(on);
    if (!m_ctx.recording->paused())
        m_state->setText(on ? tr("RECORDING") : tr("RECORDING · YOUR MICROPHONE IS OFF"));
}

void RecordView::showRecording(bool recording)
{
    if (m_markRow && m_markRow->isVisible())
        closeMarkNote();
    if (m_mark && recording)
        m_mark->setText(tr("Mark"));
    if (m_catchUp && m_catchUp->isVisible())
        closeCatchUp();
    m_stack->setCurrentIndex(recording ? 1 : 0);
    if (recording) {
        const MeetingInfo m = m_ctx.store->get(m_ctx.recording->meetingId());
        m_title->setText(m.title);
        m_computerLabel->setText(m.sourceLabel);
        m_micLabel->setText(m.microphoneLabel.isEmpty() ? tr("Microphone off") : m.microphoneLabel);
        m_micMeter->setActive(!m.microphoneLabel.isEmpty());
        m_warning->hide();
        m_pause->setText(tr("Pause"));
        m_pause->setIcon(icon("pause"));
        m_dot->setPaused(false);
        m_state->setText(tr("RECORDING"));
        updateMicButton();
        m_timerTick.start();
        m_partial.clear();
        {
            QSignalBlocker block(m_liveSwitch);
            m_liveSwitch->setChecked(m_ctx.settings->liveTranscript());
        }
        m_live->setVisible(m_ctx.settings->liveTranscript());
        renderLive();
    } else {
        m_testing = false;
        m_test->setText(tr("Test"));
        updatePreview();
    }
}

void RecordView::tick()
{
    if (m_autoStop && m_autoStop->isVisible()) {
        const int left = std::max(0, m_autoStopSeconds - int(m_autoStopSince.elapsed() / 1000));
        m_autoStopText->setText(
            m_autoStopApp.isEmpty()
                ? tr("<b>Nothing has been heard for a while.</b><br>AfterLine will stop and save the recording in "
                     "%1 s.").arg(left)
                : tr("<b>The call in %1 seems to have ended.</b><br>AfterLine will stop and save the recording in "
                     "%2 s.").arg(m_autoStopApp.toHtmlEscaped()).arg(left));
    }
    if (!m_ctx.recording->recording()) {
        m_previewMeter->setLevel(m_ctx.recording->microphonePreviewLevel());
        return;
    }
    const auto st = m_ctx.recording->status();
    m_timer->setText(formatTime(st.seconds));
    auto describe = [](const audio::TrackStatus &t, bool mic) -> QString {
        using S = CaptureStream::State;
        switch (t.state) {
        case S::Active:
            if (!mic && t.linkedStreams > 1)
                return tr("%n audio streams", nullptr, t.linkedStreams);
            return tr("Receiving audio");
        case S::Waiting:
            return mic ? tr("Waiting for the microphone") : tr("Waiting for audio to play");
        case S::Lost:
            return mic ? tr("Disconnected") : tr("Source disconnected");
        case S::Failed:
            return tr("Not available");
        default:
            return {};
        }
    };
    m_computerState->setText(describe(st.computer, false));
    m_computerMeter->setLevel(st.computer.level);
    if (st.microphone.enabled && st.microphone.muted) {
        m_micState->setText(tr("Off: the recording can't hear you"));
        m_micMeter->setLevel(0);
    } else if (st.microphone.enabled) {
        m_micState->setText(describe(st.microphone, true));
        m_micMeter->setLevel(st.microphone.level);
    } else {
        m_micState->setText(tr("Off: turn it on with “Mic off” above"));
    }
}

void RecordView::showWarning(const QString &title, const QString &message)
{
    m_warningTitle->setText(title);
    m_warningText->setText(message);
    m_warning->show();
}

}  // namespace afterline::ui
