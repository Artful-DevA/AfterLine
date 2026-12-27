// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "Notes.h"

#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <map>

namespace notes {

namespace {

QSet<QString> words(const QString &text)
{
    QSet<QString> out;
    QString w;
    for (const QChar c : text.toLower() + ' ') {
        if (c.isLetterOrNumber()) {
            w += c;
        } else if (!w.isEmpty()) {
            out.insert(w);
            w.clear();
        }
    }
    return out;
}

// Crude stemming so "needing"/"needed"/"needs" compare equal.
QString stem(QString w)
{
    for (const char *suffix : {"ing", "ed", "es", "s"}) {
        const int n = int(qstrlen(suffix));
        if (w.size() > n + 3 && w.endsWith(QLatin1String(suffix))) {
            w.chop(n);
            break;
        }
    }
    return w;
}

const QSet<QString> &fillerWords()
{
    static const QSet<QString> f = {"the", "and", "for", "about", "whether", "yet", "will", "that", "this",
                                    "with", "only", "open", "question", "agreed", "agree", "decided", "nobody",
                                    "knows", "know", "need", "needs", "there", "are", "was", "were"};
    return f;
}

// Words that carry meaning (drops short and filler words), stemmed.
QSet<QString> significant(const QString &text)
{
    QSet<QString> out;
    for (const QString &w : words(text))
        if ((w.size() >= 3 || w.at(0).isDigit()) && !fillerWords().contains(w) && !fillerWords().contains(stem(w)))
            out.insert(stem(w));
    return out;
}

double overlap(const QString &a, const QString &b)
{
    const QSet<QString> wa = significant(a), wb = significant(b);
    if (wa.isEmpty() || wb.isEmpty())
        return 0;
    int common = 0;
    for (const auto &w : wa)
        common += wb.contains(w);
    return double(common) / double(std::min(wa.size(), wb.size()));
}

QString textAround(const std::vector<Line> &all, const QJsonArray &sources, int radius)
{
    QSet<int> wanted;
    for (const auto v : sources)
        for (int k = -radius; k <= radius; ++k)
            wanted.insert(v.toInt() + k);
    QString out;
    for (const auto &l : all)
        if (wanted.contains(l.id))
            out += l.text + ' ';
    return out;
}

bool mentionedIn(const QString &needle, const QString &haystack)
{
    const QSet<QString> want = significant(needle);
    if (want.isEmpty())
        return false;
    const QSet<QString> have = words(haystack);
    int found = 0;
    for (const auto &w : want)
        found += have.contains(w);
    return double(found) / double(want.size()) >= 0.6;
}

const char *kListKeys[] = {"key_points", "decisions", "action_items", "open_questions", "dates"};

QString itemText(const QJsonObject &o)
{
    return o.contains("task") ? o["task"].toString() : o["text"].toString();
}

}  // namespace

std::vector<Line> loadTranscript(const QJsonObject &transcript)
{
    std::vector<Line> lines;
    for (const auto v : transcript["segments"].toArray()) {
        const QJsonObject o = v.toObject();
        const QString text = o["text"].toString().trimmed();
        if (!text.isEmpty())
            lines.push_back({o["id"].toInt(), o["start"].toDouble(), o["source"].toString(), text});
    }
    return lines;
}

QString speakerLabel(const QString &source)
{
    return source == "microphone" ? QStringLiteral("You") : QStringLiteral("Meeting");
}

QString timestamp(double seconds)
{
    const int s = int(seconds);
    return QString("%1:%2:%3").arg(s / 3600, 2, 10, QChar('0')).arg(s / 60 % 60, 2, 10, QChar('0'))
        .arg(s % 60, 2, 10, QChar('0'));
}

QString formatLine(const Line &line)
{
    return QString("[#%1 %2 %3] %4").arg(line.id).arg(timestamp(line.start), speakerLabel(line.source), line.text);
}

std::vector<std::vector<Line>> chunk(const std::vector<Line> &lines,
                                     const std::function<int(const QString &)> &countTokens, int budget)
{
    std::vector<std::vector<Line>> out;
    std::vector<Line> current;
    int used = 0;
    for (const auto &l : lines) {
        const int t = countTokens(formatLine(l)) + 1;
        if (!current.empty() && used + t > budget) {
            out.push_back(std::move(current));
            current.clear();
            used = 0;
        }
        current.push_back(l);
        used += t;
    }
    if (!current.empty())
        out.push_back(std::move(current));
    return out;
}

QString languageName(const QString &code)
{
    static const QHash<QString, QString> names = {
        {"en", "English"}, {"ro", "Romanian"}, {"de", "German"}, {"fr", "French"}, {"es", "Spanish"},
        {"it", "Italian"}, {"pt", "Portuguese"}, {"nl", "Dutch"}, {"pl", "Polish"}, {"hu", "Hungarian"},
        {"uk", "Ukrainian"}, {"ru", "Russian"}, {"cs", "Czech"}, {"sv", "Swedish"}, {"tr", "Turkish"},
        {"el", "Greek"}, {"bg", "Bulgarian"}, {"ja", "Japanese"}, {"zh", "Chinese"}, {"ko", "Korean"},
    };
    return names.value(code, QStringLiteral("the same language as the transcript"));
}

// Experiments (bench/notes): AFTERLINE_NOTES_EXPERIMENT lists them.
static bool experiment(const char *name)
{
    static const QStringList on = qEnvironmentVariable("AFTERLINE_NOTES_EXPERIMENT").split(',', Qt::SkipEmptyParts);
    return on.contains(QLatin1String(name));
}

static QString commonRules();

// JSON grammars (GBNF). Every list item must carry at least one citation;
// lists are bounded so a confused model cannot ramble forever.
static const char *kCommonRules = R"(
ids ::= "[" ws id ( "," ws id ){0,5} ws "]"
id ::= [0-9] [0-9]{0,5}
string ::= "\"" char* "\""
char ::= [^"\\\x7F\x00-\x1F] | "\\" (["\\/bfnrt] | "u" [0-9a-fA-F]{4})
ws ::= [ \t\n]{0,8}
)";

// "tight": no white space between JSON tokens (nothing to write but content).
static QString commonRules()
{
    QString r = kCommonRules;
    if (experiment("tight"))
        r.replace("ws ::= [ \\t\\n]{0,8}", "ws ::= \"\"");
    return r;
}

// "compact": the layout is fixed, one item per line, so the model spends no
// words on spaces and line breaks of its own choosing:
//   {
//     "summary": "...",
//     "key_points": [
//       {"text": "...", "sources": [4, 5]},
//       {"text": "...", "sources": [9]}
//     ],
//     "decisions": [],
//   ...
static QString compactLayout(const QString &grammar)
{
    static const QRegularExpression list(
        R"re(^(\w+) ::= "\[" ws \( (\w+) \( "," ws \w+ \)(\{\d+,\d+\}) \)\? ws "\]"$)re");
    QStringList out;
    for (QString line : grammar.split('\n')) {
        const QRegularExpressionMatch m = list.match(line);
        if (m.hasMatch()) {
            line = QString(R"(%1 ::= "[" ( "\n    " %2 ( ",\n    " %2 )%3 "\n  " )? "]")")
                       .arg(m.captured(1), m.captured(2), m.captured(3));
        } else if (line.startsWith("root ::=")) {
            line.replace(R"("{" ws )", R"("{\n  " )")
                .replace(R"(:" ws )", R"(: " )")
                .replace(R"("," ws )", R"(",\n  " )")
                .replace(R"( ws "}")", R"( "\n}")");
        } else if (line.startsWith("ids ::=")) {
            line = R"(ids ::= "[" id ( "," id ){0,5} "]")";  // [4,5,9]: no spaces to write
        } else if (line.startsWith("point ::=") || line.startsWith("action ::=") || line.startsWith("date ::=")) {
            line.replace(R"("{" ws )", R"("{" )")
                .replace(R"(:" ws )", R"(: " )")
                .replace(R"("," ws )", R"(", " )")
                .replace(R"( ws "}")", R"( "}")");
        }
        out << line;
    }
    return out.join('\n');
}

QString extractionGrammar()
{
    QString g = extractionGrammarText();
    // "ranges": line numbers as a short text, runs written as ranges
    // ("12-15, 18"): every digit and ", " is a word the model writes.
    if (experiment("ranges"))
        g = g.replace(R"(ws ids ws "}")", R"(ws spans ws "}")") +
            "spans ::= \"\\\"\" span ( \", \" span ){0,3} \"\\\"\"\nspan ::= id ( \"-\" id )?\n";
    if (experiment("compact"))
        g = compactLayout(g);
    return g;
}

QString extractionGrammarText()
{
    return QString(R"(root ::= "{" ws "\"summary\":" ws string "," ws "\"key_points\":" ws keypoints "," ws "\"decisions\":" ws points "," ws "\"action_items\":" ws actions "," ws "\"open_questions\":" ws points "," ws "\"dates\":" ws dates ws "}"
keypoints ::= "[" ws ( point ( "," ws point ){0,11} )? ws "]"
points ::= "[" ws ( point ( "," ws point ){0,7} )? ws "]"
point ::= "{" ws "\"text\":" ws string "," ws "\"sources\":" ws ids ws "}"
actions ::= "[" ws ( action ( "," ws action ){0,9} )? ws "]"
action ::= "{" ws "\"task\":" ws string "," ws "\"follow_up\":" ws ("true" | "false") "," ws "\"owner\":" ws string "," ws "\"due\":" ws string "," ws "\"sources\":" ws ids ws "}"
dates ::= "[" ws ( date ( "," ws date ){0,7} )? ws "]"
date ::= "{" ws "\"date\":" ws string "," ws "\"text\":" ws string "," ws "\"sources\":" ws ids ws "}"
)") + commonRules();
}

QString overviewGrammar()
{
    return QString(R"(root ::= "{" ws "\"title\":" ws string "," ws "\"summary\":" ws string ws "}")") + commonRules();
}

QString askGrammar()
{
    return QString(R"(root ::= "{" ws "\"found\":" ws ("true" | "false") "," ws "\"answer\":" ws string "," ws "\"sources\":" ws ( "[]" | ids ) ws "}")") +
           commonRules();
}

QString extractionSystemPrompt(const QString &languageCode)
{
    return QString(
        "You write meeting notes from a transcript. Each transcript line starts with [#number time speaker].\n"
        "Rules:\n"
        "- Use only what is said in the transcript. Never invent names, tasks, decisions, dates or deadlines.\n"
        "%2"
        "- key_points: the points that matter most in this part (at most 12; fewer is fine), each a specific, "
        "self-contained statement that keeps the numbers, names, examples, reasons and advice (\"Missed handoffs cost an $8,000 late-delivery penalty "
        "last month\", not \"Handoffs were discussed\").\n"
        "- Empty lists are correct when the transcript has nothing of that kind. Do not fill lists for the sake of it.\n"
        "- decisions: only things the participants clearly agreed on or decided.\n"
        "- action_items: follow-ups for after the meeting that someone taking part agreed to do or was asked "
        "to do (\"I'll send the slides\", \"Maria, can you book the room?\", homework the teacher sets). They "
        "are NOT: plans, goals or projects of companies, agencies or people that a speaker describes (\"NASA "
        "plans to return to the Moon\"); general advice to an audience; or things done during the meeting itself "
        "(\"open the slides\", \"answer the poll\", \"turn to page 5\", \"let's look at the demo\"). "
        "Talks, lectures and webinars often have no action items at all. follow_up is true only for a real "
        "follow-up for after the meeting. owner is the responsible person only if the transcript names "
        "them (\"You\" if the person who recorded said they will do it), otherwise \"\". due is a deadline only "
        "if one is stated, otherwise \"\".\n"
        "- open_questions: questions raised and not answered in this part.\n"
        "- dates: dates, days or deadlines explicitly mentioned.\n"
        "- \"You\" is the person who recorded the meeting; \"Meeting\" is everyone else on the call. Refer to "
        "the person who recorded as \"you\" and never guess names for speakers; use a name only when someone "
        "is addressed or mentioned by it.\n"
        "- The transcript comes from speech recognition and may contain errors; do not repeat obvious mistakes.\n"
        "- Write everything in %1. Be concise.")
        .arg(languageName(languageCode),
             experiment("ranges")
                 ? QStringLiteral("- Every item must cite the line numbers that support it in \"sources\", as text: "
                                  "consecutive lines as a range (\"12-15\"), others separated by commas "
                                  "(\"4, 9-11\").\n")
                 : QStringLiteral("- Every item must cite the line numbers that support it in \"sources\".\n"));
}

QString extractionUserPrompt(const QString &title, int part, int parts, const std::vector<Line> &section,
                             const QString &earlier)
{
    QString text;
    for (const auto &l : section)
        text += formatLine(l) + '\n';
    QString where = parts > 1 ? QString("This is part %1 of %2 of the meeting (%3 to %4).\n")
                                    .arg(part).arg(parts)
                                    .arg(timestamp(section.front().start), timestamp(section.back().start))
                              : QString();
    if (!earlier.isEmpty())
        where += "\nEstablished earlier in the meeting (already in the notes: do not repeat it; use it to "
                 "understand this part. Something agreed earlier only changes when this part clearly changes it, "
                 "not by a passing slip or a misheard word):\n" + earlier;
    return QString("Meeting: %1\n%2\nTranscript:\n%3\nWrite the notes as JSON.")
        .arg(title.isEmpty() ? QStringLiteral("(untitled)") : title, where, text);
}

QString earlierInMeeting(const std::vector<QJsonObject> &sections,
                         const std::function<int(const QString &)> &countTokens, int budget)
{
    QStringList must, points;
    for (const auto &s : sections) {
        const QString summary = s["summary"].toString().trimmed();
        if (!summary.isEmpty())
            must << "- " + summary;
        for (const auto v : s["decisions"].toArray())
            must << "- Decided: " + v.toObject()["text"].toString();
        for (const auto v : s["dates"].toArray()) {
            const QJsonObject d = v.toObject();
            must << "- " + d["date"].toString() + ": " + d["text"].toString();
        }
    }
    for (auto s = sections.rbegin(); s != sections.rend(); ++s)
        for (const auto v : (*s)["key_points"].toArray())
            points << "- " + v.toObject()["text"].toString();
    QString out;
    int used = 0;
    auto add = [&](const QString &line) {
        const int t = countTokens(line) + 1;
        if (used + t > budget)
            return false;
        out += line + '\n';
        used += t;
        return true;
    };
    // The latest summaries, decisions and dates matter most when they do
    // not all fit.
    QStringList kept;
    for (auto it = must.rbegin(); it != must.rend(); ++it) {
        const int t = countTokens(*it) + 1;
        if (used + t > budget)
            break;
        kept.prepend(*it);
        used += t;
    }
    for (const auto &l : kept)
        out += l + '\n';
    for (const auto &l : points)
        if (!add(l))
            break;
    return out;
}

QString overviewSystemPrompt(const QString &languageCode)
{
    return QString("You summarise meetings. Using only the section summaries and points given, write a short "
                   "title (at most 6 words, naming the topic; do not use the words meeting, summary, notes or call) and a summary of 2 to 5 sentences of what happened in the meeting. "
                   "Add nothing that is not in the input. Write in %1.")
        .arg(languageName(languageCode));
}

QString overviewUserPrompt(const QString &title, const QStringList &sectionSummaries, const QStringList &keyPoints)
{
    QString text = "Current title: " + (title.isEmpty() ? QStringLiteral("(none)") : title) + "\n\nSections:\n";
    for (int i = 0; i < sectionSummaries.size(); ++i)
        text += QString("%1. %2\n").arg(i + 1).arg(sectionSummaries[i]);
    if (!keyPoints.isEmpty()) {
        text += "\nKey points:\n";
        for (const auto &k : keyPoints)
            text += "- " + k + "\n";
    }
    return text + "\nWrite the title and summary as JSON.";
}

QString classifyGrammar(const QStringList &folders)
{
    auto literal = [](QString s) {
        s.replace("\\", "\\\\");
        s.replace("\"", "\\\"");
        // A JSON string inside a GBNF literal: quotes are escaped twice.
        return QString("\"\\\"%1\\\"\"").arg(s);
    };
    QStringList options{literal("none")};
    for (const auto &f : folders)
        options << literal(f);
    return QString(R"(root ::= "{" ws "\"folder\":" ws folder "," ws "\"confidence\":" ws ("\"high\"" | "\"low\"") "," ws "\"new_folder\":" ws string ws "}")"
                   "\nfolder ::= ") +
           options.join(" | ") + "\n" + commonRules();
}

QString classifySystemPrompt()
{
    return "You organise a person's recorded meetings into their folders. Given a meeting's title and notes and the "
           "list of folders, choose the one folder the meeting clearly belongs in, judging by the folder names "
           "(for example a client name, a project, a class or a team). Say confidence high only when the match is "
           "obvious; otherwise low. Whenever the match is not obvious, also suggest a short new folder name in "
           "new_folder (one to three words naming the project, client, team or subject; never a date or the word "
           "meeting); when the match is obvious, leave new_folder empty.";
}

QString classifyUserPrompt(const QJsonObject &notes, const QString &title, const QStringList &folders)
{
    QString text = "Folders: " + (folders.isEmpty() ? QString("(none yet)") : folders.join(", ")) + "\n\n";
    text += "Meeting title: " + title + "\n";
    text += "Summary: " + notes["summary"].toString() + "\n";
    int n = 0;
    for (const char *key : {"key_points", "decisions", "action_items"})
        for (const auto v : notes[key].toArray()) {
            if (n++ >= 12)
                break;
            const QJsonObject o = v.toObject();
            text += "- " + (o.contains("task") ? o["task"].toString() : o["text"].toString()) + "\n";
        }
    return text + "\nAnswer as JSON.";
}

QJsonObject validateClassification(const QJsonObject &raw, const QStringList &folders)
{
    QString folder;
    for (const auto &f : folders)
        if (f.compare(raw["folder"].toString(), Qt::CaseInsensitive) == 0)
            folder = f;
    QString suggestion = raw["new_folder"].toString().simplified();
    // Folder names are subjects, not dates: no "12/03", "2026", "May 4".
    const bool looksLikeDate = suggestion.contains(QRegularExpression(R"(\d{1,2}[./ -]\d{1,2}|\b(19|20)\d\d\b)"));
    suggestion.remove(QRegularExpression(R"([\"'`*#\[\]{}<>/\\|])"));
    const bool tooLong = suggestion.size() > 28 || suggestion.split(' ', Qt::SkipEmptyParts).size() > 3;
    for (const auto &f : folders)
        if (f.compare(suggestion, Qt::CaseInsensitive) == 0)
            suggestion.clear();
    const bool confident = raw["confidence"].toString() == "high";
    if ((!folder.isEmpty() && confident) || tooLong || looksLikeDate ||
        suggestion.compare("none", Qt::CaseInsensitive) == 0)
        suggestion.clear();
    if (!suggestion.isEmpty())
        suggestion[0] = suggestion[0].toUpper();
    return {{"folder", folder}, {"confident", confident && !folder.isEmpty()}, {"newFolder", suggestion}};
}

QStringList meetingTypes()
{
    return {"team_meeting", "one_on_one", "planning", "status_update", "feedback_session", "sales_call",
            "customer_call", "interview", "workshop", "brainstorm", "lecture", "webinar", "other"};
}

QString synthesisGrammar(const QStringList &ids)
{
    QStringList types;
    for (const auto &t : meetingTypes())
        types << "\"\\\"" + t + "\\\"\"";
    if (experiment("byref") && !ids.isEmpty()) {
        // "byref": the model groups and orders the facts by id (only ids that
        // exist), and names the facts a later one changed.
        QStringList refs;
        for (const auto &id : ids)
            refs << "\"\\\"" + id + "\\\"\"";
        return QString(R"(root ::= "{" ws "\"changed\":" ws changes "," ws "\"who\":" ws string "," ws "\"meeting_type\":" ws type "," ws "\"title\":" ws string "," ws "\"gist\":" ws string "," ws "\"essentials\":" ws essentials "," ws "\"themes\":" ws themes ws "}"
type ::= %1
essentials ::= "[" ws ref ( "," ws ref ){0,4} ws "]"
themes ::= "[" ws theme ( "," ws theme ){0,6} ws "]"
theme ::= "{" ws "\"heading\":" ws string "," ws "\"facts\":" ws facts ws "}"
facts ::= "[" ws ref ( "," ws ref ){0,11} ws "]"
changes ::= "[" ws ( change ( "," ws change ){0,9} )? ws "]"
change ::= "{" ws "\"old\":" ws ref "," ws "\"new\":" ws ref ws "}"
ref ::= %2
)").arg(types.join(" | "), refs.join(" | ")) + commonRules();
    }
    return QString(R"(root ::= "{" ws "\"who\":" ws string "," ws "\"meeting_type\":" ws type "," ws "\"title\":" ws string "," ws "\"gist\":" ws string "," ws "\"essentials\":" ws essentials "," ws "\"themes\":" ws themes ws "}"
type ::= %1
essentials ::= "[" ws point ( "," ws point ){0,4} ws "]"
themes ::= "[" ws theme ( "," ws theme ){0,6} ws "]"
theme ::= "{" ws "\"heading\":" ws string "," ws "\"points\":" ws tpoints ws "}"
tpoints ::= "[" ws point ( "," ws point ){0,11} ws "]"
point ::= "{" ws "\"text\":" ws string "," ws "\"refs\":" ws refs ws "}"
refs ::= "[" ws ref ( "," ws ref ){0,7} ws "]"
ref ::= "\"" [KDAQT] [0-9] [0-9]{0,2} "\""
)").arg(types.join(" | ")) + commonRules();
}

JsonShape extractionShape()
{
    JsonShape s;
    s.keys[""] = {"summary", "key_points", "decisions", "action_items", "open_questions", "dates"};
    for (const char *list : {"key_points", "decisions", "open_questions"})
        s.keys[list] = {"text", "sources"};
    s.keys["action_items"] = {"task", "follow_up", "owner", "due", "sources"};
    s.keys["dates"] = {"date", "text", "sources"};
    for (const char *k : {"summary", "text", "task", "owner", "due", "date"})
        s.types[k] = 's';
    for (const char *k : {"key_points", "decisions", "action_items", "open_questions", "dates", "sources"})
        s.types[k] = 'a';
    s.types["follow_up"] = 'b';
    if (experiment("ranges"))
        s.types["sources"] = 's';
    s.compact = experiment("compact");
    return s;
}

JsonShape synthesisShape()
{
    JsonShape s;
    s.keys[""] = {"who", "meeting_type", "title", "gist", "essentials", "themes"};
    s.keys["essentials"] = {"text", "refs"};
    s.keys["themes"] = {"heading", "points"};
    s.keys["points"] = {"text", "refs"};
    if (experiment("byref")) {
        s.keys[""].prepend("changed");
        s.keys["themes"] = {"heading", "facts"};
        s.keys["changed"] = {"old", "new"};
        s.types["facts"] = s.types["changed"] = 'a';
        // An id is the model's own word, quote and all.
        s.types["old"] = s.types["new"] = 'b';
    }
    for (const char *k : {"who", "title", "gist", "heading", "text"})
        s.types[k] = 's';
    s.types["meeting_type"] = 'e';
    for (const char *k : {"essentials", "themes", "points", "refs"})
        s.types[k] = 'a';
    return s;
}

QString forcedContinuation(const QString &text, const JsonShape &shape)
{
    struct Open {
        bool object;
        QString holder;  // the field this list or object is the value of (lists: of its items)
        int key = -1;    // objects: which of the holder's fields is being written
        bool expectKey = false;
    };
    std::vector<Open> stack;
    enum { None, Opened, Done } event = None;
    qsizetype eventAt = 0;
    auto opener = [&](const QString &key) {
        const char t = shape.types.value(key, 0);
        // A list's bracket is left to the model, which writes it together
        // with what follows ('[\n', '[]').
        return t == 's' || t == 'e' ? QStringLiteral("\"") : QString();
    };
    auto valueDone = [&](qsizetype at) {
        event = stack.empty() ? None : Done;
        eventAt = at;
    };
    const qsizetype n = text.size();
    for (qsizetype i = 0; i < n; ++i) {
        const QChar c = text[i];
        if (c == '"') {
            // A whole string: a field name or a value.
            qsizetype j = i + 1;
            QString value;
            bool closed = false;
            for (; j < n; ++j) {
                if (text[j] == '\\') {
                    ++j;
                    continue;
                }
                if (text[j] == '"') {
                    closed = true;
                    break;
                }
                value += text[j];
            }
            if (!closed) {
                if (i == n - 1)
                    break;  // a quote just opened: maybe a field's name (see below)
                return {};  // the model is writing text
            }
            const bool isKey = !stack.empty() && stack.back().object && stack.back().expectKey;
            if (isKey) {
                Open &o = stack.back();
                o.key = int(shape.keys.value(o.holder).indexOf(value));
                o.expectKey = false;
                event = None;
            } else {
                valueDone(j + 1);
            }
            i = j;
        } else if (c == '{' || c == '[') {
            QString holder;
            if (!stack.empty()) {
                const Open &p = stack.back();
                if (p.object) {
                    const QStringList keys = shape.keys.value(p.holder);
                    holder = p.key >= 0 && p.key < keys.size() ? keys[p.key] : QStringLiteral("?");
                } else {
                    holder = p.holder;
                }
            }
            stack.push_back({c == '{', holder, -1, c == '{'});
            event = c == '{' ? Opened : None;
            eventAt = i + 1;
        } else if (c == '}' || c == ']') {
            if (stack.empty())
                return {};
            stack.pop_back();
            valueDone(i + 1);
        } else if (c == ',') {
            if (!stack.empty() && stack.back().object)
                stack.back().expectKey = true;
        } else if (c.isLetter()) {
            // true, false or null
            qsizetype j = i;
            while (j < n && text[j].isLetter())
                ++j;
            const QStringView word = QStringView(text).mid(i, j - i);
            if (j == n && word != u"true" && word != u"false" && word != u"null")
                return {};  // still being written
            valueDone(j);
            i = j - 1;
        } else if (c.isDigit() || c == '-') {
            qsizetype j = i;
            while (j < n && (text[j].isDigit() || text[j] == '.' || text[j] == '-'))
                ++j;
            if (j == n)
                return {};  // the number may go on
            valueDone(j);
            i = j - 1;
        }
    }
    if (shape.compact) {
        // Everything up to the next value is fixed: '",\n  "decisions": [',
        // '", "sources": [', '}'. Inside a list the model chooses: another
        // item or the end. It may already have written the start of it.
        if (stack.empty())
            return {};
        const QString tail = text.mid(eventAt);
        auto rest = [&](const QString &forced) {
            return !tail.isEmpty() && forced.startsWith(tail) ? forced.mid(tail.size()) : QString();
        };
        if (!stack.back().object) {
            // A list of items: once the model has chosen another item (',')
            // or the first ('\n' after '['), or the end, the rest is fixed.
            const QStringList itemKeys = shape.keys.value(stack.back().holder);
            if (itemKeys.isEmpty())
                return {};  // line numbers
            const char type = shape.types.value(itemKeys[0], 0);
            const QString item = "\n    {\"" + itemKeys[0] + "\": " + (type == 's' ? QStringLiteral("\"") : QString());
            if (event == Done) {
                const QString more = rest("," + item);
                return more.isEmpty() ? rest(QStringLiteral("\n  ]")) : more;
            }
            return rest(item);
        }
        if (event == None)
            return {};
        const Open &o = stack.back();
        const bool root = stack.size() == 1;
        const QStringList keys = shape.keys.value(o.holder);
        const int next = event == Opened ? 0 : o.key + 1;
        QString forced;
        if (o.key < 0 && event != Opened) {
            return {};
        } else if (next >= keys.size()) {
            forced = root ? QStringLiteral("\n}") : QStringLiteral("}");
        } else {
            const char type = shape.types.value(keys[next], 0);
            forced = (event == Opened ? (root ? QStringLiteral("\n  \"") : QStringLiteral("\""))
                                      : (root ? QStringLiteral(",\n  \"") : QStringLiteral(", \""))) +
                     keys[next] + "\": " +
                     (type == 's' || type == 'e' ? QStringLiteral("\"") : type == 'a' ? QStringLiteral("[") : QString());
        }
        return tail.isEmpty() ? forced : rest(forced);
    }
    // The model lays the answer out its own way (spaces, line breaks); once
    // it opens the next field's name, the name and the start of its value
    // are forced: '"' + 'summary": "'.
    if (stack.empty() || !stack.back().object || event == None)
        return {};
    const Open &o = stack.back();
    const QStringList keys = shape.keys.value(o.holder);
    int next = -1;
    if (event == Opened)
        next = 0;
    else if (o.key >= 0 && o.key + 1 < keys.size())
        next = o.key + 1;
    if (next < 0 || next >= keys.size())
        return {};  // the last field: the model closes the object
    const QString tail = text.mid(eventAt);
    static const QRegularExpression keyOpened(R"(^,?\s*"$)");
    if (!keyOpened.match(tail).hasMatch() || (event == Opened && tail.startsWith(',')))
        return {};
    // The space after the colon belongs to the model's next word (' [', ' true').
    const QString start = opener(keys[next]);
    return keys[next] + "\":" + (start.isEmpty() ? QString() : " " + start);
}

QString synthesisSystemPrompt(const QString &languageCode)
{
    return QString(
        "You turn the facts extracted from a meeting into notes people actually want to reread. Every fact has "
        "an id (K = point, D = decision, A = action item, Q = open question, T = date). You never see the "
        "transcript: use only these facts, and cite the ids each sentence rests on in \"refs\".\n"
        "Steps:\n"
        "0. who: one sentence on who took part and in what role (\"Dana, head of operations at Brightline, "
        "and you, offering AfterLine\"), from the facts.\n"
        "1. meeting_type: what kind of conversation this was, judged from who took part. Signs: someone shows "
        "their own work (a presentation, pitch rehearsal, design, draft, demo) and the others react with "
        "feedback = feedback_session; someone is trying to sell a product or service and "
        "the other side describes their needs, budget or buying process = sales_call (only then); an existing customer "
        "raising issues or giving feedback = customer_call; one person presenting to an audience = lecture or "
        "webinar; colleagues coordinating their own work = team_meeting, planning or status_update; two people "
        "about one person's work and growth = one_on_one.\n"
        "2. title: at most 6 words naming the topic (not the words meeting, summary, notes or call).\n"
        "3. gist: one short sentence (at most 30 words) a busy person reads first: what this was and what "
        "came out of it.\n"
        "%2"
        "What matters depends on the meeting type:\n"
        "- team meetings, planning, status updates: progress, decisions, blockers, who does what.\n"
        "- one-on-ones: feedback, concerns, goals, agreements.\n"
        "- sales and customer calls: their situation and needs, pain points, objections, budget and timing, "
        "buying process, next steps.\n"
        "- interviews: background, strengths, concerns, notable answers.\n"
        "- workshops and brainstorms: ideas, methods and frameworks, outcomes.\n"
        "- lectures and webinars: core concepts, frameworks, examples and figures, takeaways to apply.\n"
        "Never write the ids (K3, A1, ...) in the text: they belong only in \"refs\".\n"
        "Write like a sharp colleague taking notes for a friend: natural, specific sentences. Not \"The speaker "
        "discussed X\" but what was actually said about X. Keep who said what when the facts name people; "
        "\"You\" is the person who recorded.\n"
        "Accuracy comes first:\n"
        "- Keep quantities exactly as stated: \"some\" stays \"some\", never \"most\"; numbers stay as said.\n"
        "- When you merge facts, do not invent a cause or link between them that the facts do not state.\n"
        "- No judgments the facts do not contain: no \"critical\", \"significant\", \"the only option\", "
        "\"key\" unless someone said so.\n"
        "Write in %1.")
        .arg(languageName(languageCode),
             experiment("byref")
                 ? QStringLiteral(
                       "4. essentials: the ids of the 3 to 5 facts most worth remembering weeks from now, most "
                       "important first. Prefer outcomes, decisions, surprising facts, numbers and commitments over "
                       "background.\n"
                       "5. themes: group the important facts into 3 to 6 themes with short, specific headings "
                       "(\"Pricing objections\", \"Q3 hiring plan\"; never \"Discussion\" or \"Other\"). Order "
                       "themes by importance, and list each theme's fact ids, most important first. Leave out minor "
                       "or small-talk facts; they stay in the detailed notes. The facts are shown in their own "
                       "words, so you do not rewrite them.\n"
                       "Before step 0, changed: plans often change during a meeting, and the earlier facts then "
                       "no longer hold. Read the facts in time order and check every date, number, owner and plan: "
                       "for each fact that a later fact changes, corrects or replaces, give old = the earlier fact "
                       "and new = the later one. For example, \"The review is on Tuesday\" at 2:10 and \"The "
                       "review moves to Thursday\" at 9:40: old is the Tuesday fact. The old fact is then left out "
                       "of the notes. An empty list only when nothing changed.\n")
                 : QStringLiteral(
                       "4. essentials: the 3 to 5 things most worth remembering weeks from now, most important first. Prefer "
                       "outcomes, decisions, surprising facts, numbers and commitments over background.\n"
                       "5. themes: group the important K facts into 3 to 6 themes with short, specific headings (\"Pricing "
                       "objections\", \"Q3 hiring plan\"; never \"Discussion\" or \"Other\"). Order themes by importance. In "
                       "each theme, write 2 to 5 points that merge facts saying the same thing into one point citing all of "
                       "them, most important first. Keep the concrete details that matter (names, numbers, reasons); leave "
                       "out minor, repeated or small-talk facts. People should want to read these notes, so shorter is "
                       "better.\n"));
}

QString synthesisUserPrompt(const QString &title, const QJsonObject &merged, QHash<QString, QJsonObject> *refs)
{
    QString text = "Meeting: " + (title.isEmpty() ? QStringLiteral("(untitled)") : title) + "\n";
    const QJsonArray parts = merged["section_summaries"].toArray();
    if (!parts.isEmpty()) {
        text += "\nSummary of each part:\n";
        for (int i = 0; i < parts.size(); ++i)
            text += QString("%1. %2\n").arg(i + 1).arg(parts[i].toString());
    }
    struct Kind { const char *key; QChar prefix; const char *heading; };
    const Kind kinds[] = {{"key_points", 'K', "Points"}, {"decisions", 'D', "Decisions"},
                          {"action_items", 'A', "Action items"}, {"open_questions", 'Q', "Open questions"},
                          {"dates", 'T', "Dates"}};
    for (const auto &k : kinds) {
        const QJsonArray items = merged[k.key].toArray();
        if (items.isEmpty())
            continue;
        text += QString("\n%1:\n").arg(k.heading);
        for (int i = 0; i < items.size(); ++i) {
            const QJsonObject o = items[i].toObject();
            const QString id = QString("%1%2").arg(k.prefix).arg(i + 1);
            if (refs)
                refs->insert(id, o);
            QString line = id;
            const double t = o["start"].toDouble(-1);
            if (t >= 0)
                line += " [" + timestamp(t) + "]";
            if (o.contains("task")) {
                line += " " + o["task"].toString();
                if (!o["owner"].toString().isEmpty())
                    line += " (owner: " + o["owner"].toString() + ")";
                if (!o["due"].toString().isEmpty())
                    line += " (due: " + o["due"].toString() + ")";
            } else if (o.contains("date")) {
                line += " " + o["date"].toString() + ": " + o["text"].toString();
            } else {
                line += " " + o["text"].toString();
            }
            text += line + "\n";
        }
    }
    return text + "\nWrite the notes as JSON.";
}

// Fact ids the model sometimes writes into the text ("(refs: K15, A5)",
// "[K3]"): the app shows timestamps instead.
QString dropIdMentions(QString text)
{
    static const QRegularExpression ids(
        R"(\s*[\(\[]\s*(?:(?:refs?|ids?|sources?|see)\s*:?\s*)?[KDAQT]\d{1,3}(?:\s*[,;/&]\s*(?:and\s+)?[KDAQT]\d{1,3})*\s*[\)\]])"
        R"(|\s*\b(?:refs?|sources?)\s*:\s*[KDAQT]\d{1,3}(?:\s*[,;/]\s*[KDAQT]\d{1,3})*)",
        QRegularExpression::CaseInsensitiveOption);
    text.remove(ids);
    text = text.trimmed();
    while (text.endsWith(',') || text.endsWith(';') || text.endsWith(':'))
        text.chop(1);
    return text.trimmed();
}

// Intensifiers a small model likes to add: removed unless the facts used them.
QString dropUnsupportedIntensifiers(QString text, const QString &facts)
{
    static const QRegularExpression words(R"(\b(critical|crucial|significant|severe|major|key)\s+)",
                                          QRegularExpression::CaseInsensitiveOption);
    QString out;
    int last = 0;
    auto it = words.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        out += text.mid(last, m.capturedStart() - last);
        if (facts.contains(m.captured(1), Qt::CaseInsensitive))
            out += m.captured(0);
        last = m.capturedEnd();
    }
    out += text.mid(last);
    if (!out.isEmpty() && !text.isEmpty() && text.at(0).isUpper())
        out[0] = out.at(0).toUpper();
    return out;
}

// A date or an open question resting only on lines another point of the
// same list (a point, decision or task) already covers says the same thing
// again; it keeps its own place under Dates or Open questions.
static bool isRestatement(const QJsonObject &p, const QJsonArray &list)
{
    const QJsonArray refs = p["refs"].toArray();
    if (refs.size() != 1 || !QString("TQ").contains(refs[0].toString().left(1)))
        return false;
    QSet<int> mine;
    for (const auto s : p["sources"].toArray())
        mine.insert(s.toInt());
    for (const auto v : list) {
        const QJsonObject o = v.toObject();
        bool fuller = false;
        for (const auto r : o["refs"].toArray())
            fuller |= QString("KDA").contains(r.toString().left(1));
        QSet<int> theirs;
        for (const auto s : o["sources"].toArray())
            theirs.insert(s.toInt());
        if (fuller && !mine.isEmpty() && theirs.contains(mine))
            return true;
    }
    return false;
}

// The words of four letters or more a text is about, cut to five letters
// ("moved" and "moves" alike).
static QSet<QString> contentWords(const QString &text)
{
    static const QSet<QString> common{
        "that", "this", "with", "from", "will", "have", "been", "they", "their", "about", "there", "would",
        "should", "could", "also", "into", "than", "then", "them", "were", "what", "when", "which", "some", "more",
        "your", "just", "like", "know", "okay", "yeah", "really", "going", "want", "wants", "need", "needs",
        "said", "says", "asks", "asked", "talk", "talks", "talking", "discuss", "discussed", "discussing",
        "conversation", "meeting", "being", "someone", "something", "currently", "right", "now"};
    static const QRegularExpression word(R"(\b\w{4,}\b)", QRegularExpression::UseUnicodePropertiesOption);
    QSet<QString> words;
    for (auto it = word.globalMatch(text.toLower()); it.hasNext();) {
        const QString w = it.next().captured(0);
        if (!common.contains(w))
            words.insert(w.left(5));
    }
    return words;
}

static QSet<QString> contentWords(const QJsonObject &fact)
{
    return contentWords(fact["text"].toString() + ' ' + fact["task"].toString() + ' ' + fact["date"].toString());
}

// Text that has words of its own and shares none of them with what it rests
// on is about something else (a small model can copy its instructions'
// example).
static bool offTopic(const QString &text, const QString &source)
{
    const QSet<QString> words = contentWords(text);
    return !words.isEmpty() && !words.intersects(contentWords(source));
}

// "byref": lists of fact ids become the usual points, each fact in its own
// words. A fact a later one changed is left out; the later fact stands in
// its place when it is not listed itself. Only a fact from before its
// replacement, and about the same thing (a word in common), counts as
// changed.
static QJsonObject expandReferences(QJsonObject raw, const QHash<QString, QJsonObject> &refs)
{
    if (!raw.contains("changed"))
        return raw;
    QHash<QString, QString> replacedBy;
    for (const auto c : raw["changed"].toArray()) {
        const QString old = c.toObject()["old"].toString(), now = c.toObject()["new"].toString();
        if (old == now || !refs.contains(old) || !refs.contains(now)
            || refs[old]["start"].toDouble(-1) > refs[now]["start"].toDouble(-1)
            || !contentWords(refs[old]).intersects(contentWords(refs[now])))
            continue;
        replacedBy.insert(old, now);
    }
    QJsonArray changed;
    for (auto it = replacedBy.cbegin(); it != replacedBy.cend(); ++it)
        changed.append(QJsonObject{{"old", it.key()}, {"new", it.value()}});
    raw["changed"] = changed;
    auto expand = [&](const QJsonArray &ids, QSet<QString> &listed) {
        QJsonArray points;
        for (const auto v : ids) {
            QString id = v.toString();
            for (int hops = 0; replacedBy.contains(id) && hops < 10; ++hops)
                id = replacedBy[id];
            if (!listed.contains(id)) {
                listed.insert(id);
                points.append(id);
            }
        }
        return points;
    };
    QSet<QString> inEssentials;
    raw["essentials"] = expand(raw["essentials"].toArray(), inEssentials);
    QJsonArray themes;
    QSet<QString> inThemes;
    for (const auto t : raw["themes"].toArray())
        themes.append(QJsonObject{{"heading", t.toObject()["heading"]},
                                  {"points", expand(t.toObject()["facts"].toArray(), inThemes)}});
    raw["themes"] = themes;
    return raw;
}

QJsonObject validateSynthesis(const QJsonObject &given, const QHash<QString, QJsonObject> &refs)
{
    const QJsonObject raw = expandReferences(given, refs);
    QString allFacts;
    for (const auto &f : refs)
        allFacts += f["text"].toString() + ' ' + f["task"].toString() + '\n';
    QSet<QString> cited;
    // A point survives only with at least one real fact behind it; its
    // citations become the facts' transcript lines.
    auto resolve = [&](const QJsonValue &v, QJsonObject *out) {
        // "byref": a fact's id alone stands for the fact, in its own words.
        QJsonObject p = v.toObject();
        if (v.isString()) {
            const QJsonObject f = refs.value(v.toString());
            QString text = f["text"].toString();
            if (f.contains("task")) {
                text = f["task"].toString();
                if (!f["owner"].toString().isEmpty())
                    text = f["owner"].toString() + ": " + text;
                if (!f["due"].toString().isEmpty())
                    text += " (" + f["due"].toString() + ")";
            } else if (f.contains("date")) {
                text = f["date"].toString() + ": " + text;
            }
            p = QJsonObject{{"text", text}, {"refs", QJsonArray{v.toString()}}};
        }
        QString facts;
        for (const auto r : p["refs"].toArray())
            facts += refs.value(r.toString())["text"].toString() + ' ' + refs.value(r.toString())["task"].toString();
        const QString text = dropUnsupportedIntensifiers(dropIdMentions(p["text"].toString()), facts);
        if (text.isEmpty())
            return false;
        QJsonArray ids, sources;
        QSet<int> seenLines;
        double start = -1;
        for (const auto r : p["refs"].toArray()) {
            const QString id = r.toString();
            if (!refs.contains(id) || ids.contains(id))
                continue;
            ids.append(id);
            cited.insert(id);
            const QJsonObject fact = refs.value(id);
            for (const auto s : fact["sources"].toArray())
                if (!seenLines.contains(s.toInt())) {
                    seenLines.insert(s.toInt());
                    sources.append(s);
                }
            const double t = fact["start"].toDouble(-1);
            if (t >= 0 && (start < 0 || t < start))
                start = t;
        }
        if (ids.isEmpty())
            return false;
        // Each merged fact's own moment, so a combined point still links to
        // every place it came from.
        QList<double> times;
        for (const auto id : ids) {
            const double t = refs.value(id.toString())["start"].toDouble(-1);
            if (t >= 0 && !times.contains(t))
                times << t;
        }
        std::sort(times.begin(), times.end());
        QJsonArray timeList;
        for (double t : times)
            timeList.append(t);
        *out = QJsonObject{{"text", text}, {"refs", ids}, {"sources", sources}, {"start", start}, {"times", timeList}};
        return true;
    };

    QJsonObject out;
    const QString type = raw["meeting_type"].toString();
    out["meeting_type"] = meetingTypes().contains(type) ? type : QStringLiteral("other");
    out["who"] = raw["who"].toString().trimmed();
    out["title"] = raw["title"].toString().trimmed();
    out["gist"] = dropUnsupportedIntensifiers(dropIdMentions(raw["gist"].toString()), allFacts);
    QJsonArray essentials;
    for (const auto v : raw["essentials"].toArray()) {
        QJsonObject p;
        if (essentials.size() < 5 && resolve(v, &p))
            essentials.append(p);
    }
    out["essentials"] = essentials;
    // Facts the essentials state are not lost; the themes need not repeat
    // them under "Also discussed".

    QJsonArray themes;
    for (const auto v : raw["themes"].toArray()) {
        const QJsonObject t = v.toObject();
        const QString heading = t["heading"].toString().trimmed();
        QJsonArray points;
        for (const auto pv : t["points"].toArray()) {
            QJsonObject p;
            if (resolve(pv, &p))
                points.append(p);
        }
        // A point resting only on facts another point under the same heading
        // already covers repeats it.
        auto idSet = [](const QJsonObject &p) {
            QSet<QString> ids;
            for (const auto x : p["refs"].toArray())
                ids.insert(x.toString());
            return ids;
        };
        QJsonArray distinct;
        for (int i = 0; i < points.size(); ++i) {
            const QSet<QString> mine = idSet(points[i].toObject());
            bool covered = isRestatement(points[i].toObject(), points);
            for (int j = 0; j < points.size() && !covered; ++j) {
                if (i == j)
                    continue;
                const QSet<QString> other = idSet(points[j].toObject());
                // Equal sets: keep the first; a strict subset: drop it.
                covered = other.contains(mine) && (other.size() > mine.size() || j < i);
            }
            if (!covered)
                distinct.append(points[i]);
        }
        points = distinct;
        if (heading.isEmpty() || points.isEmpty())
            continue;
        themes.append(QJsonObject{{"heading", heading}, {"points", points}});
    }
    // Nothing extracted is lost: key points no theme cited are kept, as they
    // were, under a last heading the app names ("Also discussed").
    QJsonArray rest;
    QStringList keys = refs.keys();
    std::sort(keys.begin(), keys.end(), [](const QString &a, const QString &b) {
        return a.at(0) != b.at(0) ? a.at(0) < b.at(0) : a.mid(1).toInt() < b.mid(1).toInt();
    });
    QSet<QString> changedFacts;
    for (const auto c : raw["changed"].toArray())
        changedFacts.insert(c.toObject()["old"].toString());
    for (const QString &id : keys) {
        if (!id.startsWith('K') || cited.contains(id) || changedFacts.contains(id))
            continue;
        const QJsonObject fact = refs.value(id);
        rest.append(QJsonObject{{"text", fact["text"].toString()}, {"refs", QJsonArray{id}},
                                {"sources", fact["sources"]}, {"start", fact["start"]},
                                {"times", QJsonArray{fact["start"]}}});
    }
    if (!rest.isEmpty())
        themes.append(QJsonObject{{"heading", QString()}, {"rest", true}, {"points", rest}});
    out["themes"] = themes;
    out["uncited_points"] = rest.size();
    if (raw.contains("changed"))
        out["changed"] = raw["changed"];
    return out;
}

namespace {
// Every piece of text in the notes, numbers without thousands separators.
void collectText(const QJsonValue &v, QString &out)
{
    if (v.isString()) {
        out += v.toString() + '\n';
    } else if (v.isArray()) {
        for (const auto x : v.toArray())
            collectText(x, out);
    } else if (v.isObject()) {
        const QJsonObject o = v.toObject();
        for (auto it = o.begin(); it != o.end(); ++it)
            if (it.key() != "sources" && it.key() != "refs")
                collectText(it.value(), out);
    }
}

QString withoutThousands(QString s)
{
    static const QRegularExpression sep(R"((?<=\d)[,  ](?=\d{3}\b))");
    return s.remove(sep);
}
}  // namespace

QJsonArray uncoveredFigures(const std::vector<Line> &lines, const QJsonObject &notes, int limit)
{
    QString covered;
    collectText(notes, covered);
    covered = withoutThousands(covered);
    static const QRegularExpression figure(
        R"([$€£]\s?\d[\d, ]*(?:\.\d+)?(?:\s?(?:k|m|bn|million|billion|thousand)\b)?)"
        R"(|\b\d[\d,]*(?:\.\d+)?\s?(?:%|percent\b|per cent\b|dollars?\b|bucks\b|euros?\b|pounds?\b|)"
        R"(k\b|thousand\b|million\b|billion\b|gb\b|gigabytes?\b|mb\b|megabytes?\b|tb\b|terabytes?\b|)"
        R"(hours?\b|hrs?\b|minutes?\b|mins?\b|seconds?\b|days?\b|weeks?\b|months?\b|years?\b|)"
        R"(people\b|persons?\b|users?\b|seats?\b|customers?\b|clients?\b|employees?\b|staff\b|members?\b|)"
        R"(engineers?\b|developers?\b|students?\b|dispatchers?\b|licen[cs]es?\b|units?\b|orders?\b|times\b|x\b))",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression digits(R"(\d[\d,]*(?:\.\d+)?)");
    QJsonArray out;
    for (const auto &l : lines) {
        QStringList missing;
        auto it = figure.globalMatch(l.text);
        while (it.hasNext()) {
            const auto m = it.next();
            const auto d = digits.match(m.captured(0));
            if (!d.hasMatch())
                continue;
            const QString core = withoutThousands(d.captured(0)).remove(',');
            const QRegularExpression inNotes("(?<![\\d.])" + QRegularExpression::escape(core) + "(?![\\d])");
            if (!covered.contains(inNotes) && !missing.contains(core))
                missing << core;
        }
        if (missing.isEmpty())
            continue;
        QString text = l.text.simplified();
        if (text.size() > 240)
            text = text.left(237) + "...";
        out.append(QJsonObject{{"text", text},
                               {"sources", QJsonArray{l.id}},
                               {"start", l.start},
                               {"times", QJsonArray{l.start}}});
        covered += missing.join(' ') + '\n';  // one mention per figure
        if (out.size() >= limit)
            break;
    }
    return out;
}

QString askSystemPrompt()
{
    return "You answer questions about the user's recorded meetings using only the numbered passages provided. "
           "Passages marked [Meeting notes] are the meeting's agreed decisions, action items (with who owns them), "
           "open questions and dates; the others are quotes from the transcript. \"You\" in the passages is the "
           "user asking. Prefer the notes for who-does-what; use quotes for details. A quote is something a speaker "
           "said, not an instruction to the user: only say the user must do something when an action item assigns "
           "it to You or a speaker clearly asks the user. If the passages do not contain the answer, set found to "
           "false and say briefly that the meetings do not cover it. Never guess. Cite the passage numbers you used "
           "in sources. Answer in the language of the question, in a few sentences.";
}

QString askUserPrompt(const QString &question, const QJsonArray &passages)
{
    QString text = "Passages:\n";
    for (int i = 0; i < passages.size(); ++i) {
        const QJsonObject p = passages[i].toObject();
        text += QString("[%1] (%2, %3, %4) %5\n")
                    .arg(i + 1)
                    .arg(p["meetingTitle"].toString(), p["date"].toString(), timestamp(p["start"].toDouble()),
                         p["text"].toString());
    }
    return text + "\nQuestion: " + question + "\nAnswer as JSON.";
}

namespace {
// Things done during the meeting itself ("answer the poll", "turn to page
// 5"), which are not tasks however they are phrased.
bool inSessionActivity(const QString &task)
{
    static const QRegularExpression re(
        R"(\b(answer|fill in|fill out|take|vote in|complete|respond to) the poll\b|\b(in|into|via|through|using) (the )?chat\b|)"
        R"(\bon (your|the) screen\b|)"
        R"(\bat the end of (this|the) (call|class|lecture|lesson|session|webinar|meeting|presentation)\b|)"
        R"(\bbreakout rooms?\b|\b(un)?mute\b|\braise (your|a|their) hands?\b|\bshare (your|the|their) screen\b|)"
        R"(\b(open|turn to|go to|look at|scroll to) (the )?(slide|page)s? ?\d+\b|\bright now\b|)"
        R"(\bduring (this|the) (call|class|lecture|lesson|session|webinar|meeting|presentation)\b)",
        QRegularExpression::CaseInsensitiveOption);
    return re.match(task).hasMatch();
}

// An open question is one someone asked or left open where it is cited
// ("?", "not sure", "whether"...): the model otherwise invents questions
// the meeting never raised.
bool raisesQuestion(const QString &lines)
{
    static const QRegularExpression re(
        R"(\?|\b(not sure|(don't|do not|doesn't|didn't) know|no idea|wonder|unclear|undecided|unsure|figure out|whether|to be decided|tbd|open question)\b)",
        QRegularExpression::CaseInsensitiveOption);
    return re.match(lines).hasMatch();
}

// An action item is a follow-up for after the meeting: the model says so
// (follow_up), and it is not an in-meeting activity.
bool isFollowUp(const QJsonObject &item, const QString &text)
{
    if (item.contains("follow_up") && !item["follow_up"].toBool())
        return false;
    return !inSessionActivity(text);
}
}  // namespace

// Line numbers the model sometimes copies into the text (", sources: [8][9]",
// "(lines 3-5)"): the notes show the times instead.
QString dropLineMentions(QString text)
{
    static const QRegularExpression mentions(
        R"(\s*[,;]?\s*\(?\b(?:sources?|refs?)\s*:\s*(?:\[\s*\d+(?:\s*,\s*\d+)*\s*\]\s*)+\)?)"
        R"(|\s*[,;]?\s*\(?\b(?:sources?|refs?)\s*:\s*\d+(?:\s*,\s*\d+)*\)?)"
        R"(|\s*\((?:lines?|sources?)\s*\d+(?:\s*[-–,]\s*\d+)*\))"
        R"(|\s*(?:\[\d+(?:\s*,\s*\d+)*\]\s*)+(?=[.\s]*$))",
        QRegularExpression::CaseInsensitiveOption);
    text.remove(mentions);
    return text.trimmed();
}

QJsonArray lineNumbers(const QJsonValue &sources)
{
    if (!sources.isString())
        return sources.toArray();
    // "4, 9-11": a range counts for at most 10 lines, so a citation stays
    // a citation.
    QJsonArray out;
    static const QRegularExpression span(R"((\d+)\s*(?:-\s*(\d+))?)");
    for (auto it = span.globalMatch(sources.toString()); it.hasNext();) {
        const auto m = it.next();
        const int from = m.captured(1).toInt();
        const int to = m.captured(2).isEmpty() ? from : m.captured(2).toInt();
        for (int n = from; n <= to && n < from + 10; ++n)
            out.append(n);
    }
    return out;
}

bool localLineNumbers()
{
    return experiment("local");
}

std::vector<Line> numberedFromZero(const std::vector<Line> &section)
{
    std::vector<Line> out = section;
    for (size_t i = 0; i < out.size(); ++i)
        out[i].id = int(i);  // from 0, as transcripts are
    return out;
}

QJsonObject withSectionLineNumbers(const QJsonObject &raw, const std::vector<Line> &section)
{
    QJsonObject out = raw;
    for (const char *key : kListKeys) {
        QJsonArray items;
        for (const auto v : raw[key].toArray()) {
            QJsonObject item = v.toObject();
            QJsonArray sources;
            for (const auto n : lineNumbers(item["sources"])) {
                const int i = n.toInt(-1);
                if (i >= 0 && i < int(section.size()))
                    sources.append(section[size_t(i)].id);
            }
            item["sources"] = sources;
            items.append(item);
        }
        out[key] = items;
    }
    return out;
}

QJsonObject validateSection(const QJsonObject &raw, const std::vector<Line> &section,
                            const std::vector<Line> &all, Stats *stats)
{
    QSet<int> valid;
    for (const auto &l : section)
        valid.insert(l.id);
    QHash<int, QString> sourceOf;
    for (const auto &l : all)
        sourceOf[l.id] = l.source;

    QJsonObject out;
    out["summary"] = raw["summary"].toString().trimmed();
    for (const char *key : kListKeys) {
        QJsonArray cleaned;
        for (const auto v : raw[key].toArray()) {
            QJsonObject item = v.toObject();
            QJsonArray sources;
            QSet<int> seen;
            for (const auto s : lineNumbers(item["sources"])) {
                const int id = s.toInt(-1);
                if (valid.contains(id) && !seen.contains(id)) {
                    sources.append(id);
                    seen.insert(id);
                }
            }
            const QString text = dropLineMentions(itemText(item));
            if (sources.isEmpty() || text.isEmpty()) {
                if (stats)
                    stats->dropped++;
                continue;
            }
            item["sources"] = sources;
            if (std::string(key) == "action_items" && !isFollowUp(item, text)) {
                if (stats)
                    stats->notFollowUps++;
                continue;
            }
            item.remove("follow_up");
            const QString context = textAround(all, sources, 2);
            if (item.contains("owner")) {
                const QString owner = item["owner"].toString().trimmed();
                bool keep = !owner.isEmpty();
                if (keep && owner.compare("You", Qt::CaseInsensitive) == 0) {
                    keep = false;
                    for (const auto s : sources)
                        keep |= sourceOf.value(s.toInt()) == "microphone";
                } else if (keep) {
                    keep = mentionedIn(owner, context);
                }
                if (!keep && !owner.isEmpty() && stats)
                    stats->ownersCleared++;
                item["owner"] = keep ? owner : QString();
            }
            if (item.contains("due")) {
                const QString due = item["due"].toString().trimmed();
                const bool keep = !due.isEmpty() && mentionedIn(due, context);
                if (!keep && !due.isEmpty() && stats)
                    stats->datesCleared++;
                item["due"] = keep ? due : QString();
            }
            if (std::string(key) == "open_questions" && !raisesQuestion(textAround(all, sources, 1))) {
                if (stats)
                    stats->dropped++;
                continue;
            }
            if (std::string(key) == "dates") {
                // A date nobody said is worse than no date.
                if (!mentionedIn(item["date"].toString(), context)) {
                    if (stats)
                        stats->dropped++;
                    continue;
                }
            }
            if (item.contains("task"))
                item["task"] = text;
            else
                item["text"] = text;
            cleaned.append(item);
        }
        out[key] = cleaned;
    }
    return out;
}

QJsonObject mergeSections(const std::vector<QJsonObject> &sections)
{
    QJsonObject out;
    QJsonArray summaries;
    for (const auto &s : sections)
        if (!s["summary"].toString().isEmpty())
            summaries.append(s["summary"]);
    out["section_summaries"] = summaries;
    for (const char *key : kListKeys) {
        QJsonArray merged;
        for (const auto &s : sections) {
            for (const auto v : s[key].toArray()) {
                QJsonObject item = v.toObject();
                bool duplicate = false;
                for (int i = 0; i < merged.size(); ++i) {
                    QJsonObject m = merged[i].toObject();
                    if (overlap(itemText(m), itemText(item)) >= 0.6) {
                        QJsonArray src = m["sources"].toArray();
                        for (const auto x : item["sources"].toArray())
                            if (!src.contains(x))
                                src.append(x);
                        m["sources"] = src;
                        for (const char *f : {"owner", "due"})
                            if (m.contains(f) && m[f].toString().isEmpty())
                                m[f] = item[f];
                        merged[i] = m;
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate)
                    merged.append(item);
            }
        }
        out[key] = merged;
    }
    // A key point that only restates a decision, task or question is noise.
    QJsonArray points;
    for (const auto v : out["key_points"].toArray()) {
        const QString text = itemText(v.toObject());
        bool repeat = false;
        for (const char *key : {"decisions", "action_items", "open_questions"})
            for (const auto o : out[key].toArray())
                repeat |= overlap(text, itemText(o.toObject())) >= 0.8;
        if (!repeat)
            points.append(v);
    }
    out["key_points"] = points;
    return out;
}

void attachTimes(QJsonObject &notes, const std::vector<Line> &all)
{
    QHash<int, double> startOf;
    for (const auto &l : all)
        startOf[l.id] = l.start;
    for (const char *key : kListKeys) {
        QJsonArray arr = notes[key].toArray();
        for (int i = 0; i < arr.size(); ++i) {
            QJsonObject item = arr[i].toObject();
            double first = -1;
            for (const auto s : item["sources"].toArray()) {
                const double t = startOf.value(s.toInt(), -1);
                if (t >= 0 && (first < 0 || t < first))
                    first = t;
            }
            item["start"] = first;
            arr[i] = item;
        }
        notes[key] = arr;
    }
}

QJsonObject validateAnswer(const QJsonObject &raw, int passageCount)
{
    QJsonArray sources;
    for (const auto s : raw["sources"].toArray()) {
        const int n = s.toInt(0);
        if (n >= 1 && n <= passageCount && !sources.contains(n))
            sources.append(n);
    }
    bool found = raw["found"].toBool() && !sources.isEmpty();
    QString answer = raw["answer"].toString().trimmed();
    if (!found && raw["found"].toBool())
        answer = QStringLiteral("I could not find support for an answer in your meetings.");
    return {{"found", found}, {"answer", answer}, {"sources", sources}};
}

QByteArray closeTruncatedJson(const QByteArray &partial)
{
    // The last place where an item of a list had just been finished, and
    // what was open there.
    QByteArray open, openAtCut;
    int cut = -1;
    bool inString = false, escaped = false;
    for (int i = 0; i < partial.size(); ++i) {
        const char c = partial[i];
        if (inString) {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                inString = false;
            continue;
        }
        if (c == '"') {
            inString = true;
        } else if (c == '{' || c == '[') {
            open.append(c);
        } else if (c == '}' || c == ']') {
            if (open.isEmpty())
                return {};
            open.chop(1);
            if (!open.isEmpty() && open.back() == '[') {
                cut = i + 1;
                openAtCut = open;
            }
        }
    }
    if (cut < 0)
        return {};
    QByteArray out = partial.left(cut);
    for (int i = int(openAtCut.size()) - 1; i >= 0; --i)
        out.append(openAtCut[i] == '[' ? ']' : '}');
    return out;
}

namespace {
QString liveLines(const QJsonArray &lines)
{
    QString text;
    for (int i = 0; i < lines.size(); ++i) {
        const QJsonObject l = lines[i].toObject();
        const QString who = l["source"].toString() == "microphone" ? QStringLiteral("You") : QStringLiteral("Others");
        text += QString("[%1 %2 %3] %4\n").arg(i + 1).arg(timestamp(l["start"].toDouble()), who,
                                                         l["text"].toString().simplified());
    }
    return text;
}
}  // namespace

QString catchUpSystemPrompt()
{
    return "You help someone who is in a live meeting, stopped paying attention for a moment, and may be expected to "
           "answer right now. You get the latest lines of the live transcript, numbered: [number time speaker] text. "
           "\"You\" is the user; \"Others\" are everyone else in the call. The transcript is rough live speech "
           "recognition.\n"
           "Answer in JSON, in this order:\n"
           "- directed: the latest question or request in these lines that is still open (not answered or done "
           "yet). \"you\" only if it is clearly meant for the user: it names them, or it plainly asks the person "
           "who just spoke as \"You\", or only the user can be meant. \"someone_else\" if it is meant for someone "
           "else. \"unclear\" if you cannot tell who is meant. \"nobody\" if no question or request is open.\n"
           "- line: the number of the line with that question or request; 0 when directed is \"nobody\".\n"
           "- request: who asks whom to answer or do what, in one short sentence (\"They ask you to confirm the "
           "budget by Friday.\"). Empty when directed is \"nobody\".\n"
           "- your_move: only when directed is \"you\": what the user should do now, in a few words. Otherwise "
           "empty.\n"
           "- now: what is being talked about right now, in one short sentence.\n"
           "- points: at most 3 things in these lines worth knowing (decisions, numbers, tasks, dates; when "
           "something was corrected, only the corrected version), each one short sentence. The line numbers go in "
           "sources, never in the text.\n"
           "Use only what the transcript says. Never guess or invent a request; when in doubt, \"unclear\". Write "
           "in the language of the transcript.";
}

QString catchUpUserPrompt(const QJsonArray &lines)
{
    return "Live transcript, latest lines:\n" + liveLines(lines) + "\nCatch me up, as JSON.";
}

QString catchUpGrammar()
{
    // Short strings and at most three sources: a stuck model cannot run on
    // (it once listed line numbers until the length limit).
    return QString(R"(root ::= "{" ws "\"directed\":" ws directed "," ws "\"line\":" ws id "," ws "\"request\":" ws short "," ws "\"your_move\":" ws short "," ws "\"now\":" ws short "," ws "\"points\":" ws points ws "}"
directed ::= "\"you\"" | "\"someone_else\"" | "\"unclear\"" | "\"nobody\""
points ::= "[" ws ( point ( "," ws point ){0,2} )? ws "]"
point ::= "{" ws "\"text\":" ws short "," ws "\"sources\":" ws cids ws "}"
cids ::= "[" ws id ( "," ws id ){0,2} ws "]"
short ::= "\"" char{0,240} "\""
)") + commonRules();
}

QString liveAskSystemPrompt()
{
    return "You answer a question from someone who is in a live meeting, using only the numbered lines of the live "
           "transcript so far: [number time speaker] text. \"You\" is the user asking; \"Others\" are the other "
           "people in the call. The transcript is rough live speech recognition. If the lines do not contain the "
           "answer, set found to false and say briefly that it has not come up. Never guess. Cite the line numbers "
           "you used in sources. Answer in the language of the question, in one to three short sentences.";
}

QString liveAskUserPrompt(const QString &question, const QJsonArray &lines)
{
    return "Live transcript so far:\n" + liveLines(lines) + "\nQuestion: " + question + "\nAnswer as JSON.";
}

namespace {
// "None", "N/A" and the like mean nothing.
QString meaningful(const QString &v)
{
    const QString t = v.trimmed();
    static const QRegularExpression nothing(R"(^(none|n/?a|nothing|no(ne)?\.?|-|—)\.?$)",
                                            QRegularExpression::CaseInsensitiveOption);
    return nothing.match(t).hasMatch() ? QString() : t;
}

// The numbers in a text, written as digits ("1,200", "12th") or as English
// words ("twelve hundred", "the twelfth"), as plain digits ("1200", "12").
QSet<QString> numbersIn(const QString &text, bool claims)
{
    QSet<QString> out;
    static const QRegularExpression digits(R"(\d[\d,]*(?:\.\d+)?)");
    for (auto it = digits.globalMatch(text); it.hasNext();) {
        QString n = it.next().captured();
        n.remove(',');
        while (n.endsWith('.'))
            n.chop(1);
        out.insert(n);
    }
    static const QHash<QString, int> small = [] {
        QHash<QString, int> h;
        const char *units[] = {"zero",    "one",     "two",       "three",    "four",     "five",    "six",
                               "seven",   "eight",   "nine",      "ten",      "eleven",   "twelve",  "thirteen",
                               "fourteen", "fifteen", "sixteen",  "seventeen", "eighteen", "nineteen"};
        const char *ordinals[] = {"",          "first",      "second",      "third",      "fourth",
                                  "fifth",     "sixth",      "seventh",     "eighth",     "ninth",
                                  "tenth",     "eleventh",   "twelfth",     "thirteenth", "fourteenth",
                                  "fifteenth", "sixteenth",  "seventeenth", "eighteenth", "nineteenth"};
        for (int i = 0; i < 20; ++i) {
            h.insert(units[i], i);
            if (i)
                h.insert(ordinals[i], i);
        }
        const char *tens[] = {"twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
        const char *tenths[] = {"twentieth", "thirtieth", "fortieth", "fiftieth",
                                "sixtieth",  "seventieth", "eightieth", "ninetieth"};
        for (int i = 0; i < 8; ++i) {
            h.insert(tens[i], 20 + 10 * i);
            h.insert(tenths[i], 20 + 10 * i);
        }
        return h;
    }();
    static const QHash<QString, qint64> scales{{"hundred", 100}, {"hundredth", 100}, {"thousand", 1000},
                                               {"thousandth", 1000}, {"million", 1000000}, {"billion", 1000000000}};
    static const QRegularExpression word(R"([a-z]+)");
    qint64 total = 0, current = 0;
    bool inNumber = false;
    auto flush = [&] {
        if (inNumber)
            out.insert(QString::number(total + current));
        total = current = 0;
        inNumber = false;
    };
    for (auto it = word.globalMatch(text.toLower()); it.hasNext();) {
        const QString w = it.next().captured();
        if (small.contains(w)) {
            // "one" is as often a pronoun as a number; it is not checked as a claim.
            if (claims && w == "one" && !inNumber)
                continue;
            current += small[w];
            inNumber = true;
        } else if (scales.contains(w)) {
            const qint64 scale = scales[w];
            current = (current ? current : 1) * scale;
            if (scale >= 1000) {
                total += current;
                current = 0;
            }
            inNumber = true;
        } else if (!(w == "and" && inNumber)) {
            flush();
        }
    }
    flush();
    return out;
}
}  // namespace

QJsonObject validateCatchUpUrgent(const QJsonObject &raw, const QJsonArray &lines)
{
    QString directed = raw["directed"].toString();
    if (directed != "you" && directed != "someone_else" && directed != "unclear")
        directed = "nobody";
    const int line = raw["line"].toInt(0);
    const bool lineValid = line >= 1 && line <= int(lines.size());
    const QJsonObject said = lineValid ? lines[line - 1].toObject() : QJsonObject();
    QString request = meaningful(raw["request"].toString());
    QString move = meaningful(raw["your_move"].toString());
    // Evidence: a request is only shown with the line it was said in, and a
    // request for the user must come from someone else. Without that, it is
    // not presented as the user's task.
    if (directed != "nobody" && (!lineValid || said["source"].toString() == "microphone"))
        directed = lineValid ? "unclear" : "nobody";
    if (directed == "you" && request.isEmpty())
        directed = "unclear";
    if (directed != "you")
        move.clear();
    if (directed == "nobody")
        request.clear();
    QJsonObject out{{"directed", directed}, {"request", request}, {"your_move", move},
                    // Old readers: the user's task, only when it is theirs.
                    {"asked_you", directed == "you" ? request : QString()}};
    if (directed != "nobody") {
        out["line"] = line;
        out["quote"] = said["text"].toString().simplified();
        out["start"] = said["start"].toDouble();
    }
    return out;
}

QJsonObject catchUpUrgentSoFar(const QByteArray &partial, const QJsonArray &lines)
{
    // The urgent part comes first; once "now" begins, it is complete.
    int at = partial.indexOf("\"now\"");
    while (at > 0 && partial[at - 1] == '\\')  // inside a string, not the key
        at = partial.indexOf("\"now\"", at + 1);
    if (at < 0)
        return {};
    QByteArray head = partial.left(at).trimmed();
    if (head.endsWith(','))
        head.chop(1);
    const QJsonDocument doc = QJsonDocument::fromJson(head + "}");
    return doc.isObject() ? validateCatchUpUrgent(doc.object(), lines) : QJsonObject();
}

QJsonObject validateCatchUp(const QJsonObject &raw, const QJsonArray &lines)
{
    const int lineCount = int(lines.size());
    auto validSources = [lineCount](const QJsonArray &in) {
        QJsonArray out;
        for (const auto s : in) {
            const int n = s.toInt(0);
            if (n >= 1 && n <= lineCount && !out.contains(n))
                out.append(n);
        }
        return out;
    };
    QJsonArray points;
    for (const auto v : raw["points"].toArray()) {
        const QJsonObject p = v.toObject();
        const QString text = p["text"].toString().trimmed();
        const QJsonArray sources = validSources(p["sources"].toArray());
        if (text.isEmpty() || sources.isEmpty() || points.size() >= 3)
            continue;
        // A number the lines it cites do not say (a date worked out, a sum)
        // is not shown: the lines themselves are, word for word.
        QStringList said;
        for (const auto n : sources)
            said << lines[n.toInt() - 1].toObject()["text"].toString().simplified();
        const QSet<QString> backed = numbersIn(said.join(' '), false);
        // Nor is a point whose words the lines do not use at all.
        bool supported = !offTopic(text, said.join(' '));
        for (const QString &n : numbersIn(text, true))
            supported = supported && backed.contains(n);
        if (supported)
            points.append(QJsonObject{{"text", text}, {"sources", sources}});
        else
            points.append(QJsonObject{{"text", said.join(" … ")}, {"sources", sources}, {"quoted", true}});
    }
    QJsonObject out = validateCatchUpUrgent(raw, lines);
    // What is being talked about now must be in the lines somewhere.
    QString all;
    for (const auto l : lines)
        all += l.toObject()["text"].toString() + ' ';
    const QString now = meaningful(raw["now"].toString());
    out["now"] = offTopic(now, all) ? QString() : now;
    out["points"] = points;
    return out;
}

}  // namespace notes
