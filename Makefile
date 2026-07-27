CFLAGS = -Werror -Wall -O2
CC = cc

ENGINE = perfect6502.o netlist_sim.o
CBM = cbmbasic/cbmbasic.o cbmbasic/runtime.o cbmbasic/runtime_init.o \
      cbmbasic/plugin.o cbmbasic/console.o cbmbasic/emu.o

BINARIES = cbmbasic/cbmbasic measure tests/illegal tests/functest tests/timetrace

all: $(BINARIES)

cbmbasic/cbmbasic: $(ENGINE) $(CBM)
	$(CC) -o $@ $(ENGINE) $(CBM)

measure: $(ENGINE) measure.o
	$(CC) -o $@ $(ENGINE) measure.o

tests/illegal: $(ENGINE) tests/illegal.o
	$(CC) -o $@ $(ENGINE) tests/illegal.o

tests/functest: $(ENGINE) tests/functest.o
	$(CC) -o $@ $(ENGINE) tests/functest.o

tests/timetrace: $(ENGINE) tests/timetrace.o
	$(CC) -o $@ $(ENGINE) tests/timetrace.o

tests/%.o: tests/%.c
	$(CC) $(CFLAGS) -I. -c -o $@ $<

HEADERS = types.h netlist_sim.h perfect6502.h netlist_6502.h netlist_6502_caps.h nodenames.h
$(ENGINE) $(CBM) measure.o tests/illegal.o tests/functest.o tests/timetrace.o: $(HEADERS)

check: all
	./tests/run.sh

check-full: all
	./tests/run.sh --full

clean:
	rm -f $(ENGINE) $(CBM) measure.o tests/*.o $(BINARIES)

.PHONY: all check check-full clean
