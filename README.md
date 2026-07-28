# timed6502

**Warning all the commits in here from 423f4f9 onward are fully LLM generated. I have not checked them**

A switch-level simulator for the visual6502 6502 netlist that gets the
undocumented ALU opcodes right.

`perfect6502` and `visual6502` share a netlist and a simulation engine, and both
get `ANC` ($0B, $2B), `ALR` ($4B) and `ARR` ($6B) wrong: the immediate operand
never reaches the ALU, and every result comes out as if the operand had been
$FF. The netlist is not at fault. The engine is. It resolves the whole
transistor network to a fixed point in zero time, and that hides a race which on
the real chip is decided by the fact that a heavily loaded internal bus takes a
long time to precharge.

This simulator keeps the group forming and the value precedence of the original
engine exactly, and replaces the zero-delay settle with an event-driven one in
which a transition takes a length of time that depends on what is driving it and
on how much capacitance it has to move.

Correctness and clarity are the goals here. It is about three times slower than
`perfect6502` and that is fine.

    make            build cbmbasic, measure and the tests
    make check      run the test suite, about eight minutes
    make check-full run it including the 256x256 operand sweep

Where it stands: ANC $0B, ANC $2B, ALR $4B and ARR $6B agree with documented
NMOS behaviour, A and N/Z/C and ARR's V, on all 256x256 operand pairs with the
entry carry both clear and set -- 1048576 of 1048576 cases. perfect6502 gets
1100 of 1600 on the same test at the coarser 10x10 grid. Of all 256 opcodes,
only $0B, $2B, $4B, $6B and $BB behave differently from perfect6502; all five
are undocumented and all five now match published illegal-opcode
documentation.


## The bug

Take `ANC #$3C` with A = $5A. The right answer is A = $18.

The PLA decodes $0B into `ORS` (not `ANDS`) together with `ACSB`, `SBDB` and
`DL/DB`. That ties the accumulator's output driver and the data latch's driver
onto one merged SB/IDB net, and the precharged net does a wire-AND: it carries
`A & imm`. The ALU then passes that value through by ORing it with itself.

The old engine computes this correctly during phi2. Both ALU input latches,
`alua` and `alub`, correctly read $18. The value is then destroyed in the next
half-cycle. Instrumenting the old engine to report which settling round each
node changes in, for the half-cycle right after the operands are set up:

    ANC $0B (wrong)                        AND $29 (right, by luck)
    round 0: clk0        0 -> 1            round 0: clk0        0 -> 1
    round 4: cp1         1 -> 0            round 4: cp1         1 -> 0
    round 5: sb1         0 -> 1            round 6: SBADD       1 -> 0
    round 5: idb1        0 -> 1            round 6: DBADD       1 -> 0
    round 5: alua1       0 -> 1            round 6: ACSB        1 -> 0
    round 5: alub1       0 -> 1            round 7: idb1        0 -> 1
    round 6: SBADD       1 -> 0
    round 6: DBADD       1 -> 0
    round 6: ACSB        1 -> 0

`cp1` disconnects the data latch that was holding the bus down with the
immediate. It settles four logic levels away from `clk0`. The ALU input
isolation, `SB/ADD` and `DB/ADD`, settles at six. In the two rounds in between,
the immediate's pull-down is already gone while the accumulator's precharged
driver node (node 929, a pull-up) is still attached, so the net floats up and
takes `alua` and `alub` with it. `AND` survives only because `SBDB` is off
there, so IDB has no pull-up source at all and stays at `contains_nothing` until
after the ALU inputs have detached.

Freezing `alua0-7` and `alub0-7` for that one half-cycle makes all four opcodes
match documented hardware on every operand pair. So the fault is entirely in
*when* values are committed.


## The timing model

Group forming is unchanged: flood fill through conducting transistors, stopping
at vss and vcc. The value precedence is unchanged:

    vss > vcc > pulldown > pullup > stored-high > nothing

What changes is that resolving a group does not assign the value. It *schedules*
the value, at a time that depends on how the group is driven:

| the group's strongest influence | delay | why |
| --- | --- | --- |
| a conducting path to vss or vcc, or an active pulldown | `t_strong` | an enhancement transistor sourcing or sinking current, sized by the designer for its load |
| an off-chip driver (a pin the harness is holding) | `t_strong` | external memory drives the data bus hard |
| a depletion-mode load, and nothing better | `t_pullup * C(group) / loads(group)` | a load device supplies a fixed, small current, so `t = C dV / I` |
| no driver, but a member holds charge | `t_charge` | charge redistributing over the group, no current source involved |
| no driver and no charge | none | the group holds what it has |

A pending transition is dropped as soon as a re-evaluation says the node is no
longer heading there, and brought forward if the group acquires a faster driver.
A transition that is already in flight is never pushed further out, or a busy
network would never resolve.

The cancellation is the mechanism that fixes ANC. When `SB/ADD` opens, `alua1`
becomes a group of one with no driver and no charge, so its pending rise is
cancelled and the latch keeps the $18 it captured. The bus goes on precharging
and reaches a one a long time later, with the ALU inputs no longer connected to
it.

### `C(group)`: where the capacitances come from

`netlist_6502_caps.h` is generated from the polygon geometry in visual6502's
`segdefs.js`. For every node, the areas of all its metal, polysilicon and
diffusion polygons are summed with the shoelace formula and expressed in
thousandths of the median node area, so a typical node has capacitance 1000.
This is a relative proxy, not an extraction in farads, and it is used for
nothing except scaling the delay of a rise through depletion loads.

It is doing real work. At the deciding moment in `ANC $0B`:

| node | capacitance | role |
| --- | --- | --- |
| node 38 | 806 | the one slow rise on the path that turns `SB/ADD` off |
| `sb1` | 8144 | |
| `idb1` | 11706 | |
| `alub1` | 1625 | |
| `alua1` | 890 | |
| node 929 | 1254 | the accumulator's precharged driver node |

The merged bus group totals 25200 against node 38's 806, a ratio of 31. At
`t_pullup = 10` that is a delay of 252 against 8.

### Why a flat pull-up delay does not work

"Pull-ups are slow, pull-downs are fast" on its own does not fix this, at any
value of `t_pullup`. The path that turns `SB/ADD` off contains a pull-up rise
too, on node 38, so scaling all pull-up rises equally scales both sides of the
race and the bus keeps its two-gate lead. The engine can be run this way with
`TIMED6502_PULLUP_MODEL=flat`, and it fails identically at every `t_pullup` from
1 to 1000:

    flat  t_pullup=1     1100/1600 cases match documented hardware
    flat  t_pullup=1000  1100/1600 cases match documented hardware

Here is the same half-cycle as the round table above, run with a flat pull-up
delay. `t+` is time from the start of the half-cycle:

    t+1   clk0         -> 1
    t+15  cp1          -> 0
    t+25  idb1         -> 1     <-- the bus precharges
    t+25  alub1        -> 1     <-- and takes the ALU input latches with it
    t+25  sb1          -> 1
    t+25  alua1        -> 1
    t+27  dpc11_SBADD  -> 0     <-- the isolation arrives two units too late
    t+27  dpc9_DBADD   -> 0
    ...   final A=5A            (wrong; should be 18)

And with the load-dependent delay:

    t+1   clk0         -> 1
    t+37  cp1          -> 0
    t+47  dpc11_SBADD  -> 0     <-- the isolation arrives first
    t+47  dpc9_DBADD   -> 0
    t+47  dpc24_ACSB   -> 0
    t+72  clk2out      -> 1
    t+73  idb1         -> 1     <-- the bus precharges 26 units later,
    t+73  sb1          -> 1         with the ALU inputs already detached
    ...   final A=18            (right)

`alua1` and `alub1` do not appear at all: their pending rises were cancelled at
t+47.

The essential ingredient is that the delay scales with how much capacitance is
tied together, not that pull-ups are slower than pull-downs in the abstract.
Using the layout areas is the physically grounded way to say that, but even the
crude proxy of counting nodes in the group works
(`TIMED6502_PULLUP_MODEL=count`): it gives the bus a factor of 6 over node 38
instead of 31, and that is already enough. Both are reported by the test suite.

### Delays are not a knob that was tuned

The three parameters can be set with `nl_set_delays()` or from the environment:

    TIMED6502_T_STRONG=1 TIMED6502_T_PULLUP=10 TIMED6502_T_CHARGE=1

`t_pullup` is the only interesting one, and the correct answer for all four
opcodes is stable over `t_pullup` from 2 to at least 50000, a factor of 25000.
Over that whole range cbmbasic's boot is byte-identical half-cycle by
half-cycle, and so are 199824 half-cycles of the Klaus Dormann functional test.

There is one failing value at each end, and both fail loudly rather than
quietly:

`t_pullup = 1` rings. The delay is `t_pullup * C / 1000` in integer arithmetic,
so at 1 every group with less than a typical node's worth of capacitance
collapses onto the one time unit floor, the model stops being able to order
anything, and the ALU carry chain ends up in a limit cycle. The operand sweep
happens to pass anyway; the functional test does not get far before the
oscillation detector fires.

Above about 10000, a settle takes longer than the default `max_settle_time` of
1000000 time units and the oscillation detector fires on a settle that would
have finished. Raising `TIMED6502_MAX_SETTLE` to 10000000 makes `t_pullup =
50000` behave exactly like `t_pullup = 10`. This is a budget, not a cliff.


## Power-on state

A 6502 powers up with its flip-flops in whatever state they settle into, and
this engine does not settle into the same one as perfect6502: it comes up with
X=$00 S=$00 P=$46 where perfect6502 comes up with X=$C0 S=$C0 P=$02. Neither is
more right than the other; real silicon is not repeatable here either.

It matters for one thing only. cbmbasic issues its first `JSR` without ever
setting the stack pointer, so its entire boot runs on the power-on S, and every
stack access lands 192 bytes away from where it does under perfect6502. The
instruction stream is identical either way -- all 11123 (PC, IR) transitions of
the boot agree -- but a naive per-half-cycle diff of the boot is meaningless.

`cbmbasic --trace N` therefore installs a prologue in front of the reset vector
that puts S, P, A, X and Y into a known state first; see
`normalize_power_on_state` in `cbmbasic/cbmbasic.c`. With that, 33032 of the
33074 traced half-cycles of the boot are byte-identical between the two
engines, and the 42 that are not are the CPU's own reset sequence, which runs
before the prologue does. `--benchmark` does not install the prologue, so the
numbers it reports are those of an ordinary boot.


## Simultaneous transitions

Delays are integers, so transitions collide. When several events fall in the
same instant, the engine commits them one at a time and propagates the
consequences of each before looking at the next, so an event can be cancelled by
a sibling that was committed a moment earlier in the same instant. That is
exactly the sequential relaxation the original engine performs over the whole
network; the difference is that here it only ever resolves genuinely
*simultaneous* transitions, and never lets a fast signal race ahead of a slow one
that is still in flight.

This is not cosmetic. Committing a whole instant at once and only then
propagating (a Jacobi update rather than a Gauss-Seidel one) makes the ALU ring
for ever: the XOR and carry nodes of all eight bits flip together with a period
of two time units and never settle. That happens at every combination of delay
parameters, including a pure unit-delay model. The original engine avoids it
without ever noticing, because it updates node values as it walks its work list.


## Oscillation

A settle runs until the event queue is empty. If simulated time advances by more
than `max_settle_time` (default 1000000, `TIMED6502_MAX_SETTLE`) within one
settle, the network is genuinely oscillating, and the engine says so on stderr:
the busiest nodes with transition counts and a replay of the last 200 committed
transitions, all with their visual6502 signal names, and then exits. It does not
truncate a settle and carry on, which is what the 50-iteration limiter in the
original engine would do.

For scale, the longest genuine settle of this netlist is between 300 and 500
time units at the default delays, and between 40000 and 100000 at
`t_pullup=1000`. Nothing in the test suite trips the detector. For the record,
perfect6502's own 50-iteration limiter is never hit either, on cbmbasic's boot
or on `measure`; the old engine is not silently truncating anything.


## The Klaus Dormann functional test

`tests/functest.c` runs Klaus Dormann's 6502 functional test suite, which
exercises every documented opcode exhaustively, in binary and in decimal. The
suite traps both failures and completion by jumping to the address of the jump
itself, so the runner watches for the program counter to stop moving.

The whole suite is about 200 million half-cycles. perfect6502 gets through it
in a little under two hours on this machine and lands on the success trap at
$3469. This engine is about three times slower, so the same run is a five to
six hour proposition, and the test suite does not do it unless you pass
`--functest`.

What the suite does instead is check that the two engines stay in step over the
part of that run it can afford: `--checkpoint N` prints the registers and a
digest of all 64K of memory every N half-cycles. Taken out to 60 million
half-cycles, about 30% of the suite, all 29 checkpoints agree exactly, and both
engines end that budget on the same instruction with the same memory:

    ./tests/functest tests/6502_functional_test.bin --max 60000000 --checkpoint 2000000

This engine has not been run through the suite to completion. perfect6502 has,
and passes.


## Layout

    netlist_sim.c           the engine
    netlist_sim.h           its interface, and the timing controls
    netlist_6502.h          the netlist, from visual6502 via perfect6502
    netlist_6502_caps.h     per-node capacitances, generated from segdefs.js
    nodenames.h             visual6502 signal names, for diagnostics
    perfect6502.c/.h        the 6502 glue: pins, registers, clock, memory
    measure.c               perfect6502's opcode characteriser, unmodified
    cbmbasic/               perfect6502's Commodore BASIC harness
    tests/run.sh            the whole test suite
    tests/illegal.c         the operand sweep for ANC, ALR, ARR and controls
    tests/functest.c        Klaus Dormann's functional test, and the corpus
                            for the per-half-cycle regression comparison
    tests/timetrace.c       prints when each node moves, with times
    tests/golden/           reference output captured from perfect6502

`tests/6502_functional_test.bin` is Klaus Dormann's
[6502_65C02_functional_tests](https://github.com/Klaus2m5/6502_65C02_functional_tests)
binary. It is not in the repository; drop it in `tests/` and the suite will use
it, otherwise those checks are skipped.


## Provenance

The netlist, the layout geometry and the signal names are visual6502's, by Greg
James, Brian Silverman and Barry Silverman, CC BY-NC-SA 3.0. The 6502 glue, the
BASIC harness and the opcode characteriser are perfect6502's, by Michael Steil,
Brian Silverman and Barry Silverman, MIT. The engine is a rewrite; it keeps the
group and precedence logic of the original and its licence.
