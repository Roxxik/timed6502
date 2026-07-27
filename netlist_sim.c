/*
 Copyright (c) 2010,2014 Michael Steil, Brian Silverman, Barry Silverman
 Copyright (c) 2026 Stefan Nitz

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in
 all copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 THE SOFTWARE.
*/

/*
 * Event-driven switch-level simulator with load-dependent NMOS delays.
 *
 * Group forming and the value precedence
 *
 *     vss > vcc > pulldown > pullup > stored-high > nothing
 *
 * are exactly those of the original perfect6502 engine, so the resolved value
 * of a group is never different.  What is different is *when* that value is
 * committed to the nodes.  Instead of relaxing the whole network to a fixed
 * point in zero time, each node transition is scheduled as an event at a
 * future simulation time, with a delay that depends on how the group is being
 * driven:
 *
 *   - a group with a conducting path to a supply, an active pulldown, or an
 *     off-chip driver is being driven by a transistor that the chip's
 *     designers sized for its load: one time unit (t_strong).
 *
 *   - a group whose only source of a high level is a depletion-mode load is
 *     being charged by a fixed, small current, so its rise time really is
 *     proportional to the capacitance it has to charge.  The delay is
 *     t_pullup scaled by the group's capacitance (taken from the visual6502
 *     layout geometry) and divided by the number of loads charging it.
 *
 *   - a group with no driver at all in which some member holds stored charge
 *     redistributes that charge over the group: t_charge.
 *
 *   - a group with no driver and no charge holds its value; no event.
 *
 * Pending events are cancelled, or brought forward, whenever a re-evaluation
 * says the node is no longer heading where it was heading.  That cancellation
 * is the whole point: it is what stops a bus that has started to precharge
 * from dragging an ALU input latch up with it after the latch has already been
 * isolated.
 *
 * See README.md.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "types.h"

typedef unsigned int count_t;
typedef unsigned long long simtime_t;

/* a transistor from the point of view of one of its two channel nodes */
typedef struct {
	nodenum_t gate;
	nodenum_t other_node;
} c1c2_t;

typedef enum {
	contains_nothing = 0,
	contains_hi = 1,
	contains_pullup = 2,
	contains_pulldown = 3,
	contains_vcc = 4,
	contains_vss = 5
} group_value;

/* capacitances are in thousandths of a typical node */
#define CAP_UNIT 1000u

/* the oscillation report replays the last HISTORY_LEN committed transitions */
#define HISTORY_LEN 200

/* one entry of the event queue */
typedef struct {
	simtime_t time;
	unsigned long seq;
	nodenum_t node;
} event_t;

typedef struct {
	nodenum_t nodes;
	nodenum_t transistors;
	nodenum_t vss;
	nodenum_t vcc;

	/* everything that describes a node */
	unsigned char *pullup;		/* depletion load, or externally forced high */
	unsigned char *pulldown;	/* pulled low, or externally forced low */
	unsigned char *forced;		/* driven from outside the chip, i.e. strongly */
	unsigned char *value;		/* the committed logic value */
	unsigned int *cap;		/* relative capacitance, CAP_UNIT == typical */

	/* transistors seen from one of their channel nodes */
	c1c2_t *nodes_c1c2s;
	count_t *nodes_c1c2offset;

	/* nodes that must be re-evaluated when a gate node changes value */
	nodenum_t *gate_deps;
	count_t *gate_dep_offset;

	/* scratch: the group currently being resolved */
	nodenum_t *group;
	count_t group_count;
	unsigned char *in_group;

	/* scratch: nodes whose group must be re-evaluated at the current instant */
	nodenum_t *dirty;
	count_t dirty_head;
	count_t dirty_tail;
	unsigned char *in_dirty;

	/* the event queue: a min-heap on (time, seq) with lazy deletion */
	simtime_t now;
	event_t *heap;
	count_t heap_count;
	count_t heap_capacity;
	unsigned long next_seq;
	simtime_t *ev_time;
	unsigned long *ev_seq;
	unsigned char *ev_pending;
	unsigned char *ev_target;
	count_t live_events;

	/* diagnostics */
	unsigned int *fire_count;
	struct {
		simtime_t t;
		nodenum_t node;
		unsigned char value;
	} history[HISTORY_LEN];
	unsigned long history_next;
} state_t;

#define INCLUDED_FROM_NETLIST_SIM_C
#include "netlist_sim.h"
#undef INCLUDED_FROM_NETLIST_SIM_C

/************************************************************
 *
 * Timing parameters
 *
 ************************************************************/

static unsigned t_strong = 1;
static unsigned t_pullup = 10;
static unsigned t_charge = 1;

/*
 * How the delay of a rise through depletion loads is worked out.  See
 * nl_set_pullup_model() in netlist_sim.h.  NL_PULLUP_LAYOUT is the model; the
 * other two exist so that the test suite can show what each ingredient
 * contributes, and in particular that a flat pull-up delay cannot work.
 */
static int pullup_model = NL_PULLUP_LAYOUT;

void
nl_set_pullup_model(int model)
{
	pullup_model = model;
}

int
nl_get_pullup_model(void)
{
	return pullup_model;
}

/*
 * If a single settle spans more simulated time than this, the network is
 * oscillating.  The longest genuine settle of this netlist measures between
 * 300 and 500 time units at the default delays, and between 40000 and 100000
 * at t_pullup=1000, so this leaves a wide margin.
 */
static simtime_t max_settle_time = 1000000ULL;

void
nl_set_delays(unsigned strong, unsigned pullup, unsigned charge)
{
	assert(strong >= 1);
	assert(pullup >= 1);
	assert(charge >= 1);
	t_strong = strong;
	t_pullup = pullup;
	t_charge = charge;
}

unsigned nl_get_t_strong(void) { return t_strong; }
unsigned nl_get_t_pullup(void) { return t_pullup; }
unsigned nl_get_t_charge(void) { return t_charge; }

void (*nl_trace_hook)(state_t *state, nodenum_t node, BOOL newv, simtime_t t) = NULL;
const char *(*nl_node_name)(nodenum_t node) = NULL;
void (*nl_eval_hook)(state_t *state, const nodenum_t *group, unsigned count,
                     int strength, unsigned delay, simtime_t t) = NULL;

static void
delays_from_environment(void)
{
	static int done = 0;
	const char *s;
	if (done)
		return;
	done = 1;
	if ((s = getenv("TIMED6502_T_STRONG")) != NULL)
		t_strong = (unsigned)atoi(s);
	if ((s = getenv("TIMED6502_T_PULLUP")) != NULL)
		t_pullup = (unsigned)atoi(s);
	if ((s = getenv("TIMED6502_T_CHARGE")) != NULL)
		t_charge = (unsigned)atoi(s);
	if ((s = getenv("TIMED6502_MAX_SETTLE")) != NULL)
		max_settle_time = (simtime_t)strtoull(s, NULL, 10);
	if ((s = getenv("TIMED6502_PULLUP_MODEL")) != NULL) {
		if (!strcmp(s, "layout"))
			pullup_model = NL_PULLUP_LAYOUT;
		else if (!strcmp(s, "count"))
			pullup_model = NL_PULLUP_COUNT;
		else if (!strcmp(s, "flat"))
			pullup_model = NL_PULLUP_FLAT;
		else {
			fprintf(stderr, "### TIMED6502_PULLUP_MODEL must be layout, count or flat\n");
			exit(2);
		}
	}
	nl_set_delays(t_strong, t_pullup, t_charge);
}

/************************************************************
 *
 * Groups
 *
 ************************************************************/

/* what resolving a group found out about it */
typedef struct {
	group_value strength;
	int forced_high;		/* the high level comes from off chip */
	unsigned long long cap;		/* total capacitance of the group */
	unsigned loads;			/* depletion loads charging it */
} resolution_t;

static void
group_clear(state_t *state)
{
	for (count_t i = 0; i < state->group_count; i++)
		state->in_group[state->group[i]] = 0;
	state->group_count = 0;
}

/*
 * Flood fill through conducting transistors, collecting the strongest
 * influence on the group and the load it presents.  Stops at vss and vcc,
 * exactly like the original engine, so that separate groups that both happen
 * to touch a supply do not get merged.
 */
static void
collect_group(state_t *state, nodenum_t n, resolution_t *r)
{
	if (n == state->vss) {
		if (r->strength < contains_vss)
			r->strength = contains_vss;
		return;
	}
	if (n == state->vcc) {
		if (r->strength < contains_vcc)
			r->strength = contains_vcc;
		return;
	}
	if (state->in_group[n])
		return;

	state->in_group[n] = 1;
	state->group[state->group_count++] = n;
	r->cap += state->cap[n];

	if (state->pulldown[n] && r->strength < contains_pulldown)
		r->strength = contains_pulldown;
	if (state->pullup[n]) {
		if (r->strength < contains_pullup)
			r->strength = contains_pullup;
		if (state->forced[n])
			r->forced_high = 1;
		else
			r->loads++;
	}
	if (state->value[n] && r->strength < contains_hi)
		r->strength = contains_hi;

	const count_t start = state->nodes_c1c2offset[n];
	const count_t end = state->nodes_c1c2offset[n + 1];
	for (count_t t = start; t < end; t++) {
		const c1c2_t c = state->nodes_c1c2s[t];
		if (state->value[c.gate])
			collect_group(state, c.other_node, r);
	}
}

static BOOL
group_is_high(group_value val)
{
	switch (val) {
	case contains_vcc:
	case contains_pullup:
	case contains_hi:
		return YES;
	case contains_vss:
	case contains_pulldown:
	case contains_nothing:
		return NO;
	}
	assert(0);
	return NO;
}

/*
 * How long the group takes to reach the value it resolved to.
 *
 * The only case that is not a flat constant is a rise through depletion-mode
 * loads.  There the current is fixed by the load devices, so t = C dV / I: the
 * delay is proportional to the capacitance of everything currently connected
 * together, and inversely proportional to the number of loads sharing the
 * work.  That is what makes a precharging bus slow while an ordinary gate
 * output, which has only itself to charge, stays fast.
 */
static unsigned
resolution_delay(const resolution_t *r)
{
	switch (r->strength) {
	case contains_vss:
	case contains_vcc:
	case contains_pulldown:
		return t_strong;
	case contains_pullup:
		if (r->forced_high)
			return t_strong;	/* an off-chip driver, not a load device */
		if (pullup_model == NL_PULLUP_FLAT)
			return t_pullup;
		{
			const unsigned loads = r->loads ? r->loads : 1;
			const unsigned long long d = (unsigned long long)t_pullup * r->cap /
			                             ((unsigned long long)CAP_UNIT * loads);
			return d < 1 ? 1 : (unsigned)d;
		}
	case contains_hi:
		return t_charge;
	default:
		/*
		 * contains_nothing: nothing in the group is high and nothing drives
		 * it, so every member already holds the target value and no event is
		 * ever scheduled.  The delay is unused.
		 */
		return t_strong;
	}
}

/************************************************************
 *
 * The event queue
 *
 ************************************************************/

static int
event_before(const event_t *a, const event_t *b)
{
	if (a->time != b->time)
		return a->time < b->time;
	return a->seq < b->seq;
}

static void
heap_push(state_t *state, event_t e)
{
	if (state->heap_count == state->heap_capacity) {
		state->heap_capacity = state->heap_capacity ? state->heap_capacity * 2 : 256;
		state->heap = realloc(state->heap, state->heap_capacity * sizeof(*state->heap));
	}
	count_t i = state->heap_count++;
	while (i > 0) {
		const count_t parent = (i - 1) / 2;
		if (!event_before(&e, &state->heap[parent]))
			break;
		state->heap[i] = state->heap[parent];
		i = parent;
	}
	state->heap[i] = e;
}

static event_t
heap_pop(state_t *state)
{
	const event_t top = state->heap[0];
	const event_t last = state->heap[--state->heap_count];
	if (state->heap_count == 0)
		return top;
	count_t i = 0;
	for (;;) {
		count_t child = 2 * i + 1;
		if (child >= state->heap_count)
			break;
		if (child + 1 < state->heap_count &&
		    event_before(&state->heap[child + 1], &state->heap[child]))
			child++;
		if (!event_before(&state->heap[child], &last))
			break;
		state->heap[i] = state->heap[child];
		i = child;
	}
	state->heap[i] = last;
	return top;
}

/* a heap entry is live only if it is still the node's current pending event */
static int
entry_is_live(const state_t *state, const event_t *e)
{
	return state->ev_pending[e->node] &&
	       state->ev_time[e->node] == e->time &&
	       state->ev_seq[e->node] == e->seq;
}

static void
heap_drop_stale(state_t *state)
{
	while (state->heap_count > 0 && !entry_is_live(state, &state->heap[0]))
		heap_pop(state);
}

static void
event_cancel(state_t *state, nodenum_t n)
{
	if (state->ev_pending[n]) {
		state->ev_pending[n] = 0;
		state->live_events--;
	}
	/* the heap entry stays behind and is recognised as stale when it surfaces */
}

static void
event_schedule(state_t *state, nodenum_t n, unsigned char target, unsigned delay)
{
	const simtime_t when = state->now + delay;

	/*
	 * A node that is already on its way to the same value keeps its original
	 * arrival time: re-evaluating a group must not push a transition that is
	 * already in flight further into the future, or a busy network would never
	 * resolve.  A shorter delay does win, because a group that has just
	 * acquired a stronger driver really does arrive sooner.
	 */
	if (state->ev_pending[n]) {
		assert(state->ev_target[n] == target);
		if (state->ev_time[n] <= when)
			return;
	} else {
		state->ev_pending[n] = 1;
		state->live_events++;
	}
	state->ev_target[n] = target;
	state->ev_time[n] = when;
	state->ev_seq[n] = state->next_seq++;

	const event_t e = { when, state->ev_seq[n], n };
	heap_push(state, e);
}

/************************************************************
 *
 * Evaluation
 *
 ************************************************************/

/*
 * The dirty set is a FIFO ring.  in_dirty[] keeps it free of duplicates, so it
 * never holds more than `nodes` entries and a ring of nodes+1 slots suffices.
 */
static void
dirty_add(state_t *state, nodenum_t n)
{
	if (!state->in_dirty[n]) {
		state->in_dirty[n] = 1;
		state->dirty[state->dirty_tail] = n;
		state->dirty_tail = (state->dirty_tail + 1) % (state->nodes + 1);
	}
}

static int
dirty_pop(state_t *state, nodenum_t *out)
{
	if (state->dirty_head == state->dirty_tail)
		return 0;
	*out = state->dirty[state->dirty_head];
	state->dirty_head = (state->dirty_head + 1) % (state->nodes + 1);
	state->in_dirty[*out] = 0;
	return 1;
}

/*
 * Resolve the group that node n belongs to and schedule, cancel or leave alone
 * the pending event of every member.  This never commits a value.
 */
static void
evaluate_node(state_t *state, nodenum_t n)
{
	resolution_t r = { contains_nothing, 0, 0, 0 };

	group_clear(state);
	collect_group(state, n, &r);

	const BOOL target = group_is_high(r.strength);
	const unsigned delay = resolution_delay(&r);

	for (count_t i = 0; i < state->group_count; i++) {
		const nodenum_t m = state->group[i];
		if (state->value[m] == target)
			event_cancel(state, m);
		else
			event_schedule(state, m, target, delay);
	}

	if (nl_eval_hook)
		nl_eval_hook(state, state->group, state->group_count, (int)r.strength,
		             delay, state->now);
}

/*
 * Re-resolve every group that the transitions committed so far may have
 * disturbed.  This costs no simulation time: evaluation only schedules,
 * cancels and brings forward events.  Since every delay is at least one time
 * unit, nothing scheduled here can land in the current instant, so the loop
 * always terminates.
 */
static void
drain_dirty(state_t *state)
{
	nodenum_t n;
	while (dirty_pop(state, &n))
		evaluate_node(state, n);
}

static void
node_changed(state_t *state, nodenum_t n)
{
	/*
	 * The node's own group has to be looked at again, because its stored
	 * charge just changed and that can change how the group resolves, and so
	 * does everything on the far side of every transistor this node gates.
	 */
	dirty_add(state, n);
	const count_t start = state->gate_dep_offset[n];
	const count_t end = state->gate_dep_offset[n + 1];
	for (count_t i = start; i < end; i++)
		dirty_add(state, state->gate_deps[i]);
}

/*
 * Run one instant of simulated time: commit every event that is due now.
 *
 * The consequences of each commit are propagated before the next event of the
 * same instant is looked at.  That matters: an event that is due now can be
 * cancelled by a sibling event of the same instant that has already been
 * committed, and without that a switch-level network rings for ever on
 * structures whose two halves keep flipping each other.  It is the same
 * sequential relaxation the original zero-delay engine performs over the whole
 * network; here it only ever resolves genuinely *simultaneous* transitions,
 * and never lets a signal race ahead of a slower one that is still in flight.
 */
static void
run_instant(state_t *state)
{
	for (;;) {
		heap_drop_stale(state);
		if (state->heap_count == 0 || state->heap[0].time != state->now)
			break;

		const event_t e = heap_pop(state);
		const nodenum_t n = e.node;
		state->ev_pending[n] = 0;
		state->live_events--;
		if (state->value[n] != state->ev_target[n]) {
			state->value[n] = state->ev_target[n];
			state->fire_count[n]++;
			const unsigned long h = state->history_next++ % HISTORY_LEN;
			state->history[h].t = state->now;
			state->history[h].node = n;
			state->history[h].value = state->value[n];
			if (nl_trace_hook)
				nl_trace_hook(state, n, state->value[n], state->now);
			node_changed(state, n);
			drain_dirty(state);
		}
	}
	drain_dirty(state);
}

static int
compare_fire_count(const void *a, const void *b)
{
	const unsigned int *x = a, *y = b;
	return (x[1] < y[1]) - (x[1] > y[1]);
}

static void
report_oscillation(state_t *state)
{
	unsigned int (*rank)[2] = malloc(state->nodes * sizeof(*rank));
	count_t n = 0;

	for (nodenum_t i = 0; i < state->nodes; i++) {
		if (state->fire_count[i] == 0)
			continue;
		rank[n][0] = i;
		rank[n][1] = state->fire_count[i];
		n++;
	}
	qsort(rank, n, sizeof(*rank), compare_fire_count);

	fprintf(stderr,
	        "### timed6502: the network did not settle within %llu time units.\n"
	        "### %u events are still pending at t=%llu.  This is a genuine\n"
	        "### oscillation, not a truncated settle.  Busiest nodes:\n",
	        max_settle_time, state->live_events, state->now);
	for (count_t i = 0; i < n && i < 20; i++)
		fprintf(stderr, "###   node %4u %-26s %u transitions\n",
		        rank[i][0], nl_node_name ? nl_node_name(rank[i][0]) : "", rank[i][1]);

	fprintf(stderr, "### last %d committed transitions:\n", HISTORY_LEN);
	const unsigned long first = state->history_next > HISTORY_LEN ?
	                            state->history_next - HISTORY_LEN : 0;
	for (unsigned long i = first; i < state->history_next; i++) {
		const unsigned long h = i % HISTORY_LEN;
		fprintf(stderr, "###   t=%llu %4u %-26s -> %d\n",
		        state->history[h].t, state->history[h].node,
		        nl_node_name ? nl_node_name(state->history[h].node) : "",
		        state->history[h].value);
	}
	free(rank);
	exit(1);
}

void
recalcNodeList(state_t *state)
{
	const simtime_t deadline = state->now + max_settle_time;

	memset(state->fire_count, 0, state->nodes * sizeof(*state->fire_count));

	/* whatever setNode()/writeNodes()/stabilizeChip() marked */
	drain_dirty(state);

	for (;;) {
		heap_drop_stale(state);
		if (state->heap_count == 0)
			break;
		if (state->heap[0].time > deadline)
			report_oscillation(state);
		state->now = state->heap[0].time;
		run_instant(state);
	}
	assert(state->live_events == 0);
}

unsigned long long
nl_now(state_t *state)
{
	return state->now;
}

/************************************************************
 *
 * Initialization
 *
 ************************************************************/

void
nl_set_capacitances(state_t *state, const unsigned int *caps, nodenum_t count)
{
	assert(count == state->nodes);
	/* the other two models do not use the layout at all */
	if (pullup_model != NL_PULLUP_LAYOUT)
		return;
	for (nodenum_t i = 0; i < count; i++)
		state->cap[i] = caps[i] ? caps[i] : 1;
}

state_t *
setupNodesAndTransistors(netlist_transdefs *transdefs, BOOL *node_is_pullup,
                         nodenum_t nodes, nodenum_t transistors,
                         nodenum_t vss, nodenum_t vcc)
{
	delays_from_environment();

	state_t *state = calloc(1, sizeof(state_t));
	state->nodes = nodes;
	state->transistors = transistors;
	state->vss = vss;
	state->vcc = vcc;

	state->pullup = calloc(nodes, sizeof(*state->pullup));
	state->pulldown = calloc(nodes, sizeof(*state->pulldown));
	state->forced = calloc(nodes, sizeof(*state->forced));
	state->value = calloc(nodes, sizeof(*state->value));
	state->cap = calloc(nodes, sizeof(*state->cap));

	state->group = calloc(nodes, sizeof(*state->group));
	state->in_group = calloc(nodes, sizeof(*state->in_group));
	state->dirty = calloc(nodes + 1, sizeof(*state->dirty));
	state->in_dirty = calloc(nodes, sizeof(*state->in_dirty));

	state->ev_time = calloc(nodes, sizeof(*state->ev_time));
	state->ev_seq = calloc(nodes, sizeof(*state->ev_seq));
	state->ev_pending = calloc(nodes, sizeof(*state->ev_pending));
	state->ev_target = calloc(nodes, sizeof(*state->ev_target));
	state->fire_count = calloc(nodes, sizeof(*state->fire_count));

	for (nodenum_t i = 0; i < nodes; i++) {
		state->pullup[i] = node_is_pullup[i] ? 1 : 0;
		state->cap[i] = CAP_UNIT;	/* until nl_set_capacitances() knows better */
	}

	/* de-duplicate the transistors, including c1/c2 swapped duplicates */
	nodenum_t *tg = calloc(transistors, sizeof(*tg));
	nodenum_t *t1 = calloc(transistors, sizeof(*t1));
	nodenum_t *t2 = calloc(transistors, sizeof(*t2));
	count_t used = 0;
	for (count_t i = 0; i < transistors; i++) {
		const nodenum_t gate = transdefs[i].gate;
		const nodenum_t c1 = transdefs[i].c1;
		const nodenum_t c2 = transdefs[i].c2;
		BOOL found = NO;
		if (gate >= nodes || c1 >= nodes || c2 >= nodes) {
			fprintf(stderr, "### bad transistor definition %u\n", i);
			exit(1);
		}
		for (count_t j = 0; j < used; j++) {
			if (tg[j] == gate &&
			    ((t1[j] == c1 && t2[j] == c2) || (t1[j] == c2 && t2[j] == c1))) {
				found = YES;
				break;
			}
		}
		if (!found) {
			tg[used] = gate;
			t1[used] = c1;
			t2[used] = c2;
			used++;
		}
	}
	state->transistors = used;

	/* channel-node cross reference */
	count_t *count = calloc(nodes + 1, sizeof(*count));
	for (count_t i = 0; i < used; i++) {
		count[t1[i]]++;
		count[t2[i]]++;
	}
	state->nodes_c1c2offset = calloc(nodes + 1, sizeof(*state->nodes_c1c2offset));
	count_t total = 0;
	for (nodenum_t i = 0; i < nodes; i++) {
		state->nodes_c1c2offset[i] = total;
		total += count[i];
	}
	state->nodes_c1c2offset[nodes] = total;
	state->nodes_c1c2s = calloc(total ? total : 1, sizeof(*state->nodes_c1c2s));
	memset(count, 0, (nodes + 1) * sizeof(*count));
	for (count_t i = 0; i < used; i++) {
		const c1c2_t a = { tg[i], t2[i] };
		const c1c2_t b = { tg[i], t1[i] };
		state->nodes_c1c2s[state->nodes_c1c2offset[t1[i]] + count[t1[i]]++] = a;
		state->nodes_c1c2s[state->nodes_c1c2offset[t2[i]] + count[t2[i]]++] = b;
	}

	/*
	 * Gate cross reference: when a node changes value, every transistor it
	 * gates opens or closes, so both channel nodes of those transistors have
	 * to be re-evaluated.  Supplies never need re-evaluating.
	 */
	memset(count, 0, (nodes + 1) * sizeof(*count));
	for (count_t i = 0; i < used; i++) {
		if (t1[i] != vss && t1[i] != vcc)
			count[tg[i]]++;
		if (t2[i] != vss && t2[i] != vcc)
			count[tg[i]]++;
	}
	count_t *tmp_offset = calloc(nodes + 1, sizeof(*tmp_offset));
	total = 0;
	for (nodenum_t i = 0; i < nodes; i++) {
		tmp_offset[i] = total;
		total += count[i];
	}
	tmp_offset[nodes] = total;
	nodenum_t *tmp_deps = calloc(total ? total : 1, sizeof(*tmp_deps));
	memset(count, 0, (nodes + 1) * sizeof(*count));
	for (count_t i = 0; i < used; i++) {
		const nodenum_t g = tg[i];
		const nodenum_t ends[2] = { t1[i], t2[i] };
		for (int k = 0; k < 2; k++) {
			const nodenum_t e = ends[k];
			if (e == vss || e == vcc)
				continue;
			BOOL dup = NO;
			for (count_t j = 0; j < count[g]; j++)
				if (tmp_deps[tmp_offset[g] + j] == e) {
					dup = YES;
					break;
				}
			if (!dup)
				tmp_deps[tmp_offset[g] + count[g]++] = e;
		}
	}
	/* the dedup leaves holes, so pack the lists */
	state->gate_dep_offset = calloc(nodes + 1, sizeof(*state->gate_dep_offset));
	state->gate_deps = calloc(total ? total : 1, sizeof(*state->gate_deps));
	count_t out = 0;
	for (nodenum_t i = 0; i < nodes; i++) {
		state->gate_dep_offset[i] = out;
		for (count_t j = 0; j < count[i]; j++)
			state->gate_deps[out++] = tmp_deps[tmp_offset[i] + j];
	}
	state->gate_dep_offset[nodes] = out;

	free(tmp_deps);
	free(tmp_offset);
	free(count);
	free(tg);
	free(t1);
	free(t2);

	return state;
}

void
destroyNodesAndTransistors(state_t *state)
{
	free(state->pullup);
	free(state->pulldown);
	free(state->forced);
	free(state->value);
	free(state->cap);
	free(state->nodes_c1c2s);
	free(state->nodes_c1c2offset);
	free(state->gate_deps);
	free(state->gate_dep_offset);
	free(state->group);
	free(state->in_group);
	free(state->dirty);
	free(state->in_dirty);
	free(state->heap);
	free(state->ev_time);
	free(state->ev_seq);
	free(state->ev_pending);
	free(state->ev_target);
	free(state->fire_count);
	free(state);
}

void
stabilizeChip(state_t *state)
{
	for (nodenum_t i = 0; i < state->nodes; i++)
		dirty_add(state, i);
	recalcNodeList(state);
}

/************************************************************
 *
 * Node State
 *
 ************************************************************/

void
setNode(state_t *state, nodenum_t nn, BOOL s)
{
	state->pullup[nn] = s ? 1 : 0;
	state->pulldown[nn] = s ? 0 : 1;
	state->forced[nn] = 1;
	dirty_add(state, nn);
	recalcNodeList(state);
}

BOOL
isNodeHigh(state_t *state, nodenum_t nn)
{
	return state->value[nn];
}

/************************************************************
 *
 * Interfacing and Extracting State
 *
 ************************************************************/

unsigned int
readNodes(state_t *state, int count, nodenum_t *nodelist)
{
	unsigned int result = 0;
	for (int i = count - 1; i >= 0; i--) {
		result <<= 1;
		result |= isNodeHigh(state, nodelist[i]);
	}
	return result;
}

void
writeNodes(state_t *state, int count, nodenum_t *nodelist, int v)
{
	for (int i = 0; i < count; i++, v >>= 1) {
		const nodenum_t nn = nodelist[i];
		state->pullup[nn] = v & 1;
		state->pulldown[nn] = !(v & 1);
		state->forced[nn] = 1;
		dirty_add(state, nn);
	}
	recalcNodeList(state);
}
