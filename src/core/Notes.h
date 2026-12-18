// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Meeting notes as produced by the notes engine (notes.json) and their
// Markdown form. Timestamps become links of the form "afterline:t=754.2" that
// the meeting view turns into "play from here".
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>

namespace afterline {

class Transcript;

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
// The notes as the app shows them first: short enough to read on one screen,
// whatever the length of the meeting. The gist, the essentials, decisions and
// next steps, and a few points per theme, each list capped. `hidden` (if
// given) receives how many items were left out; the full set is in
// detailedNotesMarkdown.
QString briefNotesToMarkdown(const MeetingNotes &notes, bool links = true, const QSet<QString> &done = {},
                             int *hidden = nullptr);
// Every point, in the order it was said, with its time (and each part's
// summary on long meetings), under a heading.
QString detailedNotesMarkdown(const MeetingNotes &notes, bool links = true);
// "Sales call", "Lecture", ... for a meeting_type; empty for unknown.
QString meetingTypeName(const QString &type);
// Number of detailed (timestamped) points.
int detailedPointCount(const MeetingNotes &notes);
// Which action items have been ticked off, kept next to the notes in
// tasks.json so regenerating notes keeps them.
QSet<QString> loadDoneTasks(const QString &path);
bool saveDoneTasks(const QString &path, const QSet<QString> &done);
// Action items that the transcript shows were already done before the
// meeting ended: promised, then "I've sent it" / "it's in the chat" /
// "done" from the same side within 15 minutes. Returns their task texts.
// Moments marked while recording (marks.json: {"marks":[{"t":754.2,
// "note":"ask Sam"}]}), each given "quote" (what was said just before) and
// "start" (where that begins). loadNotes() adds them to the notes as "marks".
QJsonArray quoteMarks(const QJsonArray &marks, const Transcript &transcript);
QStringList tasksDoneDuringMeeting(const MeetingNotes &notes, const Transcript &transcript);
QString timeLink(double seconds);
// Parses "afterline:t=754.2"; returns -1 if it is not a time link.
double parseTimeLink(const QString &url);
// Markdown with AfterLine's clickable times ("[12:34](afterline:t=754.2) ·
// [13:05](…)") turned into plain ones ("(12:34, 13:05)"), for copying,
// exporting and search.
QString withoutTimeLinks(const QString &markdown);

}  // namespace afterline
