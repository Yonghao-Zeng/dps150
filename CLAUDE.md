# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

A MIDAS frontend for DPS150 programmable power supplies over USB serial (115200 baud). One source file (`dps150_fe.cxx`); the compiled `dps150_fe` binary is a MIDAS slow-control frontend that supports up to 4 devices.

## Build

`MIDASSYS` env var is required (no default path):

```
export MIDASSYS=/path/to/midas
make
```

`*.o` and `dps150_fe` are gitignored. There is no test suite or lint step.

## Architecture

`dps150_fe.cxx` is structured in three layers, top to bottom:

1. **Serial protocol defines** — DPS150 frame headers (0xF1 cmd / 0xF0 resp), command opcodes, register addresses, `DPS150_MAX_DEV = 4`. Frames are length-prefixed with a single-byte additive checksum.
2. **`DPS150Device` class** — POSIX `termios` wrapper. Owns the fd, runs the init1/init2 handshake, exposes `connect_device / disconnect / apply_voltage / apply_current / apply_output / read_status`. The only place in the file that calls `read()` / `write()`.
3. **MIDAS frontend glue** — `equipment[]` table (periodic, 2000 ms), `frontend_init`, `read_periodic_event`. All other MIDAS hooks (`begin_of_run`, `pause_run`, `frontend_loop`, etc.) are stubs returning `SUCCESS`.

## ODB layout

```
/Equipment/DPS150%02d/
├── Settings/Devices/Device<i>/
│   ├── SerialPort                       # default = first ttyACM*/ttyUSB* in /dev
│   ├── Vset (V), Iset (A), Output       # setpoints (user-writable)
│   └── Vmon (V), Imon (A), Status       # written by readout
└── Variables/Vmon_B<i>, Imon_B<i>, Vset_B<i>, Iset_B<i>, Output_B<i>   # history
```

`num_devices` is the highest index with an ODB key present (1..`DPS150_MAX_DEV`). Adding a new device = creating its ODB subtree; no code change needed.

## Periodic readout

`read_periodic_event` runs every 2000 ms. Per device: read ODB → (re)connect if SerialPort changed → push Vset/Iset/Output to hardware if they differ from cached `last_*` → read Vmon/Imon back → update Status string + history Variables → emit `VAR<i>` MIDAS bank of 5 floats.

The `last_*` caches ensure a steady-state tick performs no serial writes.

## Gotchas

- **odbxx initializer lists mis-parse `/`-prefixed strings.** `SerialPort` is set via direct assignment after `connect_and_fix_structure`, not in the initializer list (see comment at `dps150_fe.cxx:262`).
- **No automated tests.** Only the build catches compile errors; functional regressions show up only at runtime against real hardware.
- **Cmd/resp headers aren't symmetric.** `DPS150_HDR_CMD` = 0xF1, `DPS150_HDR_RESP` = 0xF0 — easy to flip when editing `send_pkt` vs the parser in `recv_vi`.
- **`detect_default_serial()` only runs at fresh ODB creation.** Once a `SerialPort` key exists, the user's value wins — the auto-detect is a one-time fallback for new installs.