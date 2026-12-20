// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// Cleaning up what the speech recogniser writes.
#pragma once

#include <QString>
#include <QStringList>

namespace afterline {

// The recogniser sometimes loops ("ice ice ice ...", "that's the mom, that's
// the mom, ..."), mostly on music or noise. A phrase of 2 to 8 words said three
// or more times in a row, or a single word said four or more times, is kept
// once. `removedWords` receives how many words were dropped.
QString collapseRepetition(const QString &text, int *removedWords = nullptr);
// More words than anyone can say in that time: invented, not heard.
bool implausiblyFast(const QString &text, double seconds);
// Far beyond anyone's speaking rate (more than 12 words at over 15 a second):
// the recogniser wrote text for audio it never had, even without repeating
// itself. Real sentences in long meetings never come close.
bool impossiblyFast(const QString &text, double seconds);
// Spells names and terms the person listed their way. A capitalised word a
// letter or two away from a listed one ("Pria" for "Priya"; two letters only
// for names of 7 letters or more), or a listed name split in two ("North
// wind"), is replaced. Short names (under 4 letters) are left alone.
QString applySpellings(const QString &text, const QStringList &names);

}  // namespace afterline
