#include "wav.h"
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int read16(FILE *file, uint16_t *val)
{
    uint8_t byte[2];
    if (fread(byte, 1, 2, file) != 2) return -1;
    *val = (uint16_t)(byte[0] | byte[1] << 8);
    return 0;
}

static int read32(FILE *file, uint32_t *val)
{
    uint8_t byte[4];
    if (fread(byte, 1, 4, file) != 4) return -1;
    *val = (byte[0] | byte[1] << 8 | byte[2] <<16 | ((uint32_t)byte[3] << 24));
    return 0;
}

int wav_load(const char *path, wav_t *out)
{
    int status = WAV_ERR_FORMAT;
    uint8_t *raw = NULL;
    char id[4];
    uint32_t size, rate = 0, byte_rate;
    uint16_t format = 0, channels = 0, bits = 0, align;
    int have_format = 0;
    FILE *file = fopen(path, "rb");

    out->data = NULL;
    out->frames = 0;
    out->rate = 0;

    if (!file) return WAV_ERR_OPEN;

    // File header: "RIFF <size> "WAVE"
    if (fread(id, 1, 4, file) != 4 || memcmp(id, "RIFF", 4)) goto done;
    if (read32(file, &size)) goto done; // value never used but used to check if file is good
    if (fread(id, 1, 4, file) != 4 || memcmp(id, "WAVE", 4)) goto done;

    // Walk chunks
    while (fread(id, 1, 4, file) == 4 && read32(file, &size) == 0)
    {
        if (!memcmp(id, "fmt ", 4))
        {
            // Check that header/format is OK
            if (size < 16 || read16(file, &format) || read16(file, &channels)
                || read32(file, &rate) || read32(file, &byte_rate)
                || read16(file, &align) || read16(file, &bits))
                goto done;
            // Move file position forward to start of data
            if (fseek(file, (long)(size - 16) + (size & 1), SEEK_CUR))
                goto done;
            have_format = 1;
        }
        else if (!memcmp(id, "data", 4))
        {
            if (!have_format) goto done;
            if (format != 1 || bits != 16 || channels < 1) //PCM16 only
            {
                status = WAV_ERR_UNSUPPORTED;
                goto done;
            }

            // Files might claim false size, clamp
            long pos = ftell(file);
            fseek(file, 0, SEEK_END);
            long left = ftell(file) - pos;
            fseek(file, pos, SEEK_SET);
            if (size > (uint32_t)left)
                size = (uint32_t)left;

            // Malloc how much space we need to read the frame
            size_t frame_bytes = 2u * channels;
            raw = malloc(size ? size : 1);
            if (!raw)
            {
                status = WAV_ERR_MEM;
                goto done;
            }
            size_t frames = fread(raw, 1, size, file) / frame_bytes;

            // Malloc how much space we need to store all frames
            out->data = malloc((frames ? frames : 1) * sizeof(int16_t));
            if (!out->data)
            {
                status = WAV_ERR_MEM;
                goto done;
            }

            // Decode and downmix
            size_t i;
            for (i = 0; i < frames; i++)
            {
                int accumilator = 0;
                int c;
                for (c = 0; c < channels; c++)
                {
                    const uint8_t *p = raw + i * frame_bytes + 2u * c;
                    accumilator += (int16_t)(uint16_t)(p[0] | p[1] << 8);
                }
                out->data[i] = (int16_t)(accumilator / channels);
            }

            out->frames = frames;
            out->rate = rate;
            status = WAV_OK;
            goto done;

        }
        else if (fseek(file, (long)size + (size & 1), SEEK_CUR))
            goto done;  // Skip unknown chunk
    }

done:
    free(raw);
    fclose(file);
    if (status != WAV_OK)
    {
        free(out->data);
        out->data = NULL;
        out->frames = 0;
    }
    return status;
}

void wav_free(wav_t *wav)
{
    free(wav->data);
    wav->data = NULL;
    wav->frames = 0;
}
