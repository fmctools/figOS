// IMA ADPCM in a WAV file (format 0x11, 16 kHz mono, 256-byte blocks of 505 samples): a voice note at 8 KB a second,
// which ffmpeg, AVFoundation and every WAV reader with IMA support decode.
#pragma once
#include <stddef.h>
#include <stdint.h>

/// Bytes the WAV of n samples takes.
size_t adpcm_wav_size(size_t n);
/// Writes the WAV of n samples at rate into out (adpcm_wav_size(n) bytes). Returns its length.
size_t adpcm_wav(const int16_t *pcm, size_t n, int rate, uint8_t *out);
