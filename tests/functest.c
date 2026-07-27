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
 *
 * --checkpoint N prints the registers and a digest of all of memory every N
 * half-cycles.  That is the cheap way to check two engines stay in lockstep
 * over a run far too long to trace.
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
	long checkpoint = 0;
	int quiet = 0;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--max") && i + 1 < argc)
			max_halfcycles = atol(argv[++i]);
		else if (!strcmp(argv[i], "--trace") && i + 1 < argc)
			trace = atol(argv[++i]);
		else if (!strcmp(argv[i], "--checkpoint") && i + 1 < argc)
			checkpoint = atol(argv[++i]);
		else if (!strcmp(argv[i], "--quiet"))
			quiet = 1;
		else if (argv[i][0] != '-')
			path = argv[i];
		else {
			fprintf(stderr, "usage: %s <image.bin> [--max N] [--trace N]"
			        " [--checkpoint N] [--quiet]\n", argv[0]);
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

	/*
	 * The suite signals both failure and completion by jumping to the address
	 * of the jump itself.  Sampling the program counter and waiting for two
	 * equal readings is not enough to spot that: a JMP is three cycles long
	 * and the program counter walks over all three bytes while it executes, so
	 * consecutive samples of a trapped CPU usually differ.  Watch the range
	 * the program counter covers over a window of samples instead; inside a
	 * self-jump it never spans more than the three bytes of the JMP.
	 */
#define WINDOW 16
	unsigned trapped_at = 0xFFFFFFFFu;
	unsigned window[WINDOW];
	int filled = 0, w = 0;
	long i;
	for (i = 0; i < max_halfcycles; i++) {
		step(state);
		if (trace && i < trace)
			chipStatus(state);
		if (checkpoint && i && i % checkpoint == 0) {
			unsigned long sum = 0;
			for (int k = 0; k < 65536; k++)
				sum = sum * 1000003u + memory[k];
			printf("checkpoint %ld: test case %3u PC=$%04X A=%02X X=%02X Y=%02X"
			       " S=%02X P=%02X mem=%08lX\n", i, memory[TEST_CASE_ADDR],
			       readPC(state), readA(state), readX(state), readY(state),
			       readSP(state), readP(state), sum & 0xFFFFFFFFu);
			fflush(stdout);
		}
		if ((i & 63) != 0)
			continue;
		window[w] = readPC(state);
		w = (w + 1) % WINDOW;
		if (++filled < WINDOW)
			continue;
		unsigned lo = window[0], hi = window[0];
		for (int k = 1; k < WINDOW; k++) {
			if (window[k] < lo) lo = window[k];
			if (window[k] > hi) hi = window[k];
		}
		if (hi - lo <= 2) {
			trapped_at = lo;
			break;
		}
	}

	const unsigned pc = trapped_at != 0xFFFFFFFFu ? trapped_at : readPC(state);
	const unsigned test_case = memory[TEST_CASE_ADDR];
	const int finished = trapped_at != 0xFFFFFFFFu;
	const int ok = finished && pc == SUCCESS_PC;

	if (!quiet || !ok)
		printf("functional test: %s after %ld half-cycles, PC=$%04X, test case %u -- %s\n",
		       finished ? "halted" : "budget exhausted", i, pc, test_case,
		       ok ? "PASS" : finished ? "FAIL (trapped)" : "INCOMPLETE");

	destroyChip(state);
	return ok ? 0 : 1;
}
