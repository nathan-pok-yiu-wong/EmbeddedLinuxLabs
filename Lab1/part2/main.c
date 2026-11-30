#include <stdio.h>
#include <fcntl.h>
#include <sys/mman.h>
#include "address_map_arm.h"

#include <time.h> // For delay function
#include <unistd.h> // For usleep function

#define DELAY 250000

int open_physical (int);
void *map_physical (int, unsigned int, unsigned int);
void close_physical(int);
int unmap_physical(void *, unsigned int);

int main(void)
{
    volatile int * LEDR_ptr;
    int fd = -1;
    void *LW_virtual;
    
    if ((fd = open_physical(fd)) == -1)
        return (-1);
        
    if  (!(LW_virtual = map_physical(fd, LW_BRIDGE_BASE, LW_BRIDGE_SPAN)))
        return (-1);

    LEDR_ptr = (int *) (LW_virtual + LEDR_BASE);
    *LEDR_ptr = 0;
        
    int k = 0;
    while (k < 4)
    {
        
        // 0000000001, 0000000010, 0000000100 ...
        for (int i = 0; i < 10; i++)
        {
            *LEDR_ptr = 1 << i;
            usleep(DELAY);
        }

        //Reversal
        // 0100000000, 0010000000, 0001000000 ...
        for (int i = 8; i >= 0; i--)
        {
            *LEDR_ptr = i << i;
            usleep(DELAY);
        }

        k++;
    }
    
    *LEDR_ptr = 0;

    unmap_physical(LW_virtual, LW_BRIDGE_SPAN);
    close_physical(fd);
    return 0;

}

// Open /dev/mem, if not already done, to give access to physical addresses
int open_physical (int fd)
{
	if (fd == -1)
		if ((fd = open( "/dev/mem", (O_RDWR | O_SYNC))) == -1)
		{
			printf ("ERROR: could not open \"/dev/mem\"...\n");
			return (-1);
		}
	return fd;
}

// Close /dev/mem to give access to physical addresses
void close_physical (int fd)
{
	close (fd);
}

/*
 * Establish a virtual address mapping for the physical addresses starting at base, and
 * extending by span bytes.
 */
void* map_physical(int fd, unsigned int base, unsigned int span)
{
	void *virtual_base;

	// Get a mapping from physical addresses to virtual addresses
	virtual_base = mmap (NULL, span, (PROT_READ | PROT_WRITE), MAP_SHARED, fd, base);
	if (virtual_base == MAP_FAILED)
	{
		printf ("ERROR: mmap() failed...\n");
		close (fd);
		return (NULL);
	}
	return virtual_base;
}

/*
 * Close the previously-opened virtual address mapping
 */
int unmap_physical(void * virtual_base, unsigned int span)
{
	if (munmap (virtual_base, span) != 0)
	{
		printf ("ERROR: munmap() failed...\n");
		return (-1);
	}
	return 0;
}