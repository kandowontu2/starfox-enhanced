# ares GSU core

Imported from [ares](https://github.com/ares-emulator/ares) at
`620acad1fa87ad7e04abc1994621e21932693064` under its ISC license.
`UPSTREAM.json` records the hashes of the unmodified files.

The processor instruction and register definitions come from
`ares/component/processor/gsu`. Pixel plotting comes from
`ares/sfc/coprocessor/superfx/core.cpp`.

Star Fox Enhanced supplies its own cartridge memory, register access, cache,
bounded execution and standard C++ integer shim. Framework serialization and
disassembly are omitted. STOP's interrupt is delivered through the cartridge
host after the job completes. These adaptations contain no game assets or ROMs.

The cartridge host can observe selected pipelined instruction addresses and
final PLOT inks after transparency and dithering. These read-only callbacks
capture SF2 presentation poses and native pixel provenance without changing
GSU clocks, memory writes, pixel caches or instruction execution.
