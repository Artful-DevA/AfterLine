// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ui/RecapView.h"

#include "app/MeetingStore.h"
#include "app/Settings.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"

#include <QComboBox>
#include <QTimer>
#include <QGuiApplication>
#include <QClipboard>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRegularExpression>
#include <QShortcut>
#include <QStandardPaths>
#include <QVBoxLayout>

#include <cmath>

namespace afterline::ui {

namespace {

QString serifFamily()
{
    static const QString family = [] {
        const int id = QFontDatabase::addApplicationFont(":/fonts/DMSerifDisplay-Regular.ttf");
        QFontDatabase::addApplicationFont(":/fonts/DMSerifDisplay-Italic.ttf");
        const QStringList f = id >= 0 ? QFontDatabase::applicationFontFamilies(id) : QStringList();
        return f.isEmpty() ? QString("serif") : f.first();
    }();
    return family;
}

// "1 meeting", "46 meetings".
QString count(int n, const QString &one, const QString &many)
{
    return (n == 1 ? one : many).arg(QLocale().toString(n));
}

// "9:05" or "9:05 AM", whatever the locale uses, without seconds.
QString shortTime(const QTime &t)
{
    QString f = QLocale().timeFormat(QLocale::ShortFormat);
    f.remove(QRegularExpression(R"([:.]ss)"));
    return QLocale().toString(t, f);
}

QString hoursText(double minutes)
{
    if (minutes < 90)
        return count(int(std::lround(minutes)), QObject::tr("%1 min"), QObject::tr("%1 min"));
    const int h = int(minutes / 60);
    const int m = int(std::lround(minutes - h * 60));
    return m ? QObject::tr("%1 h %2 min").arg(h).arg(m) : QObject::tr("%1 h").arg(h);
}

struct Bar {
    QString label;
    double fraction = 0;
    QString value;
};

// What one card says.
struct CardContent {
    QString eyebrow;
    QString big;       // large serif text
    QString accent;    // serif italic, in the accent colour
    QStringList body;  // plain lines
    QList<Bar> bars;
    QList<double> months = {};  // a small chart, January to December (-1 = no data)
};

QList<CardContent> cardsFor(const Recap &r)
{
    QList<CardContent> cards;
    const QLocale loc;
    if (r.isEmpty()) {
        cards.append({QObject::tr("YOUR YEAR, WRITTEN DOWN"), QString::number(r.year),
                      QObject::tr("nothing recorded yet"),
                      {QObject::tr("Record a meeting and this is where your year will add up.")}, {}});
        return cards;
    }
    const double hours = r.minutes / 60.0;
    cards.append({QObject::tr("YOUR YEAR, WRITTEN DOWN"), QString::number(r.year),
                  QObject::tr("in meetings"),
                  {count(r.meetings, QObject::tr("%1 meeting"), QObject::tr("%1 meetings")),
                   hours >= 1 ? QObject::tr("%1 hours, every word on the record").arg(loc.toString(hours, 'f', hours < 10 ? 1 : 0))
                              : QObject::tr("%1 on the record").arg(hoursText(r.minutes))},
                  {}});

    // Where it started.
    if (r.firstMeetingDate.isValid()) {
        const int days = int(r.firstMeetingDate.daysTo(QDate::currentDate()));
        CardContent c{QObject::tr("WHERE IT STARTED"), loc.toString(r.firstMeetingDate, "d MMMM yyyy"),
                      QObject::tr("your first meeting with AfterLine"), {}, {}};
        if (!r.firstMeetingTitle.isEmpty())
            c.body << QObject::tr("It was “%1”.").arg(r.firstMeetingTitle);
        if (days > 0)
            c.body << QObject::tr("%1 since then, and %2.")
                          .arg(count(days, QObject::tr("%1 day"), QObject::tr("%1 days")),
                               count(r.meetingsSinceFirst, QObject::tr("%1 meeting"), QObject::tr("%1 meetings")));
        cards.append(c);
    }

    {
        CardContent c{QObject::tr("TIME"), hoursText(r.minutes), {}, {}, {}};
        if (r.busiestWeekday)
            c.accent = QObject::tr("%1s were the busiest")
                           .arg(loc.standaloneDayName(r.busiestWeekday, QLocale::LongFormat));
        if (r.longestDay.isValid())
            c.body << QObject::tr("Longest day: %1, with %2 of meetings.")
                          .arg(loc.toString(r.longestDay, "d MMMM"), hoursText(r.longestDayMinutes));
        if (!r.longestMeetingTitle.isEmpty())
            c.body << QObject::tr("Longest meeting: “%1”, %2.")
                          .arg(r.longestMeetingTitle, hoursText(r.longestMeetingMinutes));
        cards.append(c);
    }

    // Words written down.
    if (r.words > 0) {
        CardContent c{QObject::tr("WORDS"), loc.toString(r.words), QObject::tr("words written down for you"), {}, {}};
        const double novels = r.words / 80000.0;  // a typical novel
        if (novels >= 1)
            c.body << QObject::tr("About %1, if you had typed them yourself.")
                          .arg(novels < 1.5 ? QObject::tr("a whole novel")
                                            : QObject::tr("%1 novels").arg(int(std::lround(novels))));
        else if (r.words >= 2000)
            c.body << QObject::tr("About %1 pages you did not have to type.").arg(int(std::lround(r.words / 300.0)));
        if (r.busiestMonth)
            c.body << QObject::tr("Busiest month: %1, with %2.")
                          .arg(loc.standaloneMonthName(r.busiestMonth),
                               count(r.busiestMonthMeetings, QObject::tr("%1 meeting"), QObject::tr("%1 meetings")));
        if (r.earliestStart.isValid() && r.latestEnd.isValid())
            c.body << QObject::tr("Earliest start %1, latest finish %2.")
                          .arg(shortTime(r.earliestStart), shortTime(r.latestEnd));
        cards.append(c);
    }

    const double spoken = r.youSpokeMinutes + r.othersSpokeMinutes;
    if (spoken > 1 && r.youSpokeMinutes > 0) {
        const int you = int(std::lround(100 * r.youSpokeMinutes / spoken));
        CardContent c{QObject::tr("TALKING AND LISTENING"), QStringLiteral("%1%").arg(you),
                      QObject::tr("of the talking was you"), {}, {}};
        c.bars << Bar{QObject::tr("You"), r.youSpokeMinutes / spoken, hoursText(r.youSpokeMinutes)}
               << Bar{QObject::tr("Everyone else"), r.othersSpokeMinutes / spoken, hoursText(r.othersSpokeMinutes)};
        c.body << (you < 35   ? QObject::tr("Mostly listening. The best meetings need people like you.")
                   : you > 60 ? QObject::tr("You carried the conversation.")
                              : QObject::tr("A good balance of talking and listening."));
        cards.append(c);
    }

    if (r.youSpokeMinutes > 1) {
        CardContent c{QObject::tr("YOUR FILLER WORDS"), {}, {}, {}, {}};
        if (r.fillerTotal == 0) {
            c.big = QStringLiteral("0");
            c.accent = QObject::tr("filler words");
            c.body << QObject::tr("Not a single “basically”. Either you are a born speaker, or very good at "
                                  "editing yourself in real time.");
        } else {
            c.big = QStringLiteral("“%1”").arg(r.fillers.first().first);
            c.accent = count(r.fillers.first().second, QObject::tr("%1 time"), QObject::tr("%1 times"));
            const int top = r.fillers.first().second;
            for (int i = 1; i < std::min<int>(4, r.fillers.size()); ++i)  // the runners-up
                c.bars << Bar{r.fillers[i].first, double(r.fillers[i].second) / top, loc.toString(r.fillers[i].second)};
            if (r.fillersPerMinute > 0) {
                const double every = 1.0 / r.fillersPerMinute;
                const QString total = count(r.fillerTotal, QObject::tr("%1 filler word"), QObject::tr("%1 filler words"));
                c.body << (every < 1 ? QObject::tr("%1 in all, about %2 for every minute you talked.")
                                           .arg(total, loc.toString(r.fillersPerMinute, 'f', 1))
                                     : QObject::tr("%1 in all, about one every %2 you talked.")
                                           .arg(total, hoursText(every)));
            }
            if (!r.othersFillers.isEmpty())
                c.body << QObject::tr("Everyone else, counted together: “%1” most, %2 a minute between them "
                                      "(you: %3).")
                              .arg(r.othersFillers.first().first, loc.toString(r.othersFillersPerMinute, 'f', 1),
                                   loc.toString(r.fillersPerMinute, 'f', 1));
        }
        cards.append(c);
    }

    // Filler words over the year: when, and in which meetings.
    bool anyMonth = false;
    for (double v : r.fillerRateByMonth)
        anyMonth |= v >= 0;
    if (r.fillerTotal > 0 && (anyMonth || !r.wordiestMeeting.isEmpty())) {
        CardContent c{QObject::tr("FILLER WORDS, OVER THE YEAR"), {}, {}, {}, {}, {}};
        if (r.hasFillerTrend && std::abs(r.fillerTrendPercent) < 5) {
            c.big = QObject::tr("%1 / min").arg(loc.toString(r.fillersPerMinute, 'f', 1));
            c.accent = QObject::tr("about the same all year");
        } else if (r.hasFillerTrend) {
            const int pct = int(std::lround(r.fillerTrendPercent));
            c.big = QStringLiteral("%1%2%").arg(pct > 0 ? "+" : pct < 0 ? "−" : "").arg(std::abs(pct));
            c.accent = pct < 0 ? QObject::tr("fewer in the second half of the year")
                     : pct > 0 ? QObject::tr("more in the second half of the year")
                               : QObject::tr("the same all year");
        } else {
            c.big = QObject::tr("%1 / min").arg(loc.toString(r.fillersPerMinute, 'f', 1));
            c.accent = QObject::tr("while you were talking");
        }
        if (anyMonth)
            c.months = r.fillerRateByMonth;
        if (!r.cleanestMeeting.isEmpty())
            c.body << QObject::tr("Cleanest: “%1”, %2 a minute.")
                          .arg(r.cleanestMeeting, loc.toString(r.cleanestRate, 'f', 1));
        if (!r.wordiestMeeting.isEmpty())
            c.body << QObject::tr("Wordiest: “%1”, %2 a minute.")
                          .arg(r.wordiestMeeting, loc.toString(r.wordiestRate, 'f', 1));
        cards.append(c);
    }

    // A handful of tasks says little; from ten up it shows a habit.
    if (r.tasksMine >= 10) {
        const int pct = int(std::lround(100.0 * r.tasksDone / r.tasksMine));
        cards.append({QObject::tr("PROMISES"), QStringLiteral("%1 / %2").arg(r.tasksDone).arg(r.tasksMine),
                      QObject::tr("tasks from your meetings, ticked off"),
                      {QObject::tr("Of the tasks assigned to you in this year's notes, %1% are ticked off in My "
                                   "tasks.").arg(pct)},
                      {}});
    }

    if (!r.sources.isEmpty()) {
        CardContent c{QObject::tr("WHERE IT HAPPENED"), r.sources.first().first, QObject::tr("was home base"), {}, {}};
        for (int i = 0; i < std::min<int>(4, r.sources.size()); ++i)
            c.bars << Bar{r.sources[i].first, double(r.sources[i].second) / r.meetings,
                          count(r.sources[i].second, QObject::tr("%1 meeting"), QObject::tr("%1 meetings"))};
        if (!r.topFolder.isEmpty())
            c.body << QObject::tr("Biggest folder: %1, with %2.")
                          .arg(r.topFolder, count(r.topFolderMeetings, QObject::tr("%1 meeting"), QObject::tr("%1 meetings")));
        cards.append(c);
    }

    cards.append({QObject::tr("THAT'S THE YEAR"), QObject::tr("Written down."),
                  QObject::tr("and kept to yourself"),
                  {QObject::tr("Every number here was worked out on this computer. Nobody else has seen them, "
                               "unless you share them.")},
                  {}});
    return cards;
}

}  // namespace

QString recapSerifFamily() { return serifFamily(); }

// ---------------------------------------------------------------------------

class RecapCard : public QWidget {
public:
    explicit RecapCard(QWidget *parent = nullptr) : QWidget(parent) { setFixedSize(420, 540); }
    void setContent(const CardContent &c, int year, int index, int count)
    {
        m_c = c;
        m_year = year;
        m_index = index;
        m_count = count;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const bool dark = Theme::isDark();
        const QColor accent = Theme::color(Token::Accent);
        const QColor text = Theme::color(Token::Text);
        const QColor muted = Theme::color(Token::Muted);
        const QRectF r = rect().adjusted(1, 1, -1, -1);

        // Paper card with a soft wash of the accent colour.
        QPainterPath card;
        card.addRoundedRect(r, 22, 22);
        QLinearGradient bg(r.topLeft(), r.bottomRight());
        QColor top = Theme::color(Token::Surface);
        QColor bottom = Theme::color(Token::AccentSoft);
        bottom.setAlpha(dark ? 150 : 200);
        bg.setColorAt(0, top);
        bg.setColorAt(1, bottom);
        p.fillPath(card, bg);
        p.setPen(QPen(Theme::color(Token::Border), 1));
        p.drawPath(card);
        p.setClipPath(card);

        // A waveform along the top: the year as sound.
        const int bars = 46;
        const double w = (r.width() - 56) / bars;
        for (int i = 0; i < bars; ++i) {
            const double v = 0.25 + 0.75 * std::fabs(std::sin(i * 0.71 + m_index * 1.3) * std::cos(i * 0.23 + m_year));
            const double h = 8 + 30 * v;
            QColor c = accent;
            c.setAlpha(i % 7 == m_index % 7 ? 255 : 120);
            p.setPen(Qt::NoPen);
            p.setBrush(c);
            p.drawRoundedRect(QRectF(28 + i * w, 36 + (38 - h) / 2, std::max(2.0, w - 3), h), 1.5, 1.5);
        }

        const double left = 32, width = r.width() - 64;
        double y = 104;
        QFont eyebrow = font();
        eyebrow.setPointSizeF(8.5);
        eyebrow.setBold(true);
        eyebrow.setLetterSpacing(QFont::AbsoluteSpacing, 1.6);
        p.setFont(eyebrow);
        p.setPen(accent);
        p.drawText(QRectF(left, y, width, 20), Qt::AlignLeft | Qt::AlignVCenter, m_c.eyebrow);
        y += 30;

        QFont big(serifFamily());
        big.setPixelSize(m_c.big.size() > 12 ? 46 : 68);
        p.setFont(big);
        p.setPen(text);
        QRectF bigRect = p.boundingRect(QRectF(left, y, width, 400), Qt::TextWordWrap, m_c.big);
        p.drawText(bigRect, Qt::TextWordWrap, m_c.big);
        y = bigRect.bottom() + 2;

        if (!m_c.accent.isEmpty()) {
            QFont italic(serifFamily());
            italic.setItalic(true);
            italic.setPixelSize(30);
            p.setFont(italic);
            p.setPen(accent);
            QRectF a = p.boundingRect(QRectF(left, y, width, 200), Qt::TextWordWrap, m_c.accent);
            p.drawText(a, Qt::TextWordWrap, m_c.accent);
            y = a.bottom() + 18;
        }

        QFont body = font();
        body.setPointSizeF(10.5);
        if (!m_c.months.isEmpty()) {
            double top = 0;
            for (double v : m_c.months)
                top = std::max(top, v);
            const double chartH = 70, slot = width / 12.0;
            QFont tiny = font();
            tiny.setPointSizeF(8);
            p.setFont(tiny);
            const QLocale loc;
            for (int i = 0; i < m_c.months.size() && i < 12; ++i) {
                const double v = m_c.months[i];
                const QRectF col(left + i * slot + 3, y, slot - 6, chartH);
                p.setPen(Qt::NoPen);
                if (v < 0 || top <= 0) {
                    p.setBrush(Theme::color(Token::Border));
                    p.drawRoundedRect(QRectF(col.left(), col.bottom() - 3, col.width(), 3), 1.5, 1.5);
                } else {
                    const double h = std::max(4.0, chartH * v / top);
                    p.setBrush(accent);
                    p.drawRoundedRect(QRectF(col.left(), col.bottom() - h, col.width(), h), 3, 3);
                }
                p.setPen(muted);
                p.drawText(QRectF(col.left() - 3, col.bottom() + 4, slot, 14), Qt::AlignHCenter,
                           loc.standaloneMonthName(i + 1, QLocale::NarrowFormat));
            }
            y += chartH + 30;
        }
        for (const Bar &b : m_c.bars) {
            p.setFont(body);
            p.setPen(text);
            p.drawText(QRectF(left, y, width * 0.6, 20), Qt::AlignLeft | Qt::AlignVCenter, b.label);
            p.setPen(muted);
            p.drawText(QRectF(left, y, width, 20), Qt::AlignRight | Qt::AlignVCenter, b.value);
            y += 22;
            QColor track = Theme::color(Token::Border);
            p.setPen(Qt::NoPen);
            p.setBrush(track);
            p.drawRoundedRect(QRectF(left, y, width, 7), 3.5, 3.5);
            p.setBrush(accent);
            p.drawRoundedRect(QRectF(left, y, std::max(7.0, width * std::clamp(b.fraction, 0.0, 1.0)), 7), 3.5, 3.5);
            y += 17;
        }
        if (!m_c.bars.isEmpty())
            y += 6;
        p.setFont(body);
        p.setPen(muted);
        const double limit = r.bottom() - 60;  // the footer starts here
        for (const QString &line : m_c.body) {
            QRectF lr = p.boundingRect(QRectF(left, y, width, 200), Qt::TextWordWrap, line);
            if (lr.bottom() > limit)
                break;
            p.drawText(lr, Qt::TextWordWrap, line);
            y = lr.bottom() + 8;
        }

        // Footer: who made it, and which card this is.
        QFont small = font();
        small.setPointSizeF(9);
        small.setBold(true);
        p.setFont(small);
        p.setPen(text);
        const QRectF foot(left, r.bottom() - 46, width, 24);
        QIcon(":/icons/afterline.svg").paint(&p, QRect(int(left), int(foot.top()), 22, 22));
        p.drawText(foot.adjusted(30, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("AfterLine"));
        p.setPen(muted);
        p.drawText(foot, Qt::AlignRight | Qt::AlignVCenter, QStringLiteral("%1 · %2/%3").arg(m_year).arg(m_index + 1).arg(m_count));
    }

private:
    CardContent m_c;
    int m_year = 0, m_index = 0, m_count = 1;
};

// ---------------------------------------------------------------------------

RecapView::RecapView(AppContext ctx, QWidget *parent) : QWidget(parent), m_ctx(ctx)
{
    setFocusPolicy(Qt::StrongFocus);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(28, 24, 28, 24);
    outer->setSpacing(14);

    auto *head = new QHBoxLayout;
    auto *titles = new QVBoxLayout;
    titles->setSpacing(2);
    titles->addWidget(label(tr("YEAR RECAP"), "Eyebrow"));
    titles->addWidget(label(tr("Your year, written down"), "PageTitle"));
    head->addLayout(titles, 1);
    m_year = new QComboBox;
    head->addWidget(m_year, 0, Qt::AlignVCenter);
    auto *done = new QPushButton(tr("Done"));
    connect(done, &QPushButton::clicked, this, &RecapView::closeRequested);
    head->addWidget(done, 0, Qt::AlignVCenter);
    outer->addLayout(head);

    outer->addStretch(1);
    m_card = new RecapCard;
    outer->addWidget(m_card, 0, Qt::AlignHCenter);

    auto *nav = new QHBoxLayout;
    nav->addStretch();
    m_prev = new QPushButton(icon("back"), {});
    m_prev->setToolTip(tr("Previous (←)"));
    m_next = new QPushButton(icon("chevron-right"), {});
    m_next->setToolTip(tr("Next (→)"));
    m_dots = new QLabel;
    m_dots->setObjectName("Muted");
    m_copy = new QPushButton(icon("copy"), tr("Copy image"));
    m_copy->setToolTip(tr("Copy this card, to paste into a chat or a post"));
    m_save = new QPushButton(icon("download"), tr("Save image…"));
    m_save->setToolTip(tr("Save this card as a picture to share"));
    for (auto *b : {m_prev, m_next, m_copy, m_save})
        b->setCursor(Qt::PointingHandCursor);
    nav->addWidget(m_prev);
    nav->addSpacing(8);
    nav->addWidget(m_dots);
    nav->addSpacing(8);
    nav->addWidget(m_next);
    nav->addSpacing(18);
    nav->addWidget(m_copy);
    nav->addWidget(m_save);
    nav->addStretch();
    outer->addLayout(nav);
    outer->addStretch(1);

    // Arrow keys work wherever the focus is while the recap is open.
    for (auto [key, delta] : {std::pair{Qt::Key_Right, 1}, std::pair{Qt::Key_Left, -1}}) {
        auto *sc = new QShortcut(QKeySequence(key), this);
        sc->setContext(Qt::WindowShortcut);
        connect(sc, &QShortcut::activated, this, [this, delta] {
            if (isVisible())
                go(delta);
        });
    }
    connect(m_prev, &QPushButton::clicked, this, [this] { go(-1); });
    connect(m_next, &QPushButton::clicked, this, [this] { go(1); });
    connect(m_save, &QPushButton::clicked, this, &RecapView::saveImage);
    connect(m_copy, &QPushButton::clicked, this, [this] {
        QGuiApplication::clipboard()->setPixmap(cardImage());
        m_copy->setText(tr("Copied"));
        QTimer::singleShot(2000, m_copy, [this] { m_copy->setText(tr("Copy image")); });
    });
    connect(m_year, &QComboBox::activated, this, [this] { showYear(m_year->currentData().toInt()); });
}

int RecapView::defaultYear()
{
    const QDate today = QDate::currentDate();
    return today.month() == 1 ? today.year() - 1 : today.year();
}

void RecapView::showYear(int year)
{
    // Years that have meetings, newest first, plus the requested one.
    QList<int> years{year};
    for (const auto &m : m_ctx.store->list()) {
        const int y = m.created.toLocalTime().date().year();
        if (!years.contains(y))
            years << y;
    }
    std::sort(years.begin(), years.end(), std::greater<int>());
    m_year->blockSignals(true);
    m_year->clear();
    for (int y : years)
        m_year->addItem(QString::number(y), y);
    m_year->setCurrentIndex(std::max(0, m_year->findData(year)));
    m_year->setVisible(years.size() > 1);
    m_year->blockSignals(false);

    m_recap = computeRecap(*m_ctx.store, year, m_ctx.settings->ownFillerWords());
    m_index = 0;
    updateNav();
    setFocus();
}

void RecapView::go(int delta)
{
    const int count = cardsFor(m_recap).size();
    m_index = std::clamp(m_index + delta, 0, count - 1);
    updateNav();
}

void RecapView::updateNav()
{
    const auto cards = cardsFor(m_recap);
    m_index = std::clamp(m_index, 0, int(cards.size()) - 1);
    m_card->setContent(cards[m_index], m_recap.year, m_index, int(cards.size()));
    QString dots;
    for (int i = 0; i < cards.size(); ++i)
        dots += i == m_index ? QStringLiteral("●") : QStringLiteral("○");
    m_dots->setText(dots);
    m_prev->setEnabled(m_index > 0);
    m_next->setEnabled(m_index + 1 < cards.size());
}

void RecapView::saveImage()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    const QString suggested = QStringLiteral("%1/AfterLine recap %2 (%3).png").arg(dir).arg(m_recap.year).arg(m_index + 1);
    const QString path = QFileDialog::getSaveFileName(this, tr("Save card as image"), suggested, tr("PNG image (*.png)"));
    if (path.isEmpty())
        return;
    cardImage().save(path, "PNG");
}

QPixmap RecapView::cardImage() const
{
    // Twice the size on screen, so it stays sharp when shared.
    QPixmap pix(m_card->size() * 2);
    pix.setDevicePixelRatio(2);
    pix.fill(Qt::transparent);
    m_card->render(&pix);
    return pix;
}

void RecapView::keyPressEvent(QKeyEvent *e)
{
    if (e->key() == Qt::Key_Space)
        go(1);
    else if (e->key() == Qt::Key_Escape)
        Q_EMIT closeRequested();
    else
        QWidget::keyPressEvent(e);
}

}  // namespace afterline::ui
