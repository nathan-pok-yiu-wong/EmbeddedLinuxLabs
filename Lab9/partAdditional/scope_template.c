/*
 * scope_template.c  --  TEMPLATE ONLY (Lab 9 Parts III/IV + software filter)
 *
 * Goal: read the ADC fast, low-pass filter the raw PWM / pulse-density
 * samples in software, trigger on the filtered signal, draw it on VGA, and
 * let KEY0/KEY1 change the sweep time. Every "TODO" is yours to implement.
 *
 * Build:  gcc -o scope scope_template.c -lrt
 *
 * Suggested order of work:
 *   1. Map the peripherals and read raw ADC values (Part I code).
 *   2. Measure how fast the ADC actually refreshes (section 2).
 *   3. Implement the filter and print filtered values to the terminal.
 *   4. Add the trigger, then the sweep buffer and drawing.
 *   5. Add sweep-time control (Part IV).
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sched.h>
#include <time.h>
#include <signal.h>
#include <sys/mman.h>

/* ------------------------------------------------------------------ */
/* 0. Constants                                                         */
/* ------------------------------------------------------------------ */

#define LW_BRIDGE_BASE   0xFF200000
#define LW_BRIDGE_SPAN   0x00005000
#define SW_OFFSET        0x00040
#define KEY_OFFSET       0x00050
#define ADC_OFFSET       0x04000   /* ch0 at +0x0, auto-update at +0x4 */

#define SCREEN_W         320
#define SCREEN_H         240

/* TODO: decide and justify these (see questions in section 3):
 *   CARRIER_HZ        - PWM / pulse-density rate your generator produces
 *   FILTER_WINDOW     - number of ADC samples averaged per output point
 *   SWEEP_MS_DEFAULT  - 100 ms to start, changed by KEY0/KEY1
 */
#define CARRIER_HZ        0   /* TODO */
#define FILTER_WINDOW     1   /* TODO */
#define SWEEP_MS_DEFAULT  100

/* ------------------------------------------------------------------ */
/* 1. Global state                                                      */
/* ------------------------------------------------------------------ */

static volatile uint32_t *sw_ptr;
static volatile uint32_t *key_ptr;
static volatile uint32_t *adc_ptr;

static uint16_t sweep_buf[SCREEN_W];   /* one filtered value per column */
static int sweep_ms = SWEEP_MS_DEFAULT;

/* ------------------------------------------------------------------ */
/* 2. Setup and measurements                                            */
/* ------------------------------------------------------------------ */

static int map_peripherals(void)
{
	/* TODO: open /dev/mem, mmap the lightweight bridge, set the pointers
	 * above. (VGA pixel buffer: reuse what you did for the previous labs.)
	 * Return 0 on success, -1 on failure. */
	return -1;
}

static void enable_adc_auto_update(void)
{
	/* TODO: write 1 to the auto-update control register. */
}

static void raise_priority(void)
{
	/* TODO: ask for SCHED_FIFO real-time scheduling (and consider what
	 * happens if you aren't allowed to). Why does this matter for a
	 * tight sampling loop? */
}

static double measure_adc_refresh_rate(void)
{
	/* TODO: the R bit of a channel register is 1 when the channel was
	 * refreshed and 0 once it's read. Poll it for a fixed time
	 * (clock_gettime) and count how many refreshes you see per second.
	 * Return samples/second. Use this number to choose CARRIER_HZ and
	 * FILTER_WINDOW. */
	return 0.0;
}

/* ------------------------------------------------------------------ */
/* 3. Software low-pass filter                                          */
/* ------------------------------------------------------------------ */

/* Questions to answer before implementing:
 *  - If the ADC gives M samples per carrier period, how many levels can
 *    you possibly resolve per window? What does that mean for CARRIER_HZ?
 *  - Why is a window of exactly one carrier period (or a multiple of it)
 *    special?
 *  - What limits how fast the *displayed* waveform can change?
 */

typedef struct {
	/* TODO: whatever state your filter needs (running sum, ring buffer,
	 * IIR accumulator, ...). */
	int placeholder;
} filter_t;

static void filter_init(filter_t *f)
{
	/* TODO */
	(void)f;
}

static uint16_t filter_push(filter_t *f, uint16_t raw_sample)
{
	/* TODO: feed one raw ADC sample, return the current filtered value.
	 * Choose: boxcar over FILTER_WINDOW samples, exponential IIR, or a
	 * cascade. Mind overflow/rounding in your arithmetic. */
	(void)f;
	return raw_sample;
}

/* ------------------------------------------------------------------ */
/* 4. Acquisition and trigger                                           */
/* ------------------------------------------------------------------ */

static uint16_t read_adc_ch0(void)
{
	/* TODO: read ch0, mask to 12 bits. (Optionally wait for the R bit so
	 * you never use the same conversion twice.) */
	return 0;
}

static int wait_for_trigger(filter_t *f)
{
	/* TODO: the square-wave edge trigger from Part III won't work on a
	 * sine/saw. Instead:
	 *   - choose a threshold level (fixed? midpoint of recent min/max?)
	 *   - add hysteresis so noise doesn't re-trigger
	 *   - SW0 selects rising (1) vs falling (0)
	 * Decide what to do if no trigger ever arrives (timeout?).
	 * Return 0 when triggered, -1 on timeout. */
	(void)f;
	return -1;
}

static void capture_sweep(filter_t *f)
{
	/* TODO: fill sweep_buf[0..SCREEN_W-1]. Each column spans
	 * (sweep_ms / SCREEN_W) milliseconds, and may contain MANY raw ADC
	 * samples. How do you pace columns - clock_gettime, sample counting,
	 * or the timer API from the lab handout? What are the trade-offs? */
	(void)f;
}

/* ------------------------------------------------------------------ */
/* 5. Display                                                           */
/* ------------------------------------------------------------------ */

static void clear_screen(void)
{
	/* TODO */
}

static void draw_sweep(void)
{
	/* TODO: map 0..4095 (0-5 V) onto SCREEN_H pixels, y=0 is the TOP.
	 * Erase the previous trace before drawing the new one. Consider
	 * double buffering or only erasing the old trace's pixels to avoid
	 * flicker. */
}

/* ------------------------------------------------------------------ */
/* 6. Sweep-time control (Part IV)                                      */
/* ------------------------------------------------------------------ */

static void handle_keys(void)
{
	/* TODO: use the Edgecapture register: KEY0 -> +100 ms, KEY1 -> -100 ms.
	 * Clamp to sensible limits and clear the edge bits you handled.
	 * What should happen to FILTER_WINDOW / column pacing when the sweep
	 * time changes? */
}

/* ------------------------------------------------------------------ */
/* 7. Main                                                              */
/* ------------------------------------------------------------------ */

int main(void)
{
	filter_t filt;

	if (map_peripherals() != 0) {
		fprintf(stderr, "failed to map peripherals\n");
		return 1;
	}
	enable_adc_auto_update();
	raise_priority();
	filter_init(&filt);

	/* Optional bring-up helpers: print measure_adc_refresh_rate(), or
	 * print filtered values to the terminal before drawing anything. */

	while (1) {
		handle_keys();
		if (wait_for_trigger(&filt) == 0) {
			capture_sweep(&filt);
			clear_screen();
			draw_sweep();
		}
	}
	return 0;
}
