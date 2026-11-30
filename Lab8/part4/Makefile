INCLUDES=-I../include -I/usr/include/intelfpgaup/
FLAGS=-Wall

obj-m += video.o

all: video part4

video:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) modules

part4:	part4.c
	gcc $(FLAGS) $(INCLUDES) -o part4 part4.c audio.c ../physical.c -lintelfpgaup -lm -pthread

.PHONY:	clean

clean:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) clean
	rm -f part4
