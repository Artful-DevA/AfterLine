// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Meeting notes as produced by the notes engine (notes.json) and their
// Markdown form. Timestamps become links of the form "afterline:t=754.2" that
// the meeting view turns into "play from here".
#pragma once

#include <QJsonObject>
#include <QSet>
#include <QString>

namespace afterline {

struct MeetingNotes {
    QJsonObject data;  // notes.json
    bool isEmpty() const { return data.isEmpty(); }
    QString title() const { return data["title"].toString(); }
    QString summary() const { return data["summary"].toString(); }
    int actionItemCount() const;
};

MeetingNotes loadNotes(const QString &path);
// Markdown with clickable timestamps; `links` false gives plain timestamps
// (for export to other applications).
// `done`: action items (by their text) already ticked off.
// Notes written with the synthesis pass (version 2) are layered: the gist
// and essentials, notes by theme, decisions / next steps / questions / dates
// when there are any, then the detailed, timestamped notes. `details` false
// leaves the last layer out (the app shows it on request).
QString notesToMarkdown(const MeetingNotes &notes, bool links = true, const QSet<QString> &done = {},
                        bool details = true);
// "Sales call", "Lecture", ... for a meeting_type; empty for unknown.
QString meetingTypeName(const QString &type);
// Number of detailed (timestamped) points.
int detailedPointCount(const MeetingNotes &notes);
// Which action items have been ticked off, kept next to the notes in
// tasks.json so regenerating notes keeps them.
QSet<QString> loadDoneTasks(const QString &path);
bool saveDoneTasks(const QString &path, const QSet<QString> &done);
QString timeLink(double seconds);
// Parses "afterline:t=754.2"; returns -1 if it is not a time link.
double parseTimeLink(const QString &url);

}  // namespace afterline
