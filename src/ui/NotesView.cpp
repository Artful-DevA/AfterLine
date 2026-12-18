// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "ui/NotesView.h"


#include "app/ModelCatalog.h"
#include "app/Tasks.h"
#include "core/Json.h"
#include "core/Notes.h"
#include "ui/Dialogs.h"
#include "ui/Icons.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QMimeData>
#include <QTextDocument>
#include <QTimer>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QJsonArray>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QKeySequence>
#include <QShortcut>
#include <QTextEdit>
#include <QRegularExpression>
#include <QScrollBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace afterline::ui {

NotesView::NotesView(QWidget *parent) : QWidget(parent)
{
    auto *v = new QVBoxLayout(this);
    v->setContentsMargins(0, 8, 0, 0);
    v->setSpacing(6);
    auto *bar = new QHBoxLayout;
    m_info = label({}, "Muted");
    bar->addWidget(m_info, 1);
    m_revert = new QPushButton(tr("Restore generated notes"));
    m_copy = new QPushButton(icon("copy"), tr("Copy"));
    m_copy->setToolTip(tr("Copy the notes, to paste into an email, a document or a chat"));
    m_edit = new QPushButton(icon("edit"), tr("Edit"));
    m_cancel = new QPushButton(tr("Cancel"));
    m_save = new QPushButton(icon("check", Theme::color(Token::OnAccent)), tr("Save"));
    m_save->setObjectName("Primary");
    for (auto *b : {m_revert, m_copy, m_edit, m_cancel, m_save})
        bar->addWidget(b);
    v->addLayout(bar);

    m_stack = new QStackedWidget;
    m_view = new QTextBrowser;
    m_view->setOpenLinks(false);
    m_view->setAccessibleName(tr("Meeting notes"));
    m_view->document()->setDocumentMargin(18);
    // The notes are edited as they look: headings, bullets, tick boxes and
    // times stay as they are. Typing "- " or "* " starts a list.
    m_editor = new QTextEdit;
    m_editor->setAccessibleName(tr("Edit notes"));
    m_editor->setAcceptRichText(false);
    m_editor->setAutoFormatting(QTextEdit::AutoAll);
    m_editor->setTabChangesFocus(false);
    m_editor->installEventFilter(this);
    // Typing right after a time ("1:51") writes plain text, not more of the
    // link; only typing inside a link's text changes the link's text.
    connect(m_editor, &QTextEdit::cursorPositionChanged, this, [this] {
        const QTextCursor c = m_editor->textCursor();
        const QTextCharFormat f = c.charFormat();
        if (c.hasSelection() || !f.isAnchor())
            return;
        QTextCursor next = c;
        const bool inside = next.movePosition(QTextCursor::NextCharacter) && next.block() == c.block() &&
                            next.charFormat().anchorHref() == f.anchorHref();
        if (inside)
            return;
        QTextCharFormat plain = f;
        for (const int p : {int(QTextFormat::IsAnchor), int(QTextFormat::AnchorHref), int(QTextFormat::AnchorName),
                            int(QTextFormat::ForegroundBrush), int(QTextFormat::TextUnderlineStyle)})
            plain.clearProperty(p);
        m_editor->setCurrentCharFormat(plain);
    });

    auto *empty = new QWidget;
    auto *ev = new QVBoxLayout(empty);
    ev->addStretch();
    auto *ic = new QLabel;
    ic->setPixmap(icon("notes", Theme::color(Token::Muted)).pixmap(40, 40));
    ic->setAlignment(Qt::AlignCenter);
    ev->addWidget(ic);
    m_emptyText = label({}, "Muted");
    m_emptyText->setAlignment(Qt::AlignCenter);
    ev->addWidget(m_emptyText);
    m_emptyAction = new QPushButton;
    m_emptyAction->setObjectName("Primary");
    auto *row = new QHBoxLayout;
    row->addStretch();
    row->addWidget(m_emptyAction);
    row->addStretch();
    ev->addLayout(row);
    ev->addStretch(2);

    m_stack->addWidget(m_view);
    m_stack->addWidget(m_editor);
    m_stack->addWidget(empty);
    v->addWidget(m_stack, 1);

    m_view->viewport()->installEventFilter(this);
    m_view->viewport()->setMouseTracking(true);
    connect(m_view, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        if (url.toString() == "afterline:details") {
            const int scroll = m_view->verticalScrollBar()->value();
            m_showDetails = !m_showDetails;
            load(m_meeting, m_emptyText->text(), m_emptyAction->text());
            m_view->verticalScrollBar()->setValue(scroll);
            return;
        }
        const double t = parseTimeLink(url.toString());
        if (t >= 0)
            Q_EMIT seekRequested(t);
    });
    connect(m_emptyAction, &QPushButton::clicked, this, &NotesView::actionRequested);
    connect(m_edit, &QPushButton::clicked, this, &NotesView::edit);
    connect(m_copy, &QPushButton::clicked, this, &NotesView::copy);
    connect(m_save, &QPushButton::clicked, this, &NotesView::save);
    connect(m_cancel, &QPushButton::clicked, this, &NotesView::cancelEdit);
    m_edit->setToolTip(tr("Change the notes right here (or double-click them). Ctrl+S saves, Esc cancels."));
    auto *saveKey = new QShortcut(QKeySequence::Save, m_editor, nullptr, nullptr, Qt::WidgetShortcut);
    connect(saveKey, &QShortcut::activated, this, &NotesView::save);
    auto *bold = new QShortcut(QKeySequence::Bold, m_editor, nullptr, nullptr, Qt::WidgetShortcut);
    connect(bold, &QShortcut::activated, this, [this] {
        m_editor->setFontWeight(m_editor->fontWeight() > QFont::Normal ? QFont::Normal : QFont::Bold);
    });
    auto *italic = new QShortcut(QKeySequence::Italic, m_editor, nullptr, nullptr, Qt::WidgetShortcut);
    connect(italic, &QShortcut::activated, this, [this] { m_editor->setFontItalic(!m_editor->fontItalic()); });
    connect(m_revert, &QPushButton::clicked, this, &NotesView::revert);
}

// Sets the notes into doc, styled for reading: room around headings and
// list items. Used for both reading and editing, so they look the same.
void NotesView::styleDocument(QTextDocument *doc, const QString &markdown) const
{
    doc->setDefaultStyleSheet(
        QString("a { color: %1; text-decoration: none; } h1, h2 { margin-top: 22px; margin-bottom: 8px; } "
                "p { line-height: 145%; } li { margin-bottom: 6px; }")
            .arg(Theme::hex(Token::Accent)));
    doc->setDocumentMargin(20);
    doc->setMarkdown(markdown);
    // Markdown import sets its own block formats: give headings and list
    // items room to breathe.
    QTextCursor c(doc);
    c.beginEditBlock();
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        QTextBlockFormat f = b.blockFormat();
        if (f.headingLevel() > 0) {
            f.setTopMargin(b == doc->begin() ? 0 : 20);
            f.setBottomMargin(6);
        } else {
            f.setLineHeight(b.textList() ? 118 : 135, QTextBlockFormat::ProportionalHeight);
            f.setBottomMargin(b.textList() ? 3 : 8);
        }
        c.setPosition(b.position());
        c.setBlockFormat(f);
    }
    c.endEditBlock();
}

void NotesView::load(const MeetingInfo &meeting, const QString &emptyMessage, const QString &actionText)
{
    m_meeting = meeting;
    m_markdown.clear();
    QString info, tip;
    QFile md(meeting.path("notes.md"));
    if (md.open(QIODevice::ReadOnly)) {
        m_markdown = QString::fromUtf8(md.readAll());
        info = tr("Edited by you.");
    } else if (QFile::exists(meeting.path("notes.json"))) {
        const MeetingNotes n = loadNotes(meeting.path("notes.json"));
        if (meeting.id != m_detailsFor) {
            m_detailsFor = meeting.id;
            m_showDetails = false;
        }
        // Short first, whatever the length of the meeting; everything on
        // request.
        autoTickTasks(meeting);
        const QSet<QString> done = loadDoneTasks(meeting.path("tasks.json"));
        int hidden = 0;
        if (m_showDetails) {
            m_markdown = notesToMarkdown(n, true, done, true) + "\n[" + tr("Show the short notes") +
                         "](afterline:details)\n";
        } else {
            m_markdown = briefNotesToMarkdown(n, true, done, &hidden);
            if (hidden > 0)
                m_markdown += "\n[" + tr("Show the full notes (%1 more items)").arg(hidden) +
                              " →](afterline:details)\n";
            else if (detailedPointCount(n) > 0)
                m_markdown += "\n[" + tr("Show every point, in order") + " →](afterline:details)\n";
        }
        const QJsonObject checks = n.data["checks"].toObject();
        const int removed = checks["unsupportedItemsRemoved"].toInt() + checks["ownersCleared"].toInt() +
                            checks["deadlinesCleared"].toInt();
        // Only say something when there is something to say; which model wrote
        // the notes is in the tooltip.
        const QString model = friendlyModelName(n.data["model"].toString());
        tip = (model.isEmpty() ? tr("Written on this computer.") : tr("Written on this computer by %1.").arg(model)) +
              " " + tr("Every item links to the moment it was said; check anything important against the transcript.");
        if (removed > 0)
            info = tr("%n detail(s) the transcript did not support were left out.", nullptr, removed);
    }
    m_info->setText(info);
    m_info->setToolTip(tip);
    const bool has = !m_markdown.isEmpty();
    if (has) {
        styleDocument(m_view->document(), m_markdown);
        m_stack->setCurrentIndex(0);
    } else {
        m_emptyText->setText(emptyMessage);
        m_emptyAction->setText(actionText);
        m_emptyAction->setVisible(!actionText.isEmpty());
        m_stack->setCurrentIndex(2);
    }
    m_edit->setVisible(has);
    m_copy->setVisible(has);
    m_revert->setVisible(has && meeting.notesEdited() && QFile::exists(meeting.path("notes.json")));
    m_save->hide();
    m_cancel->hide();
}

// Action items are Markdown task-list entries: a click on the box ticks
// the item off (kept in tasks.json, or in your edited notes).
bool NotesView::eventFilter(QObject *o, QEvent *e)
{
    if (o == m_editor && e->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Escape) {
        cancelEdit();
        return true;
    }
    // Double-click the notes to change them, with the cursor where you clicked.
    if (o == m_view->viewport() && e->type() == QEvent::MouseButtonDblClick && m_edit->isVisible()) {
        const QPoint pos = static_cast<QMouseEvent *>(e)->position().toPoint();
        if (m_view->anchorAt(pos).isEmpty()) {
            edit(m_view->cursorForPosition(pos).position());
            return true;
        }
    }
    if (o != m_view->viewport() || (e->type() != QEvent::MouseButtonPress && e->type() != QEvent::MouseMove))
        return QWidget::eventFilter(o, e);
    const QPoint pos = static_cast<QMouseEvent *>(e)->position().toPoint();
    const QTextCursor c = m_view->cursorForPosition(pos);
    const QTextBlock block = c.block();
    int index = -1;
    if (block.blockFormat().marker() != QTextBlockFormat::MarkerType::NoMarker) {
        QTextCursor start(block);
        const int textLeft = m_view->cursorRect(start).left();
        const QRect line = m_view->cursorRect(start);
        if (pos.x() < textLeft && pos.x() > textLeft - 34 && pos.y() >= line.top() - 4 && pos.y() <= line.bottom() + 4) {
            index = 0;
            for (QTextBlock b = m_view->document()->begin(); b.isValid() && b != block; b = b.next())
                index += b.blockFormat().marker() != QTextBlockFormat::MarkerType::NoMarker;
        }
    }
    if (e->type() == QEvent::MouseMove) {
        if (index >= 0)
            m_view->viewport()->setCursor(Qt::PointingHandCursor);
        else if (m_view->anchorAt(pos).isEmpty())
            m_view->viewport()->unsetCursor();
        return false;
    }
    if (index < 0)
        return false;
    toggleTask(index);
    return true;
}

void NotesView::toggleTask(int index)
{
    const int scroll = m_view->verticalScrollBar()->value();
    if (m_meeting.notesEdited()) {
        static const QRegularExpression box(R"(^(\s*[-*+] )\[( |x|X)\])", QRegularExpression::MultilineOption);
        auto it = box.globalMatch(m_markdown);
        for (int i = 0; it.hasNext(); ++i) {
            const auto m = it.next();
            if (i != index)
                continue;
            const bool checked = m.captured(2) != " ";
            m_markdown.replace(m.capturedStart(2), 1, checked ? " " : "x");
            QString err;
            writeTextFile(m_meeting.path("notes.md"), m_markdown, &err);
            break;
        }
    } else {
        const QJsonArray items = loadNotes(m_meeting.path("notes.json")).data["action_items"].toArray();
        if (index >= items.size())
            return;
        const QString task = items[index].toObject()["task"].toString();
        QSet<QString> done = loadDoneTasks(m_meeting.path("tasks.json"));
        if (done.contains(task))
            done.remove(task);
        else
            done.insert(task);
        saveDoneTasks(m_meeting.path("tasks.json"), done);
    }
    load(m_meeting, m_emptyText->text(), m_emptyAction->text());
    m_view->verticalScrollBar()->setValue(scroll);
    Q_EMIT tasksChanged();
}

// Copies the notes both as formatted text (for email, Google Docs, Word…)
// and as Markdown (for chats, Obsidian, GitHub…). Timestamps become plain
// "(12:34)" instead of AfterLine's internal links.
void NotesView::copy()
{
    QString markdown = withoutTimeLinks(m_markdown);
    if (!m_meeting.notesEdited() && QFile::exists(m_meeting.path("notes.json"))) {
        // What is on screen: the short notes, or the full ones if open.
        const MeetingNotes n = loadNotes(m_meeting.path("notes.json"));
        const QSet<QString> done = loadDoneTasks(m_meeting.path("tasks.json"));
        markdown = m_showDetails ? notesToMarkdown(n, false, done, true) : briefNotesToMarkdown(n, false, done);
    }
    const QString title = m_meeting.title.trimmed();
    if (!title.isEmpty() && !markdown.startsWith("# "))
        markdown = "# " + title + "\n\n" + markdown;
    QTextDocument doc;
    doc.setMarkdown(markdown);
    auto *mime = new QMimeData;
    mime->setText(markdown);
    mime->setHtml(doc.toHtml());
    QGuiApplication::clipboard()->setMimeData(mime);
    m_copy->setText(tr("Copied"));
    m_copy->setIcon(icon("check", Theme::color(Token::Success)));
    QTimer::singleShot(2000, m_copy, [this] {
        m_copy->setText(tr("Copy"));
        m_copy->setIcon(icon("copy"));
    });
}

QString NotesView::shownMarkdown() const
{
    if (m_meeting.notesEdited() || !QFile::exists(m_meeting.path("notes.json")))
        return m_markdown;
    // The generated notes as on screen (short, or full when open), with
    // their clickable times but without the show-more link.
    const MeetingNotes n = loadNotes(m_meeting.path("notes.json"));
    const QSet<QString> done = loadDoneTasks(m_meeting.path("tasks.json"));
    return m_showDetails ? notesToMarkdown(n, true, done, true) : briefNotesToMarkdown(n, true, done);
}

void NotesView::edit(int position)
{
    styleDocument(m_editor->document(), shownMarkdown());
    m_editor->document()->setModified(false);
    QTextCursor c(m_editor->document());
    if (position >= 0)
        c.setPosition(std::min(position, m_editor->document()->characterCount() - 1));
    m_editor->setTextCursor(c);
    m_stack->setCurrentIndex(1);
    m_editor->verticalScrollBar()->setValue(m_view->verticalScrollBar()->value());
    m_editor->setFocus();
    m_info->setText(m_meeting.notesEdited()
                        ? tr("Editing your notes.")
                        : tr("Editing. Your version replaces the generated notes; you can restore them later."));
    m_edit->hide();
    m_copy->hide();
    m_revert->hide();
    m_save->show();
    m_cancel->show();
}

void NotesView::cancelEdit()
{
    if (m_stack->currentIndex() == 1 && m_editor->document()->isModified() &&
        !confirm(this, tr("Discard your changes?"), tr("What you changed in these notes will not be saved."),
                 tr("Discard"), Tone::Warning))
        return;
    load(m_meeting, m_emptyText->text(), m_emptyAction->text());
}

void NotesView::save()
{
    if (m_stack->currentIndex() != 1)
        return;
    if (!m_editor->document()->isModified()) {  // nothing changed: keep the generated notes
        load(m_meeting, m_emptyText->text(), m_emptyAction->text());
        return;
    }
    const QString text = m_editor->document()->toMarkdown(QTextDocument::MarkdownDialectGitHub).trimmed() + "\n";
    QString err;
    if (!writeTextFile(m_meeting.path("notes.md"), text, &err)) {
        inform(this, tr("Could not save"), err, Tone::Warning);
        return;
    }
    load(m_meeting, m_emptyText->text(), m_emptyAction->text());
    Q_EMIT changed();
}

void NotesView::revert()
{
    if (!confirm(this, tr("Restore generated notes?"),
                 tr("Your edits to these notes will be discarded and the notes AfterLine generated will be shown "
                    "again."),
                 tr("Restore"), Tone::Warning, "rewind"))
        return;
    QFile::remove(m_meeting.path("notes.md"));
    load(m_meeting, m_emptyText->text(), m_emptyAction->text());
    Q_EMIT changed();
}

}  // namespace afterline::ui
