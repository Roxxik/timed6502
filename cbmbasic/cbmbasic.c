#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../perfect6502.h"
#include "runtime.h"
#include "runtime_init.h"
#include <time.h>

int benchmark_mode = 0;
long trace_halfcycles = 0;


/*
See https://www.c64-wiki.com/wiki/C64-Commands

10 PRINT 200 * 25.4
20 PRINT 200 / 3.3333
30 END
RUN

*/

#define SHOW_AVG_SPEED      0

/*
 * A 6502 powers up with its registers holding whatever its flip-flops settled
 * into, and cbmbasic's KERNAL emulation never re-initialises the stack
 * pointer, so that power-on garbage stays visible for the whole run.  Two
 * simulators need not agree on it, and if they do not, every stack access
 * lands at a different address and a per-half-cycle comparison is meaningless.
 *
 * This puts a prologue in front of the reset vector that sets S, P, A, X and Y
 * to fixed values before jumping to where the reset vector pointed, so that
 * two engines can be compared line by line.  It changes 16 bytes of RAM at
 * $0334 in exactly the same way for both, so they still execute the same
 * program.
 *
 * The values are the ones perfect6502 happens to power up with.  They are not
 * arbitrary: cbmbasic issues its first JSR without ever setting the stack
 * pointer, so its boot depends on the power-on value of S, and only this one
 * reproduces the reference boot exactly.
 */
#define PROLOGUE_ADDR 0x0334

static void
normalize_power_on_state(void)
{
	unsigned short vector = memory[0xFFFC] | (memory[0xFFFD] << 8);
	unsigned short a = PROLOGUE_ADDR;

	memory[a++] = 0xA2; memory[a++] = 0xC0;		/* LDX #$C0   */
	memory[a++] = 0x9A;				/* TXS        */
	memory[a++] = 0xA9; memory[a++] = 0x02;		/* LDA #$02   */
	memory[a++] = 0x48;				/* PHA        */
	memory[a++] = 0x28;				/* PLP        */
	memory[a++] = 0xA9; memory[a++] = 0x00;		/* LDA #$00   */
	memory[a++] = 0xA2; memory[a++] = 0xC0;		/* LDX #$C0   */
	memory[a++] = 0xA0; memory[a++] = 0x00;		/* LDY #$00   */
	memory[a++] = 0x4C;				/* JMP vector */
	memory[a++] = vector & 0xFF;
	memory[a++] = vector >> 8;

	memory[0xFFFC] = PROLOGUE_ADDR & 0xFF;
	memory[0xFFFD] = PROLOGUE_ADDR >> 8;
}

int
main(int argc, char *argv[])
{
	int clk = 0;

	if (argc > 1 && strcmp(argv[1], "--benchmark") == 0)
		benchmark_mode = 1;
	if (argc > 2 && strcmp(argv[1], "--trace") == 0)
		trace_halfcycles = atol(argv[2]);
 
	void *state = initAndResetChip();

	/* set up memory for user program */
	if (init_monitor()) {
		return 1;
	}

	if (trace_halfcycles)
		normalize_power_on_state();

#if SHOW_AVG_SPEED
    clock_t end_time;
    clock_t start_time = clock();
#endif

	/* emulate the 6502! */
	for (;;) {
		step(state);
		if (trace_halfcycles) {
			chipStatus(state);
			if ((long)cycle >= trace_halfcycles)
				return 0;
		}
		clk = !clk;
		if (clk)
			handle_monitor(state);

/*		chipStatus(state);
*/

#if SHOW_AVG_SPEED
		if ( (cycle % 20000) == 0 ) {
            end_time = clock();
            double time = (end_time - start_time)/ (double)(CLOCKS_PER_SEC);
            double speed = cycle / time;
            printf("cycle %lu, speed %g steps per second\n", cycle, speed);
        }
#endif

	}   /* end infinite loop */

}
