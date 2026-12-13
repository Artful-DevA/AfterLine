// SPDX-License-Identifier: MIT
//
// Splitting one recording into two meetings (two meetings recorded in a row):
// the audio, the transcript and the meeting's history are cut at one moment;
// the notes, which covered both, are written again for each part.
#pragma once

#include <QString>

#include <functional>

namespace afterline {

class MeetingStore;
struct MeetingInfo;

// The middle of the longest quiet stretch (at least a minute, not at the very
// start or end), a likely gap between two meetings; -1 if there is none.
double suggestSplitPoint(const MeetingInfo &meeting);

// Step 1, any thread: writes the audio from `at` seconds into `toDir` and
// cuts the original files down to `at`. `progress` gets 0..1.
bool splitAudio(const QString &fromDir, const QString &toDir, double at, const std::function<void(double)> &progress,
                QString *error);

// Step 2, the thread that owns the store: creates the second meeting's
// record, splits the transcript and the history, and clears the notes of the
// first. `secondDir` is from prepareSplit(). Returns the new meeting's id.
QString prepareSplit(MeetingStore &store, const QString &meetingId, double at);
bool finishSplit(MeetingStore &store, const QString &meetingId, const QString &secondId, double at, QString *error);

}  // namespace afterline
