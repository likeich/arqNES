# arqNES: the sound after a state is loaded in a new process

A small libretro frontend (`repro.c`, plain C, `dlopen` and `include/libretro.h`, no audio or video output). Each run is its own process (fork, then `dlopen`). The pad follows a fixed pattern per frame number, so two runs get the same buttons. It compares a run that never stopped with one that saved a state at frame N and loaded it in a new process.

## Build and run

    git submodule update --init && cmake -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target arq_nes_libretro   # in arqNES
    make                                                     # here: builds ./repro
    ./repro cold <path>/build/arq_nes_libretro.so lj65.nes 120

Output on main (d409a18), Linux x86-64:

    first-frame peak: uninterrupted 4927, restored 17590; 300-frame peak 10034 vs 17590
    samples 239605 vs 239605; differing 210308 (first index 0, last in frame 299, max abs diff 17500); frames with another sample count 178

With the patch:

    first-frame peak: uninterrupted 4927, restored 4855; 300-frame peak 10034 vs 10034
    samples 239605 vs 239605; differing 4102 (first index 0, last in frame 2, max abs diff 742); frames with another sample count 0

The picture, RAM and the state saved straight after the load are the same in both.

## Content

- LJ65 (free homebrew): https://buildbot.libretro.com/assets/cores/Nintendo%20-%20Nintendo%20Entertainment%20System/LJ65.zip, `LJ65.nes`, sha256 b38e0b3fe7351966ae091fd05348c4ddf3f0d71c4c80062c2cd0147078595afb
- Thwaite v0.04 (free homebrew): https://github.com/pinobatch/thwaite-nes/releases/download/v0.04/thwaite.nes
- `carts/`: tiny test carts and NSFs written for this (public domain). The CPU writes the chip's registers once and spins, with no picture. `mkexp.py` makes `vrc6`, `mmc5` and `mmc5dc`, and `mkexp2.py` makes the rest (`python3 mkexp2.py n163 out.nes`). Each script's header says what its carts play: a tone or a held level on the VRC6, VRC7, N163, Sunsoft 5B or MMC5, plus the same as NSFs.

## Commands

    ./repro cold      <core.so> <rom> <N> [-o key=value]...   the comparison above (coldq: the RESULT line only)
    ./repro roundtrip <core.so> <rom> <N>                     a state saved straight after a load equals the one loaded
    ./repro warm      <core.so> <rom> <N>                     a load in the process that saved it: must match exactly
    ./repro rewind    <core.so> <rom> <N>                     600 frames of save, run, load, run again: must equal the plain run
    ./repro bytes     <core.so> <rom> <N> -o a=b --vs -o c=d  are two players' states byte-equal with different mixer settings?
    ./matrix.sh <core.so> <rom>...     cold at N = 60, 120, 600, 3000 for NTSC, PAL, Dendy and a custom mixer, plus warm, rewind and bytes
    ./chips.sh  <core.so> [cart...]    the carts: cold at 60, 120, 600, 3000, PAL, after play, after another load

Environment switches:

    REPRO_PRE_RUN=200      the loading process plays 200 frames of its own first (a state loaded mid-game)
    REPRO_PRE_LOAD=1       the loading process loads the frame N/2 state first, then the frame N one
    REPRO_WARM_SAVES=40    (warm) 40 more saves before the load, past the 32 whose sound the core keeps
    REPRO_NOPAD=1          no buttons (for an NSF: the pad changes the song); chips.sh sets it for .nsf
    REPRO_PRINT=6          print the first 6 samples of both runs

In the RESULT line, `peak1A`/`peak1B` are the loudest sample of the first frame after the load (uninterrupted/restored), `countdiff_frames` counts frames with a different number of samples, and `maxdiff_after3` is the largest sample difference after frame 3.
