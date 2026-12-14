// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Imports a recording made elsewhere (a phone voice memo, a video call
// exported as MP4, ...) as a meeting. The file's audio is decoded, mixed to
// mono and stored as the meeting's single track, so it is transcribed and
// summarised like any recording.
//
// Decoding uses FFmpeg on Linux and Media Foundation on Windows; both read
// MP3, M4A/AAC, MP4, WAV and more. The original file is never changed.
#pragma once

#include "app/MeetingStore.h"

#include <QStringList>

#include <functional>

namespace afterline {

// Whether this build can import anything beyond WAV.
bool canImportAudio();
// File dialog filter, e.g. "Audio and video (*.mp3 *.m4a ...)".
QString importFileFilter();
// Lower-case extensions (without dot) the import accepts.
QStringList importExtensions();

// Creates the meeting entry (state "importing"). Returns its id.
QString prepareImport(MeetingStore &store, const QString &file);
// Decodes `file` into `toDir` (computer.opus + computer.peaks). Runs on any
// thread. `progress` gets 0..1. Returns the duration in seconds, or < 0 with
// `error` set.
double importAudio(const QString &file, const QString &toDir, const std::function<void(double)> &progress,
                   QString *error);
// Records the result on the store's thread; removes the meeting on failure.
bool finishImport(MeetingStore &store, const QString &meetingId, double duration);

}  // namespace afterline
