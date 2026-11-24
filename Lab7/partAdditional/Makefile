obj-m += accel.o
accel-objs += accel_kernel_module.o ../ADXL345.o

all: accel partAdditional

accel:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) modules KCPPFLAGS="-DKERNEL"

../ADXL345.o: ../ADXL345.c
	gcc -I. -I../include -Wall -DKERNEL -c ../ADXL345.c -o ../ADXL345.o

partAdditional: partAdditional.c ../accel_wrappers.c
	gcc -I. -I../include -Wall -o partAdditional ../accel_wrappers.c partAdditional.c

.PHONY: clean accel all

clean:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) clean
	rm -f *.o partAdditional
	rm -f ../ADXL345.o
