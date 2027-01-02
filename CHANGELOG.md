# Changelog

All notable changes to AfterLine are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[semantic versioning](https://semver.org/).

## [Unreleased]

### Added
- Your computer no longer goes to sleep on its own while AfterLine records or works on a meeting, the way a video player keeps it awake. The screen can still turn off and lock. Closing the lid or choosing Sleep still sleeps, and the work carries on after waking.
- Notes are saved part by part. If they are interrupted (the app closed, the computer shut down or the battery ran out), they carry on from the last finished part instead of starting over.
- Groundwork for transcripts and notes on the graphics card (Linux and Windows). It is built in and tested automatically, but switched off for now: it comes back once it has been measured on real computers. Macs keep using their graphics as before, and if the graphics fail partway, the processor now takes over there.
- Catch me up while recording: zoned out for a minute? Press "Catch me up" above the live transcript (or Ctrl+K). The last few lines of the transcript show at once, with how far the transcript is behind the conversation. Then, first, whether someone asked you something: "What you were asked", with the exact words and the time they were said, or a request to someone else, or one where it isn't clear who it is for. It never says flatly that nobody asked: the model can miss a request. Then what is being talked about now and up to three things worth knowing, each with its time; when one of them has a number or date the transcript lines it comes from don't say, those lines are shown word for word instead. Catch me up reads the last minute of the transcript. On our test set (12 short conversations, a 4-core processor without a graphics card, the model already in memory) it found who was asked in 11 of 12, never gave you a task that wasn't yours, answered the first part in about 20 seconds and the whole in about 40. Type a question underneath ("what did they say about the budget?") to ask about the meeting so far. It runs on your computer like everything else, uses the notes model and needs the live transcript on.
- Click a line of the transcript to go to that moment in the audio (the player follows; it keeps playing if it was). Clicking the time plays from there, and a double click still corrects the line.
- Mark this moment while recording: the Mark button next to Pause, Ctrl+M, or "Mark this moment" in the tray menu. A short note box appears for a few seconds (optional; type a word or two and press Enter, or ignore it). The notes start with "You marked": each moment with your note and what was said just before you pressed, linked to that time. Marks are saved at once, move with Trim and Split, and show in the meeting's history.

### Changed
- The transcript is ready seconds after you press Stop, instead of minutes. The live transcript is no longer thrown away and made again: it is saved as the meeting goes, and after Stop AfterLine only transcribes what it had not reached yet (such as the sentence being spoken when you pressed Stop), then checks that every second of the recording is covered before the transcript counts as complete. On a 30-minute meeting the wait after Stop went from 11½ minutes to 10 seconds, and on 33 minutes of continuous speech from 10½ minutes to 15 seconds, with the same accuracy on the meeting (and 0.5% fewer words kept on the continuous speech; every number kept). If anything about the saved work doesn't fit, or finishing from it fails, the whole recording is transcribed again as before, and "Transcribe again" still starts from scratch. Before, a meeting that ended while someone was still talking could lose its last sentence in the live transcript; that sentence is now always transcribed.
- A quieter live transcript: it uses one processor thread instead of two (12–14% less processing on our test recordings, just as accurate) at the lowest priority, so anything else you run comes first. When the computer is busy it falls behind and catches up later or at Stop; the recording is never affected.
- No more invented passages in transcripts. The speech recogniser could occasionally write a paragraph nobody said at the end of a long stretch of speech. Such text is now dropped and that audio transcribed again in two shorter parts; a passage that still isn't clear after every try is recorded as unclear with the transcript (and in the log) instead of being left out silently.
- Tasks you finish during the meeting tick themselves off. When the transcript shows a task was done before the call ended ("I'll send you the link" … "Okay, I've sent it, it's in the chat"; "I'll book the room" … "Booked it, all done"), it is ticked in the notes and moves to Done in My tasks, marked "done during the meeting". Only the owner's side of the call counts, within 15 minutes of the promise; "I haven't sent it yet", questions and things done before the meeting don't. Untick one and it stays open. Meetings you already have are checked too.
- Long meetings keep all their notes. A busy stretch of a meeting could run over the notes model's length limit, and the notes for that whole stretch (about 15 minutes) were thrown away; when organising the notes took longer than five minutes, the essentials and themes were dropped. Now everything the model finished is kept. On a 58-minute test meeting the notes went from 27 key points, 4 decisions and 3 tasks to 32, 6 and 5, in the same time.
- Notes are written about 10% faster, with exactly the same result: for each word, the notes model now checks the note format only on the likeliest words instead of on its whole vocabulary of 150,000.
- No waiting on the notes model download. Recording and the live transcript already worked as soon as the transcription model was in; now a meeting recorded while a model is still downloading is transcribed, or gets its notes, as soon as that model is ready, instead of waiting for "Process all". Work that failed or that you cancelled is left alone, and it only happens when Settings say to transcribe or write notes automatically.
- Edit notes where you read them. Edit (or a double-click on the notes) turns the notes themselves editable, with the same headings, bullets, tick boxes and clickable times, instead of a box of Markdown code. The cursor lands where you clicked; Ctrl+S saves, Esc cancels and asks before throwing away changes. You edit what is on screen (the short notes, or the full ones when open), and times stay clickable in your version. Copy, export and search get plain times.

### Fixed
- Clicking a meeting in the list always opens it. A meeting that was still selected, such as your only one after starting a new recording, did nothing when clicked.
- No more echo when you play back a meeting recorded with speakers instead of headphones. Your microphone also picked up the call a moment late, so the other side was heard twice. While playing, your track is now turned down where it only holds that echo, and left alone where you speak, including over the call. The recording itself is not changed, and "Remove speaker echo from your track" in the Audio tab turns it off. It is worked out once per meeting the first time you open it.
- The Audio tab no longer overlaps its text in a short window: the playback and recording cards keep their size and the tab scrolls.

## [0.2.7] - 2026-12-18

### Added
- Windows and Mac versions. Each release now has a Windows installer (Windows 10 2004 or newer, and 11) and a Mac DMG (Apple chip, macOS 15 or newer) next to the Linux packages. Both are new: please report anything that doesn't work.
- Website: Linux, Windows and Mac download tabs (your system is picked for you), with step-by-step help for opening the app the first time, and a beta sign-up section.
- Names and words (Settings → Transcription): list the people, companies and products you talk about, separated by commas. The speech recogniser gets them as a hint, the notes model is told the right spelling, and names one or two letters off ("Pria" for "Priya") or split in two ("North wind") are corrected in new transcripts and notes. Ordinary words are never changed into names.

### Changed
- Less on every screen. The home screen drops its three tip cards once you have meetings. The sidebar has one + for folders (new folder, or let AfterLine file your meetings) and no hint text. A meeting shows its day, time and length on one short line, with no "No folder" chip and no model line above the notes. Settings fits in about two screens instead of five: explanations moved into tooltips, each model section shows the model in use (the others are one click away), and decoding, processor threads, your own filler words and model import moved under "Advanced".
- A calmer meeting page. Waiting and progress now show as one quiet line instead of a bright banner: "Notes are next, after “…” (46%)". A "Do this first" link pauses the other meeting and processes this one now; the paused work continues afterwards (a transcription resumes where it stopped).
- Notes are short first, whatever the length of the meeting: the gist, up to 5 essentials, 4 decisions, 5 next steps, the 3 main themes with their 2 most important points, and 2 open questions. "Show the full notes" opens everything, including every point in the order it was said. Copy copies what is on screen. This applies to notes already written too.
- Notes are written faster: the notes engine now keeps the points that matter most in each part of the meeting (at most 12 instead of 24) and groups them into fewer, shorter themes, instead of keeping every detail.
- Filler words take one short line ("11 filler words · Details"); the words and the explanation open on request.
- The transcript groups lines that follow each other from the same speaker under one name and time, like a chat. The time of any line shows when you point at it and still plays from there. The "Click a time to play" hint became a tooltip.

### Fixed
- Filler words follow how linguists tell padding from meaning. "Uh-huh", "mm-hmm", "mhm" and "uh-uh" are answers (yes or no), so they no longer count as "uh" or "um". "Like" before an amount ("it took, like, five minutes") is an estimate and does not count. "Er", "erm" and "ehm" now count as hesitations, and "ah"/"eh" count only in the middle of a sentence ("we sent the, ah, report"), not as a reaction ("Ah, I see"). Every spelling of "uh-huh" the speech recogniser writes ("Uhhuh", "Uh huh", "Uh, huh", "Uh... huh", "Uh-hum") is an answer, also when it is split over two lines of the transcript, and a lone "Uh." with nothing after it no longer counts. Everyone else's filler rate is labelled as all of them together, since the computer track can hold several people.
- Stop recording when the call ends is smarter. Besides the call app letting go of your microphone, a long silence on both the call and your microphone (5 minutes, or 10 while a call app still has your microphone, so a quiet break is not cut off) now starts the same countdown. This catches call apps that keep the microphone after you leave, and calls AfterLine does not recognise. Silence before anything has been said never counts, and any sound cancels it.
- Dark mode: tooltips, menus and lists always use the app's colours, so a desktop theme can no longer draw black text on a dark background there.
- Speakers instead of headphones: the call no longer shows up as your words in the live transcript. The live transcript now uses the same echo gate as the full transcript, which already kept the call out.
- Filler words: a speaker who ends sentence after sentence with "..., right?" (or "you know?", "yeah?", "okay?") is now caught in long recordings too. The habit is also recognised in any stretch of 40 sentences, not only across the whole meeting, so one person's habit inside a 4-hour event counts.

## [0.2.6] - 2026-12-14

### Changed
- Licence: AfterLine is now source-available under the PolyForm Noncommercial License 1.0.0 instead of MIT. The code stays public and can be read, built and changed; during the beta the official builds may be used by anyone, including at work, but AfterLine may not be sold or repackaged. Versions up to 0.2.5 remain under MIT.

### Added
- **Import recordings** from your phone or anywhere else (MP3, M4A, MP4, WAV, OGG, FLAC, WEBM and more): Settings → Import recordings…, or drag files onto the window. Each becomes a meeting that is transcribed and gets notes; a date in the file name (e.g. 20261210_140302) becomes the meeting time. Lines are labelled "Speaker", since everyone is on one track. On Linux this uses the `ffmpeg` program if installed; on Windows, the system's own decoders.
- **Process all** in the sidebar: when meetings are left without a transcript or notes, one click queues them all (oldest first), and each transcribed meeting gets its notes too.
- A safety net for numbers in the notes: amounts, percentages and quantities said in the meeting that no part of the notes mentions are listed under "Other figures mentioned", each with the sentence and a link to the moment.
- A Copy button on the Transcript tab copies the whole transcript, with times and who spoke.
- Split a meeting in two (two meetings recorded in a row): the scissors next to the waveform, or ⋯ → Split into two meetings. AfterLine suggests the long quiet stretch between them, or uses the moment you clicked; audio, transcript and history are divided, and notes are written again for each part.
- Trim the start or end of a meeting: the crop button next to the waveform, or ⋯ → Trim the start or end…, then drag the two handles. The cut audio and transcript are deleted, times move to match, and notes are written again only if something said was cut.
- Filler words on every meeting: a row above the tabs shows how many you and the others used (and per minute), with each side's words under Details. Same context rules as the recap, plus your own words. The recap also compares your filler words with everyone else's.
- Recording stops by itself when the call ends: when the meeting app (Zoom, Teams, Meet in a browser, Discord, ...) stops using the microphone or is closed, a 30-second countdown appears with "Keep recording"; rejoining cancels it. On by default; Settings → General.

### Fixed
- Windows: splitting or trimming a meeting failed with "Could not replace" because the original audio was still open while being replaced.
- Meetings could all wait behind a hidden "file into a folder" job and never start. Transcripts and notes now always go first, filing never counts as waiting, and a waiting meeting says what it is waiting for (with **Stop that and continue**).
- Asking a question while a meeting was being transcribed or its notes written made the question wait (seemingly frozen) until that work finished, with no way to stop it. Questions now have their own lane: background work pauses while one is answered and then continues where it was, and the send button becomes a Stop button while answering.
- One stuck job could hold up every meeting behind it (notes stuck at "96%", the rest showing "Transcribing"). The organising step of the notes now has a time limit and falls back to the simpler summary; any transcription or notes job that shows no sign of life for 10 minutes is stopped and marked failed (with Try again), and the next meeting continues. Meetings waiting their turn now say "Waiting".
- Filler words: a tag question someone ends sentence after sentence with ("..., right?", "you know?", "yeah?", "okay?") counts as a filler when it is a habit (at least 3 times and in a fifth of their sentences); asked once, it is still a real question.
- Notes no longer show the model's internal references such as "(refs: K15, A5)", including notes already written. A presentation that gets feedback is recognised as a feedback session rather than a sales call.

## [0.2.5] - 2026-12-05

### Changed
- The year recap invitation on the home screen (December and January) is a bold banner.
- Meeting notes are layered and organised. A new pass, on top of the unchanged extraction, recognises the kind of meeting (sales call, lecture, one-on-one, ...) and writes a one-line gist, the 3-5 essentials, and the notes grouped under meaningful headings, with repeated points merged. Decisions, next steps, open questions and dates appear only when there are any. The full detailed notes, in order and timestamped, are one click away. Every point still links to the moment(s) it was said; nothing the extraction found is dropped.
- More detail is kept from each part of a meeting (up to 24 points instead of 8).
- Year recap: "Where it started" (your first meeting with AfterLine and the days since), "Words" (words written down, busiest month, earliest and latest meeting), and a second filler-words card (month by month, the trend through the year, your cleanest and wordiest meeting). Filler words are judged by context: they only count as padding (set off by commas, piled up with other fillers, repeated, or "Like," opening a sentence), never when they carry meaning ("I like it", "I actually disagree", "as you know"); "um" and "uh" always count. Add your own filler words in Settings; they count every time. Cards can be copied to the clipboard as well as saved. The tasks card only appears with 10 or more of your tasks and says what it counts.

## [0.2.4] - 2026-12-05

### Added
- Turn your microphone off and on during a recording (the "Mic on" button, Ctrl+Shift+M, or the tray menu), for a side conversation the recording should not hear. Off really stops listening; the track keeps silence in its place so it stays in step. A recording started without the microphone can turn it on partway.
- Your year, written down: a recap of the year's meetings (hours, busiest day, talking versus listening, your filler words, promises kept, where meetings happened), worked out on this computer. In Settings any time, and on the home screen in December and January. Each card can be saved as an image.
- Rename meetings: right-click a meeting in the sidebar → Rename…, "Rename" in the meeting's ⋯ menu, F2, or click the title. Enter saves, Escape cancels.

## [0.2.3] - 2026-11-13

### Added
- A banner tells you when a new version is out (once a day, only the version number is fetched from GitHub; can be switched off).
- Settings → Help and feedback: "Report a problem" and "Suggest an idea" open a pre-filled GitHub issue with system details and recent logs that you can review first. Failed processing gets a "Report this" button.
- Flatpak build, ready for Flathub. The app ID is now io.github.Artful_DevA.AfterLine.
- Groundwork for a possible Windows version (not released).
- Tasks are only real follow-ups: plans a speaker describes (in webinars, talks, classes) and things done during the meeting ("answer the poll", "turn to page 5") are no longer listed. Other people's tasks still are.
- Delete a task with the × in My tasks; it is also removed from the meeting's notes. Ticking tasks off works as before.
- New tagline: "Be in the meeting, not in your notes."

## [0.2.2] - 2026-11-12

### Changed
- "Suggest recording when a call starts" is now a desktop notification with a
  Record button that starts recording that call at once (clicking the
  notification opens the Record page), instead of a box inside the window.
  "Recording saved", "Transcript ready" and other alerts are desktop
  notifications too, and clicking one opens that meeting; they used to
  depend on a tray icon, which GNOME does not show.

### Added
- A Copy button for the notes: copies them with the meeting title, formatted
  for email and documents and as Markdown for chats and note apps.
- An on/off switch on the live transcript panel, to turn it off (or back
  on) in the middle of a recording; the choice is remembered.

## [0.2.1] - 2026-11-12

### Fixed
- The transcript (live and final) no longer fills with a phrase repeated over
  and over ("ice ice ice ...") when the speech model gets stuck, mostly on
  music or noise; such loops are collapsed and invented lines dropped.
- The live transcript runs steadily on two cores and refreshes its preview
  less often, instead of bursts on every core that made fans ramp up and
  down every few seconds.
- The live transcript no longer shows the call's own sentences under "You"
  when the call plays through speakers and reaches the microphone.

### Changed
- Tagline: "Be in the meeting, not in your notes."

## [0.2.0] - 2026-11-12

A complete rewrite. The Python prototype has been replaced with a native
C++/Qt 6 application.

### Added
- Native PipeWire recording of the entire computer, one output device, or one
  application. Application capture follows the application across stream
  restarts and never includes other applications.
- Microphone on its own track, with an on-demand microphone test; the
  microphone is never opened just because the recording page is shown.
- Crash-tolerant Ogg Opus recording (about 15 MB per hour per track) with
  automatic recovery of interrupted meetings, live warnings for disconnected
  devices, low disk space and suspend, and pause/resume.
- Live transcript while recording (preliminary, shown beside the recording and
  kept in the meeting until the full transcript is ready); can be turned off.
- Built-in offline transcription (whisper.cpp) with speech detection,
  sentence-level timestamps, echo suppression, *You*/*Meeting* labels,
  uncertainty marking, corrections, and resumable processing of long meetings.
- Built-in local notes (llama.cpp, Qwen3): summary, key points, decisions,
  action items, open questions and dates, every item cited and checked against
  the transcript; automatic meeting titles.
- Ask AfterLine: a chat with cited answers (play buttons for each source)
  about one meeting or the whole library; questions about tasks are answered
  from the notes' action items.
- My tasks: action items assigned to you across all meetings, tickable,
  each linked to the moment it was agreed. Action items can also be ticked
  off in the notes.
- Folders with chosen icons and colours, drag and drop, and AI filing of new
  meetings (with undo) or suggested new folders; an Organize button files
  existing meetings.
- A choice of where recordings are saved, with a safe move of the library.
- Optional (off by default) suggestion to record when a call app starts
  using the microphone.
- AfterLine's own dialogs instead of the desktop's stock message boxes.
- Meeting library with accent-insensitive full-text search, tags and
  safe deletion; Notes, Transcript and Audio views with a player and waveform.
- Export to Markdown, text, SRT, WebVTT, JSON and audio.
- First-run setup and model manager with resumable, verified downloads and
  offline import.
- Light and designed dark themes, tray icon, notifications, keyboard shortcuts.
- Packages for Ubuntu 22.04/24.04/26.04, Debian 12/13, Fedora 43/44, Arch and an
  AppImage, built and install-tested in clean containers; a website with
  direct per-distribution downloads.
- Tests against a real PipeWire session, codec crash tests, storage, notes
  validation, and offline transcription of real speech in CI.

### Removed
- The Python/PyInstaller prototype, `parec`-based capture and the Ollama
  dependency.

## [0.1.0] - 2026-10

- Initial prototype (Python, PySide6).
