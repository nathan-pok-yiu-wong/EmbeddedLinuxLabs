/*
 * partAdditional.c  --  Lab 9 extension: oscilloscope with a software filter
 *
 * Reads ADC channel 0 as fast as the converter refreshes it, low-pass
 * filters the 1-bit pulse-density signal from signal_generator.c in
 * software, triggers on the filtered signal, draws it on the VGA display,
 * and lets KEY0/KEY1 change the sweep time.
 *
 *   SW0  : trigger edge (1 = rising, 0 = falling)
 *   KEY0 : sweep time +100 ms      KEY1 : sweep time -100 ms
 *
 * Build:  gcc -o scope partAdditional.c -lrt
 * Run as root (needs /dev/mem, and SCHED_FIFO for steady sample timing).
 */

#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64        /* so mmap() can take offsets >= 0x80000000 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sched.h>
#include <time.h>
#include <signal.h>
#include <sys/mman.h>
#include "../include/address_map_arm.h"
#include "../include/defines.h"

#define SCREEN_W  RES_X             /* 320 */
#define SCREEN_H  RES_Y             /* 240 */

/* ------------------------------------------------------------------ */
/* 0. Constants                                                         */
/* ------------------------------------------------------------------ */

/* CARRIER_HZ       - pulse-density rate of the generator (= TICK_HZ in
 *                    signal_generator.c; change both together).
 * FILTER_CARRIERS  - how many carrier periods each boxcar stage spans.
 *                    A window of whole carrier periods sees (almost) the
 *                    same number of bits whichever phase it starts at, so
 *                    the carrier cancels. 10 periods = 1 ms per stage.
 * FILTER_WINDOW    - samples per stage. NOT a constant: it is computed at
 *                    start-up from the measured ADC rate as
 *                    rate * FILTER_CARRIERS / CARRIER_HZ  (see main()).
 * The filter is two boxcars in cascade (a triangular impulse response, ~2 ms
 * long). A simulation of this generator + ADC showed that this gives about
 * 3 px RMS error on a 10-80 Hz sine and ~8% amplitude loss at 160 Hz;
 * longer windows clean up the ripple but flatten 160 Hz.                   */
#define CARRIER_HZ          10000
#define FILTER_CARRIERS     10
#define FILTER_MAX_WINDOW   1024

#define SWEEP_MS_DEFAULT    100
#define SWEEP_MS_MIN        100
#define SWEEP_MS_MAX        1000
#define SWEEP_MS_STEP       100

#define TRIGGER_TIMEOUT_MS  300     /* > 2 periods of the slowest (10 Hz) signal */
#define MIN_PEAK_TO_PEAK    80      /* ADC counts (~0.1 V); below this = "flat" */
#define MEASURE_MS          200
#define ADC_SPIN_LIMIT      200000  /* polls before giving up on one sample */

#define ADC_R_BIT           0x8000
#define ADC_MASK            0x0FFF
#define COLOR_TRACE         0xFFFF
#define COLOR_BG            0x0000

/* ------------------------------------------------------------------ */
/* 1. Global state                                                      */
/* ------------------------------------------------------------------ */

static volatile uint32_t *sw_ptr;
static volatile uint32_t *key_ptr;
static volatile uint32_t *adc_ptr;
static volatile uint16_t *pix_ptr;      /* 320 x 240, 16-bit pixels, row stride 512 halfwords */
static volatile char     *chr_ptr;      /* 80 x 60 character buffer, row stride 128 */

static uint16_t sweep_buf[SCREEN_W];    /* one filtered value per column */
static int sweep_ms = SWEEP_MS_DEFAULT;

static unsigned filter_window = 16;     /* samples per boxcar stage, set in main() */
static uint64_t trigger_ns;             /* time of the trigger (start of the sweep) */
static volatile sig_atomic_t running = 1;

static inline uint64_t now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void on_signal(int sig)
{
	(void)sig;
	running = 0;
}

/* ------------------------------------------------------------------ */
/* 2. Setup and measurements                                            */
/* ------------------------------------------------------------------ */

static void *map_phys(int fd, off_t base, size_t span)
{
	void *p = mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_SHARED, fd, base);
	if (p == MAP_FAILED) {
		fprintf(stderr, "mmap 0x%08lx failed: %s\n", (unsigned long)base, strerror(errno));
		return NULL;
	}
	return p;
}

static int map_peripherals(void)
{
	char *lw;
	int fd = open("/dev/mem", O_RDWR | O_SYNC);

	if (fd < 0) {
		perror("open /dev/mem (are you root?)");
		return -1;
	}
	lw = map_phys(fd, LW_BRIDGE_BASE, LW_BRIDGE_SPAN);
	if (!lw)
		return -1;
	sw_ptr  = (volatile uint32_t *)(lw + SW_BASE);
	key_ptr = (volatile uint32_t *)(lw + KEY_BASE);
	adc_ptr = (volatile uint32_t *)(lw + ADC_BASE);

	/* pixel buffer in FPGA on-chip memory, character buffer on top of it */
	pix_ptr = map_phys(fd, FPGA_ONCHIP_BASE, FPGA_ONCHIP_SPAN + 1);
	chr_ptr = map_phys(fd, FPGA_CHAR_BASE, FPGA_CHAR_SPAN + 1);
	if (!pix_ptr || !chr_ptr)
		return -1;
	return 0;                           /* the mappings stay valid after close() */
}

static void enable_adc_auto_update(void)
{
	adc_ptr[1] = 1;                     /* 0xFF204004: continuous conversion of all channels */
}

static void raise_priority(void)
{
	struct sched_param sp = { .sched_priority = 50 };
	long ncpu = sysconf(_SC_NPROCESSORS_ONLN);

	/* The generator's timer interrupt goes to CPU 0. Run on the other core
	 * so a 10 kHz ISR never interrupts the sampling loop. */
	if (ncpu > 1) {
		cpu_set_t set;
		CPU_ZERO(&set);
		CPU_SET(ncpu - 1, &set);
		if (sched_setaffinity(0, sizeof set, &set) != 0)
			perror("sched_setaffinity (continuing)");
	}
	/* Why: the loop below has to see every ADC refresh and hit the column
	 * deadlines. With normal time-sharing another process can take the CPU
	 * for milliseconds -- many columns' worth -- and the time axis stretches. */
	if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0)
		fprintf(stderr, "warning: SCHED_FIFO refused (%s); continuing with normal "
		        "scheduling, expect timing jitter\n", strerror(errno));
	if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0)  /* no page faults mid-sweep */
		perror("mlockall (continuing)");
}

/* One non-blocking look at channel 0. Reading clears the R bit, so a
 * return of 1 always means a conversion we haven't used before. */
static inline int adc_poll(uint16_t *out)
{
	uint32_t v = adc_ptr[0];
	if (!(v & ADC_R_BIT))
		return 0;
	*out = (uint16_t)(v & ADC_MASK);
	return 1;
}

static double measure_adc_refresh_rate(void)
{
	uint16_t v;
	unsigned long n = 0;
	uint64_t t0 = now_ns(), t1;

	do {
		if (adc_poll(&v))
			n++;
		t1 = now_ns();
	} while (t1 - t0 < (uint64_t)MEASURE_MS * 1000000ull);

	return (double)n * 1e9 / (double)(t1 - t0);
}

/* ------------------------------------------------------------------ */
/* 3. Software low-pass filter                                          */
/* ------------------------------------------------------------------ */

/* Answers to the questions in the template:
 *  - M ADC samples per carrier period still only gives the *bits* in the
 *    window to count: a window of K carrier periods resolves K+1 levels no
 *    matter how large M is. The ADC only has to be fast enough to see each
 *    bit (M >= 3 or so); more levels needs a faster CARRIER_HZ or a longer
 *    window, which costs bandwidth.
 *  - A window of exactly N carrier periods contains exactly N*(bits per
 *    period) bits wherever it starts, so the carrier ripple cancels and only
 *    the (bounded, first-order delta-sigma) quantisation error is left.
 *  - The displayed waveform can change no faster than the filter's
 *    ~2 ms impulse response, i.e. a few hundred Hz of bandwidth.
 */

typedef struct {
	uint16_t buf[FILTER_MAX_WINDOW];
	uint32_t sum;
	unsigned idx;
} boxcar_t;

typedef struct {
	boxcar_t s1, s2;
} filter_t;

static inline uint16_t boxcar_push(boxcar_t *b, unsigned w, uint16_t x)
{
	/* running sum: add the newest value, drop the one leaving the window.
	 * Integer-only, so it never drifts; 4095 * 1024 fits easily in 32 bits. */
	b->sum += (uint32_t)x - b->buf[b->idx];
	b->buf[b->idx] = x;
	if (++b->idx >= w)
		b->idx = 0;
	return (uint16_t)((b->sum + w / 2) / w);        /* rounded average */
}

static void filter_init(filter_t *f)
{
	memset(f, 0, sizeof *f);
}

static uint16_t filter_push(filter_t *f, uint16_t raw_sample)
{
	uint16_t a = boxcar_push(&f->s1, filter_window, raw_sample);
	return boxcar_push(&f->s2, filter_window, a);
}

/* ------------------------------------------------------------------ */
/* 4. Acquisition and trigger                                           */
/* ------------------------------------------------------------------ */

/* Block until the converter has produced a new value, so the same
 * conversion is never used twice. If it never refreshes (auto-update not
 * running) repeat the last good value instead of hanging forever. */
static uint16_t read_adc_ch0(void)
{
	static uint16_t last;
	unsigned spins = ADC_SPIN_LIMIT;
	uint16_t v;

	while (spins--) {
		if (adc_poll(&v)) {
			last = v;
			return v;
		}
	}
	return last;
}

/* Run the filter on fresh samples until its memory (two windows) holds
 * only current data. Needed after the pause for drawing. */
static void filter_prime(filter_t *f)
{
	unsigned i;
	for (i = 0; i < 2 * filter_window + 2; i++)
		filter_push(f, read_adc_ch0());
}

/* Trigger level = midpoint of the signal's min/max, hysteresis = 1/8 of
 * peak-to-peak. They come from what the previous sweep (>= 100 ms, i.e. at
 * least one period of even the 10 Hz signal) or the previous timed-out wait
 * actually saw, so they follow amplitude changes without a calibration step. */
static struct {
	int valid, level, hyst;
} trig;

static void update_levels(int vmin, int vmax)
{
	if (vmax - vmin < MIN_PEAK_TO_PEAK) {
		trig.valid = 0;                 /* flat input: nothing to trigger on */
		return;
	}
	trig.valid = 1;
	trig.level = (vmin + vmax) / 2;
	trig.hyst  = (vmax - vmin) / 8;
}

/* Wait for the filtered signal to cross the trigger level on the edge chosen
 * by SW0. A crossing only counts after the signal has first gone past the
 * hysteresis band on the other side, so ripple around the level can't
 * re-trigger. Returns 0 when triggered (trigger_ns is set), -1 on timeout
 * ("auto" trigger: the caller sweeps anyway, like a real scope). */
static int wait_for_trigger(filter_t *f)
{
	const uint64_t start = now_ns();
	const uint64_t limit = (uint64_t)TRIGGER_TIMEOUT_MS * 1000000ull;
	int armed = 0, was_rising = (int)(*sw_ptr & 1);
	int vmin = 4095, vmax = 0;

	filter_prime(f);

	while (running) {
		int rising = (int)(*sw_ptr & 1);
		int v = filter_push(f, read_adc_ch0());
		uint64_t now = now_ns();

		if (rising != was_rising) {         /* edge select flipped: re-arm */
			was_rising = rising;
			armed = 0;
		}
		if (v < vmin) vmin = v;
		if (v > vmax) vmax = v;

		if (trig.valid) {
			if (rising) {
				if (v <= trig.level - trig.hyst)
					armed = 1;
				else if (armed && v >= trig.level) {
					trigger_ns = now;
					return 0;
				}
			} else {
				if (v >= trig.level + trig.hyst)
					armed = 1;
				else if (armed && v <= trig.level) {
					trigger_ns = now;
					return 0;
				}
			}
		}
		if (now - start > limit) {
			update_levels(vmin, vmax);      /* re-learn, then free-run */
			trigger_ns = now;
			return -1;
		}
	}
	return -1;
}

/* Column i is the filtered value at trigger_ns + i * sweep / SCREEN_W.
 * Pacing: absolute deadlines from clock_gettime. The ADC is polled and
 * filtered continuously (the filter needs every sample), and a column is
 * stored when its deadline has passed.
 *  + no drift: deadlines are computed from the trigger time, not chained;
 *  + if the process is delayed the column still gets the *current* value
 *    and the time axis stays right (a sample-counting loop would stretch);
 *  + works for any sweep time with no timer reconfiguration.
 *  - resolution is one ADC period (~20 us, vs 312 us per column at 100 ms);
 *  - the loop busy-polls, so it needs its own CPU core (see raise_priority).
 * The lab handout's timer_settime()/SIGALRM approach would also work for the
 * unfiltered scope, but a signal handler that has to read the filter state
 * races with the polling loop that updates it, so it isn't used here. */
static void capture_sweep(filter_t *f)
{
	const uint64_t span_ns = (uint64_t)sweep_ms * 1000000ull;
	int i;

	for (i = 0; i < SCREEN_W && running; i++) {
		uint64_t deadline = trigger_ns + span_ns * (uint64_t)i / SCREEN_W;
		uint16_t v;

		do {
			v = filter_push(f, read_adc_ch0());
		} while (now_ns() < deadline);
		sweep_buf[i] = v;
	}
}

/* ------------------------------------------------------------------ */
/* 5. Display                                                           */
/* ------------------------------------------------------------------ */

/* drawn[x] = vertical span of pixels currently lit in column x (lo > hi: none) */
static int16_t drawn_lo[SCREEN_W], drawn_hi[SCREEN_W];

#define PIX(x, y)  pix_ptr[((y) << 9) + (x)]    /* 1024-byte rows = 512 halfwords */

static void clear_screen(void)
{
	int x, y;

	for (y = 0; y < SCREEN_H; y++)
		for (x = 0; x < SCREEN_W; x++)
			PIX(x, y) = COLOR_BG;
	for (x = 0; x < SCREEN_W; x++) {
		drawn_lo[x] = SCREEN_H;
		drawn_hi[x] = -1;
	}
}

static int adc_to_y(uint16_t v)
{
	if (v > 4095)
		v = 4095;
	/* 0 -> bottom row, 4095 (5 V) -> top row; 3.3 V lands ~158 px up */
	return (SCREEN_H - 1) - (int)((uint32_t)v * (SCREEN_H - 1) / 4095);
}

/* Per column: darken only the old pixels the new trace doesn't cover, then
 * light the new span. Neighbouring samples are joined by a vertical span, so
 * edges are drawn as lines. No full-screen clear, so no flicker. */
static void draw_sweep(void)
{
	int x, y, y_prev = adc_to_y(sweep_buf[0]);

	for (x = 0; x < SCREEN_W; x++) {
		int cur = adc_to_y(sweep_buf[x]);
		int lo = cur < y_prev ? cur : y_prev;
		int hi = cur < y_prev ? y_prev : cur;

		for (y = drawn_lo[x]; y <= drawn_hi[x]; y++)
			if (y < lo || y > hi)
				PIX(x, y) = COLOR_BG;
		for (y = lo; y <= hi; y++)
			PIX(x, y) = COLOR_TRACE;
		drawn_lo[x] = (int16_t)lo;
		drawn_hi[x] = (int16_t)hi;
		y_prev = cur;
	}
}

/* One line of text in the character buffer: sweep time, edge, trigger state. */
static void draw_status(int triggered)
{
	static char shown[40];
	char line[40];
	int i;

	snprintf(line, sizeof line, "%4d ms  %-4s  %-4s", sweep_ms,
	         (*sw_ptr & 1) ? "RISE" : "FALL", triggered ? "TRIG" : "AUTO");
	if (strcmp(line, shown) == 0)
		return;
	strcpy(shown, line);
	for (i = 0; i < (int)sizeof line - 1; i++)      /* pad with blanks past the NUL */
		chr_ptr[(1 << 7) + 1 + i] = (i < (int)strlen(line)) ? line[i] : ' ';
}

/* ------------------------------------------------------------------ */
/* 6. Sweep-time control (Part IV)                                      */
/* ------------------------------------------------------------------ */

/* The Edgecapture register latches presses, so a key pressed while a sweep
 * is being captured/drawn is not missed. The sweep time is read fresh at the
 * start of every sweep, so column pacing follows it automatically; the
 * filter does not change (its window is tied to the carrier, not the sweep). */
static void handle_keys(void)
{
	uint32_t edges = key_ptr[3] & 0x3;      /* Edgecapture = KEY_BASE + 0xC */

	if (!edges)
		return;
	key_ptr[3] = edges;                     /* write 1s to clear what we handled */
	if (edges & 0x1)
		sweep_ms += SWEEP_MS_STEP;
	if (edges & 0x2)
		sweep_ms -= SWEEP_MS_STEP;
	if (sweep_ms > SWEEP_MS_MAX)
		sweep_ms = SWEEP_MS_MAX;
	if (sweep_ms < SWEEP_MS_MIN)
		sweep_ms = SWEEP_MS_MIN;
}

/* ------------------------------------------------------------------ */
/* 7. Main                                                              */
/* ------------------------------------------------------------------ */

static void update_levels_from_sweep(void)
{
	int i, vmin = 4095, vmax = 0;

	for (i = 0; i < SCREEN_W; i++) {
		if (sweep_buf[i] < vmin) vmin = sweep_buf[i];
		if (sweep_buf[i] > vmax) vmax = sweep_buf[i];
	}
	update_levels(vmin, vmax);
}

int main(void)
{
	static filter_t filt;                   /* ~4 KB, keep it off the stack */
	double rate;
	int i, triggered;

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);

	if (map_peripherals() != 0) {
		fprintf(stderr, "failed to map peripherals\n");
		return 1;
	}
	enable_adc_auto_update();
	raise_priority();

	rate = measure_adc_refresh_rate();
	if (rate < 1000.0) {
		fprintf(stderr, "ADC refresh rate measured as %.0f/s: auto-update doesn't seem to be "
		        "running. Is the DE1-SoC Computer loaded?\n", rate);
		rate = 20000.0;                 /* limp along on a guess */
	}
	{
		double w = rate * FILTER_CARRIERS / CARRIER_HZ + 0.5;
		filter_window = (unsigned)(w < 2 ? 2 : (w > FILTER_MAX_WINDOW ? FILTER_MAX_WINDOW : w));
	}
	printf("ADC refreshes %.0f samples/s = %.1f samples per %d Hz carrier period\n",
	       rate, rate / CARRIER_HZ, CARRIER_HZ);
	printf("filter: 2 boxcar stages x %u samples (%.2f ms each)\n",
	       filter_window, 1000.0 * filter_window / rate);
	if (rate / CARRIER_HZ < 3.0)
		fprintf(stderr, "warning: fewer than 3 ADC samples per carrier period; the "
		        "bit stream is under-sampled. Lower CARRIER_HZ/TICK_HZ.\n");

	filter_init(&filt);
	clear_screen();
	for (i = 0; i < 80; i++)                /* wipe any old text */
		chr_ptr[(1 << 7) + i] = ' ';

	while (running) {
		handle_keys();
		triggered = (wait_for_trigger(&filt) == 0);
		if (!running)
			break;
		capture_sweep(&filt);
		if (!running)
			break;
		update_levels_from_sweep();
		draw_sweep();
		draw_status(triggered);
	}

	clear_screen();
	for (i = 0; i < 80; i++)
		chr_ptr[(1 << 7) + i] = ' ';
	return 0;
}
