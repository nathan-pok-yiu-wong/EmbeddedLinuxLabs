#include <stdio.h>
#include <signal.h>
#include <unistd.h>
#include <time.h>
#include "physical.h"
#include "address_map_arm.h"

volatile sig_atomic_t stop;

void catchSIGINT(int signum) {
    stop = 1;
}

int main(void)
{
    int fd = -1;        // used to open /dev/mem for access to physical addresses
    void *LW_virtual;   // used to map physical addresses for the light-weight bridge
    volatile unsigned int * adc_ptr = NULL;
    time_t start_time, elapsed_time;
    float sample;

    // catch SIGINT from ctrl+c, instead of having it abruptly close this program
    signal(SIGINT, catchSIGINT);
    start_time = time (NULL);
   
    // Create access to the FPGA light-weight bridge
    if ((fd = open_physical (fd)) == -1)
        return (-1);
    else if ((LW_virtual = map_physical (fd, LW_BRIDGE_BASE, LW_BRIDGE_SPAN)) == NULL)
        return (-1);
    adc_ptr = (unsigned int *) (LW_virtual + ADC_BASE);

    *(adc_ptr + 1) = 1;    // turn on auto-update
    
    // continuously read channel 0
    while (!stop) {
        // read and print a sample
        while ((*adc_ptr & 0x8000) == 0)
            ;    // wait
        
        sample = *adc_ptr & 0xFFF; // read 12-bit sample on Channel 0
        sample = sample * 5.0 / 4095.0; // convert sample to voltage (0 - 5 V range)
        printf("%.1f V\n", sample);
        sleep (1);
        elapsed_time = time (NULL) - start_time;
        if (elapsed_time > 12 || elapsed_time < 0) stop = 1;
    }
    unmap_physical (LW_virtual, LW_BRIDGE_SPAN);    // release the physical-memory mapping
    close_physical (fd);    // close /dev/mem
    printf ("\nExiting sample solution program\n");
    return 0;
}
