# morphos-mac-mini-g4-temp-sensor

**maxtempd**: a MorphOS sensor daemon for the Mac mini G4 temperature sensor.

*[Magyar változat](README.hu.md)*

A small MorphOS daemon that makes the **Mac mini G4** temperature sensor
(Maxim MAX6642) visible to the system. It registers two temperature sensors
in `sensors.library`, so any sensor client (SensorsList, screenbar modules,
...) can show the CPU and board temperatures.

On the Mac mini G4 the fan is controlled by the PMU on its own, so MorphOS
has no built-in sensor for this machine. maxtempd fills that gap.

| Sensor | Placement | Source |
|---|---|---|
| remote | Processor | MAX6642 remote channel (CPU diode) |
| local  | Mainboard | MAX6642 local channel (on the board) |

## How it works

- The MAX6642 sits on the PMU's I2C bus: **bus 1, 8-bit address 0x90**
  (device tree node `temp-monitor@190`).
- maxtempd reaches it through MorphOS's own **`pmu.resource`**, which
  serialises access with everything else that talks to the PMU. maxtempd
  never touches the hardware directly.
- It reads the chip every `INTERVAL` seconds and keeps the last value in
  between, so clients can poll as often as they like at no extra cost.
- At start-up it checks the manufacturer ID (0x4D). If `pmu.resource` is
  missing or has an unknown version, or the ID does not match, it quits.

The `pmu.resource` interface is undocumented. It is described in
[docs/pmu-resource.md](docs/pmu-resource.md).

## Why the real sensor is read less often than clients ask

The MAX6642 is not wired to the CPU. It hangs off the PMU, a separate
microcontroller that also handles power, sleep, the clock and the fan. Every
register read is a request to the PMU over a slow, handshaked serial link,
and the PMU then runs the I2C transfer itself. In MorphOS's PMU layer one
register takes about **20 ms**, and the link to the PMU is occupied
meanwhile.

Reading the chip every time a client asks (screenbar modules often poll
every 1-2 seconds) would cause a constant, noticeable load. The temperatures
change slowly anyway, so maxtempd reads the chip every `INTERVAL` seconds
(30 by default) and answers clients from the last value in between. Clients
can poll as often as they like; the displayed value simply changes at most
once per interval.

## Why is the "Mainboard" sensor warmer than the "Processor" sensor?

Many owners will see the local (Mainboard) value a few degrees above the
remote (Processor) value, e.g. about 53 °C vs 49 °C at idle. This is normal
on this machine. The likely reasons:

- **The "local" sensor is the MAX6642 chip itself.** It measures its own
  die temperature. Open Firmware calls this channel "CPU bottom site", so the
  chip sits on the logic board under or near the CPU, among other warm parts
  (northbridge, GPU, voltage regulators) and away from the direct airflow.
  It shows how warm that part of the board is, not the CPU.
- **The CPU has the heatsink and the fan.** The remote channel reads the
  thermal diode inside the CPU die ("CPU on die" in Open Firmware). The CPU
  is the part the cooling is designed around, and the PMU adjusts the fan to
  keep it in range, so it can end up cooler than the board around it.
- **Diode readings carry an offset (uncertain how much here).** A remote
  diode reading depends on the diode's ideality factor and series
  resistance. The MAX6642 assumes a typical value; if the CPU's diode
  differs, the reading is shifted by a few degrees. It is not known whether
  Apple applied a correction for this in Mac OS X. By default maxtempd shows
  the raw values; if you know your CPU reads high or low, `CPUOFFSET=`
  corrects the Processor value (see Usage).

These are explanations, not measurements of the board: the exact position of
the chip and the size of any offset have not been verified. A published load
test on another Mac mini G4 (under Mac OS X) fits them: under CPU load both
values rose, the board value more than the CPU value, and it stayed higher.

## CPU cost

Each register read is a full PMU I2C transfer and takes about **20 ms**,
spent in MorphOS's PMU layer. One sample costs `READS × 20 ms`:

| READS | Registers per sample | Resolution | Time per sample |
|---|---|---|---|
| 2 | high bytes only | 1 °C | ~41 ms |
| 4 (default) | high + extension bytes | 0.25 °C | ~83 ms |
| 7 | status + high/extension/high again | 0.25 °C, extra checks | ~150 ms |

With the defaults (`INTERVAL=30 READS=4`) that is about 0.3 % average load.
A CPU meter with a short averaging window shows it as a brief spike every
30 seconds.

With `CPUONLY` the Mainboard channel is not read at all, so a sample needs
only half the register reads (e.g. 2 instead of 4 with the default `READS=4`,
about 41 ms).

## Requirements

- Mac mini G4 (PowerMac10,1 / 10,2) running MorphOS 3.x with `pmu.resource`
  50.x (part of the boot image)
- MorphOS SDK to build

## Build

    git clone https://github.com/ProtMonster/morphos-mac-mini-g4-temp-sensor
    cd morphos-mac-mini-g4-temp-sensor
    make

or

    gcc -noixemul -O2 -Wall -o maxtempd maxtempd.c

## Usage

    maxtempd [READER=AUTO|NATIVE|CMD] [CMD=<command>] [INTERVAL=<seconds>]
             [READS=2|4|7] [CPUONLY] [CPUOFFSET=<degrees>] [VERBOSE]

| Option | Default | Meaning |
|---|---|---|
| `INTERVAL` | 30 | seconds between hardware reads (minimum 5) |
| `READS` | 4 | registers per sample, see the table above |
| `CPUONLY` | off | registers only the Processor (remote) sensor; the Mainboard (local) sensor is not created and its registers are not read |
| `CPUOFFSET` | 0 | correction added to the Processor value, from -5.0 to +5.0 °C, at most two decimals, `.` or `,` as decimal mark (e.g. `CPUOFFSET=-1.5`); the Mainboard value is never changed |
| `READER` | AUTO | `NATIVE` = pmu.resource, `CMD` = external command, `AUTO` = NATIVE, or CMD if NATIVE is unavailable and `CMD=` is given |
| `CMD` | none | optional external reader; must print `reg00: ... [0xhhhh]` (local) and `reg01: ... [0xhhhh]` (remote), raw value / 256 = °C |
| `VERBOSE` | off | prints each reading and how long the sample took |

`Version maxtempd` shows the installed version, which is also printed when
the daemon starts.

Ctrl-C (or `Break`) stops the daemon and removes its sensors.

Example, CPU sensor only, reading 2 °C lower:

    Run >NIL: C:maxtempd CPUONLY CPUOFFSET=-2

There is no way to measure the right offset from software. Compare with a
known reference if you have one (e.g. the CPU value under Mac OS X on the
same machine, or the idle value right after a cold start, when the CPU and
board are close to room temperature). The MAX6642 itself is specified to
±1 °C on the remote channel; a larger error comes from the diode, not the
chip. The ±5 °C limit covers a realistic diode mismatch and stops typos.

## Install

1. Copy `maxtempd` to `SYS:C/` (or anywhere in your path).
2. Add this line to `S:user-startup`:

       Run >NIL: C:maxtempd

3. Reboot, then pick the new sensors in your screenbar module or check them
   in SensorsList.

The first read is retried a few times, so starting early during boot is fine.

If you restart maxtempd, the old sensors disappear and new ones are
registered. A screenbar module may need the sensor selected again, or a
restart, before it shows the new values.

## Safety and limitations

- **Read-only.** maxtempd never writes to the chip. It only reads registers
  0xFE, 0x00, 0x01, 0x10 and 0x11 (plus 0x02 with `READS=7`).
- **Mac mini G4 only.** Do not run it on other machines: other Macs may have
  a different device at that bus and address.
- It relies on an undocumented MorphOS interface. A future MorphOS release
  may change it. maxtempd checks the version and refuses unknown ones, but
  use it at your own risk.
- Tested on one Mac mini G4.

## Status

This project is provided as is, as a starting point for others. There is no
active support and issues are not tracked. If it does not fit your needs,
feel free to fork it and build on it.

## License

MIT, see [LICENSE](LICENSE).
