# Notes benchmark

How we check that AfterLine's notes are worth rereading, against Granola, on
the same conversations.

## The set

Each `*.transcript.json` is a meeting transcript in AfterLine's format.
Add real ones (with everyone's permission) to cover the meeting types that
matter: team meetings, 1:1s, sales and customer calls, interviews,
workshops, lectures and webinars, short and hour-long.

For a fair comparison, record the meeting with both tools at once, or play
the same recording to both.

## Producing AfterLine's notes

    afterline-summarizer --model <notes model .gguf> \
      --transcript bench/notes/<name>.transcript.json --output <name>.notes.json

Open the meeting in AfterLine (or copy the notes) to read them as people
will. Save Granola's notes for the same meeting as `<name>.granola.md`.

## Scoring (1–5 each, blind if possible: hide which tool wrote what)

| | What we ask |
|---|---|
| **30-second test** | Reading only the top (gist + essentials) for 30 s: do you know what happened and what matters? |
| **Accuracy** | Anything wrong, invented, exaggerated or attributed to the wrong person? (5 = nothing) |
| **Depth kept** | Are the numbers, names, examples, reasons and advice from the meeting there? Use the fact checklist below. |
| **Hierarchy** | Is the most important thing first? Are headings meaningful? |
| **No repetition** | Is the same point made more than once? Any empty or pointless sections? |
| **Actionability** | Are decisions, next steps (with owners and dates) and open questions clear? |
| **Traceability** | Can you jump to where a point was said? |
| **Fits the meeting** | Does the structure suit this kind of conversation? |
| **Weeks later** | Reread after 2+ weeks: still useful without the recording? |

### Fact checklist

For each transcript, list the 10–15 facts a participant would want to
remember (e.g. for the sales call: 40 dispatchers, ~3 h/week each lost,
120 h/week, Otter rejected by legal, data must stay local, jargon accuracy,
60% Linux thin clients, Marcus = security, Priya = budget, $15/user/month,
pilot before end of February, 10 night-shift dispatchers for 3 weeks,
$8,000 penalty, 4 GB machines, 20-minute training, shared notes question).
Count how many each tool's notes contain.

## What success means in use

The real measure is whether people come back to their notes. AfterLine
sends no telemetry, so this is measured with people's permission: ask
testers how often they reopened notes, shared or copied them, and which
layer they read (essentials, themes, details).
