# The Notes host (figOS Link example)

What you note on the device with the figOS app Notes (a chip such as "Call back", dictated text, a voice note) goes
into **Apple Notes**, in a folder "figOS", or into a **folder of Markdown files**. A note made while the Mac is asleep
or away waits on the device and lands when the device next reaches this host: once, however often it is sent. It is
the reference for anyone writing a notes host; another host serving `notes` works the same.

```bash
cd link/js && npm install                     # once: the library's crypto (@noble)
cd ../examples/notes
node notes.ts pair                            # the device: Settings › Connected devices › Pair; compare the codes,
                                              # switch Notes on, Allow; say y here
node notes.ts                                 # serve, in the foreground (Ctrl-C stops it); nothing is installed to start at login
node notes.ts devices | forget ID
node notes.ts transcribe                      # transcribe the voice notes saved as "transcribe later" (with the host stopped)
node notes.ts --backend markdown --dir ~/Documents/figOS\ Notes     # or --backend apple --folder figOS
npm test                                      # the tests (a fake Notes: nothing reaches the real one)
```

**As a Mac app (the way to run it day to day):** `node link/js/mac/make-app.ts link/examples/notes` builds
`~/Applications/Notes Host.app`, a menu-bar app that pairs, shows each device, starts at login if you turn that on in
its menu, restarts the host if it stops, and asks for Automation as "Notes Host" (link/README.md, "A Mac app in one
command"). Same key and pairings as running it from a terminal (the same `appId`); run one or the other.

Or double-click `run-notes.command` in Finder: it runs the host in a Terminal window, so macOS asks for Automation in
Terminal's name (and it stops when the window closes).

`--backend`, `--folder` and `--dir` are remembered (`notes.json` in
`~/Library/Application Support/figos-link/dev.figos.example.notes/`, 0600), so a plain `node notes.ts` keeps them.
`chips` in the same file are the quick notes the device offers (default: Call back, Buy groceries, Idea for later,
Follow up, Remember this). One host runs at a time on that folder (`serve.lock`).

## Apple Notes or Markdown

| | Apple Notes (default) | Markdown folder |
| --- | --- | --- |
| Where | Apple Notes › figOS (the default account; the folder is made if it's missing), on your iPhone through iCloud | one file a note in `--dir` (`2026-10-19 0915 Buy milk.md`), in iCloud Drive, an Obsidian vault, any folder |
| A voice note | its transcript, then a line `Voice note, 7 s, from figOS-6EF4`; the audio is kept in the data folder's `voice/` | its transcript and a link to the audio, copied to `<dir>/audio/<id>.wav` |
| Needs | Automation (Terminal → Notes), below | nothing |
| Never | edits or deletes a note it didn't make | writes over a file it didn't make (a taken name gets " 2") |

The host drives Notes with `osascript`, one process a note. The script is fixed (`CREATE_SCRIPT` and `UPDATE_SCRIPT`
in `backends.ts`); the note's text, HTML-escaped, comes in as an argument, never as script source. The only edit it
ever makes is `transcribe`'s: the body of a note whose id it recorded in `done.json` when it made it, and only while
that note still says "Transcribe later". `FIGOS_NOTES_OSASCRIPT=/path/to/program` runs another program in place of
`/usr/bin/osascript` (to try the host without touching Notes).

## macOS: Automation

The first time a note goes to Apple Notes, macOS asks, in the name of the app the host runs in:

> “Terminal” wants access to control “Notes”. Allowing control will provide access to documents and data in “Notes”,
> and to perform actions within that app.

Click **OK**. The note lands, and so do the next ones; macOS doesn't ask again.

If you clicked **Don't Allow**, notes wait here (nothing is lost: the device was told they arrived, and they stay in
the spool) and the device shows "Switch on Notes under Terminal in Privacy & Security › Automation." with **Open on
Mac**: that opens System Settings › Privacy & Security › Automation on this Mac. Under **Terminal**, switch on
**Notes**. The host tries again every 15 seconds (and at once when the device asks for the status), and the waiting
notes land in order. Run it from another app (iTerm, VS Code) and the name is that app's. A shared host should be a
signed app with its own bundle id, so the switch names it (`link/README.md`, "Packaging a host on macOS").

## Cleaning and titles (version 2)

Whisper's text is close, never clean. Every transcript (a Quick note, a phrase dictated into a note) is cleaned on this
Mac the way a dictation app cleans its text (`clean.ts`): punctuation and casing; filler words, stutters and a leading "so" out;
**self-corrections applied** ("Thursday at four, no wait, five" → "Thursday at 5", "scratch that", "I mean the 14th");
spoken punctuation ("comma", "question mark", "new line"); times, dates, numbers and money as people write them; a word
misheard fixed from the note's own words ("doctor Okay for" → "Dr. Okafor" when the note says Dr. Okafor). Everything
else stays the speaker's words: never summarised, shortened or answered. A Quick note also gets a title of 2 to 6 words.

- **Apple Intelligence** on this Mac (macOS 26): a small Swift helper built once with `swiftc` into the data folder's
  `bin/` (`fm-clean-3`), **kept running** (JSON lines on stdin/stdout) with a session prewarmed for the next request:
  about 0.5–0.7 s a phrase. A dictated phrase gets the words before and after it (and those it replaces) as context.
- **rules**, always: fillers out, the self-corrections it can be sure of (a number for a number, a day for a day…),
  spoken punctuation, casing, a full stop, a title from the first words. A phrase with nothing for a model to do (no
  filler, correction, number in words, missing capital or end mark, or word that sounds like a name in the note) is
  cleaned by the rules alone, at once.

Nothing goes to a cloud model. `FIGOS_NOTES_CLEANER=apple|rules|off` picks one. A model's answer is used only if it is
the same words, cleaned: not empty, about as long (numbers in words counted short), no preamble, at least 85 % of the
distinct words said still there (fewer only after a correction), no words that weren't said or written in the note,
and not the note's own words given back; a timeout (8 s) or anything else falls back to the rules. The raw transcript
stays in `done.json`. `node test/eval-dictations.ts` runs both cleaners on 21 realistic dictations
(`test/fixtures/dictations.json`): Apple 20/21, rules 14/21 (2026-10-20).

## Transcription, on this Mac only

Voice notes are transcribed here; nothing is sent anywhere:

- **WhisperKit** (`brew install whisperkit-cli`) with a model folder on disk: `$FIGOS_WHISPER_MODEL`, else
  `~/Documents/huggingface/models/argmaxinc/whisperkit-coreml/openai_whisper-base`, run as a **warm server**
  (`whisperkit-cli serve` on `localhost:$FIGOS_WHISPER_PORT`, default 50071), started and warmed with the host,
  started again if it dies: about 0.1–0.2 s a phrase. A server already answering on that port is used as it is (one
  left by an earlier host, or another program's with `FIGOS_WHISPER_PORT` set to its port); `FIGOS_WHISPER_SERVER=off` doesn't start one.
  While it isn't ready a clip goes through `whisperkit-cli transcribe` (cold: 0.6 s with the model in the OS's cache,
  15–25 s after a restart). The clip is converted with ffmpeg (in memory) to 16 kHz mono PCM with 0.5 s of silence
  before and 1 s after (Whisper returns nothing for very short clips); `--language` from `$FIGOS_WHISPER_LANG`, else
  detected; `HF_HUB_OFFLINE=1`: it never downloads. `FIGOS_WHISPER_PROMPT=1` gives Whisper the note's words before a
  dictation as its prompt (off: on a clip it once gave the prompt's words back instead of what was said).
- else **whisper.cpp** (`whisper-cli` or `whisper-cpp`) with the model in `$FIGOS_WHISPER_CPP_MODEL`.
- else none: the note says `Voice note, 7 s, from figOS-6EF4.` and `Transcribe later: the audio is in ….`, and
  `node notes.ts transcribe` does it once a transcriber is there (the serving host also does it when it starts).

A transcription that fails, or hears nothing, saves the note as "transcribe later" rather than losing it. Whisper's
tags for what isn't speech (`[BLANK_AUDIO]`, `(music)`) are dropped.

## Dictation: how fast, and the live path

A phrase dictated into a note has its own worker on the host: it never waits behind notes and edits going to Apple
Notes. Each one is logged with its timings, e.g. `dictation d14 into n6ad… (20 KB, 2.5 s): "Thursday at 5." · file in
68 ms (first chunk → last), waited 26 ms, transcribed in 154 ms, cleaned in 4 ms (rules), note/dictated sent 193 ms
after the file came`, then `the device had it 25 ms after it was sent`.

The **live path** (`notes.dictate.live` in the host's caps) skips the device's flash and the durable queue while the Mac
is there: the device sends the clip as live messages `note/dictate/audio` (body: `{"d","at"}`, a newline, then the
clip's bytes from offset `at`, at most 3,900: the WAV from its start, or IMA ADPCM blocks of 256 bytes with no header),
then `REQ note/dictate/live {"id","d","ms","before","after","sel"?,"bytes"}`, answered with the note/dictated body
`{"id","d","text","raw"?,"error"?}`. Audio missing: `REMOTE` "incomplete". On any failure (a send, a timeout, an error)
the device sends the durable `note/dictate` file as before; a file for a dictation already answered live gets the
same words at once, without transcribing again.

To try a change without touching your paired host, run a second one beside it:
`FIGOS_NOTES_APP_ID=dev.figos.example.notes.test FIGOS_NOTES_PORT=52300 FIGOS_WHISPER_PORT=50072 node notes.ts pair
127.0.0.1:7790 --backend markdown --dir /tmp/notes-test` with `bin/figos sim notes --link` (its own key, pairings and
data folder). `FIGOS_SIM_MIC_WAV=clip.wav` (16 kHz mono PCM) makes the simulator's microphone hear that clip.
`node test/bench-dictation.ts CLIP.aiff…` times the file and the live path over a loopback session.

## How a note lands once

1. The device sends `note/add` (or the file `note/voice`) as a durable message: it keeps it until this host acknowledges it.
2. The host writes it into its spool (`inbox/<msgId>.json`, the audio in `audio/<msgId>.wav`), each file flushed to
   disk and renamed into place, and only then returns: the library records it and acknowledges it.
3. A worker takes the spool in order. A msgId already in `done.json` is never made again (a resend, or a restart
   between making the note and clearing its spool entry). It makes the note, records it in `done.json`, queues
   `note/saved` to the device (kept on disk until the device has it, for 7 days) and clears the spool entry.
4. A failure leaves the entry where it is: not authorized, every 15 s; anything else, with a backoff (2 s, doubling,
   at most 5 minutes). A disk that is full while taking a note in answers `BUSY`: the device sends it again later.

The one gap: a crash in the instant between Notes making the note and `done.json` recording it makes that note again
on the retry (Notes has no way to make a note under a key of ours).

## Messages (Notes' own, version 1)

| | |
| --- | --- |
| device → host durable QUEUE `note/add` (never expires) | `{"id", "text", "at": unix seconds (0: the device didn't know), "src": "chip" \| "voice" \| "text"}` |
| device → host durable file `note/voice` | meta `{"id", "at", "ms", "rate": 16000, "codec": "ima-adpcm"}`; data: a WAV (IMA ADPCM, 16 kHz mono, block align 256) |
| device → host `REQ status {}` | `{"backend": "apple" \| "markdown", "where", "folder", "transcriber": "whisperkit" \| "whisper.cpp" \| null, "needs": null \| {"pane": "automation", "app", "message"}, "chips", "pending"}` |
| device → host `REQ settings {"pane"}` | System Settings opened at that pane (automation; accessibility, localNetwork); `{}` |
| host → device `MSG status` (live) | the same as the status reply, whenever it changes (needs, pending, the back end), and when the device connects |
| host → device durable QUEUE `note/saved` (7 days) | `{"id", "title" (≤ 60 characters), "text" (a voice note's transcript, ≤ 300), "where", "later": true while it waits for a transcript}` |

A body that isn't JSON, a note without text or a file that isn't a WAV is refused for good (`REMOTE`); another path,
`UNKNOWN_PATH`.

Version 2 (the device's note view: design/round-shell/notes.md) adds editing; the host serves `notes.edit`:

| | |
| --- | --- |
| device → host durable `note/edit` | `{"id", "base", "rev", "ops": [[at, del, ins], …]}`, offsets in UTF-8 bytes of the text at `base` |
| device → host durable file `note/dictate` | meta `{"id", "d", "ms", "before", "after", "sel"?}`: a phrase said into a note (`sel`: the words it replaces) |
| device → host live `note/dictate/audio` + `REQ note/dictate/live` | the fast path (above, "Dictation") |
| device → host `REQ note/list {"from"?}` | `{"notes": [{"id", "title", "preview", "at", "rev", "ro"?}], "next"?, "total"}` (`ro`: made on the Mac, id `mac:…`) |
| device → host `REQ note/get {"id", "from"?}` | `{"id", "title", "rev", "at", "ro"?, "text", "from", "total", "more"?}` (2,800 bytes a time) |
| host → device durable `note/synced` | `{"id", "rev"}`: the edit is in Notes |
| host → device durable `note/changed` | the Mac's version, when it changed there (the device's edit is then saved as a new note "… (edited on …)") |
| host → device durable `note/gone` | `{"id"}`: deleted on the Mac |
| host → device durable `note/dictated` (1 day) | `{"id", "d", "text", "raw"?, "error"?}`: the phrase, cleaned to fit between `before` and `after` |

`note/saved` now carries the note's whole text (the first 2,800 bytes; `more` if there is more) and `rev`. The host
edits only notes it made, and never over a change made on the Mac: it reads the note back first.

## Checking it end to end

`npm test` runs the host against the TypeScript device from `link/js/test/device.ts` over TCP with a fake `osascript`:
a note lands once through a resend, a lost record and a restart; `note/saved` goes back; the not-authorized state shows
and clears; voice notes, transcribed and later; the Markdown files. A last test makes a real clip (`say`, then ffmpeg
to the device's WAV) and transcribes it with WhisperKit (skipped without it).

With a device: pair, run `node notes.ts`, open Notes on the device and tap a chip. The host prints
`[notes] saved "Call back" to Apple Notes › figOS (from figOS-6EF4)`, the note is in Notes › figOS, and the device
shows it saved. Stop the host, make two notes on the device, start the host: both land, in order. `bin/figos sim
--link` is the simulator as a device, and `bin/figos link test pair` a fake one.
