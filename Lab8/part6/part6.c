#define _GNU_SOURCE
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
#include "defines.h"
#include "physical.h"

/**  your part 6 user code here  **/

// Define constants that were also in audio.h since we need them here
#define SAMPLING_RATE 8000
#define MAX_VOLUME 0x7FFFFFFF        // NOTE: make sure this matches the value in your audio.h

// Piano-style envelope: while a key is held the note decays exponentially,
// and when it is released it dies away quickly (instead of cutting off with a click)
#define DECAY_SEC   1.5             // time constant while held (amplitude falls to ~37% every DECAY_SEC; ~10 s to inaudible)
#define RELEASE_SEC 0.08            // time constant after release
#define ENV_FLOOR   0.001f          // below this (-60 dB) the note is treated as silent

static int key_to_note(int code);
void *audio_thread(void *arg);
void *video_thread(void *arg);
int  rec_init(void);
void rec_tick(void);
void rec_on_key(int note, int pressed);
int set_processor_affinity(unsigned int core);

// Audio character-driver helpers (defined at the bottom of the file)
static void audio_drv_init(void);
static void audio_drv_wait(void);
static void audio_drv_write(int sample);

#define VOLUME (MAX_VOLUME >> 4)    // If note is '1', then volume is max volume / 16 (this ensures sum of all 13 will not exceed max)
#define video_BYTES 8               // number of characters to read from /dev/video
#define NUM_NOTES 13
#define WINDOW_SEC 0.015            // Fixed time window for audio visualization, with 320 col should result in ~4 cycles of middle C
#define WAVE_COLOR 0x07E0           // green
#define GREY 0xC618                 // grey
#define MAX_EVENTS     4096
#define SW_START_HSEC  (59*6000 + 59*100 + 99)   /* 59:59:99 in 1/100 s */
#define KEY_RELEASED 0
#define KEY_PRESSED 1
#define HEX_BLANK "000000"

// Using a pre-compputed sine table for better compute efficency (only compute sin() once and then reference a table)
#define TABLE_SIZE 4096
static float  sine_table[TABLE_SIZE];     // one cycle, filled once at startup
static double phase[NUM_NOTES];           // current position in table
static double phase_inc[NUM_NOTES];       // table entries per sample

// The frequencies of the notes (C, C#/Db, D, D#/Eb, E, F, F#/Gb, G, G#/Ab, A, a#/Bb, B, C)
static double note_freq[NUM_NOTES] = {261.626, 277.183, 293.665, 311.127, 329.628, 349.228,
    369.994, 391.995, 415.305, 440.000, 466.164, 493.883, 523.251};

// Struct to store note event
typedef struct {
    unsigned int t;
    unsigned char note;
    unsigned char pressed;
} note_event_t;

// Track the state of the player
// We need a state machine in order to do recording and playing in the same thread
typedef enum {ST_IDLE, ST_RECORDING, ST_PLAYING} rec_state_t;

note_event_t rec_buf[MAX_EVENTS]; // Max number of recorded notes is 4096
int rec_count = 0, play_idx = 0; // Keep count of recorded notes
rec_state_t rec_state = ST_IDLE; // Initial state

int fd_sw = -1, fd_keys = -1, fd_led = -1, fd_hex = -1;
int prev_keys = 0;
unsigned int last_shown = ~0u;

static int fd_audio = -1; // Audio is now accessed through /dev/IntelFPGAUP/audio, not a mapped pointer
volatile unsigned int keys_played = 0b0000000000000;    // 13 keys, each represented by one bit, 1 = on, 0 = off

sem_t mutex;    // Mutex to control access to updating key presses

int main(int argc, char *argv[])
{
    set_processor_affinity(0);

    // NOTE: fd_audio is the global above; do NOT redeclare it here or it will shadow the global
    int fd_key = -1, fd_video = -1, event_size = sizeof(struct input_event);
    int err;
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

    // Open audio character device driver
    if ((fd_audio = open("/dev/IntelFPGAUP/audio", O_RDWR)) == -1) {
        printf("Error opening /dev/IntelFPGAUP/audio: %s\n", strerror(errno));
        return -1;
    }
    audio_drv_init();

    // Initialize and open all the required devices for recording
    // (rec_init prints its own error message on failure)
    if (rec_init() == -1)
        return -1;

    // Blank the HEX displays at startup
    write(fd_hex, HEX_BLANK, strlen(HEX_BLANK));
    last_shown = ~0u;

    // init tables for note compute
    int i, n;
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
        // Record the newly pressed key
        rec_tick();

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
                // If we are playing the recording, ignore key presses from keyboard
                if (rec_state == ST_PLAYING) continue;

                if      (ev.value == KEY_PRESSED)
                {
                    keys_played |=  (1u << note);
                    rec_on_key(note, KEY_PRESSED);
                }

                else if (ev.value == KEY_RELEASED)
                {
                    keys_played &= ~(1u << note);
                    rec_on_key(note, KEY_RELEASED);
                }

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
            // Wait for buffer
            audio_drv_wait();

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
            // Write to buffer (BOTH LEFT AND RIGHT CHANNELS)
            audio_drv_write(sample);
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
                        int n = __builtin_ctz(i);   // lowest set bit = next active note
                        sum += sine_table[(int)(t * note_freq[n] * TABLE_SIZE) & (TABLE_SIZE - 1)];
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

static unsigned int sw_read_hsec(void)          /* driver returns "MM:SS:DD" */
{
    static unsigned int last_hsec = 0;          // fallback if a read fails
    char buf[32];
    int mm, ss, dd, r, tries;

    for (tries = 0; tries < 3; tries++) {
        memset(buf, 0, sizeof(buf));
        lseek(fd_sw, 0, SEEK_SET);
        r = read(fd_sw, buf, sizeof(buf) - 1);
        if (r > 0 && sscanf(buf, "%d:%d:%d", &mm, &ss, &dd) == 3) {
            last_hsec = mm * 6000 + ss * 100 + dd;
            break;                              // good read
        }
        // r == 0 was the EOF read; loop and read again for real data
    }
    return last_hsec;
}

static void sw_load_start(void)
{
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "59:59:99");
    write(fd_sw, buf, n);
}

static unsigned int elapsed_hsec(void)          /* stopwatch counts down */
{
    return SW_START_HSEC - sw_read_hsec();
}

static int read_keys(void)                      /* KEY driver returns hex digit(s) */
{
    char buf[16] = {0};
    lseek(fd_keys, 0, SEEK_SET);
    if (read(fd_keys, buf, sizeof(buf) - 1) <= 0) return prev_keys;
    return (int)strtol(buf, NULL, 16);
}

static void set_led(int mask)
{
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%x", mask);
    write(fd_led, buf, n);
}

static void show_hex(unsigned int hs)           /* MMSSDD on HEX5..HEX0 */
{
    if (hs == last_shown) return;
    last_shown = hs;
    char buf[16];
    int n = snprintf(buf, sizeof(buf), "%02u%02u%02u",
                     (hs / 6000) % 100, (hs / 100) % 60, hs % 100);
    write(fd_hex, buf, n);
}

static void apply_note(int note, int pressed)
{
    sem_wait(&mutex);
    if (pressed) keys_played |=  (1u << note);
    else         keys_played &= ~(1u << note);
    sem_post(&mutex);
}

static void log_event(int note, int pressed)
{
    if (rec_count >= MAX_EVENTS) return;
    rec_buf[rec_count].t       = elapsed_hsec();
    rec_buf[rec_count].note    = note;
    rec_buf[rec_count].pressed = pressed;
    rec_count++;
}

/* call from the keyboard handler whenever a piano key changes state */
void rec_on_key(int note, int pressed)
{
    if (rec_state == ST_RECORDING) log_event(note, pressed);
}

static void start_record(void)
{
    rec_count = 0;
    sw_load_start();
    rec_state = ST_RECORDING;
    set_led(0x1);
}

static void stop_record(void)
{
    int n;
    for (n = 0; n < NUM_NOTES; n++)          /* close any notes still held */
        if (keys_played & (1u << n)) log_event(n, 0);
    rec_state = ST_IDLE;
    set_led(0x0);
}

static void start_playback(void)
{
    if (rec_count == 0) return;
    sem_wait(&mutex); keys_played = 0; sem_post(&mutex);
    play_idx = 0;
    sw_load_start();
    rec_state = ST_PLAYING;
    write(fd_hex, HEX_BLANK, strlen(HEX_BLANK));
    last_shown = ~0u;
    set_led(0x2);
}

static void stop_playback(void)
{
    sem_wait(&mutex); keys_played = 0; sem_post(&mutex);
    rec_state = ST_IDLE;
    set_led(0x0);
}

/* call once per main-loop iteration */
void rec_tick(void)
{
    int keys = read_keys();
    int edge = keys & ~prev_keys;                /* newly pressed buttons */
    prev_keys = keys;

    if (edge & 0x1) {                            /* KEY0: toggle record */
        if (rec_state == ST_IDLE)           start_record();
        else if (rec_state == ST_RECORDING) stop_record();
    }
    if ((edge & 0x2) && rec_state == ST_IDLE)    /* KEY1: playback */
        start_playback();

    if (rec_state != ST_IDLE) {

        unsigned int now = elapsed_hsec();
        if (rec_state == ST_RECORDING)
        {
            show_hex(now);                       // only show the time while recording
        }

        if (rec_state == ST_PLAYING) {
            while (play_idx < rec_count && rec_buf[play_idx].t <= now) {
                apply_note(rec_buf[play_idx].note, rec_buf[play_idx].pressed);
                play_idx++;
            }
            if (play_idx >= rec_count) stop_playback();
        }
    }
}

int rec_init(void)
{
    if ((fd_sw = open("/dev/stopwatch", O_RDWR)) == -1) {
        printf("Could not open /dev/stopwatch: %s\n", strerror(errno));
        return -1;
    }
    if ((fd_keys = open("/dev/IntelFPGAUP/KEY", O_RDONLY)) == -1) {
        printf("Could not open /dev/IntelFPGAUP/KEY: %s\n", strerror(errno));
        return -1;
    }
    if ((fd_led = open("/dev/IntelFPGAUP/LEDR", O_WRONLY)) == -1) {
        printf("Could not open /dev/IntelFPGAUP/LEDR: %s\n", strerror(errno));
        return -1;
    }
    if ((fd_hex = open("/dev/IntelFPGAUP/HEX", O_WRONLY)) == -1) {
        printf("Could not open /dev/IntelFPGAUP/HEX: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

static void audio_drv_init(void) { write(fd_audio, "init", 4); }     // clear FIFOs

static void audio_drv_wait(void) { write(fd_audio, "waitw", 5); }   // block until write FIFO has space

static void audio_drv_write(int sample)
{
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "left %d", sample);
    write(fd_audio, buf, n);
    n = snprintf(buf, sizeof(buf), "right %d", sample);
    write(fd_audio, buf, n);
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
