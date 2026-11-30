#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <asm/io.h>
#include "../include/address_map_arm.h"
#include "../include/interrupt_ID.h"

void * LW_virtual; // Lightweight bridge base address
volatile int *LEDR_ptr, *KEY_ptr, *HEX_ptr; // virtual addresses

char seg7_pattern[10] = {0b00111111, 0b00000110, 0b01011011, 0b01001111, 0b01100110, 
						 0b01101101, 0b01111101, 0b00000111, 0b01111111, 0b01100111};

irq_handler_t irq_handler(int irq, void *dev_id, struct pt_regs *regs)
{
	if (*LEDR_ptr == 0x209)
		*LEDR_ptr = 0;
	else
		*LEDR_ptr = *LEDR_ptr + 1;
	
	if (*HEX_ptr == seg7_pattern[9])
		*HEX_ptr = seg7_pattern[0];
	else
		*HEX_ptr++; // Increment array index

	// Clear the Edgecapture register (clears current interrupt)
	*(KEY_ptr + 3) = 0xF;
	return (irq_handler_t) IRQ_HANDLED;
} 

static int __init initialize_pushbutton_handler(void)
{
	int value;
	// generate a virtual address for the FPGA lightweight bridge
	LW_virtual = ioremap_nocache (LW_BRIDGE_BASE, LW_BRIDGE_SPAN);

	LEDR_ptr = LW_virtual + LEDR_BASE; // virtual address for LEDR port
	*LEDR_ptr = 0x200; // turn on the leftmost light

	HEX_ptr = LW_virtual + HEX3_HEX0_BASE; // virtual address for HEX3_HEX0 port
	*HEX_ptr = seg7_pattern[0];

	KEY_ptr = LW_virtual + KEY_BASE; // virtual address for KEY port
	*(KEY_ptr + 3) = 0xF; // Clear the Edgecapture register
	*(KEY_ptr + 2) = 0xF; // Enable IRQ generation for the 4 buttons

	// Register the interrupt handler.
	value = request_irq (KEYS_IRQ, (irq_handler_t) irq_handler, IRQF_SHARED,
	"pushbutton_irq_handler", (void *) (irq_handler));
	return value;
}

static void __exit cleanup_pushbutton_handler(void)
{
	*LEDR_ptr = 0; // Turn off LEDs and de-register irq handler
	*HEX_ptr = 0;  // Clear seven-seg display
	iounmap (LW_virtual);
	free_irq (KEYS_IRQ, (void*) irq_handler);
}

module_init(initialize_pushbutton_handler);
module_exit(cleanup_pushbutton_handler);