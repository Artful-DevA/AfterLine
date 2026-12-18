// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#pragma once

#include "app/MeetingStore.h"

#include <QWidget>

class QLabel;
class QTextDocument;
class QTextEdit;
class QPushButton;
class QStackedWidget;
class QTextBrowser;

namespace afterline::ui {

class NotesView : public QWidget {
    Q_OBJECT
public:
    explicit NotesView(QWidget *parent = nullptr);
    // emptyMessage/actionText describe what to do when there are no notes.
    void load(const MeetingInfo &meeting, const QString &emptyMessage, const QString &actionText);
    QString markdown() const { return m_markdown; }  // as shown (edited or generated)
    bool hasNotes() const { return !m_markdown.isEmpty(); }

Q_SIGNALS:
    void seekRequested(double seconds);
    void actionRequested();  // the empty state's button
    void changed();
    void tasksChanged();

private:
    void edit(int position = -1);
    void cancelEdit();
    QString shownMarkdown() const;  // what is on screen, ready to edit
    void styleDocument(QTextDocument *doc, const QString &markdown) const;
    void copy();
    void save();
    void revert();
    bool eventFilter(QObject *o, QEvent *e) override;
    void toggleTask(int index);
    MeetingInfo m_meeting;
    QString m_markdown;
    bool m_showDetails = false;  // the detailed, timestamped layer
    QString m_detailsFor;        // meeting the choice applies to
    QStackedWidget *m_stack;
    QTextBrowser *m_view;
    QTextEdit *m_editor;
    QLabel *m_info;
    QLabel *m_emptyText;
    QPushButton *m_emptyAction;
    QPushButton *m_copy, *m_edit, *m_save, *m_cancel, *m_revert;
};

}  // namespace afterline::ui
