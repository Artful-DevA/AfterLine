// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// The model-independent half of note generation: splitting a transcript into
// sections that fit the model, the prompts and output grammars, and checking
// what the model returns against the transcript.
//
// Every note must cite transcript lines. Citations that do not exist in the
// section are removed, and an item left without support is dropped. Owners
// and deadlines are kept only when the cited lines actually mention them. A
// small model will sometimes make things up; this is where that is caught.
#pragma once

#include <QJsonArray>
#include <QHash>
#include <QJsonObject>
#include <QString>

#include <functional>
#include <vector>

namespace notes {

struct Line {
    int id = 0;
    double start = 0;
    QString source;  // "computer" / "microphone"
    QString text;
};

std::vector<Line> loadTranscript(const QJsonObject &transcript);
QString speakerLabel(const QString &source);
QString timestamp(double seconds);
QString formatLine(const Line &line);

// Splits into consecutive sections of at most `budget` tokens.
std::vector<std::vector<Line>> chunk(const std::vector<Line> &lines,
                                     const std::function<int(const QString &)> &countTokens, int budget);

QString languageName(const QString &code);
QString extractionGrammar();
QString overviewGrammar();
QString askGrammar();
QString extractionSystemPrompt(const QString &languageCode);
QString extractionUserPrompt(const QString &title, int part, int parts, const std::vector<Line> &section);
QString overviewSystemPrompt(const QString &languageCode);
QString overviewUserPrompt(const QString &title, const QStringList &sectionSummaries, const QStringList &keyPoints);
// The synthesis pass: from the extracted, cited facts of the whole meeting
// to what is worth remembering. The model refers to facts by id (K3, D1, ...)
// and never to the transcript, so every point keeps its citations.
QString synthesisGrammar();
QString synthesisSystemPrompt(const QString &languageCode);
// Lists the merged facts with ids; `refs` maps each id to its item.
QString synthesisUserPrompt(const QString &title, const QJsonObject &merged, QHash<QString, QJsonObject> *refs);
// Keeps only supported points, resolves ids to transcript citations, and
// makes sure every key point lands under some heading (nothing is lost).
QJsonObject validateSynthesis(const QJsonObject &raw, const QHash<QString, QJsonObject> &refs);
// Meeting types the synthesis recognises.
QStringList meetingTypes();
// Safety net for numbers: transcript lines with an amount, a percentage or a
// quantity ("$15 per user", "8,000 dollars", "60 percent", "4 gigabytes")
// that no part of the notes mentions. One point per line, with its citation;
// at most `limit`.
QJsonArray uncoveredFigures(const std::vector<Line> &lines, const QJsonObject &notes, int limit = 12);
QString askSystemPrompt();
QString askUserPrompt(const QString &question, const QJsonArray &passages);

struct Stats {
    int dropped = 0;        // items removed for lack of valid citations
    int ownersCleared = 0;  // owners not found in the cited lines
    int datesCleared = 0;   // deadlines not found in the cited lines
    int notFollowUps = 0;   // "tasks" that are not follow-ups (plans described, in-meeting steps)
};

// Cleans one section's model output. `all` is the whole transcript (for
// looking around cited lines).
QJsonObject validateSection(const QJsonObject &raw, const std::vector<Line> &section,
                            const std::vector<Line> &all, Stats *stats);
// Combines sections, merging near-duplicate items and their citations.
QJsonObject mergeSections(const std::vector<QJsonObject> &sections);
// Adds the start time of the first citation to every item, for the UI.
void attachTimes(QJsonObject &notes, const std::vector<Line> &all);

QJsonObject validateAnswer(const QJsonObject &raw, int passageCount);

// An answer the model did not finish (it reached its length limit): the
// items it did finish, with the open lists and objects closed, so a long
// part of a meeting keeps its notes. Empty when nothing was finished.
QByteArray closeTruncatedJson(const QByteArray &partial);

// Catch me up: during a recording, what is going on in the last few minutes
// of the live transcript. `lines` = [{start, source: microphone|computer, text}].
QString catchUpSystemPrompt();
QString catchUpUserPrompt(const QJsonArray &lines);
QString catchUpGrammar();
// A question about the live meeting so far (answered with askGrammar()).
QString liveAskSystemPrompt();
QString liveAskUserPrompt(const QString &question, const QJsonArray &lines);
// {now, asked_you, your_move, points:[{text, sources}]}: sources checked
// against the line count; empty fields mean "nothing".
// Catch me up: {directed: you|someone_else|unclear|nobody, request,
// your_move, asked_you, and with a request its line, quote and start; now,
// points}. A request counts as the user's only with a line said by someone
// else; your_move only then.
QJsonObject validateCatchUp(const QJsonObject &raw, const QJsonArray &lines);
QJsonObject validateCatchUpUrgent(const QJsonObject &raw, const QJsonArray &lines);
// While the answer is being written: the urgent part, validated, once it is
// complete (empty before).
QJsonObject catchUpUrgentSoFar(const QByteArray &partial, const QJsonArray &lines);

// Filing a meeting into one of the person's folders, from its notes.
QString classifyGrammar(const QStringList &folders);
QString classifySystemPrompt();
QString classifyUserPrompt(const QJsonObject &notes, const QString &title, const QStringList &folders);
// {"folder": one of folders or "", "confident": bool, "newFolder": short name or ""}
QJsonObject validateClassification(const QJsonObject &raw, const QStringList &folders);

}  // namespace notes
