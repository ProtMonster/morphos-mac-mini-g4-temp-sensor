# Build with the MorphOS SDK (GCC).
CC      = gcc
CFLAGS  = -noixemul -O2 -Wall

maxtempd: maxtempd.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	-rm -f maxtempd

.PHONY: clean
