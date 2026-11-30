#ifndef WAV_H
#define WAV_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int16_t  *data;     // mono samples, owned by this struct
    size_t    frames;   // number of samples
    uint32_t  rate;     // original sample rate (Hz)
} wav_t;

enum { WAV_OK = 0, WAV_ERR_OPEN = -1, WAV_ERR_FORMAT = -2,
       WAV_ERR_UNSUPPORTED = -3, WAV_ERR_MEM = -4 };

int  wav_load(const char *path, wav_t *out);   // 16-bit PCM only, downmixed to mono
void wav_free(wav_t *w);
#endif
