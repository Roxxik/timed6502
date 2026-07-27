/*
 * Runner for Klaus Dormann's 6502 functional test suite, and the corpus used
 * for the per-half-cycle regression comparison against the original engine.
 *
 *   tests/functest <image.bin> [--max N] [--trace N] [--quiet]
 *
 * The image is a full 64K memory dump; execution starts at $0400.  The suite
 * traps every failure with a JMP to itself, and ends the same way, so the run
 * stops as soon as the program counter stops moving.  Reaching the documented
 * success address means every documented opcode behaved correctly.
 *
 * --trace N prints the architectural state of the CPU for the first N
 * half-cycles.  The first thing the suite does is CLD / LDX #$FF / TXS, so a
 * few instructions in, the CPU state no longer depends on what the flip-flops
 * happened to power up as, and two engines can be compared line by line.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "perfect6502.h"

#define ENTRY 0x0400
/* where the suite keeps the number of the test case it is executing */
#define TEST_CASE_ADDR 0x0200
/* the address the suite loops at when every test has passed */
#define SUCCESS_PC 0x3469

int
main(int argc, char **argv)
{
	const char *path = NULL;
	long max_halfcycles = 400000000L;
	long trace = 0;
	int quiet = 0;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--max") && i + 1 < argc)
			max_halfcycles = atol(argv[++i]);
		else if (!strcmp(argv[i], "--trace") && i + 1 < argc)
			trace = atol(argv[++i]);
		else if (!strcmp(argv[i], "--quiet"))
			quiet = 1;
		else if (argv[i][0] != '-')
			path = argv[i];
		else {
			fprintf(stderr, "usage: %s <image.bin> [--max N] [--trace N] [--quiet]\n",
			        argv[0]);
			return 2;
		}
	}
	if (!path) {
		fprintf(stderr, "no image given\n");
		return 2;
	}

	FILE *f = fopen(path, "rb");
	if (!f) {
		perror(path);
		return 2;
	}
	memset(memory, 0, sizeof(memory));
	if (fread(memory, 1, sizeof(memory), f) < 1) {
		fprintf(stderr, "%s: short read\n", path);
		return 2;
	}
	fclose(f);

	memory[0xFFFC] = ENTRY & 0xFF;
	memory[0xFFFD] = ENTRY >> 8;

	void *state = initAndResetChip();

	unsigned last_pc = 0xFFFF;
	long stuck = 0;
	long i;
	for (i = 0; i < max_halfcycles; i++) {
		step(state);
		if (trace && i < trace)
			chipStatus(state);
		if ((i & 63) == 0) {
			const unsigned pc = readPC(state);
			if (pc == last_pc) {
				stuck++;
				if (stuck >= 4)
					break;
			} else {
				stuck = 0;
				last_pc = pc;
			}
		}
	}

	const unsigned pc = readPC(state);
	const unsigned test_case = memory[TEST_CASE_ADDR];
	const int finished = (stuck >= 4);
	const int ok = finished && pc == SUCCESS_PC;

	if (!quiet || !ok)
		printf("functional test: %s after %ld half-cycles, PC=$%04X, test case %u -- %s\n",
		       finished ? "halted" : "budget exhausted", i * 2 / 2, pc, test_case,
		       ok ? "PASS" : finished ? "FAIL (trapped)" : "INCOMPLETE");

	destroyChip(state);
	return ok ? 0 : 1;
}
