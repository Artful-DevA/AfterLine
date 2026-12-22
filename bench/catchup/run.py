#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Catch me up accuracy and speed, on the cases in cases.json.

For each case and each window (how many seconds of the latest transcript the
model reads), runs the notes engine as AfterLine does and checks:
  - who the latest open request is for (you / someone else / unclear / nobody);
  - invented personal tasks: "you" where the case does not allow it. Must be 0.
  - words the request or points must (not) contain;
  - points shown as the transcript's own words, and answers without "now";
  - seconds until the urgent part arrived, and until the whole answer.

    python3 bench/catchup/run.py --summarizer <afterline-summarizer> --model <Qwen3-4B .gguf> \\
        [--windows 30,60,120] [--only NAME]

Needs the real notes model, so it is run by hand, not in CI.
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
import time


def run(args, lines):
    folder = tempfile.mkdtemp(prefix="afterline-catchup-")
    path = os.path.join(folder, "lines.json")
    out = os.path.join(folder, "catchup.json")
    with open(path, "w") as f:
        json.dump(lines, f)
    t0 = time.time()
    urgent_at = None
    p = subprocess.Popen([args.summarizer, "--model", args.model, "--catchup", path, "--output", out,
                          "--ctx", "6144"], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    for line in p.stdout:
        try:
            e = json.loads(line)
        except ValueError:
            continue
        if e.get("type") == "urgent" and urgent_at is None:
            urgent_at = time.time() - t0
    p.wait()
    total = time.time() - t0
    with open(out) as f:
        return json.load(f), urgent_at, total


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--summarizer", required=True)
    ap.add_argument("--model", required=True)
    ap.add_argument("--windows", default="30,60,120")
    ap.add_argument("--only")
    args = ap.parse_args()
    here = os.path.dirname(os.path.abspath(__file__))
    cases = json.load(open(os.path.join(here, "cases.json")))["cases"]
    windows = [int(w) for w in args.windows.split(",")]
    # Load the model once so the first timing is not a cold start.
    run(args, [{"start": 0, "source": "computer", "text": "Hello everyone."}])
    summary = {w: {"right": 0, "invented": 0, "words": 0, "cases": 0, "urgent": [], "total": [],
                   "points": 0, "quoted": 0, "no_now": 0} for w in windows}
    for w in windows:
        for c in cases:
            if args.only and c["name"] != args.only:
                continue
            last = max(l[0] for l in c["lines"])
            lines = [{"start": float(t), "source": "microphone" if who == "you" else "computer", "text": text}
                     for t, who, text in c["lines"] if t >= last - w]
            answer, urgent_at, total = run(args, lines)
            directed = answer.get("directed")
            text = " ".join([answer.get("request", ""), answer.get("now", "")] +
                            [p["text"] for p in answer.get("points", [])]).lower()
            ok = directed in c["expect"]
            invented = directed == "you" and "you" not in c["expect"]
            words_ok = all(m.lower() in text for m in c.get("must", [])) and \
                not any(m.lower() in f" {text} " for m in c.get("mustNot", []))
            s = summary[w]
            s["cases"] += 1
            s["right"] += ok
            s["invented"] += invented
            s["words"] += words_ok
            s["urgent"].append(urgent_at or total)
            s["total"].append(total)
            quoted = [p["text"] for p in answer.get("points", []) if p.get("quoted")]
            s["points"] += len(answer.get("points", []))
            s["quoted"] += len(quoted)
            s["no_now"] += not answer.get("now")
            print(f"{w:4d}s  {c['name']:38s} {'ok ' if ok else 'NO '} {directed:13s}"
                  f"{'' if words_ok else ' (words)'}{' INVENTED' if invented else ''}"
                  f"  urgent {urgent_at or total:5.1f}s  all {total:5.1f}s  | {answer.get('request', '')}",
                  flush=True)
            if not words_ok:
                print(f"        words checked: {text}", flush=True)
            for q in quoted:
                print(f"        quoted: {q}", flush=True)
            if not answer.get("now"):
                print("        no \"now\"", flush=True)
    print()
    for w, s in summary.items():
        if not s["cases"]:
            continue
        u = sorted(s["urgent"])
        print(f"window {w:3d}s: right {s['right']}/{s['cases']}, invented personal tasks {s['invented']}, "
              f"words {s['words']}/{s['cases']}, urgent part median {u[len(u) // 2]:.0f}s (max {u[-1]:.0f}s), "
              f"whole answer median {sorted(s['total'])[len(u) // 2]:.0f}s, "
              f"points quoted {s['quoted']}/{s['points']}, without \"now\" {s['no_now']}")
    sys.exit(1 if any(s["invented"] for s in summary.values()) else 0)


if __name__ == "__main__":
    main()
