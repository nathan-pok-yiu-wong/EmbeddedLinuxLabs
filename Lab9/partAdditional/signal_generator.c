/*
 * signal_generator_template.c  --  TEMPLATE ONLY (Lab 9 extension)
 *
 * Goal: generate sine / sawtooth / triangle / square on JP1 D0 using a
 * 1-bit modulated output (PWM or pulse-density) driven from the FPGA
 * interval timer interrupt. Every "TODO" is yours to implement.
 *
 * Suggested switch use (SW0 is taken by the scope's trigger select in Part III):
 *   SW9-6 : frequency select (same as the lab: 0000 -> 10 Hz ... 1111 -> 160 Hz)
 *   SW5-4 : waveform select  (e.g. 00 sine, 01 saw, 10 triangle, 11 square)
 *
 * Suggested order of work:
 *   1. Get the module loading/unloading cleanly (sections 1, 2, 8).
 *   2. Re-create the Part II square wave with this structure.
 *   3. Add the phase accumulator + one table (sine) and look at it on the scope.
 *   4. Add the other waveforms, then the switch handling and displays.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/types.h>

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Lab 9 extension: multi-waveform generator on JP1 D0");

/* ------------------------------------------------------------------ */
/* 0. Constants                                                         */
/* ------------------------------------------------------------------ */

/* Lightweight HPS-to-FPGA bridge: physical base and offsets taken from the
 * lab handout / DE1-SoC Computer document. TODO: confirm the span to map
 * against the "Using Linux on DE-Series Boards" tutorial. */
#define LW_BRIDGE_BASE   0xFF200000
#define LW_BRIDGE_SPAN   0x00005000

#define LEDR_OFFSET      0x00000
#define HEX3_0_OFFSET    0x00020
#define SW_OFFSET        0x00040
#define JP1_OFFSET       0x00060
#define TIMER_OFFSET     0x02000   /* FPGA interval timer 0 */

#define TIMER_IRQ        72
#define TIMER_CLK_HZ     100000000u

/* TODO: choose these, and write down WHY (see questions below).
 *   TICK_HZ    - how often the ISR runs
 *   TABLE_SIZE - entries per waveform table (power of two is convenient)
 *   PHASE_BITS - width of the phase accumulator
 *   DUTY_MAX   - number of levels the table values span
 * Questions to answer before picking numbers:
 *   - What carrier / interrupt rate can Linux sustain without hurting the
 *     rest of the system?
 *   - How many bits of the phase accumulator select the table index?
 *   - How does the phase step relate to output frequency and TICK_HZ?
 */
#define TICK_HZ          10000 // Needs to be high enough to maintain resolution but low enough to not overload CPU
                               // additional constraint: 100MHz / TICK_HZ needs to divide evenly
#define TABLE_SIZE       256   // 256 results in the index just being the top 8 bits of the phase
#define PHASE_BITS       24
#define DUTY_MAX         255   // 3.3v spans 158 pixels, 2^7 < 158 to 2^8 needed

enum waveform { WAVE_SINE, WAVE_SAW, WAVE_TRIANGLE, WAVE_SQUARE, WAVE_COUNT };

// 7-seg bit patterns for digits 0-9
static const u8 seg7[10] = {0b00111111, 0b00000110, 0b01011011, 0b01001111, 0b01100110,
                 0b01101101, 0b01111101, 0b00000111, 0b01111111, 0b01100111};


/* ------------------------------------------------------------------ */
/* 1. Module state                                                      */
/* ------------------------------------------------------------------ */

static void *LW_virtual;      // used to map physical addresses for the light-weight bridge
volatile int * LEDR_ptr;      // virtual address for the LEDR port
volatile int * SW_ptr;        // virtual address for the SW port
volatile int * HEX3_HEX0_ptr; // virtual pointer to HEX displays
volatile int * HEX5_HEX4_ptr; // virtual pointer to HEX displays
volatile int * GPIO0_ptr;     // virtual address for the GPIO0 port
volatile int * timer_ptr;     // virtual address for the timer

static u32 phase, phase_step;

static enum waveform cur_wave;
static int cur_freq_hz;           /* 10..160, shown on HEX */

/* TODO: state for your modulator (e.g. error accumulator for pulse-density
 * output, or high/low state for a two-interrupt PWM). */

/* ------------------------------------------------------------------ */
/* 2. Waveform tables                                                   */
/* ------------------------------------------------------------------ */

/* No floating point in the kernel, so tables are integers.
 * TODO: fill in, e.g. generate offline (Python/C on your PC) and paste, or
 * build with an integer-only method at module init.
 * Think about: what range should each entry cover (0..DUTY_MAX)? */
static u16 wave_table[WAVE_COUNT][TABLE_SIZE] =
        { [WAVE_SINE] = {128, 131, 134, 137, 140, 144, 147, 150, 153, 156, 159, 162, 165, 168, 171, 174, 177,
        179, 182, 185, 188, 191, 193, 196, 199, 201, 204, 206, 209, 211, 213, 216, 218, 220, 222, 224, 226, 228, 230, 232, 234, 235,
        237, 239, 240, 241, 243, 244, 245, 246, 248, 249, 250, 250, 251, 252, 253, 253, 254, 254, 254, 255, 255, 255, 255, 255, 255,
        255, 254, 254, 254, 253, 253, 252, 251, 250, 250, 249, 248, 246, 245, 244, 243, 241, 240, 239, 237, 235, 234, 232, 230, 228,
        226, 224, 222, 220, 218, 216, 213, 211, 209, 206, 204, 201, 199, 196, 193, 191, 188, 185, 182, 179, 177, 174, 171, 168, 165,
        162, 159, 156, 153, 150, 147, 144, 140, 137, 134, 131, 128, 125, 122, 119, 116, 112, 109, 106, 103, 100, 97, 94, 91, 88, 85,
        82, 79, 77, 74, 71, 68, 65, 63, 60, 57, 55, 52, 50, 47, 45, 43, 40, 38, 36, 34, 32, 30, 28, 26, 24, 22, 21, 19, 17, 16, 15,
        13, 12, 11, 10, 8, 7, 6, 6, 5, 4, 3, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 3, 4, 5, 6, 6, 7, 8, 10, 11, 12, 13, 15,
        16, 17, 19, 21, 22, 24, 26, 28, 30, 32, 34, 36, 38, 40, 43, 45, 47, 50, 52, 55, 57, 60, 63, 65, 68, 71, 74, 77, 79, 82, 85,
        88, 91, 94, 97, 100, 103, 106, 109, 112, 116, 119, 122, 125},
        [WAVE_SAW] = {0},           // TODO
        [WAVE_TRIANGLE] = {0},      // TODO
        [WAVE_SQUARE] = {[0 ... 127] = 255, [128 ... 255] = 0} };


/* ------------------------------------------------------------------ */
/* 3. Helpers                                                           */
/* ------------------------------------------------------------------ */

static void update_frequency(void) {
    // Want square wave frequency to be 10 Hz  +  SW[9:6]*10 Hz.
    // This gives range of 10 Hz to 160 Hz square wave.
    // Configure the timer to count down from SW[9:6] * 10
    unsigned int temp_freq = 10 + 10 * (((*SW_ptr) & 0x3FF) >> 6);
    unsigned int digit;
    *LEDR_ptr = *SW_ptr;

    if (cur_freq_hz != temp_freq) {
        cur_freq_hz = temp_freq;

        // Configure and start timer. Timer runs at 100 MHz, so cycles to count down is
        // 100 M / frequency / 2. Divide by extra 2 because need two timeouts per period of
        // the square wave (one for rise edge, one for falling edge).
        *timer_ptr = 0;                                     // clear timeout bit
        *(timer_ptr + 1) = 0x8;                             // stop the timer
        *(timer_ptr + 2) = 50000000 / cur_freq_hz;            // set Counter start (low)
        *(timer_ptr + 3) = (50000000 / cur_freq_hz) >> 16;    // set Counter start (high)
        *(timer_ptr + 1) = 0x7;                             // start, continuous, interrupts

        // Display frequency, from 10 to 160, on HEX displays
        digit = 0;
        *HEX3_HEX0_ptr = seg7[digit] << 24;
        digit = temp_freq / 100;
        *HEX3_HEX0_ptr |= seg7[digit] << 16;
        temp_freq = temp_freq % 100;
        digit = temp_freq / 10;
        *HEX3_HEX0_ptr |= seg7[digit] << 8;
        digit = temp_freq % 10;
        *HEX3_HEX0_ptr |= seg7[digit];
    }
}

static u32 step_from_freq(void)
{
	/* phase increment per tick for the requested frequency. */
	return ((u32)cur_freq_hz << PHASE_BITS ) / TICK_HZ;
}

static void write_pin(int level)
{
	/* set/clear bit D0 of the JP1 data register without disturbing the other bits. */
	if (level)
	    *GPIO0_ptr |= 0x1;
	else
		*GPIO0_ptr &= ~0x1;
}

/* ------------------------------------------------------------------ */
/* 4. Modulator: turn a table value into the next output bit            */
/* ------------------------------------------------------------------ */

static int next_output_bit(uint16_t level)
{
	/* TODO: choose ONE and implement it.
	 *  (a) Pulse-density / first-order delta-sigma:
	 *        accumulate 'level', compare against a threshold, subtract
	 *        what you "spent". One bit per tick, fixed timer reload.
	 *  (b) Classic PWM:
	 *        needs a counter and either a fixed fast tick or two
	 *        interrupts per period with different timer reload values.
	 * Return 0 or 1. */
	return 0;
}

/* ------------------------------------------------------------------ */
/* 5. Interrupt handler                                                 */
/* ------------------------------------------------------------------ */

static irqreturn_t timer_isr(int irq, void *dev_id)
{
	/* TODO, in this order (keep it SHORT - it runs thousands of times/s):
	 *  1. Clear the timer's TO bit (status register).
	 *  2. Read the switches; if frequency/waveform changed, update
	 *     phase_step, cur_wave, LEDR, HEX. Avoid redoing slow work when
	 *     nothing changed.
	 *  3. Advance the phase accumulator.
	 *  4. Derive the table index from the phase; look up the level.
	 *  5. Call next_output_bit() and write_pin().
	 */

	//Clear interrupt
	*timer_ptr = 0;

	phase = (phase + phase_step) & PHASE_MASK;
	index = phase >> (PHASE_BITS - 8);


	return IRQ_HANDLED;
}

/* ------------------------------------------------------------------ */
/* 6. Hardware setup                                                    */
/* ------------------------------------------------------------------ */

// static void setup_jp1(void)
// {
// 	/* TODO: make D0 an output (direction register = base + 4). */
// }

static void setup_timer(void)
{
    u32 reload = TIMER_CLK_HZ / TICK_HZ;   /* 10,000 at 10 kHz */
	*(timer_ptr + 1) = 0x8;                /* stop */
	*(timer_ptr + 2) = reload & 0xFFFF;    /* low half */
	*(timer_ptr + 3) = reload >> 16;       /* high half */
	*timer_ptr = 0;                        /* clear TO */
	*(timer_ptr + 1) = 0x7;                /* START | CONT | ITO */
}

static void stop_timer(void)
{
    *(timer_ptr + 1) = 0x8;                /* STOP, ITO off */
	*timer_ptr = 0;
}

/* ------------------------------------------------------------------ */
/* 7. Module init / exit                                                */
/* ------------------------------------------------------------------ */

static int __init generator_init(void)
{
	int err = 0;

	/* TODO:
	 *  - ioremap the bridge
	 *  - build_tables(), initial phase/step/wave
	 *  - setup_jp1(), setup_timer()
	 *  - request_irq() for TIMER_IRQ (follow the DE-series Linux tutorial
	 *    for the flags and the dev_id argument)
	 *  - handle errors: undo what you already did before returning
	 */
	// generate a virtual address for the FPGA lightweight bridge
	LW_virtual = ioremap_nocache(LW_BRIDGE_BASE, LW_BRIDGE_SPAN); /* plain ioremap() on newer kernels */
	if (!LW_virtual)
		return -ENOMEM;

	SW_ptr        = LW_virtual + SW_OFFSET;
	LEDR_ptr      = LW_virtual + LEDR_OFFSET;
	HEX3_HEX0_ptr = LW_virtual + HEX3_0_OFFSET;
	HEX5_HEX4_ptr = LW_virtual + HEX5_4_OFFSET;   /* define as 0x00030 */
	GPIO0_ptr     = LW_virtual + JP1_OFFSET;
	timer_ptr     = LW_virtual + TIMER_OFFSET;

	*HEX3_HEX0_ptr = 0;
	*HEX5_HEX4_ptr = 0;
	*(GPIO0_ptr + 1) = 0x1;            /* only D0 is an output */

	err = request_irq(TIMER_IRQ, (irq_handler_t)timer_isr, IRQF_SHARED,
	                  "signal_generator", (void *)timer_isr);
	if (err) {
		iounmap(LW_virtual);
		return err;
	}

	cur_freq_hz = 0;                   /* forces the first update */
	update_frequency();
	setup_timer();                     /* start the timer last */
	return 0;
}

/* ------------------------------------------------------------------ */
/* 8. Cleanup                                                           */
/* ------------------------------------------------------------------ */

static void __exit generator_exit(void)
{
	/* TODO (reverse order of init):
	 *  - stop_timer(), free_irq()
	 *  - drive the pin low, clear LEDR and HEX
	 *  - iounmap()
	 */

	stop_timer();                              /* stop interrupts first */
	free_irq(TIMER_IRQ, (void *)timer_isr);    /* same dev_id as request_irq */
	write_pin(0);
	*HEX3_HEX0_ptr = 0;
	*HEX5_HEX4_ptr = 0;
	*LEDR_ptr = 0;
	iounmap(LW_virtual);                       /* unmap last */
}

module_init(generator_init);
module_exit(generator_exit);
