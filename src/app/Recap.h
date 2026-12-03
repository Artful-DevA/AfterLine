// SPDX-License-Identifier: MIT
//
// "Your year, written down": a year of meetings in numbers, worked out on
// this computer from the library (nothing is sent anywhere).
#pragma once

#include <QDate>
#include <QList>
#include <QPair>
#include <QString>

namespace afterline {

class MeetingStore;

struct Recap {
    int year = 0;
    int meetings = 0;
    double minutes = 0;
    // Busiest day of the week (1 = Monday) by time in meetings; 0 if none.
    int busiestWeekday = 0;
    QDate longestDay;            // the date with the most time in meetings
    double longestDayMinutes = 0;
    QString longestMeetingTitle;
    double longestMeetingMinutes = 0;
    // Talking and listening: speech on your microphone vs everyone else.
    double youSpokeMinutes = 0;
    double othersSpokeMinutes = 0;
    // Filler words you said (your microphone only), most used first.
    QList<QPair<QString, int>> fillers;
    int fillerTotal = 0;
    double fillersPerMinute = 0;  // per minute of your own speech
    // Tasks assigned to you in that year's meetings.
    int tasksMine = 0;
    int tasksDone = 0;
    // Where meetings happened ("Zoom", "Firefox", ...), most used first.
    QList<QPair<QString, int>> sources;
    QString topFolder;
    int topFolderMeetings = 0;

    bool isEmpty() const { return meetings == 0; }
};

Recap computeRecap(const MeetingStore &store, int year);
// Filler words and phrases in a piece of text, e.g. {"like": 3, "you know": 1}.
QList<QPair<QString, int>> countFillers(const QString &text);

}  // namespace afterline
