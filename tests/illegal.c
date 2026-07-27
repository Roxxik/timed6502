/*
 * Operand sweep for the undocumented immediate-mode ALU opcodes ANC, ALR and
 * ARR, plus documented control opcodes that must keep working.
 *
 * The chip is reset once and then runs this loop for ever:
 *
 *      0400  D8        CLD             (the 6502 does not clear D on reset)
 *      0401  B8        CLV
 *      0402  18 / 38   CLC / SEC       (patched per test case)
 *      0403  A9 aa     LDA #a          (patched per test case)
 *      0405  oo ii     <opcode> #imm   (patched per test case)
 *      0407  4C 00 04  JMP $0400
 *
 * A test case is patched in right after the CPU fetches the CLD at $0400, and
 * its result is read when the CPU comes back round to $0400 again.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "perfect6502.h"
#include "types.h"
#include "netlist_sim.h"

#define LOOP_TOP 0x0400

/* P register bits */
#define FLAG_C 0x01
#define FLAG_Z 0x02
#define FLAG_V 0x40
#define FLAG_N 0x80

static void *state;

static void
install_loop(void)
{
	memset(memory, 0, sizeof(memory));
	memory[0xFFFC] = LOOP_TOP & 0xFF;
	memory[0xFFFD] = LOOP_TOP >> 8;
	memory[0x0400] = 0xD8;		/* CLD        */
	memory[0x0401] = 0xB8;		/* CLV        */
	memory[0x0402] = 0x18;		/* CLC        */
	memory[0x0403] = 0xA9;		/* LDA #imm   */
	memory[0x0404] = 0x00;
	memory[0x0405] = 0xEA;		/* opcode     */
	memory[0x0406] = 0x00;
	memory[0x0407] = 0x4C;		/* JMP $0400  */
	memory[0x0408] = LOOP_TOP & 0xFF;
	memory[0x0409] = LOOP_TOP >> 8;
}

/* run until the CPU fetches the byte at $0400 */
static void
run_to_loop_top(void)
{
	for (int i = 0; i < 4000; i++) {
		step(state);
		if ((cycle & 1) && readRW(state) && readAddressBus(state) == LOOP_TOP)
			return;
	}
	fprintf(stderr, "### the CPU never came back to $%04X\n", LOOP_TOP);
	exit(1);
}

/*
 * Run one case and return the resulting A and P.  Must be called with the CPU
 * sitting on the fetch of $0400.
 */
static void
run_case(unsigned char carry_in, unsigned char a, unsigned char opcode,
         unsigned char imm, unsigned char *out_a, unsigned char *out_p)
{
	memory[0x0402] = carry_in ? 0x38 : 0x18;	/* SEC / CLC */
	memory[0x0404] = a;
	memory[0x0405] = opcode;
	memory[0x0406] = imm;
	run_to_loop_top();
	*out_a = readA(state);
	*out_p = readP(state);
}

/*
 * Documented NMOS 6502 behaviour of the opcodes under test.  mask says which
 * P bits the opcode is defined to produce.
 */
static void
reference(unsigned char opcode, unsigned char carry_in, unsigned char a,
          unsigned char imm, unsigned char *out_a, unsigned char *out_p,
          unsigned char *mask)
{
	unsigned char t = a & imm;
	unsigned char r, p = 0;

	switch (opcode) {
	case 0x0B:	/* ANC #imm */
	case 0x2B:	/* ANC #imm */
		r = t;
		if (r & 0x80) p |= FLAG_C | FLAG_N;
		if (r == 0) p |= FLAG_Z;
		*mask = FLAG_N | FLAG_Z | FLAG_C;
		break;
	case 0x4B:	/* ALR / ASR #imm */
		r = t >> 1;
		if (t & 0x01) p |= FLAG_C;
		if (r == 0) p |= FLAG_Z;
		*mask = FLAG_N | FLAG_Z | FLAG_C;
		break;
	case 0x6B:	/* ARR #imm, binary mode */
		r = (unsigned char)((t >> 1) | (carry_in ? 0x80 : 0x00));
		if (carry_in) p |= FLAG_N;
		if (r == 0) p |= FLAG_Z;
		if (r & 0x40) p |= FLAG_C;
		if (((r >> 6) ^ (r >> 5)) & 1) p |= FLAG_V;
		*mask = FLAG_N | FLAG_Z | FLAG_C | FLAG_V;
		break;
	case 0x29:	/* AND #imm, documented control */
		r = t;
		if (r & 0x80) p |= FLAG_N;
		if (r == 0) p |= FLAG_Z;
		*mask = FLAG_N | FLAG_Z;
		break;
	case 0x09:	/* ORA #imm, documented control */
		r = a | imm;
		if (r & 0x80) p |= FLAG_N;
		if (r == 0) p |= FLAG_Z;
		*mask = FLAG_N | FLAG_Z;
		break;
	case 0x49:	/* EOR #imm, documented control */
		r = a ^ imm;
		if (r & 0x80) p |= FLAG_N;
		if (r == 0) p |= FLAG_Z;
		*mask = FLAG_N | FLAG_Z;
		break;
	case 0x69:	/* ADC #imm, documented control, binary mode */
		{
			unsigned int s = a + imm + (carry_in ? 1 : 0);
			r = (unsigned char)s;
			if (s > 0xFF) p |= FLAG_C;
			if (r & 0x80) p |= FLAG_N;
			if (r == 0) p |= FLAG_Z;
			if (~(a ^ imm) & (a ^ r) & 0x80) p |= FLAG_V;
			*mask = FLAG_N | FLAG_Z | FLAG_C | FLAG_V;
		}
		break;
	default:
		fprintf(stderr, "### no reference model for opcode $%02X\n", opcode);
		exit(1);
	}
	*out_a = r;
	*out_p = p;
}

static const unsigned char grid[] = {
	0x00, 0x01, 0x0F, 0x3C, 0x5A, 0x7F, 0x80, 0xA5, 0xF0, 0xFF
};

struct op {
	unsigned char code;
	const char *name;
	int documented;
};

static const struct op ops[] = {
	{ 0x0B, "ANC", 0 },
	{ 0x2B, "ANC", 0 },
	{ 0x4B, "ALR", 0 },
	{ 0x6B, "ARR", 0 },
	{ 0x29, "AND", 1 },
	{ 0x09, "ORA", 1 },
	{ 0x49, "EOR", 1 },
	{ 0x69, "ADC", 1 },
};

int
main(int argc, char **argv)
{
	int full = 0;
	int quiet = 0;
	int failures_shown = 0;
	int total_pass = 0, total_cases = 0;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--full"))
			full = 1;
		else if (!strcmp(argv[i], "--quiet"))
			quiet = 1;
		else {
			fprintf(stderr, "usage: %s [--full] [--quiet]\n", argv[0]);
			return 2;
		}
	}

	install_loop();
	state = initAndResetChip();
	run_to_loop_top();

	printf("operand sweep, t_strong=%u t_pullup=%u t_charge=%u, %s,"
	       " entry carry both clear and set\n",
	       nl_get_t_strong(), nl_get_t_pullup(), nl_get_t_charge(),
	       full ? "all 256x256 operand pairs" : "10x10 operand grid");

	for (unsigned k = 0; k < sizeof(ops) / sizeof(*ops); k++) {
		int pass = 0, cases = 0;
		for (int ci = 0; ci < 2; ci++) {
			int na = full ? 256 : (int)sizeof(grid);
			int ni = full ? 256 : (int)sizeof(grid);
			for (int i = 0; i < na; i++) {
				for (int j = 0; j < ni; j++) {
					unsigned char a = full ? (unsigned char)i : grid[i];
					unsigned char imm = full ? (unsigned char)j : grid[j];
					unsigned char got_a, got_p, want_a, want_p, mask;
					run_case((unsigned char)ci, a, ops[k].code, imm, &got_a, &got_p);
					reference(ops[k].code, (unsigned char)ci, a, imm,
					          &want_a, &want_p, &mask);
					cases++;
					if (got_a == want_a && (got_p & mask) == (want_p & mask)) {
						pass++;
					} else if (!quiet && failures_shown < 10) {
						printf("  %s $%02X C=%d A=%02X #%02X: got A=%02X P=%02X"
						       "  want A=%02X P=%02X (mask %02X)\n",
						       ops[k].name, ops[k].code, ci, a, imm,
						       got_a, got_p & mask, want_a, want_p & mask, mask);
						failures_shown++;
					}
				}
			}
		}
		printf("  %-3s $%02X %-12s %6d/%-6d %s\n", ops[k].name, ops[k].code,
		       ops[k].documented ? "(documented)" : "(illegal)",
		       pass, cases, pass == cases ? "PASS" : "FAIL");
		total_pass += pass;
		total_cases += cases;
	}

	printf("illegal-opcode sweep: %d/%d cases match documented hardware\n",
	       total_pass, total_cases);
	destroyChip(state);
	return total_pass == total_cases ? 0 : 1;
}
