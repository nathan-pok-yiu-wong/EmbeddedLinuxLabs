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
#define PHASE_BITS       0     /* TODO */
#define DUTY_MAX         255   // 3.3v spans 158 pixels, 2^7 < 158 to 2^8 needed

enum waveform { WAVE_SINE, WAVE_SAW, WAVE_TRIANGLE, WAVE_SQUARE, WAVE_COUNT };

/* ------------------------------------------------------------------ */
/* 1. Module state                                                      */
/* ------------------------------------------------------------------ */

static void __iomem *lw_base;     /* ioremap'd bridge */

static u32 phase;                 /* phase accumulator */
static u32 phase_step;            /* added to phase every tick */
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
static u16 wave_table[WAVE_COUNT][TABLE_SIZE ? TABLE_SIZE : 1];

static void build_tables(void)
{
	/* TODO */
}

/* ------------------------------------------------------------------ */
/* 3. Helpers                                                           */
/* ------------------------------------------------------------------ */

static u32 freq_from_switches(u32 sw)
{
	/* TODO: SW9-6 -> 10..160 Hz */
	return 0;
}

static u32 step_from_freq(u32 freq_hz)
{
	/* TODO: phase increment per tick for the requested frequency.
	 * Hint: output cycles/second = (step * TICK_HZ) / 2^PHASE_BITS. */
	return 0;
}

static void show_freq_on_hex(int freq_hz)
{
	/* TODO: 7-segment encode the decimal digits of freq_hz on HEX3-HEX0.
	 * Remember the segment bit layout (Figure 7) and that HEX3-0 share
	 * one 32-bit register. */
}

static void write_pin(int level)
{
	/* TODO: set/clear bit D0 of the JP1 data register without
	 * disturbing the other bits. */
}

/* ------------------------------------------------------------------ */
/* 4. Modulator: turn a table value into the next output bit            */
/* ------------------------------------------------------------------ */

static int next_output_bit(u16 level)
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
	return IRQ_HANDLED;
}

/* ------------------------------------------------------------------ */
/* 6. Hardware setup                                                    */
/* ------------------------------------------------------------------ */

static void setup_jp1(void)
{
	/* TODO: make D0 an output (direction register = base + 4). */
}

static void setup_timer(void)
{
	/* TODO: write the 32-bit reload value for TICK_HZ as two 16-bit
	 * halves, then set START | CONT | ITO in the control register.
	 * Optionally stop the timer first. */
}

static void stop_timer(void)
{
	/* TODO: STOP bit, and disable ITO. */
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
	return err;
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
}

module_init(generator_init);
module_exit(generator_exit);
