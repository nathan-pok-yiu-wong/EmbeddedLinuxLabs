#include <stdio.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include "../include/address_map_arm.h"
#include "../include/physical.h"
#include "../include/defines.h"
#include <fcntl.h>
#include <unistd.h> // For write
#include <string.h> // for strerror

// Not sure why these two headers were included in the template
// #include "video.h"
// #include "SW.h"
// #include "KEY.h"

/*
    To detect the trigger, we have to set the midpoint of the JP1 pin, which is at 3.3V. So half of 3.3V is 1.65V.
    Range of value is 4095 * 1.65V / 5V = 1351
*/
#define TRIGGER_LEVEL 1351

// In milliseconds
#define MIN_SWEEP_PERIOD 100
#define MAX_SWEEP_PERIOD 1000
#define SWEEP_INCREMENT 100

/** timer data structures **/
struct itimerspec interval_timer_start = {
    .it_interval = {.tv_sec=0,.tv_nsec=SAMPLING_PERIOD_NS},
    .it_value = {.tv_sec=0,.tv_nsec=SAMPLING_PERIOD_NS}};

struct itimerspec interval_timer_stop  = {
    .it_interval = {.tv_sec=0,.tv_nsec=0},
    .it_value = {.tv_sec=0,.tv_nsec=0}};

volatile unsigned int *adc_ptr;
volatile unsigned int *sw_ptr;
volatile unsigned int *key_ptr;
volatile unsigned int samples[NUM_SAMPLES];
volatile int sample_idx = 0;
volatile sig_atomic_t sweep_done = 0;
volatile sig_atomic_t stop = 0;

int sweep_time = MIN_SWEEP_PERIOD;

void catchSIGINT(int signum) { stop = 1; }

timer_t interval_timer_id;
/** timeout handler **/

// Recompute the timer period from the current sweep time
static void update_sampling_period(void) {
    // Change from milliseconds to nanoseconds, and then divide by number of samples (320)
    long period_ns = (long)sweep_time * 1000000L / NUM_SAMPLES;
    interval_timer_start.it_interval.tv_sec  = period_ns / 1000000000L;
    interval_timer_start.it_interval.tv_nsec = period_ns % 1000000000L;
    interval_timer_start.it_value = interval_timer_start.it_interval;
}

static void check_keys(void) {
    unsigned int edge = *(key_ptr + 3);        // Edgecapture register (offset 0xC)

    if ((edge & 0x1) && (sweep_time < 1000)) sweep_time += SWEEP_INCREMENT; // KEY0: increment sweep period
    if ((edge & 0x2) && (sweep_time > 100)) sweep_time -= SWEEP_INCREMENT; // KEY1: decrement sweep period

    if (edge & 0x3) {
        *(key_ptr + 3) = edge;                 // write 1s to clear the bits we handled
        update_sampling_period();
    }
}

void timeout_handler(int signo) {

    /** please complete this function **/
    // Grab one ADC sample, and put it in the next array index
    samples[sample_idx] = *adc_ptr & 0xFFF;
    sample_idx++;
    
    // Once we've gotten a max number of samples (320 for X resolution)
    if (sample_idx >= NUM_SAMPLES)
    {
        // turn off timer
        timer_settime(interval_timer_id, 0, &interval_timer_stop, NULL);
        sweep_done = 1;
    }
}

static void video_cmd(int vfd, const char *fmt, int a, int b, int c, int d, int color) {
    char buf[64];
    int n = snprintf(buf, sizeof(buf), fmt, a, b, c, d, color);
    write(vfd, buf, n);
}

static int sample_to_y(unsigned int s) {
    return (RES_Y - 1) - ((int)s * (RES_Y - 1)) / 4095;   // y grows downward
}

static void plot_sweep(int vfd) {
    int x;
    write(vfd, "clear", 5);                       // clears the back buffer
    for (x = 1; x < NUM_SAMPLES; x++)
        video_cmd(vfd, "line %d,%d %d,%d %X",
                  x - 1, sample_to_y(samples[x - 1]),
                  x,     sample_to_y(samples[x]), 0x07E0); // 0x07E0 IS GREEN
    write(vfd, "sync", 4);                        // swap buffers so the new frame appears
}


int main(void)
{

    int fd_adc = -1, fd_video = -1;        // used to open /dev/mem for access to physical addresses
    void *LW_virtual;   // used to map physical addresses for the light-weight bridge
    unsigned int prev, cur;
    int rising, triggered;

    // map the lightweight bridge for the ADC and the switches
    if ((fd_adc = open_physical(fd_adc)) == -1) return -1;
    if ((LW_virtual = map_physical(fd_adc, LW_BRIDGE_BASE, LW_BRIDGE_SPAN)) == NULL) return -1;
    adc_ptr = (unsigned int *)(LW_virtual + ADC_BASE);
    sw_ptr  = (unsigned int *)(LW_virtual + SW_BASE);
    key_ptr = (unsigned int *) (LW_virtual + KEY_BASE);

    *(adc_ptr + 1) = 1;                           // ADC auto-update on

    *(key_ptr + 3) = 0xF;          // clear any stale edge bits
    update_sampling_period();

    if ((fd_video = open("/dev/IntelFPGAUP/video", O_RDWR)) == -1) {
        printf("Error opening /dev/IntelFPGAUP/video: %s\n", strerror(errno));
        return -1;
    }

    // set up signal handling (shorter version shown in lecture)
    signal(SIGALRM, timeout_handler);
    
    // ctrl + c signal handling
    signal(SIGINT, catchSIGINT);

    // Create a monotonically increasing timer
    timer_create (CLOCK_MONOTONIC, NULL, &interval_timer_id);

    prev = *adc_ptr & 0xFFF;
   // continuously read channel 0
    while (!stop) {
        check_keys();
        rising = *sw_ptr & 0x1;                   // SW0: 1 = rising, 0 = falling
        cur = *adc_ptr & 0xFFF;

        // Top equality is for rising edge
        // Bottom equality is for falling edge
        triggered = rising ? (prev <  TRIGGER_LEVEL && cur >= TRIGGER_LEVEL)
                           : (prev >= TRIGGER_LEVEL && cur <  TRIGGER_LEVEL);

        prev = cur;
        if (!triggered) continue; // Skip this loop if there has not been a trigger


        samples[0]  = cur;                            // the triggering sample is x = 0
        sample_idx  = 1;
        sweep_done  = 0;
        timer_settime(interval_timer_id, 0, &interval_timer_start, NULL);

        while (!sweep_done && !stop)
            ;                                         // handler fills samples[]

        if (sweep_done) {
            plot_sweep(fd_video);
            prev = *adc_ptr & 0xFFF;                  // re-arm with a fresh reference
        }

    }
    timer_settime(interval_timer_id, 0, &interval_timer_stop, NULL);
    timer_delete(interval_timer_id);
    unmap_physical(LW_virtual, LW_BRIDGE_SPAN);
    close_physical(fd_adc);
    return 0;
}
