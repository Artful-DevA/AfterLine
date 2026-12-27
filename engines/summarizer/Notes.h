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
QString extractionGrammarText();  // without experiments
// Line numbers as a list, or as text with ranges ("4, 9-11").
QJsonArray lineNumbers(const QJsonValue &sources);
// The "local" experiment: a section's lines numbered from 0 for the model
// (short numbers are fewer words to write), and its citations mapped back.
bool localLineNumbers();
std::vector<Line> numberedFromZero(const std::vector<Line> &section);
QJsonObject withSectionLineNumbers(const QJsonObject &raw, const std::vector<Line> &section);
QString overviewGrammar();
QString askGrammar();
QString extractionSystemPrompt(const QString &languageCode);
QString extractionUserPrompt(const QString &title, int part, int parts, const std::vector<Line> &section,
                             const QString &earlier = {});
// What earlier parts of the meeting established, for the next part: their
// summaries, decisions and dates, then their points from the latest back,
// up to `budget` tokens. Without it, a part that holds only the end of a
// talk can take a slip ("see you at 6 am") for what was agreed.
QString earlierInMeeting(const std::vector<QJsonObject> &sections,
                         const std::function<int(const QString &)> &countTokens, int budget);
QString overviewSystemPrompt(const QString &languageCode);
QString overviewUserPrompt(const QString &title, const QStringList &sectionSummaries, const QStringList &keyPoints);
// The fields of a JSON answer, in the order its grammar fixes, so that what
// the format forces (field names, brackets, the layout) is written by the
// program instead of word by word by the model. `keys[""]` are the answer's
// fields; `keys[k]` the fields of the objects in the list under `k`.
// `types[k]`: 's' text, 'e' one of several words, 'a' list, 'b' true/false,
// 'n' number.
struct JsonShape {
    QHash<QString, QStringList> keys;
    QHash<QString, char> types;
    // The layout is fixed (the "compact" experiment): then the spaces, line
    // breaks and brackets between values are forced too.
    bool compact = false;
};
JsonShape extractionShape();
JsonShape synthesisShape();
// What the format forces next after `text`, the answer so far: once the
// model has opened the next field's name, the rest of the name and the start
// of its value. "" when the model has a choice to make there (including its
// own layout: spaces and line breaks).
QString forcedContinuation(const QString &text, const JsonShape &shape);

// The synthesis pass: from the extracted, cited facts of the whole meeting
// to what is worth remembering. The model refers to facts by id (K3, D1, ...)
// and never to the transcript, so every point keeps its citations.
// `ids`: the facts' ids (the "byref" experiment lets only these be cited).
QString synthesisGrammar(const QStringList &ids = {});
QString synthesisSystemPrompt(const QString &languageCode);
// Lists the merged facts with ids; `refs` maps each id to its item.
QString synthesisUserPrompt(const QString &title, const QJsonObject &merged, QHash<QString, QJsonObject> *refs);
// Keeps only supported points, resolves ids to transcript citations, and
// makes sure every key point lands under some heading (nothing is lost).
// Removes line numbers copied into a note's text (", sources: [8][9]").
QString dropLineMentions(QString text);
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
