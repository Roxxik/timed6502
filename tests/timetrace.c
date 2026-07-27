/*
 * Print, with simulation times, every transition of a set of watched nodes
 * over the execution of one immediate-mode instruction.  This is the tool the
 * README's timing tables come from.
 *
 *   tests/timetrace [opcode] [A] [imm] [carry]
 *
 * With -a, every node transition is printed, not just the watched ones.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "perfect6502.h"
#include "types.h"
#include "netlist_sim.h"
#include "nodenames.h"

static const char *const watch[] = {
	"clk0", "cclk", "cp1", "clk1out", "clk2out",
	"dpc43_DL", "dpc24_ACSB", "dpc25_SBDB", "dpc11_SBADD", "dpc9_DBADD",
	"dpc15_ANDS", "dpc13_ORS", "dpc16_EORS", "dpc17_SUMS",
	"idl1", "sb1", "idb1", "alua1", "alub1", "notalu1",
	NULL
};

static int watched[64], nwatched;
static int watch_all;
static int armed;
static unsigned long long t0;

static int
lookup(const char *name)
{
	for (int i = 0; i < NODENAMES_COUNT; i++) {
		if (!nodenames[i])
			continue;
		const char *p = nodenames[i];
		while (*p) {
			const char *slash = strchr(p, '/');
			size_t len = slash ? (size_t)(slash - p) : strlen(p);
			if (len == strlen(name) && !strncmp(p, name, len))
				return i;
			if (!slash)
				break;
			p = slash + 1;
		}
	}
	fprintf(stderr, "unknown node '%s'\n", name);
	exit(1);
}

static void
trace(void *st, nodenum_t n, BOOL v, unsigned long long t)
{
	(void)st;
	if (!armed)
		return;
	if (!watch_all) {
		int found = 0;
		for (int i = 0; i < nwatched; i++)
			if (watched[i] == n)
				found = 1;
		if (!found)
			return;
	}
	printf("      t+%-5llu %4u %-24s -> %d\n", t - t0, n,
	       (n < NODENAMES_COUNT && nodenames[n]) ? nodenames[n] : "(unnamed)", v);
}

int
main(int argc, char **argv)
{
	unsigned char opcode = 0x0B, a = 0x5A, imm = 0x3C, carry = 0;
	int argi = 1;

	if (argi < argc && !strcmp(argv[argi], "-a")) {
		watch_all = 1;
		argi++;
	}
	if (argi < argc) opcode = (unsigned char)strtol(argv[argi++], 0, 16);
	if (argi < argc) a      = (unsigned char)strtol(argv[argi++], 0, 16);
	if (argi < argc) imm    = (unsigned char)strtol(argv[argi++], 0, 16);
	if (argi < argc) carry  = (unsigned char)atoi(argv[argi++]);

	for (nwatched = 0; watch[nwatched]; nwatched++)
		watched[nwatched] = lookup(watch[nwatched]);

	memset(memory, 0, sizeof(memory));
	memory[0xFFFC] = 0x00;
	memory[0xFFFD] = 0x04;
	memory[0x0400] = 0xB8;			/* CLV       */
	memory[0x0401] = carry ? 0x38 : 0x18;	/* SEC / CLC */
	memory[0x0402] = 0xA9;			/* LDA #a    */
	memory[0x0403] = a;
	memory[0x0404] = opcode;
	memory[0x0405] = imm;
	memory[0x0406] = 0x4C;			/* JMP $0400 */
	memory[0x0407] = 0x00;
	memory[0x0408] = 0x04;

	void *state = initAndResetChip();
	nl_trace_hook = trace;

	printf("opcode $%02X A=$%02X imm=$%02X C=%d,"
	       " t_strong=%u t_pullup=%u t_charge=%u\n",
	       opcode, a, imm, carry,
	       nl_get_t_strong(), nl_get_t_pullup(), nl_get_t_charge());

	const int clk0 = lookup("clk0");

	/* find the fetch of the opcode under test and trace from there */
	int seen = 0;
	for (int i = 0; i < 4000 && seen < 40; i++) {
		if ((cycle & 1) && readRW(state) && readAddressBus(state) == 0x0404 && !armed) {
			armed = 1;
			seen = 1;
		}
		if (armed) {
			printf("   half-cycle %lu  phi0=%d AB=%04X D=%02X A=%02X P=%02X\n",
			       cycle, isNodeHigh(state, (nodenum_t)clk0), readAddressBus(state),
			       readDataBus(state), readA(state), readP(state));
			seen++;
		}
		t0 = nl_now(state);
		step(state);
	}
	printf("   final A=%02X P=%02X\n", readA(state), readP(state));
	destroyChip(state);
	return 0;
}
