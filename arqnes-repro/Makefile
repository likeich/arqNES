# make CORE=/path/to/arq_nes_libretro.so ROM=/path/to/game.nes check
CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
CORE ?= ./arq_nes_libretro.so
ROM ?= game.nes

repro: repro.c include/libretro.h
	$(CC) $(CFLAGS) -Iinclude -o $@ repro.c -ldl

# the observation: one game, a state saved at frame 120 and loaded in a fresh process
check: repro
	./repro cold $(CORE) $(ROM) 120
	./repro roundtrip $(CORE) $(ROM) 120
	./repro warm $(CORE) $(ROM) 120

clean:
	rm -f repro
.PHONY: check clean
