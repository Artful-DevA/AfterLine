// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// "Your year, written down": a year of meetings in numbers, worked out on
// this computer from the library (nothing is sent anywhere).
#pragma once

#include <QDate>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

namespace afterline {

class MeetingStore;
class Transcript;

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
    // Everyone else's filler words, for comparison.
    QList<QPair<QString, int>> othersFillers;
    double othersFillersPerMinute = 0;
    // Per month (index 0 = January): fillers per minute you talked; -1 when
    // you said too little that month to tell.
    QList<double> fillerRateByMonth;
    // First half of the year against the second: the change in rate, in
    // percent (negative = fewer). Only when both halves have enough talking.
    bool hasFillerTrend = false;
    double fillerTrendPercent = 0;
    // Meetings where you talked at least 2 minutes: the lowest and highest
    // rate of filler words.
    QString cleanestMeeting, wordiestMeeting;
    double cleanestRate = 0, wordiestRate = 0;
    // Tasks assigned to you in that year's meetings.
    int tasksMine = 0;
    int tasksDone = 0;
    // Where meetings happened ("Zoom", "Firefox", ...), most used first.
    QList<QPair<QString, int>> sources;
    // Since the very first meeting (all years).
    QDate firstMeetingDate;
    QString firstMeetingTitle;
    int meetingsSinceFirst = 0;
    // Words transcribed this year (everyone's), busiest month (1-12) and the
    // earliest start and latest end of a meeting in the day.
    qint64 words = 0;
    int busiestMonth = 0;
    int busiestMonthMeetings = 0;
    QTime earliestStart, latestEnd;
    QString topFolder;
    int topFolderMeetings = 0;

    bool isEmpty() const { return meetings == 0; }
};

// `ownFillers`: words or phrases the person added; they count every time.
Recap computeRecap(const MeetingStore &store, int year, const QStringList &ownFillers = {});
// Tag questions a person ends sentences with out of habit ("..., right?" in
// sentence after sentence): counted only when one person says the same tag at
// least 3 times and in at least a fifth of their sentences. All of one
// person's words in a meeting, as one text.
QList<QPair<QString, int>> habitualTags(const QString &text);

// One meeting's filler words, for one side of the conversation.
struct FillerSummary {
    int total = 0;
    double minutes = 0;  // that side's speech
    QList<QPair<QString, int>> words;  // most used first
    double perMinute() const { return minutes > 0.5 ? total / minutes : 0; }
};
// You (the microphone track) and everyone else (the computer track).
QPair<FillerSummary, FillerSummary> meetingFillers(const Transcript &t, const QStringList &ownWords = {});

// Each segment's text ready for countFillers: a reply sound split over two
// segments ("Uh-" | "huh.") is joined back up.
QStringList fillerTexts(const Transcript &t);

// Filler words and phrases used as padding in a piece of text, judged from
// context (see Recap.cpp), e.g. {"like": 3, "you know": 1}.
QList<QPair<QString, int>> countFillers(const QString &text, const QStringList &ownWords = {});

}  // namespace afterline
