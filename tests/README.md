# Tests

    tests/run.sh              the standard run, about eight minutes
    tests/run.sh --full       adds the 256x256 operand sweep
    tests/run.sh --functest   adds the complete Klaus Dormann suite

`6502_functional_test.bin` is not in the repository because it is GPL-licensed
and this tree is not. Fetch it from Klaus Dormann's
[6502_65C02_functional_tests](https://github.com/Klaus2m5/6502_65C02_functional_tests)
and drop it here:

    curl -sSLo tests/6502_functional_test.bin \
      https://raw.githubusercontent.com/Klaus2m5/6502_65C02_functional_tests/master/bin_files/6502_functional_test.bin

Without it, checks 6 and 7 are skipped and check 2 loses its per-half-cycle
column.

`golden/` holds output captured from the original perfect6502 engine, built from
`https://github.com/mist64/perfect6502`:

    measure-perfect6502.txt        `./measure`, all 256 opcodes
    functest-trace-200000.md5      md5 of `functest --trace 200000`, from
                                   half-cycle 177 on
    cbmbasic-trace-33155.md5       md5 of `cbmbasic --trace 33155`, from
                                   half-cycle 43 on
