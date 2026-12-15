# The text view and the Notes app

figOS has a toolkit component for text you read and edit on the round glass, the text view (`fig_textview.h`). The app
owns what the text means: where it is kept and how it syncs. The OS lays the text out, draws it and reads every gesture
on it. This document gives the text view's rules (layout, cursor, selection, handles, loupe, the edit tools,
dictation), and the rules of `apps/notes`, the reference app that uses it with a tool blind, the microphone and figOS
Link. The text view's code is `components/figos/ui/textview.c` and `ui/text_edit.c` (the pure parts, `fig_text_edit.h`).

## 1. Layout

1. Text is UTF-8, up to `FIG_TEXT_MAX` (16,384) bytes. It wraps greedily at spaces in a fixed column, x 64 to 402. A
   word longer than the column breaks between characters.
2. With `.title_first_line`, the first paragraph is the title when it is 90 bytes or shorter. It is set in
   `FIG_TYPE_TITLE_MEDIUM`, centred, and wrapped to the glass's chord at its resting y. The first line's top is y 76.
   `.meta` is a line under the title ("Mon 10:02", "Sat · Made on the Mac").
3. The body is `FIG_TYPE_BODY_LARGE`. Lines are 42 px apart while reading and 50 px while editing, on a spring, so a
   fingertip lands between lines.
4. Lines near the glass shrink toward the centre (x 233) and fade, the TransformingLazyColumn's chord rule applied per
   line. Near the top every line fades as it leaves. Lines never reflow as the text scrolls, because reflowing would
   move words, and the cursor with them, under the finger. Only the title, which rests at the top, is wrapped to the
   chord for real.
5. A change re-wraps from its paragraph down. Lines are cached.
6. One function maps a point to a byte offset (the line's inverse transform, then the nearest grapheme boundary by
   advance) and an offset to its caret. Drawing and touch use the same numbers.

## 2. Editing

1. **Tap.** A tap puts the cursor at the nearer edge of the word. A fingertip covers three or four letters, so letter
   precision is the handle's job. The cursor is a 3 px bar in `primary`, blinking once a second (on for 0.55 s), steady
   while dragged.
2. **Select.** A double tap (within 300 ms and 36 px) or a hold of 400 ms selects the word. Holding on and moving
   extends the selection. The highlight is `primary` at 34 %, each line's part with 6 px corners.
3. **Extend.** Extending snaps to whole words. Coming back goes letter by letter (Android's rule).
4. **Handles.** Material teardrops (radius 17 px) hang under the line, with 96 px targets. The handle stands for the
   cursor, so the grab offset is kept while it moves and the finger never covers the letters it moves between. Handles
   idle at 70 % and show full while dragged. Near the top or the bottom (y < 96 or y > 372) a dragged handle scrolls
   the text at 340 px/s.
5. **Loupe.** 212 × 72 px at 1.6×, above the finger (below it when the finger is within 86 px of the top), its corners
   16 px inside the glass, with the cursor drawn in it. It appears only once a handle has moved 6 px, so a tap on the
   handle doesn't flash it. It redraws the lines through its own transform and never reads the frame buffer. Its
   position springs on `FIG_SPRING_WEAR_EXPRESSIVE_FAST_SPATIAL` and it appears on `FIG_SPRING_WEAR_FAST_EFFECTS`.
6. **Auto-scroll.** The cursor's line is kept ending by y 220 (its handle clear of the tools) and below y 96.
7. **Leaving the editing.** While there is a cursor or a selection, a swipe right from anywhere but a handle or the
   selection ends the editing, and a second swipe right is the OS's back. A tap off the text also ends it. The left
   edge band is always the OS's back. `fig_textview_swipe(tv)` returns `FIG_SWIPE_CONTENT` while editing and
   `FIG_SWIPE_BACK` otherwise; set the screen's `.swipe` from it every step. The app's top button should call
   `fig_textview_end_editing(tv)` first.

## 3. The edit tools

The tools are undo, the mic and delete. They show only with a cursor or a selection, and any scroll hides them. A tap on
the cursor or the selection brings them back. Behind them the text fades to black between y 236 and 290, so the tools
never sit on readable words.

| Tool | Anatomy | Behaviour |
| --- | --- | --- |
| Mic | An EdgeButton, Small (112 px tall). | Held for 160 ms, it talks until let go. Tapped, it talks until tapped again. While it listens, × replaces undo. Slide onto ×, or 80 px left, to drop the dictation. The app does the recording (`.on_mic` gets `FIG_TV_MIC_START`, `_STOP`, `_CANCEL`). |
| Undo | A 64 px circle in `surfaceContainerHigh` at (63, 333), on the glass's bottom curve beside the mic, with a 96 px target. | Undoes the last change (an edit, a delete, a dictation), up to 32 deep. |
| Delete | A 64 px circle at (403, 333), with a 96 px target. | Deletes the selection, or the word before the cursor (a punctuation mark alone, a line break alone). It acts on release, never on press. Held, it repeats every 300 ms after 450 ms. |

## 4. Dictation into the text

1. `fig_textview_pending(tv, id)` puts a pill where the words will go: at the cursor, or after the selection, whose
   words dim and are struck through. The pill shows the mic's level while it listens.
2. `fig_textview_pending_wait(tv, id, label)` shows three dots after the mic stops, or a label ("Waiting for your
   Mac").
3. `fig_textview_context(tv, before, 201, after, 121)` gives up to 200 bytes before and 120 after, never splitting a
   character, so the computer can clean the dictation to fit the words around it.
4. `fig_textview_resolve(tv, id, s, n)` puts the words in, with a space before and after where the words around need
   one, tinted for 1.6 s, with the cursor after them. It is one undo step and one `.on_change`. `fig_textview_unpend`
   drops the pill and puts nothing in.
5. The pill survives scrolling and edits elsewhere. Its anchor moves with each change.

## 5. Read only

With `.editable` false there is no cursor and there are no tools. A tap calls `.on_readonly_tap` (Notes says "Edit it
on your Mac").

## 6. Using it

```c
static fig_textview_t *tv;                     // fig_textview_alloc(&APP) once, when first needed: PSRAM; NULL without memory
tv->editable = true; tv->title_first_line = true; tv->meta = "Mon 10:02";
tv->on_change = changed;   // void (fig_textview_t *, const fig_text_op_t *op): op->del bytes at op->at became op->n bytes of op->ins
tv->on_state = state;      // a cursor or a selection came or went (FIG_TV_IDLE, _CURSOR, _SELECTION)
tv->on_mic = mic;          // FIG_TV_MIC_START, _STOP, _CANCEL
tv->on_readonly_tap = ro;
fig_textview_set(tv, text, len);               // no cursor, the undo stack emptied, the view at its top
static fig_screen_t NOTE = { …, .raw = r, .step = s, .draw = d, .draw_moving = m, .moving_box = b };   // not const
//   raw:  fig_textview_touch(tv, on, x, y, t)
//   step: fig_textview_step(tv, dt); NOTE.swipe = fig_textview_swipe(tv);
//   draw: fig_textview_draw(tv, f, a); m and b: fig_textview_draw_moving, fig_textview_moving_box
```

Edits from code: `fig_textview_insert`, `fig_textview_delete_back`, `fig_textview_undo` (each one undo step),
`fig_textview_caret`, `fig_textview_select`, `fig_textview_put_away`. State: `fig_textview_state`,
`fig_textview_range`, `fig_textview_editing`, `fig_textview_text`.

Budgets: the text redraws only when it changes. The blinking cursor and the dictation pill are the screen's moving part
(`.draw_moving` and `.moving_box`), so a still note sends only that small box. Dragging a handle redraws the lines it
crosses. The loupe is one box of about 15k px.

Scenario words: `text tap|hold WORD|WORD#N|AT [S]`, `text handle caret|start|end DX DY [S]` (a drag), `text grab
caret|start|end DX DY` (the finger left down: `shot`, then `up`), `text where WORD`. WORD is the first occurrence's
middle, WORD#2 the second, AT a byte offset. On the board's console `text where WORD` and `text handle caret` print the
point to use with `in tap X Y`. The pure parts (UTF-8, graphemes, words, delete, the diff of two texts) are tested by
`figos-host textview-test` in `make test`.

## 7. The Notes app (`apps/notes`)

Notes shows the notes in Apple Notes › figOS on a paired Mac, lets the user read and edit them on the device, and makes
voice notes. It shows no clock on any screen.

1. **The list.** The notes the Mac's host lists (`note/list`), newest first, cached for when the Mac sleeps. There are
   no sample notes. Empty, it says "No notes yet" and "Tap Quick note and talk. Notes in Apple Notes › figOS show up
   here too." A note made on the Mac carries a laptop glyph. Settings is the last row, set apart, and pushes a page.
2. **The top bar is one blind button, "Quick note"** (the mic icon), and its blind is a tool blind
   (`top-bar-pattern.md`). Its blind is the recording. It comes down out of the capsule already recording, with the
   talk bar (×, the level, ✓), the time and the system's live-mic indicator. It keeps its handle and goes back up the
   same ways as any blind.
3. **Every way the blind goes up saves**: ✓, a swipe up, a tap below it, back, the top button. Losing a voice note costs
   more than keeping one the user can delete. **× deletes it**, with "Deleted · Undo" for 4 s.
4. From 0:20 the time shows "of 0:30", the mic service's limit. A clip with no speech in it (`fig_mic_speech()` false)
   is not kept, whatever its length ("Nothing recorded").
5. **The top button.** On the list it opens a Quick note (`fig_top_bar_open`). Pressed again it closes the blind,
   which saves. In a note being edited it ends the editing. Otherwise it is not taken, and the OS shows the face.
   `on_lock` closes the blind (which saves) before the mic stops.
6. **A Quick note lands at once.** Its row goes to the top as "Voice note · 0:04" with "Saving", then "Transcribing on
   Mac" (or "Saved here, waiting for your Mac" when the Mac isn't reachable). It is filled in with the cleaned text and
   a title when `note/saved` comes.
7. **A note is a pushed page with no top bar.** The text view gets the whole glass: the title, the date under it (and
   "Made on the Mac" for a read-only note), the body in the column.
8. **Edits** become `note/edit` ops, batched after a 2 s pause and always on leaving the note.
9. **Dictation** records through `fig_mic`, encodes IMA ADPCM, and sends the clip with the 200 bytes before and 120 after
   the cursor. The pill stays until `note/dictated` comes. Without a Mac the pill says "Waiting for your Mac" and the
   note keeps working.
10. **Read-only notes** are the Mac's own notes in the figOS folder, shown when Settings › Show Mac notes is on. They
    have no cursor and no tools, and a tap says "Edit it on your Mac". The host never edits a note it didn't make.
11. **Settings** (pushed from the list's last row): Where notes go (a fact), Show Mac notes (a switch, "Read only"),
    Clean up dictation (a switch), Microphone (a fact, or "Tap to allow" while the permission hasn't been asked).
12. **The Mac's states.** With no host serving Notes, or a host not allowed to reach it, the list's place is a screen
    that says so, with Pair or Allow as its EdgeButton. Other problems (asleep, not answering, another network) come from
    `fig_link_status` and show as a card above the list (`fig_link_status_card`).

Scenarios: `apps/notes/scenarios/tour.scn` (the list, a Quick note, a note edited and dictated into, Settings) and
`leave.scn`.

## 8. Notes' Link messages

The protocol is Notes' own, version 2. The full description, with the host's behaviour, is
`link/examples/notes/README.md`, and the host is `link/examples/notes`.

| Direction | Path | Body |
| --- | --- | --- |
| device → host, durable file | `note/voice` | meta `{"id","at","ms","rate","codec"}`; a WAV, IMA ADPCM, 16 kHz mono |
| device → host, durable | `note/edit` | `{"id","base","rev","ops":[[at,del,ins],…]}`; offsets in UTF-8 bytes of the text at `base`, ascending, not overlapping |
| device → host, durable file | `note/dictate` | meta `{"id","d","ms","before","after","sel"?}`; `d` is the dictation's id, `sel` the words it replaces |
| device → host, live | `note/dictate/audio`, then `REQ note/dictate/live` | the fast path while the host offers `notes.dictate.live`; any failure falls back to the durable file |
| device → host, durable | `note/add` | `{"id","text","at","src"}` |
| device → host, request | `note/list`, `note/get`, `status`, `settings` | `note/get` returns 2,800 bytes from `from`, never splitting a character |
| host → device, durable | `note/saved` (7 days) | `{"id","title","text","more"?,"rev","where","later"?}`, the first 2,800 bytes of the text |
| host → device, durable | `note/synced`, `note/changed`, `note/gone` (7 days) | the edit is in Notes; the Mac's version when it changed there; deleted on the Mac |
| host → device, durable | `note/dictated` (1 day) | `{"id","d","text","raw"?,"error"?}`, the phrase cleaned to fit between `before` and `after` |

An edit or a dictation for a read-only note (`mac:` ids) or an unknown note is refused for good (`REMOTE`). The host
cleans transcripts on the Mac only (Apple Intelligence's on-device model, else rules) and never sends them to a cloud
model.
