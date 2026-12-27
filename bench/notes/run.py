#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""What writing the notes costs, and what the notes keep.

Runs the notes engine on each meeting of this folder (and any other
transcripts given), as AfterLine does, and reports:
  - each step: tokens read, tokens written, seconds;
  - what the written tokens were: JSON structure, field names, and the text
    of each field (summary, text, task, refs, ...);
  - the whole meeting's processing time;
  - the facts of facts.json the notes kept, among what the notes show
    (gist, essentials, themes, decisions, tasks, open questions) and
    anywhere in them (with the detailed points), and any action item that
    is not one.

    python3 bench/notes/run.py --summarizer <afterline-summarizer> --model <Qwen3-4B .gguf> \\
        [--out DIR] [--only NAME] [extra.transcript.json ...]

Needs the real notes model, so it is run by hand, not in CI.
"""

import argparse
import collections
import json
import os
import re
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))


def categorise(pieces):
    """Counts the tokens of one answer by what they are: the category of the
    first character of each token that is not white space."""
    counts = collections.Counter()
    stack = []  # "{" or "[" with the key that holds it
    key, in_string, is_key, escaped = None, False, False, False
    expect_key = False
    for piece in pieces:
        forced = isinstance(piece, dict)  # written by the program, not the model
        if forced:
            piece = piece["forced"]
        category = None
        for ch in piece:
            if in_string:
                here = "keys" if is_key else "text:" + (key or "?")
                if escaped:
                    escaped = False
                elif ch == "\\":
                    escaped = True
                elif ch == '"':
                    in_string = False
                    if is_key:
                        key = current
                    current = None
                else:
                    current = (current or "") + ch
            else:
                if ch == '"':
                    in_string, current = True, ""
                    is_key = bool(stack) and stack[-1][0] == "{" and expect_key
                    here = "keys" if is_key else "text:" + (key or "?")
                elif ch == "{":
                    stack.append(("{", key))
                    expect_key = True
                    here = "structure"
                elif ch == "[":
                    stack.append(("[", key))
                    here = "structure"
                elif ch in "}]":
                    if stack:
                        key = stack.pop()[1]
                    here = "structure"
                elif ch == ",":
                    expect_key = bool(stack) and stack[-1][0] == "{"
                    here = "structure"
                elif ch == ":":
                    expect_key = False
                    here = "structure"
                elif ch.isdigit():
                    here = "ids" if key in ("sources", "refs") else "numbers"
                elif ch.isspace():
                    continue
                else:
                    here = "structure"  # true, false, null
            if category is None:
                category = here
        if not forced:
            counts[category or "structure"] += 1
    # Names of the fields inside a list of objects were counted as keys of
    # the list; that is what we want ("text" of a point is text:text).
    return counts


def shown_items(notes):
    """What the full notes show, item by item."""
    items = []
    for k in ("gist", "who", "title", "summary"):
        if notes.get(k):
            items.append(notes[k])
    for k in ("essentials", "decisions", "open_questions"):
        items += [p.get("text", "") for p in notes.get(k, [])]
    for th in notes.get("themes", []):
        items += [p.get("text", "") for p in th.get("points", [])]
    for a in notes.get("action_items", []):
        items.append(" ".join(x for x in (a.get("task", ""), a.get("owner", ""), a.get("due", "")) if x))
    return items


def all_items(notes):
    items = shown_items(notes)
    for k in ("key_points", "dates"):
        items += [(p.get("date", "") + " " + p.get("text", "")).strip() for p in notes.get(k, [])]
    items += [p.get("summary", "") for p in notes.get("parts", [])]
    return items


def kept(fact, items):
    return any(all(re.search(p, item, re.I) for p in alt) for alt in fact["any"] for item in items)


def run(args, transcript, out_dir):
    name = os.path.basename(transcript).replace(".transcript.json", "").replace(".json", "")
    trace = os.path.join(out_dir, name + ".trace.jsonl")
    notes_path = os.path.join(out_dir, name + ".notes.json")
    if os.path.exists(trace):
        os.remove(trace)
    env = dict(os.environ, AFTERLINE_NOTES_TRACE=trace)
    t0 = time.time()
    p = subprocess.run([args.summarizer, "--model", args.model, "--transcript", transcript, "--output", notes_path],
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True, env=env)
    seconds = time.time() - t0
    if p.returncode != 0:
        print(f"{name}: the notes engine failed:\n{p.stderr[-2000:]}")
        return None
    steps = [json.loads(l) for l in open(trace)]
    notes = json.load(open(notes_path))
    return name, seconds, steps, notes


def step_name(step):
    text = "".join(p if isinstance(p, str) else p["forced"] for p in step["pieces"])
    if '"themes"' in text or '"essentials"' in text:
        return "organise"
    if '"key_points"' in text:
        return "extract"
    return "overview"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--summarizer", required=True)
    ap.add_argument("--model", required=True)
    ap.add_argument("--out")
    ap.add_argument("--only")
    ap.add_argument("--facts", action="append", default=[],
                    help="more checklists, for transcripts kept outside the repository")
    ap.add_argument("extra", nargs="*")
    args = ap.parse_args()
    out_dir = args.out or tempfile.mkdtemp(prefix="afterline-notes-bench-")
    os.makedirs(out_dir, exist_ok=True)
    facts = json.load(open(os.path.join(HERE, "facts.json")))["meetings"]
    for path in args.facts:
        facts.update(json.load(open(path))["meetings"])
    transcripts = sorted(os.path.join(HERE, f) for f in os.listdir(HERE) if f.endswith(".transcript.json"))
    transcripts += args.extra
    if args.only:
        transcripts = [t for t in transcripts if args.only in os.path.basename(t)]

    totals = collections.Counter()
    summary = []
    for transcript in transcripts:
        r = run(args, transcript, out_dir)
        if not r:
            summary.append(None)
            continue
        name, seconds, steps, notes = r
        print(f"== {name}: {seconds:.0f} s in all")
        by_step = collections.Counter()
        categories = collections.Counter()
        for s in steps:
            kind = step_name(s)
            forced = f" (+{s['forced']} forced)" if s.get("forced") else ""
            print(f"   {kind:9s} read {s['read']:5d} (+{s['remembered']} remembered) in {s['readSeconds']:5.1f} s,"
                  f" wrote {s['written']:5d}{forced} in {s['writeSeconds']:5.1f} s")
            by_step[kind] += s["written"]
            c = categorise(s["pieces"])
            for k, v in c.items():
                categories[(kind, k)] += v
        written = sum(s["written"] for s in steps)
        print(f"   written in all: {written} tokens; reading {sum(s['readSeconds'] for s in steps):.0f} s,"
              f" writing {sum(s['writeSeconds'] for s in steps):.0f} s")
        for kind in ("extract", "organise", "overview"):
            row = {k: v for (s, k), v in categories.items() if s == kind}
            if not row:
                continue
            total = sum(row.values())
            parts = ", ".join(f"{k} {v} ({100 * v / total:.0f}%)" for k, v in sorted(row.items(), key=lambda x: -x[1]))
            print(f"   {kind}: {parts}")
        line = {"name": name, "seconds": seconds, "written": written}
        f = facts.get(name)
        if f:
            shown, everywhere = shown_items(notes), all_items(notes)
            k_shown = [x["fact"] for x in f["facts"] if kept(x, shown)]
            k_all = [x["fact"] for x in f["facts"] if kept(x, everywhere)]
            tasks = [a.get("task", "") for a in notes.get("action_items", [])]
            wrong = [t for t in tasks for p in f["notTasks"] if re.search(p, t, re.I)]
            stale = [i for i in shown for x in f.get("stale", [])
                     if re.search(x["match"], i, re.I) and not re.search(x["unless"], i, re.I)]
            invented = [i for i in shown for p in f.get("invented", []) if re.search(p, i, re.I)]
            print(f"   facts shown {len(k_shown)}/{len(f['facts'])}, anywhere {len(k_all)}/{len(f['facts'])};"
                  f" not-tasks listed as tasks: {len(wrong)}; no longer true: {len(stale)}; wrong or invented: {len(invented)}")
            missing = [x["fact"] for x in f["facts"] if x["fact"] not in k_shown]
            if missing:
                print("   not shown: " + "; ".join(missing))
            for t in wrong:
                print(f"   NOT A TASK: {t}")
            for i in stale:
                print(f"   NO LONGER TRUE: {i}")
            for i in invented:
                print(f"   WRONG OR INVENTED: {i}")
            line.update(shown=len(k_shown), anywhere=len(k_all), facts=len(f["facts"]),
                        wrong=len(wrong) + len(stale) + len(invented))
        summary.append(line)
        for (kind, k), v in categories.items():
            totals[k] += v
    print()
    good = [s for s in summary if s]
    print(f"all meetings: {sum(s['written'] for s in good)} tokens written, {sum(s['seconds'] for s in good):.0f} s; "
          f"facts shown {sum(s.get('shown', 0) for s in good)}/{sum(s.get('facts', 0) for s in good)}, "
          f"anywhere {sum(s.get('anywhere', 0) for s in good)}/{sum(s.get('facts', 0) for s in good)}, "
          f"wrong items (not tasks, or no longer true) {sum(s.get('wrong', 0) for s in good)}")
    total = sum(totals.values())
    print("written, by kind: " + ", ".join(f"{k} {v} ({100 * v / total:.0f}%)"
                                         for k, v in sorted(totals.items(), key=lambda x: -x[1])))
    print(f"notes and traces: {out_dir}")
    sys.exit(0 if all(summary) else 1)


if __name__ == "__main__":
    main()
