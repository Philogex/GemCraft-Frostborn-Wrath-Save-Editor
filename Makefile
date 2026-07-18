CC ?= gcc
CFLAGS ?= -std=c17 -O2 -Wall -Wextra -Wpedantic -Werror
LDLIBS ?= -lz

.PHONY: all clean

all: gcfw-save

gcfw-save: gcfw_save.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

clean:
	rm -f gcfw-save
