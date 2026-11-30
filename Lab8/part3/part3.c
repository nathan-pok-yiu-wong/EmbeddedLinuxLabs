#define _GNU_SOURCE
#include <sched.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <signal.h>
#include <time.h>
#include <math.h>
#include <linux/input.h>
#include <pthread.h>
#include <semaphore.h>
#include "address_map_arm.h"
#include "audio.h"
#include "defines.h"
#include "physical.h"

/**  your part 3 user code here  **/

// If note is '1', then volume is max volume / 16 (this ensures sum of all 13 will not exceed max)
#define VOLUME (MAX_VOLUME >> 4)
#define NUM_NOTES 13
#define KEY_PRESSED 1
#define KEY_RELEASED 0

static int key_to_note(int code);
void *audio_thread(void *arg);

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
    sem_init(&mutex, 0, 1);

    struct input_event ev;

    int fd_key = -1, fd_audio = -1, event_size = sizeof(struct input_event);
    void *LW_virtual;
    int err, i, n;
    pthread_t tid;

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
    if ((err = pthread_create(&tid, NULL, &audio_thread, NULL)) != 0)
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

    pthread_cancel(tid);
    pthread_join(tid, NULL);

    return 0;
}

void *audio_thread(void *arg)
{
    unsigned int m;
    int sample, i;

    while(1)
    {
        for (i = 0; i < SAMPLING_RATE; i++)
        {
            // audio thread, per sample
            Audio_Wait_For_Buffer_Space();

            sem_wait(&mutex);
            m = keys_played;             // fresh snapshot each sample
            sem_post(&mutex);

            sample = 0;
            while (m) {
                int n = __builtin_ctz(m);             // lowest set bit = next active note
                m &= m - 1;                           // clear it
                sample += (int)(VOLUME * sine_table[(int)phase[n]]);
                phase[n] += phase_inc[n];
                if (phase[n] >= TABLE_SIZE) phase[n] -= TABLE_SIZE;
            }
            Audio_Write_To_Buffer(sample);;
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
