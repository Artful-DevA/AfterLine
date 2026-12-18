#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Checks AfterLine's graphics card support on this computer.

Runs the real engines with real models and checks that:
  1. the graphics card is found and used (Vulkan on Linux and Windows, Metal on a Mac);
  2. a transcript made on the card says the same as one made on the processor;
  3. the notes model goes on the card fully, partly, or not at all, depending on
     how much of the card's memory is free, and works in every case;
  4. when the card fails (while loading, or partway), the processor takes over
     and the result is still there.
With --meeting it also times a whole real meeting on the card (and with
--compare-cpu on the processor too).

CI runs it on every push with small models and a software or virtual card.
To try it on your own computer with AfterLine installed:

    python3 gpu_check.py                 # Linux, Mac
    py gpu_check.py                      # Windows

It finds the installed engines and your downloaded models by itself
(--engines, --whisper, --llm to point elsewhere), prints a report and saves
it as gpu-report.txt. Nothing leaves your computer except, once, the 11-second
test clip downloaded from AfterLine's GitHub page if it is not next to this file.
"""

import argparse
import difflib
import glob
import json
import os
import platform
import subprocess
import sys
import tempfile
import time
import urllib.request

CLIP_URL = "https://raw.githubusercontent.com/Artful-DevA/AfterLine/main/tests/data/jfk.opus"
EXE = ".exe" if os.name == "nt" else ""
IS_MAC = sys.platform == "darwin"

results = []  # (name, ok, detail)
report = []


def say(line=""):
    print(line, flush=True)
    report.append(line)


def check(name, ok, detail=""):
    results.append((name, ok, detail))
    say(f"  [{'PASS' if ok else 'FAIL'}] {name}" + (f": {detail}" if detail else ""))
    return ok


# ---------------------------------------------------------------- finding things

def data_dir():
    if os.environ.get("AFTERLINE_DATA_DIR"):
        return os.environ["AFTERLINE_DATA_DIR"]
    if IS_MAC:
        return os.path.expanduser("~/Library/Application Support/AfterLine")
    base = os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share")
    return os.path.join(base, "AfterLine")


def find_engines(given):
    candidates = [given] if given else []
    if IS_MAC:
        candidates += ["/Applications/AfterLine.app/Contents/MacOS/engines",
                       os.path.expanduser("~/Applications/AfterLine.app/Contents/MacOS/engines")]
    elif os.name == "nt":
        for base in (os.environ.get("LOCALAPPDATA", "") + r"\Programs\AfterLine",
                     os.environ.get("ProgramFiles", r"C:\Program Files") + r"\AfterLine"):
            candidates.append(os.path.join(base, "lib", "afterline"))
    else:
        candidates += glob.glob("/usr/lib*/afterline") + glob.glob("/usr/lib/*/afterline") + \
            glob.glob("/usr/libexec/afterline") + glob.glob("/app/lib/afterline")
    for c in candidates:
        if c and os.path.isfile(os.path.join(c, "transcriber", "afterline-transcriber" + EXE)):
            return c
    return None


def find_models(args):
    models = os.path.join(data_dir(), "models")
    whisper = args.whisper
    llm = args.llm
    if not whisper:
        # The biggest installed speech model is most likely the one in use.
        found = [f for f in glob.glob(os.path.join(models, "**", "ggml-*.bin"), recursive=True)
                 if "silero" not in os.path.basename(f)]
        whisper = max(found, key=os.path.getsize) if found else None
    if not llm:
        found = glob.glob(os.path.join(models, "**", "*.gguf"), recursive=True)
        llm = max(found, key=os.path.getsize) if found else None
    vad = args.vad
    if not vad:
        found = glob.glob(os.path.join(models, "**", "ggml-silero*.bin"), recursive=True)
        vad = found[0] if found else None
    return whisper, llm, vad


def find_clip(given):
    if given:
        return given
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data", "jfk.opus")
    if os.path.isfile(here):
        return here
    path = os.path.join(tempfile.gettempdir(), "afterline-jfk.opus")
    if not os.path.isfile(path):
        say(f"Downloading the 11-second test clip from {CLIP_URL}")
        urllib.request.urlretrieve(CLIP_URL, path)
    return path


def newest_meeting():
    found = glob.glob(os.path.join(data_dir(), "meetings", "*", "computer.opus"))
    return max(found, key=os.path.getmtime) if found else None


# ---------------------------------------------------------------- running engines

class Run:
    def __init__(self, code, seconds, devices, stderr, output):
        self.code, self.seconds, self.devices, self.stderr, self.output = code, seconds, devices, stderr, output

    @property
    def device(self):
        """What the work finished on: the card's name, or '' for the processor."""
        return self.devices[-1] if self.devices else ""

    def tail(self):
        return "\n".join(self.stderr.strip().splitlines()[-15:])


def run(exe, args, env_extra=None, output=None, timeout=None):
    env = dict(os.environ)
    env.update(env_extra or {})
    start = time.monotonic()
    p = subprocess.run([exe] + args, capture_output=True, text=True, env=env, timeout=timeout,
                       encoding="utf-8", errors="replace")
    seconds = time.monotonic() - start
    devices = []
    for line in p.stdout.splitlines():
        try:
            ev = json.loads(line)
        except ValueError:
            continue
        if ev.get("type") == "device":
            devices.append(ev.get("name", ""))
    data = None
    if output and p.returncode == 0 and os.path.isfile(output):
        with open(output, encoding="utf-8") as f:
            data = json.load(f)
    return Run(p.returncode, seconds, devices, p.stderr, data)


def transcribe(eng, models, audio, out, mode, env=None, timeout=None):
    whisper, _, vad = models
    args = ["--model", whisper, "--track", "computer=" + audio, "--output", out, "--language", "en"]
    if vad:
        args += ["--vad", vad]
    args.append("--cpu" if mode == "cpu" else "--gpu")
    return run(os.path.join(eng, "transcriber", "afterline-transcriber" + EXE), args, env, out, timeout)


def summarize(eng, models, args, out, mode, env=None, timeout=None):
    _, llm, _ = models
    full = ["--model", llm, "--output", out] + args + ["--cpu" if mode == "cpu" else "--gpu"]
    return run(os.path.join(eng, "summarizer", "afterline-summarizer" + EXE), full, env, out, timeout)


def words(transcript):
    text = " ".join(s["text"] for s in (transcript or {}).get("segments", []))
    return "".join(c.lower() if c.isalnum() else " " for c in text).split()


def similar(a, b):
    return difflib.SequenceMatcher(None, a, b).ratio()


def layers_line(r):
    for line in r.stderr.splitlines():
        if line.startswith("summarizer: using") or "not enough free memory" in line or "no graphics card" in line:
            return line.replace("summarizer: ", "")
    return ""


# ---------------------------------------------------------------- the checks

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--engines", help="folder with transcriber/ and summarizer/ (found automatically)")
    ap.add_argument("--whisper", help="speech model (default: the biggest one AfterLine downloaded)")
    ap.add_argument("--llm", help="notes model .gguf (default: the one AfterLine downloaded)")
    ap.add_argument("--vad", help="voice activity model (optional)")
    ap.add_argument("--clip", help="short Ogg Opus clip for the comparisons (default: tests/data/jfk.opus)")
    ap.add_argument("--meeting", nargs="?", const="newest",
                    help="also time a whole meeting on the card: a computer.opus, or your newest recording")
    ap.add_argument("--compare-cpu", action="store_true", help="with --meeting, time it on the processor too (slow)")
    ap.add_argument("--expect-cpu", action="store_true", help="this computer has no usable graphics card")
    ap.add_argument("--transcripts-only", action="store_true",
                    help="skip the notes model checks (for a card known to break them)")
    ap.add_argument("--report", default="gpu-report.txt")
    args = ap.parse_args()

    eng = find_engines(args.engines)
    models = find_models(args)
    say("AfterLine graphics card check")
    say(f"  System:   {platform.system()} {platform.release()} ({platform.machine()})")
    say(f"  Engines:  {eng or 'not found (use --engines)'}")
    say(f"  Speech:   {models[0] or 'not found (download it in AfterLine, or use --whisper)'}")
    say(f"  Notes:    {models[1] or 'not found (download it in AfterLine, or use --llm)'}")
    if not eng or not models[0] or not models[1]:
        return finish(args, missing=True)
    clip = find_clip(args.clip)
    tmp = tempfile.mkdtemp(prefix="afterline-gpu-")
    say()

    # 1-2. Transcripts.
    say("Transcript of the test clip")
    cpu = transcribe(eng, models, clip, os.path.join(tmp, "t-cpu.json"), "cpu")
    check("on the processor", cpu.code == 0 and cpu.device == "", f"{cpu.seconds:.1f} s" if cpu.code == 0 else cpu.tail())
    gpu = transcribe(eng, models, clip, os.path.join(tmp, "t-gpu.json"), "gpu")
    if args.expect_cpu:
        check("no card: falls back to the processor", gpu.code == 0 and gpu.device == "", gpu.tail() if gpu.code else "")
    else:
        check("on the graphics card", gpu.code == 0 and gpu.device != "",
              f"{gpu.device}, {gpu.seconds:.1f} s" if gpu.code == 0 and gpu.device else gpu.tail())
    base = words(cpu.output)
    if base:
        r = similar(base, words(gpu.output))
        if not check("card and processor agree", r >= 0.9, f"{r:.0%} of words the same"):
            say("    processor: " + " ".join(base)[:300])
            say("    card:      " + (" ".join(words(gpu.output))[:300] or "(nothing)"))
            say("    " + gpu.tail().replace("\n", "\n    "))
    # Only meaningful when the card was really used.
    for stage in ("load", "run") if gpu.device and not args.expect_cpu else ():
        f = transcribe(eng, models, clip, os.path.join(tmp, f"t-fail-{stage}.json"), "gpu", {"AFTERLINE_GPU_FAIL": stage})
        r = similar(base, words(f.output)) if f.output else 0
        what = "loading" if stage == "load" else "working"
        check(f"card fails while {what}: processor takes over", f.code == 0 and f.device == "" and r >= 0.9,
              f"{r:.0%} of words the same" if f.code == 0 else f.tail())
    say()

    if args.transcripts_only:
        return finish(args)
    # 3-4. Notes model: catch-up on lines from the transcript, for speed.
    say("Notes model")
    segs = (gpu.output or cpu.output or {}).get("segments", [])
    lines = [{"start": s["start"] + 12 * i, "source": "computer" if i % 2 else "microphone", "text": s["text"]}
             for i in range(8) for s in segs[:1]]
    lines_path = os.path.join(tmp, "lines.json")
    with open(lines_path, "w", encoding="utf-8") as fh:
        json.dump(lines, fh)
    cu = ["--catchup", lines_path, "--ctx", "4096"]

    def valid(r):
        return r.code == 0 and r.output is not None and "now" in r.output and "points" in r.output

    def on_topic(r):
        # Every line is the "ask not what your country can do for you" quote:
        # notes that never mention it are garbage, however well formed.
        text = json.dumps(r.output or {}).lower()
        return "countr" in text or "american" in text

    s_cpu = summarize(eng, models, cu, os.path.join(tmp, "s-cpu.json"), "cpu")
    check("on the processor", valid(s_cpu), f"{s_cpu.seconds:.1f} s" if valid(s_cpu) else s_cpu.tail())
    s_gpu = summarize(eng, models, cu, os.path.join(tmp, "s-gpu.json"), "gpu")
    if args.expect_cpu:
        check("no card: falls back to the processor", valid(s_gpu) and s_gpu.device == "", layers_line(s_gpu))
    else:
        check("on the graphics card", valid(s_gpu) and s_gpu.device != "",
              f"{layers_line(s_gpu)}, {s_gpu.seconds:.1f} s" if valid(s_gpu) else s_gpu.tail())
    if valid(s_gpu) and s_gpu.device:
        if not check("notes from the card are about what was said", on_topic(s_gpu)):
            say("    " + json.dumps(s_gpu.output)[:300])
    if IS_MAC and s_gpu.device:
        say("  (Macs share memory with the graphics: the whole model always goes there, so the small-card")
        say("  checks don't apply.)")
    if not args.expect_cpu and s_gpu.device and not IS_MAC:
        # Pretend the card has less free memory: partly on the card, then not at all.
        model_mb = os.path.getsize(models[1]) // (1024 * 1024)
        part = summarize(eng, models, cu, os.path.join(tmp, "s-part.json"), "gpu",
                         {"AFTERLINE_GPU_FREE_MB": str(600 + model_mb * 6 // 10)})
        if not check("small card: part of the model on the card", valid(part) and on_topic(part) and " of " in layers_line(part),
                     layers_line(part)):
            say(f"    exit code {part.code}, output: {json.dumps(part.output)[:300]}")
            say("    " + part.tail().replace("\n", "\n    "))
        tiny = summarize(eng, models, cu, os.path.join(tmp, "s-tiny.json"), "gpu", {"AFTERLINE_GPU_FREE_MB": "700"})
        check("card almost full: the processor does it", valid(tiny) and tiny.device == "",
              layers_line(tiny) or tiny.tail())
    if not args.expect_cpu and s_gpu.device:
        for stage in ("load", "run"):
            f = summarize(eng, models, cu, os.path.join(tmp, f"s-fail-{stage}.json"), "gpu",
                          {"AFTERLINE_GPU_FAIL": stage})
            what = "loading" if stage == "load" else "working"
            check(f"card fails while {what}: processor takes over", valid(f) and f.device == "",
                  "" if valid(f) else f.tail())
    say()

    # A whole meeting, for real timings.
    if args.meeting:
        audio = newest_meeting() if args.meeting == "newest" else args.meeting
        if not audio or not os.path.isfile(audio):
            say("No meeting found for --meeting.")
        else:
            say(f"A whole meeting: {audio}")
            modes = ["gpu"] + (["cpu"] if args.compare_cpu else [])
            for mode in modes:
                where = "graphics card" if mode == "gpu" else "processor"
                t = transcribe(eng, models, audio, os.path.join(tmp, f"m-{mode}.json"), mode)
                length = max((s["end"] for s in (t.output or {}).get("segments", [])), default=0)
                check(f"transcript on the {where}", t.code == 0,
                      f"{t.seconds / 60:.1f} min for {length / 60:.0f} min of audio ({t.device or 'processor'})"
                      if t.code == 0 else t.tail())
                if t.code != 0:
                    continue
                n = summarize(eng, models, ["--transcript", os.path.join(tmp, f"m-{mode}.json")],
                              os.path.join(tmp, f"n-{mode}.json"), mode)
                check(f"notes on the {where}", n.code == 0,
                      f"{n.seconds / 60:.1f} min ({layers_line(n) or 'processor'})" if n.code == 0 else n.tail())
            say()
    return finish(args)


def finish(args, missing=False):
    failed = [r for r in results if not r[1]]
    if missing:
        say("Could not run: something is missing (see above).")
    elif failed:
        say(f"{len(failed)} of {len(results)} checks FAILED.")
    else:
        say(f"All {len(results)} checks passed.")
    with open(args.report, "w", encoding="utf-8") as f:
        f.write("\n".join(report) + "\n")
    print(f"Report saved to {os.path.abspath(args.report)}")
    return 1 if missing or failed else 0


if __name__ == "__main__":
    sys.exit(main())
