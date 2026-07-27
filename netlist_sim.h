#ifndef INCLUDED_FROM_NETLIST_SIM_C
#define state_t void
#endif

state_t *setupNodesAndTransistors(netlist_transdefs *transdefs, BOOL *node_is_pullup, nodenum_t nodes, nodenum_t transistors, nodenum_t vss, nodenum_t vcc);
void destroyNodesAndTransistors(state_t *state);
void setNode(state_t *state, nodenum_t nn, BOOL s);
BOOL isNodeHigh(state_t *state, nodenum_t nn);
unsigned int readNodes(state_t *state, int count, nodenum_t *nodelist);
void writeNodes(state_t *state, int count, nodenum_t *nodelist, int v);

void recalcNodeList(state_t *state);
void stabilizeChip(state_t *state);

/************************************************************
 *
 * Timing model controls (see README.md)
 *
 ************************************************************/

/*
 * Delays are expressed in abstract time units.
 *
 *   t_strong  a group with a conducting path to vss/vcc, or containing an
 *             active pulldown, or driven from outside the chip.  This is an
 *             enhancement-mode transistor actively sourcing or sinking
 *             current, and the designer sized it for its load: fast.
 *             Default 1.
 *   t_pullup  a group whose strongest influence is a depletion-mode load
 *             ("pullup" in the netlist).  The load supplies a fixed, small
 *             current, so the delay is t_pullup scaled by the capacitance the
 *             group presents and divided by the number of loads charging it.
 *             t_pullup is therefore the time a load takes to charge one
 *             typical node.  Default 10.
 *   t_charge  a group with no driver at all, in which at least one member
 *             holds stored charge, so the charge redistributes over the
 *             group.  No current source involved, just redistribution.
 *             Default 1.
 *
 * The defaults can be overridden at run time with the environment variables
 * TIMED6502_T_STRONG, TIMED6502_T_PULLUP and TIMED6502_T_CHARGE, which is how
 * the delay sweep in the test suite works.  TIMED6502_MAX_SETTLE overrides the
 * simulated time after which a settle is declared an oscillation.
 */
void nl_set_delays(unsigned t_strong, unsigned t_pullup, unsigned t_charge);

/*
 * How long a rise through depletion-mode loads takes.
 *
 *   NL_PULLUP_LAYOUT  t_pullup * C(group) / loads(group), with C taken from
 *                     the real layout geometry.  This is the model.
 *   NL_PULLUP_COUNT   the same, but every node counts as one unit of
 *                     capacitance, so only the size of the group matters.
 *   NL_PULLUP_FLAT    a flat t_pullup, ignoring how much is being charged.
 *
 * The last two are diagnostics: they let the test suite show which ingredient
 * of the model is doing the work.  Selectable at run time with
 * TIMED6502_PULLUP_MODEL=layout|count|flat.
 */
#define NL_PULLUP_LAYOUT 0
#define NL_PULLUP_COUNT 1
#define NL_PULLUP_FLAT 2
void nl_set_pullup_model(int model);
int nl_get_pullup_model(void);

/*
 * Install a per-node relative capacitance table.  Values are in thousandths of
 * a "typical" node, so 1000 means average.  Without this call every node is
 * treated as typical.  netlist_6502_caps.h holds the table derived from the
 * visual6502 layout.  Ignored unless the pull-up model is NL_PULLUP_LAYOUT.
 */
void nl_set_capacitances(state_t *state, const unsigned int *caps, nodenum_t count);

unsigned nl_get_t_strong(void);
unsigned nl_get_t_pullup(void);
unsigned nl_get_t_charge(void);

/* current simulation time, in time units, monotonically increasing */
unsigned long long nl_now(state_t *state);

/*
 * Optional trace hook.  Called every time a node's value is actually
 * committed, with the simulation time of the commit.  NULL by default.
 */
extern void (*nl_trace_hook)(state_t *state, nodenum_t node, BOOL newv, unsigned long long t);

/*
 * Optional node naming hook, used to make the oscillation report readable.
 * perfect6502.c installs one based on nodenames.h.
 */
extern const char *(*nl_node_name)(nodenum_t node);

/* Optional hook fired after every group resolution, for delay-model debugging. */
extern void (*nl_eval_hook)(state_t *state, const nodenum_t *group, unsigned count,
                            int strength, unsigned delay, unsigned long long t);
