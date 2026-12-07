#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <asm/io.h>
#include "../include/address_map_arm.h"
#include "../include/interrupt_ID.h"

/* This is a kernel module that uses interrupts from FPGA Timer 1. The interrupt service 
 * routine toggles the value of a signal written to a pin on connector GPIO 0, creating a
 * square wave on this pin. */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("Altera University Program");
MODULE_DESCRIPTION("DE1-SoC Computer Square Wave Generator");

// 7-seg bit patterns for digits 0-9
char seg7[10] = {0b00111111, 0b00000110, 0b01011011, 0b01001111, 0b01100110, 
                 0b01101101, 0b01111101, 0b00000111, 0b01111111, 0b01100111};

void *LW_virtual;             // used to map physical addresses for the light-weight bridge
volatile int * LEDR_ptr;      // virtual address for the LEDR port
volatile int * SW_ptr;        // virtual address for the SW port
volatile int * HEX3_HEX0_ptr; // virtual pointer to HEX displays
volatile int * HEX5_HEX4_ptr; // virtual pointer to HEX displays
volatile int * GPIO0_ptr;     // virtual address for the GPIO0 port
volatile int * timer_ptr;     // virtual address for the timer

unsigned int frequency = 0;

static void update_frequency(void) {
    // Want square wave frequency to be 10 Hz  +  SW[9:6]*10 Hz.
    // This gives range of 10 Hz to 160 Hz square wave.
    // Configure the timer to count down from SW[9:6] * 10
    unsigned int temp_freq = 10 + 10 * (((*SW_ptr) & 0x3FF) >> 6);
    unsigned int digit;
    *LEDR_ptr = *SW_ptr;
    
    if (frequency != temp_freq) {
        frequency = temp_freq;
        
        // Configure and start timer. Timer runs at 100 MHz, so cycles to count down is
        // 100 M / frequency / 2. Divide by extra 2 because need two timeouts per period of
        // the square wave (one for rise edge, one for falling edge).
        *timer_ptr = 0;                                     // clear timeout bit
        *(timer_ptr + 1) = 0x8;                             // stop the timer
        *(timer_ptr + 2) = 50000000 / frequency;            // set Counter start (low)
        *(timer_ptr + 3) = (50000000 / frequency) >> 16;    // set Counter start (high)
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

irq_handler_t irq_handler(int irq, void *dev_id, struct pt_regs *regs) {
    // Flip bit 0 of the GPIO0 pins
    *GPIO0_ptr = (*GPIO0_ptr) ^ 1;

    // Clear the interrupt
    *timer_ptr = 0;

    update_frequency();
   
   return (irq_handler_t) IRQ_HANDLED;
}

static int __init intitialize_signal_generator(void) {
    // generate a virtual address for the FPGA lightweight bridge
    LW_virtual = ioremap_nocache (LW_BRIDGE_BASE, LW_BRIDGE_SPAN);
    SW_ptr = LW_virtual + SW_BASE;               // virtual address for SW port
    LEDR_ptr = LW_virtual + LEDR_BASE;           // virtual address for LEDR port
    HEX3_HEX0_ptr = LW_virtual + HEX3_HEX0_BASE; // virtual address for HEX port
    HEX5_HEX4_ptr = LW_virtual + HEX5_HEX4_BASE; // virtual address for HEX port
    GPIO0_ptr = LW_virtual + GPIO0_BASE;         // virtual address for GPIO0
    timer_ptr = LW_virtual + TIMER1_BASE;        // virtual address for timer

    // HEX DISPLAY
    *HEX3_HEX0_ptr = 0;       // display blank
    *HEX5_HEX4_ptr = 0;       // display blank
    
    // Set gpio_0 to output
    *(GPIO0_ptr + 1) = 0xFFFFFFFF;
    
    update_frequency();
    
    // Register the interrupt handler.
    return request_irq(TIMER1_IRQ, (irq_handler_t)irq_handler, IRQF_SHARED, "signal_generator",
        (void *)(irq_handler));
}

static void __exit cleanup_signal_generator(void) {
   *HEX3_HEX0_ptr = 0;       // display blank
   *HEX5_HEX4_ptr = 0;       // display blank
   *LEDR_ptr = 0;             // turn off LEDs
   iounmap (LW_virtual);    // de-register irq handler
   free_irq (TIMER1_IRQ, (void*) irq_handler);
}

module_init (intitialize_signal_generator);
module_exit (cleanup_signal_generator);
