#define _GNU_SOURCE
#include <sys/poll.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <signal.h>
#include <time.h>
#include <math.h>
#include <linux/input.h>
#include <pthread.h>
#include <errno.h>
#include <sched.h>
#include "address_map_arm.h"
#include "audio.h"
#include "defines.h"
#include "physical.h"
#include "wav.h"

/**  your part 4 user code here  **/

#define VOLUME (MAX_VOLUME >> 4)    // If note is '1', then volume is max volume / 16 (this ensures sum of all 13 will not exceed max)
#define video_BYTES 8               // number of characters to read from /dev/video
#define NUM_NOTES 13
#define WINDOW_SEC 0.015            // Fixed time window for audio visualization, with 320 col should result in ~4 cycles of middle C
#define WAVE_COLOR 0x07E0           // green
#define GREY 0xC618                 // grey
#define KEY_PRESSED 1
#define KEY_RELEASED 0
#define WAV_LEVEL  0.5                                   // wav peak as a fraction of full scale
#define WAV_GAIN   ((MAX_VOLUME / 32768.0) * WAV_LEVEL)  // 16-bit sample -> codec range

static int key_to_note(int code);
void *audio_thread(void *arg);
void *video_thread(void *arg);
int set_processor_affinity(unsigned int core);

// Using a pre-compputed sine table for better compute efficency (only compute sin() once and then reference a table)
#define TABLE_SIZE 4096
static float  sine_table[TABLE_SIZE];     // one cycle, filled once at startup
static double phase[NUM_NOTES];           // current position in table
static double phase_inc[NUM_NOTES];       // table entries per sample

// The frequencies of the notes (C, C#/Db, D, D#/Eb, E, F, F#/Gb, G, G#/Ab, A, a#/Bb, B, C)
static double note_freq[NUM_NOTES] = {261.626, 277.183, 293.665, 311.127, 329.628, 349.228,
    369.994, 391.995, 415.305, 440.000, 466.164, 493.883, 523.251};

volatile unsigned int * audio_ptr;                      // virtual address pointer to audio device
volatile unsigned int keys_played = 0b0000000000000;    // 13 keys, each represented by one bit, 1 = on, 0 = off

static wav_t           wav;          // zero-initialized: frames == 0 means "no file"
static double          wav_pos, wav_step;                // audio thread only
static volatile int    wav_trigger;                      // keyboard thread -> audio thread
static volatile int    wav_playing;                      // audio thread -> video thread
static volatile size_t wav_index;                        // audio thread -> video thread

int main(int argc, char *argv[])
{
    int fd_key = -1, fd_audio = -1, fd_video, event_size = sizeof(struct input_event);
    void *LW_virtual;
    int err, i, n;
    pthread_t tid_audio, tid_video;

    struct input_event ev;

    set_processor_affinity(0);

    // Get keyboard dev
    if (argv[1] == NULL)
    {
        printf("Specify the path to the keyboard device ex. /dev/input/by-id/<KEYBOARD-ID> and WAV file");
        return -1;
    }


    if (argc > 2) {
        int err = wav_load(argv[2], &wav);
        if (err != WAV_OK) {
            printf("Could not load WAV file %s (error %d)\n", argv[2], err);
            return -1;
        }
        wav_step = (double)wav.rate / SAMPLING_RATE;         // 1.0 if rates match
    }

    // Open keyboard device
    if ((fd_key = open (argv[1], O_RDONLY | O_NONBLOCK)) == -1)
    {
        printf("Could not open %s\n", argv[1]);
        return -1;
    }

    // Open video device
    if ((fd_video = open("/dev/IntelFPGAUP/video", O_RDWR)) == -1) {
        printf("Error opening /dev/video: %s\n", strerror(errno));
        return -1;
    }

    // Create access to the FPGA light-weight bridge
    if ((fd_audio = open_physical (fd_audio)) == -1)
        return (-1);
    else if ((LW_virtual = map_physical (fd_audio, LW_BRIDGE_BASE, LW_BRIDGE_SPAN)) == NULL)
        return (-1);
    audio_ptr = (unsigned int *) (LW_virtual + AUDIO_BASE);

    // Initialize Audio core
    Audio_Init();

    // init tables for note compute
    for (i = 0; i < TABLE_SIZE; i++)
        sine_table[i] = sin(2.0 * M_PI * i / TABLE_SIZE);
    for (n = 0; n < NUM_NOTES; n++)
        phase_inc[n] = note_freq[n] * TABLE_SIZE / SAMPLING_RATE;

        // Spawn audio thread
    if ((err = pthread_create(&tid_audio, NULL, &audio_thread, NULL)) != 0)
    {
        printf("pthread_create failed:[%s]\n", strerror(err));
        return -1;
    }
    // Spawn video thread
    if ((err = pthread_create(&tid_video, NULL, &video_thread, &fd_video)) != 0)
    {
        printf("pthread_create failed:[%s]\n", strerror(err));
        return -1;
    }

    // Get keyboard input
    while(1)
    {
        // Read keyboard
        if (read (fd_key, &ev, event_size) < event_size)
            continue;   // No event

        if (ev.type == EV_KEY && ev.value == KEY_PRESSED)
            printf("Pressed key: 0x%04x\n", (int)ev.code);
        else if (ev.type == EV_KEY && ev.value == KEY_RELEASED)
            printf("Released key: 0x%04x\n", (int)ev.code);

        if (ev.type == EV_KEY)
        {
            int note = key_to_note(ev.code);
            if (note >= 0) {
                if      (ev.value == KEY_PRESSED)   keys_played |=  (1u << note);
                else if (ev.value == KEY_RELEASED)  keys_played &= ~(1u << note);
                // ev.value == 2 is auto-repeat; ignoring it is correct
            }
            if (ev.code == KEY_SPACE && ev.value == KEY_PRESSED)
                wav_trigger = 1;
        }
    }

    pthread_cancel(tid_audio);
    pthread_cancel(tid_video);
    pthread_join(tid_audio, NULL);
    pthread_join(tid_video, NULL);

    return 0;
}

void *audio_thread(void *arg)
{
    set_processor_affinity(1);
    while (1)
    {
        Audio_Wait_For_Buffer_Space();

        unsigned int m = keys_played;                    // fresh snapshot each sample
        long long acc = 0;

        while (m) {
            int n = __builtin_ctz(m);
            m &= m - 1;
            acc += (long long)(VOLUME * sine_table[(int)phase[n]]);
            phase[n] += phase_inc[n];
            if (phase[n] >= TABLE_SIZE) phase[n] -= TABLE_SIZE;
        }

        if (wav_trigger) { wav_trigger = 0; wav_pos = 0; wav_playing = 1; }
        if (wav_playing) {
            size_t i0 = (size_t)wav_pos;
            if (i0 + 1 >= wav.frames) {
                wav_playing = 0;                         // finished (or no file loaded)
            } else {
                double frac = wav_pos - i0;
                acc += (long long)((wav.data[i0] * (1.0 - frac) + wav.data[i0 + 1] * frac) * WAV_GAIN);
                wav_pos += wav_step;
                wav_index = (size_t)wav_pos;
            }
        }

        if (acc >  MAX_VOLUME) acc =  MAX_VOLUME;
        if (acc < -MAX_VOLUME) acc = -MAX_VOLUME;
        Audio_Write_To_Buffer((int)acc);
    }
}

void *video_thread(void *arg)
{
    set_processor_affinity(0);
    int fd = *(int *)arg;
    char buf[video_BYTES + 1], cmd[64];
    int res_x, res_y;

    ssize_t got = read(fd, buf, video_BYTES);
    buf[got > 0 ? got : 0] = '\0';
    sscanf(buf, "%3d %3d", &res_x, &res_y);

    int mid = res_y / 2, amp = res_y / 2 - 4;
    unsigned int last_m = ~0u;
    int last_playing = -1;

    while (1)
    {
        unsigned int m = keys_played;
        int playing = wav_playing;
        size_t base = wav_index;

        if (m != last_m || playing || playing != last_playing)
        {
            last_m = m;
            last_playing = playing;

            double peak = __builtin_popcount(m) / 16.0 + (playing ? WAV_LEVEL : 0.0);
            double wav_per_col = (double)wav.rate * WINDOW_SEC / res_x;
            int prev_y = mid;

            write(fd, "clear", 5);
            int x;
            for (x = 0; x < res_x; x++)
            {
                double v = 0.0;
                if (peak > 0.0) {
                    double t = WINDOW_SEC * x / res_x;
                    unsigned int k;
                    for (k = m; k; k &= k - 1) {
                        int n = __builtin_ctz(k);
                        v += sine_table[(int)(t * note_freq[n] * TABLE_SIZE) & (TABLE_SIZE - 1)] / 16.0;
                    }
                    if (playing) {
                        size_t i = base + (size_t)(x * wav_per_col);
                        if (i < wav.frames) v += wav.data[i] / 32768.0 * WAV_LEVEL;
                    }
                    v /= peak;                           // normalize so |v| <= 1
                }
                int y = mid - (int)(v * amp);

                if (x > 0) {
                    int len = snprintf(cmd, sizeof cmd, "line %d,%d %d,%d %X",
                                       x - 1, prev_y, x, y, 0x07E0);
                    write(fd, cmd, len);
                }
                prev_y = y;
            }
            write(fd, "sync", 4);
        }
        usleep(16500);                                   // ~60 fps cap
    }
}

static int key_to_note(int code)
{
    switch (code) {
        case KEY_Q: return 0;   case KEY_2: return 1;
        case KEY_W: return 2;   case KEY_3: return 3;
        case KEY_E: return 4;   case KEY_R: return 5;
        case KEY_5: return 6;   case KEY_T: return 7;
        case KEY_6: return 8;   case KEY_Y: return 9;
        case KEY_7: return 10;  case KEY_U: return 11;
        case KEY_I: return 12;
        default:    return -1;  // not a piano key
    }
}

// Set the current thread’s affinity to the core specified
int set_processor_affinity(unsigned int core)
{
    cpu_set_t cpuset;
    pthread_t current_thread = pthread_self();
    if (core >= sysconf(_SC_NPROCESSORS_ONLN))
    {
        printf("CPU Core %d does not exist!\n", core);
        return -1;
    }
    // Zero out the cpuset mask
    CPU_ZERO(&cpuset);
    // Set the mask bit for specified core
    CPU_SET(core, &cpuset);
    return pthread_setaffinity_np(current_thread, sizeof(cpu_set_t), &cpuset);
}
