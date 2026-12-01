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
#include <semaphore.h>
#include <errno.h>
#include "address_map_arm.h"
#include "audio.h"
#include "defines.h"
#include "physical.h"

/**  your part 4 user code here  **/

#define VOLUME (MAX_VOLUME >> 4)    // If note is '1', then volume is max volume / 16 (this ensures sum of all 13 will not exceed max)
#define video_BYTES 8               // number of characters to read from /dev/video
#define NUM_NOTES 13
#define WINDOW_SEC 0.015            // Fixed time window for audio visualization, with 320 col should result in ~4 cycles of middle C
#define WAVE_COLOR 0x07E0           // green
#define GREY 0xC618                 // grey
#define KEY_PRESSED 1
#define KEY_RELEASED 0

// Piano-style envelope: while a key is held the note decays exponentially,
// and when it is released it dies away quickly (instead of cutting off with a click)
#define DECAY_SEC   1.5             // time constant while held (amplitude falls to ~37% every DECAY_SEC; ~10 s to inaudible)
#define RELEASE_SEC 0.08            // time constant after release
#define ENV_FLOOR   0.001f          // below this (-60 dB) the note is treated as silent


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

sem_t mutex;    // Mutex to control access to updating key presses

int main(int argc, char *argv[])
{
    set_processor_affinity(0);
    int fd_key = -1, fd_audio = -1, fd_video, event_size = sizeof(struct input_event);
    void *LW_virtual;
    int err, i, n;
    pthread_t tid_audio, tid_video;

    struct input_event ev;

    sem_init(&mutex, 0, 1);

    // Get keyboard dev
    if (argv[1] == NULL)
    {
        printf("Specify the path to the keyboard device ex. /dev/input/by-id/<KEYBOARD-ID>");
        return -1;
    }

    // Open keyboard device
    if ((fd_key = open (argv[1], O_RDONLY | O_NONBLOCK)) == -1)
    {
        printf("Could not open %s\n", argv[1]);
        return -1;
    }

    // Open video device
    if ((fd_video = open("/dev/IntelFPGAUP/video", O_RDWR)) == -1) {
        printf("Error opening /dev/IntelFPGAUP/video: %s\n", strerror(errno));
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

        if (ev.type == EV_KEY) {
            int note = key_to_note(ev.code);
            if (note >= 0) {
                if      (ev.value == KEY_PRESSED)   keys_played |=  (1u << note);
                else if (ev.value == KEY_RELEASED)  keys_played &= ~(1u << note);
                // ev.value == 2 is auto-repeat; ignoring it is correct
            }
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

    unsigned int held, prev_held = 0, new_press, m, sounding = 0;
    int sample, i;
    float env[NUM_NOTES] = {0};     // current amplitude of each note, 0.0 .. 1.0

    // Per-sample multipliers: env *= factor each sample gives exp(-t / time_constant)
    const float decay_mul   = (float)exp(-1.0 / (SAMPLING_RATE * DECAY_SEC));
    const float release_mul = (float)exp(-1.0 / (SAMPLING_RATE * RELEASE_SEC));

    while(1)
    {
        for (i = 0; i < SAMPLING_RATE; i++)
        {
            // audio thread, per sample
            Audio_Wait_For_Buffer_Space();

            sem_wait(&mutex);
            held = keys_played;             // fresh snapshot each sample
            sem_post(&mutex);

            // Keys pressed since the previous sample: play at full vol
            new_press = held & ~prev_held;
            prev_held = held;
            for (m = new_press; m; m &= m - 1)
            {
                int n = __builtin_ctz(m);
                if (env[n] < ENV_FLOOR)
                    phase[n] = 0;        // note was silent: start at a zero crossing (no click)
                env[n] = 1.0f;
                sounding |= 1u << n;
            }

            sample = 0;
            for (m = sounding; m; m &= m - 1)    // held notes AND notes still ringing out after release
            {
                int n = __builtin_ctz(m);
                sample += (int)(VOLUME * env[n] * sine_table[(int)phase[n]]);
                phase[n] += phase_inc[n];
                if (phase[n] >= TABLE_SIZE) phase[n] -= TABLE_SIZE;

                env[n] *= (held & (1u << n)) ? decay_mul : release_mul;
                if (env[n] < ENV_FLOOR)
                {
                    env[n] = 0;
                    sounding &= ~(1u << n);     // fully faded, stop computing it
                }
            }

            Audio_Write_To_Buffer(sample);;
        }
    }
}

void *video_thread(void *arg)
{
    set_processor_affinity(0);
    int fd_video = *(int *)arg;
    char video_buffer[video_BYTES + 1];  // buffer for video char data
    char command[64];
    int screen_x, screen_y, mid, amp, count, prev_y, x, y, len;
    unsigned int last, m, i;
    double t;
    float sum;

    while (read (fd_video, video_buffer, video_BYTES));    // read the video port until EOF
    sscanf (video_buffer, "%3d %3d", &screen_x, &screen_y);

    mid = screen_y / 2, amp = screen_y / 2 - 4;     // 4 px margin, so no clamping needed
    last = ~0u;                            // forces a first draw

    while(1)
    {
        sem_wait(&mutex);
        m = keys_played;             // fresh snapshot each sample
        sem_post(&mutex);

        if (m != last)
        {
            last = m;
            count = __builtin_popcount(m); // Count number of active notes
            prev_y = mid;

            write(fd_video, "clear", 5);
            for (x = 0; x < screen_x; x++)
            {
                y = mid;
                if (count) // If there are any notes to compute
                {
                    t = WINDOW_SEC * x / screen_x;
                    sum = 0;
                    for (i = m; i; i &= i - 1)      // Loop for each component
                    {
                        int n = __builtin_ctz(i);                                                       // lowest set bit = next active note
                        sum += sine_table[(int)(t * note_freq[n] * TABLE_SIZE) & (TABLE_SIZE - 1)];     // Sum of component notes
                    }
                    y = mid - (int)(sum / count * amp);
                }
                if (x > 0)
                {
                    len = snprintf(command, sizeof(command), "line 0,%d %d,%d %X", mid, screen_x - 1, mid, GREY);
                    write(fd_video, command, len);

                    len = snprintf(command, sizeof(command), "line %d,%d %d,%d %X", x - 1, prev_y, x, y, WAVE_COLOR);
                    write(fd_video, command, len);
                }
                prev_y = y;
            }
            write(fd_video, "sync", 4);
        }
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
