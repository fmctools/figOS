// (the OS's own side of fig_audio.h)
#pragma once
#include "fig_audio.h"

#define AUDIO_RATE 16000

void audio_init(void);
void audio_volume(int pct);
/// Recording: starts now (after the start sound when chime is set: the recorder plays it, then opens the mics), runs
/// until audio_rec_stop. While it runs, audio_level follows the mic, and no other sound plays.
void audio_rec_start(bool chime);
/// Stops; the samples (PSRAM, valid until the next start) and how many.
const int16_t *audio_rec_stop(size_t *n);
/// What is recorded so far (or was, after the stop: as long as its samples are valid), without stopping. n 0: nothing yet.
const int16_t *audio_rec_peek(size_t *n);
bool audio_recording(void);
/// Playing: samples go out as they're given (blocking while the codec takes them); audio_level follows them.
void audio_play(const int16_t *s, size_t n);
void audio_play_end(void);
/// The live level, 0…1, of the mic while recording or of what plays; −1 when neither.
float audio_level(void);
/// Something plays now (a reply, the chime).
bool audio_speaking(void);
/// A short chime from the speaker.
void audio_tone(void);
