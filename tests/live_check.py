#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Checks that a meeting's transcript is finished from the live transcript
without losing anything.

During a recording the live transcriber saves its work as it goes; after
Stop the ordinary transcription resumes from there, transcribes only what
live did not reach, and checks that every second is covered. Runs the real
transcriber with real (small) models on a test meeting: a sentence, a pause,
then the same sentence cut off halfway, as if Stop was pressed mid-sentence.

  1. The meeting ends mid-sentence: live holds the unfinished sentence back,
     and it is transcribed after Stop.
  2. The live transcriber is killed (a crash): the work it saved is kept.
  3. The live transcriber is paused (a busy computer) when Stop is pressed,
     and has to be killed: the same.
  4. Saved work that does not fit (damaged, beyond the end of the recording,
     another model): the whole recording is transcribed from the start.
  5. Saved work that stops partway: only the gap after it is transcribed.
  6. Text dropped as invented (forced with AFTERLINE_TEST_INVENT): its audio
     is transcribed again, never just skipped; a passage still unclear after
     every try is reported in the transcript, and the retries end.

    python3 tests/live_check.py --transcriber eng/stage/afterline-transcriber \\
        --model models/ggml-base-q5_1.bin --vad models/ggml-silero-v6.2.0.bin \\
        --wav jfk.wav --wav2opus ./wav2opus

Linux and macOS (it pauses the engine with SIGSTOP).
"""

import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import wave

failures = []


def check(ok, what):
    print(("ok    " if ok else "FAIL  ") + what)
    if not ok:
        failures.append(what)


def make_meeting(wav, wav2opus, folder):
    """jfk, 3 s of silence, then the first 6 s of jfk again: 21 s, ending mid-sentence."""
    with wave.open(wav) as w:
        assert w.getframerate() == 16000 and w.getnchannels() == 1 and w.getsampwidth() == 2
        frames = w.readframes(w.getnframes())
    pcm = frames + b"\0\0" * 16000 * 3 + frames[: 16000 * 2 * 6]
    path = os.path.join(folder, "meeting.wav")
    with wave.open(path, "wb") as o:
        o.setnchannels(1)
        o.setsampwidth(2)
        o.setframerate(16000)
        o.writeframes(pcm)
    opus = os.path.join(folder, "computer.opus")
    subprocess.run([wav2opus, path, opus], check=True)
    return opus, len(pcm) / 2 / 16000


def saved(output):
    try:
        with open(output + ".partial") as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def env_with(invent):
    env = dict(os.environ)
    env.pop("AFTERLINE_TEST_INVENT", None)
    if invent:
        env["AFTERLINE_TEST_INVENT"] = invent
    return env


def run_live(args, opus, output, until_stop, invent=None):
    """Live transcription of the finished file until it has saved the first
    sentence, then stopped by `until_stop(process)`. Returns its events."""
    events = tempfile.TemporaryFile(mode="w+")
    p = subprocess.Popen([args.transcriber, "--live", "--model", args.model, "--vad", args.vad, "--language", "en",
                          "--threads", "1", "--output", output, "--track", "computer=" + opus],
                         stdout=events, stderr=subprocess.DEVNULL, env=env_with(invent))
    deadline = time.time() + 180
    while time.time() < deadline:
        s = saved(output)
        if s and s.get("position", {}).get("computer", 0) > 10:
            break
        time.sleep(0.5)
    until_stop(p)
    p.wait(timeout=30)
    events.seek(0)
    out = []
    for line in events:
        try:
            out.append(json.loads(line))
        except ValueError:
            pass
    return out


def finish(args, opus, output, invent=None):
    r = subprocess.run([args.transcriber, "--model", args.model, "--vad", args.vad, "--language", "en", "--resume",
                        "--output", output, "--track", "computer=" + opus],
                       capture_output=True, text=True, timeout=600, env=env_with(invent))
    if r.returncode != 0:
        print(r.stderr)
        return None
    with open(output) as f:
        return json.load(f)


def text_of(t):
    return " ".join(s["text"] for s in t["segments"]).lower().replace(",", "")


def check_complete(name, t, seconds, live_at_least):
    check(t is not None, f"{name}: the transcript was written")
    if t is None:
        return
    cov = {c["source"]: c for c in t.get("coverage", [])}
    c = cov.get("computer", {})
    check(abs(c.get("seconds", 0) - seconds) < 0.2, f"{name}: the whole recording is accounted for ({seconds:.1f} s)")
    check(c.get("live", 0) >= live_at_least, f"{name}: the live transcript's work was reused "
                                              f"({c.get('live', 0):.1f} s)")
    text = text_of(t)
    check("what your country can do for you" in text, f"{name}: the first sentence is there")
    check(text.count("fellow americ") == 2, f"{name}: the sentence cut off at Stop is there too")
    check(any(s["start"] > 14 for s in t["segments"]), f"{name}: it is placed after the pause")
    check(not os.path.exists(OUTPUT + ".partial"), f"{name}: the saved work is cleared once complete")


def main():
    global OUTPUT
    ap = argparse.ArgumentParser()
    ap.add_argument("--transcriber", required=True)
    ap.add_argument("--model", required=True)
    ap.add_argument("--vad", required=True)
    ap.add_argument("--wav", required=True, help="16 kHz mono speech (whisper.cpp's jfk.wav)")
    ap.add_argument("--wav2opus", required=True)
    args = ap.parse_args()
    folder = tempfile.mkdtemp(prefix="afterline-live-check-")
    opus, seconds = make_meeting(args.wav, args.wav2opus, folder)
    OUTPUT = os.path.join(folder, "transcript.json")

    def fresh():
        for f in (OUTPUT, OUTPUT + ".partial"):
            if os.path.exists(f):
                os.remove(f)

    # 1. Stop pressed mid-sentence (the app asks the engine to stop).
    fresh()
    events = run_live(args, opus, OUTPUT, lambda p: p.terminate())
    behind = [e["seconds"] for e in events if e.get("type") == "behind"]
    check(bool(behind) and all(0 <= b <= seconds for b in behind),
          f"live says how far behind the recording it is ({len(behind)} reports, last {behind[-1] if behind else '-'} s)")
    s = saved(OUTPUT) or {}
    at = s.get("position", {}).get("computer", 0)
    check(s.get("live") is True and 10 < at < seconds - 3,
          f"ends mid-sentence: live saved its work and held the unfinished sentence back (up to {at:.1f} s)")
    check_complete("ends mid-sentence", finish(args, opus, OUTPUT), seconds, 10)

    # 2. The live transcriber crashes.
    fresh()
    run_live(args, opus, OUTPUT, lambda p: p.kill())
    check_complete("live engine killed", finish(args, opus, OUTPUT), seconds, 10)

    # 3. Paused (a busy computer) when Stop is pressed: it cannot answer, and
    #    is killed, as the app does after 1.5 s.
    fresh()

    def paused_then_killed(p):
        p.send_signal(signal.SIGSTOP)
        time.sleep(2)
        p.terminate()
        time.sleep(1.5)
        p.kill()

    run_live(args, opus, OUTPUT, paused_then_killed)
    check_complete("live engine paused at Stop", finish(args, opus, OUTPUT), seconds, 10)

    # 4. Saved work that does not fit: started over, nothing lost.
    model = os.path.basename(args.model)
    for name, content in [("damaged saved work", "{not json"),
                          ("saved work beyond the end", json.dumps(
                              {"model": model, "live": True, "position": {"computer": seconds + 60},
                               "segments": []})),
                          ("saved work from another model", json.dumps(
                              {"model": "other.bin", "live": True, "position": {"computer": 12},
                               "segments": []}))]:
        fresh()
        with open(OUTPUT + ".partial", "w") as f:
            f.write(content)
        t = finish(args, opus, OUTPUT)
        check(t is not None and {c["source"]: c for c in t["coverage"]}["computer"].get("resumed") == 0,
              f"{name}: transcribed from the start")
        if t:
            text = text_of(t)
            check("what your country can do for you" in text and text.count("fellow americ") == 2,
                  f"{name}: nothing is missing ({text})")

    # 5. Saved work up to 12 s (a marker sentence stands for it): only the
    #    rest is transcribed, and the marker is kept as it was.
    fresh()
    with open(OUTPUT + ".partial", "w") as f:
        json.dump({"model": model, "live": True, "position": {"computer": 12.0},
                   "segments": [{"id": 0, "start": 1.0, "end": 11.0, "source": "computer",
                                 "text": "Marker sentence from the live transcript.", "language": "en",
                                 "confidence": 0.9}]}, f)
    t = finish(args, opus, OUTPUT)
    check(t is not None, "a gap after the saved work: the transcript was written")
    if t:
        text = text_of(t)
        check("marker sentence from the live transcript" in text, "a gap: the saved sentences are kept")
        check(text.count("fellow americ") == 1 and all(s["start"] > 11 for s in t["segments"][1:]),
              "a gap: only the audio after the saved work was transcribed")

    # 6a. Live drops its first sentence as invented: it recognises that
    #     passage again, in two parts, and nothing is missing.
    fresh()
    run_live(args, opus, OUTPUT, lambda p: p.terminate(), invent="once")
    s = saved(OUTPUT) or {}
    check(not s.get("redo"), "invented once: live's second try recovered it (nothing left to redo)")
    check_complete("invented once", finish(args, opus, OUTPUT), seconds, 10)

    # 6b. Live drops everything: the passage is flagged, not counted as done,
    #     and transcribed again after Stop.
    fresh()
    run_live(args, opus, OUTPUT, lambda p: p.terminate(), invent="always")
    s = saved(OUTPUT) or {}
    redo = s.get("redo", [])
    check(len(redo) == 1 and redo[0]["start"] < 2 and redo[0]["end"] > 10 and not s.get("segments"),
          f"invented every time live: the passage is flagged for redoing ({redo})")
    flagged = open(OUTPUT + ".partial").read()
    t = finish(args, opus, OUTPUT)
    check_complete("invented every time live", t, seconds, 10)
    check(t is not None and not t.get("uncertain"), "invented every time live: redone after Stop, nothing unclear")

    # 6c. Invented on every try, after Stop too: the retries end, the
    #     transcript is written with every second accounted for, and the
    #     passages are reported, not hidden.
    fresh()
    with open(OUTPUT + ".partial", "w") as f:
        f.write(flagged)
    t = finish(args, opus, OUTPUT, invent="always")
    check(t is not None, "invented on every try: the retries end and the transcript is written")
    if t:
        u = t.get("uncertain", [])
        check(any(x["start"] < 2 and x["end"] > 10 for x in u), f"invented on every try: the passage is reported ({u})")
        check(any("could not be transcribed reliably" in w for w in t.get("warnings", [])),
              "invented on every try: with a warning in plain words")
        cov = {c["source"]: c for c in t["coverage"]}["computer"]
        check(abs(cov["seconds"] - seconds) < 0.2, "invented on every try: still every second accounted for")

    shutil.rmtree(folder, ignore_errors=True)
    print(f"\n{len(failures)} failed" if failures else "\nall passed")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
