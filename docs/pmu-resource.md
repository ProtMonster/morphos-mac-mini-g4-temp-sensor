# pmu.resource I2C interface (as used by maxtempd)

`pmu.resource` (ident `pmu 50.2 (3.11.2018)`) is part of the MorphOS boot
image on PowerPC Macs. It has no public header or autodoc. The interface
below was worked out, for interoperability, by inspecting the resource's
jump table and code in memory on a Mac mini G4 running MorphOS. No code from
the resource is included in this project.

It may change in any MorphOS release. maxtempd therefore only uses it when
the resident ident starts with `pmu 50.` and the jump table has at least six
entries.

## Calling convention

68k-style library calls: arguments in the emulated registers, `A6` = the base
returned by `OpenResource("pmu.resource")`, call through
`MyEmulHandle->EmulCallDirectOS(lvo)`. This is the same mechanism the
SDK's `ppcinline` macros use.

## Functions

| LVO | Name used here | Inputs | Result |
|---|---|---|---|
| -6  | ObtainUnit  | D0 = unit (0 or 1) | handle, or NULL. Takes the unit's semaphore. |
| -12 | ReleaseUnit | A0 = handle | none. Releases the semaphore. |
| -18 | SetAttr     | A0 = handle, D0 = tag, D1 = value | 0, or -1 for a NULL handle |
| -24 | Write       | A0 = handle, A1 = buffer, D0 = length | not used by maxtempd |
| -30 | Read        | A0 = handle, A1 = buffer, D0 = length | bytes read; 0 or negative on error |
| -36 | (zero-length read) | A0 = handle | not used by maxtempd |

SetAttr tags:

| Tag | Meaning |
|---|---|
| `0x504D5501` | bus |
| `0x504D5502` | 8-bit device address |
| `0x504D5503` | register (sub-address) |
| `0x504D5504` | transfer mode (2 = combined) |

`Read` builds the PMU I2C request (PMU command `0x9a`: bus, mode, address,
sub-address, read address, count), sends it through a lower PMU layer, then
polls the PMU status until the data arrives. It sleeps 5 ms on
`timer.device` when the PMU reports busy, up to 64 times.

## Measured cost

On a Mac mini G4 one register read takes about 20 ms of wall-clock time,
spent in the PMU layer. maxtempd keeps the number of reads small (`READS=`)
and the interval long (`INTERVAL=`).

## The sensor

| Item | Value |
|---|---|
| Device tree node | `temp-monitor@190`, compatible `max6642` |
| Bus / address | PMU I2C bus 1, 8-bit address `0x90` (7-bit `0x48`) |
| Unit used | 1 |
| Registers | `0x00`/`0x11` local, `0x01`/`0x10` remote (bits 7:6 of the extension byte = 0.25 °C), `0x02` status (bit 2: remote diode open), `0xFE` manufacturer ID = `0x4D` |
