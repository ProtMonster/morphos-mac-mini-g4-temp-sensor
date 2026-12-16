/*
 * maxtempd.c - publish the Mac mini G4 MAX6642 temperatures as MorphOS sensors
 *
 * Reads the MAX6642 (local + remote temperature) and exposes both values
 * through sensors.library as SensorClass_Custom temperature sensors. Any
 * sensors.library client (SensorsList, screenbar modules, ...) can read them
 * as often as it likes; the hardware itself is only read every INTERVAL
 * seconds.
 *
 * Two readers:
 *
 *   NATIVE  maxtempd reads the MAX6642 itself, through MorphOS's own
 *           pmu.resource (the PMU's I2C pass-through). Read-only: 2, 4
 *           (default) or 7 register reads per sample (READS=), plus one
 *           manufacturer-ID read at start-up. If pmu.resource is missing
 *           or has an unknown version, NATIVE is not available.
 *
 *   CMD     optional fallback: runs an external command given with CMD=
 *           and parses lines of the form "reg00: ... [0xhhhh]" (local) and
 *           "reg01: ... [0xhhhh]" (remote), raw value / 256 = degrees C.
 *           Without CMD= there is no fallback.
 *
 * Hardware facts used here (see README.md and docs/pmu-resource.md):
 *   - Mac mini G4 (PowerMac10,1 / 10,2): device-tree node temp-monitor@190,
 *     compatible "max6642", on the I2C bus behind the PMU. reg 0x190 means
 *     PMU I2C bus 1, 8-bit address 0x90 (7-bit 0x48).
 *   - MAX6642 registers: 0x00 local, 0x01 remote (whole degrees),
 *     0x11 local ext, 0x10 remote ext (bits 7:6 = 0.25 C), 0x02 status
 *     (bit 2 = remote diode open), 0xFE manufacturer ID (0x4D, Maxim).
 *   - pmu.resource's I2C calls: see the "pmu.resource" section below.
 *
 * Build (MorphOS SDK):
 *   gcc -noixemul -O2 -Wall -o maxtempd maxtempd.c
 *
 * Usage:
 *   maxtempd [READER=AUTO|NATIVE|CMD] [CMD=<command>] [INTERVAL=<seconds>]
 *            [READS=2|4|7] [CPUONLY] [CPUOFFSET=<degrees>] [VERBOSE]
 *   defaults: READER=AUTO  INTERVAL=30  READS=4  CPUOFFSET=0
 *   AUTO uses NATIVE, or CMD if NATIVE is not available and CMD= is given.
 *   CPUONLY registers only the Processor (remote) sensor; the Mainboard
 *   (local) channel is then not read at all, which also halves the PMU
 *   transfers per sample.
 *   CPUOFFSET is added to the Processor (remote) value, -5.0 .. +5.0 C,
 *   e.g. CPUOFFSET=-1.5 or CPUOFFSET=2,25. The Mainboard value is never
 *   changed (it is the MAX6642's own die temperature).
 *   VERBOSE also prints how long each sample took.
 *   Ctrl-C quits and removes the sensors.
 *
 * The first read is retried START_RETRIES times, START_RETRY_DELAY seconds
 * apart, so a start from user-startup survives a reader that is not ready yet.
 *
 * Copyright (c) 2026 ProtMonster. License: MIT, see LICENSE.
 * https://github.com/ProtMonster/morphos-mac-mini-g4-temp-sensor
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <utility/tagitem.h>
#include <devices/timer.h>
#include <libraries/sensors.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/sensors.h>

#define DEFAULT_INTERVAL 30
#define MIN_INTERVAL     5
#define TMP_FILE         "T:maxtempd.tmp"
#define BUF_SIZE         2048
#define START_RETRIES     5     /* first-read attempts before giving up */
#define START_RETRY_DELAY 10    /* seconds between first-read attempts */

struct Library *SensorsBase = NULL;

/* Kept in the binary on purpose (the "Version" command reads it). */
static const char version[] __attribute__((used)) =
    "$VER: maxtempd 0.6 (16.12.2026) (c) 2026 ProtMonster";

static BOOL verbose = FALSE;

/* CPUONLY: no Mainboard (local) sensor, local channel never read. */
static BOOL cpu_only = FALSE;

/* CPUOFFSET: correction added to the remote (CPU) value, in degrees C. */
#define CPU_OFFSET_MAX   5.0
static DOUBLE cpu_offset = 0.0;

/* ------------------------------------------------------------------------ */
/* pmu.resource (MorphOS, ROM resident)                                     */
/* ------------------------------------------------------------------------ */

/*
 * MorphOS reaches the PMU's I2C bus through pmu.resource (pmu 50.2,
 * part of the boot image). It has no public header, so the calls below were
 * worked out by analysing the resource on a real Mac mini G4 (see
 * docs/pmu-resource.md). They are 68k-style LVO calls, made the same way
 * the SDK's ppcinline macros do it: arguments in emulated registers,
 * A6 = base.
 *
 *   LVO  -6  handle = ObtainUnit(D0 unit)        unit 0 or 1, takes a semaphore
 *   LVO -12  ReleaseUnit(A0 handle)              releases the semaphore
 *   LVO -18  rc = SetAttr(A0 handle, D0 tag, D1 value)
 *              PMUI2C_BUS  (0x504D5501) bus
 *              PMUI2C_ADDR (0x504D5502) 8-bit device address
 *              PMUI2C_SUB  (0x504D5503) register (sub-address)
 *              PMUI2C_MODE (0x504D5504) transfer mode
 *   LVO -24  n = Write(A0 handle, A1 buf, D0 len)   (never used here)
 *   LVO -30  n = Read(A0 handle, A1 buf, D0 len)    combined-mode read
 *
 * Read builds the PMU 0x9a I2C request itself, polls the result, sleeps
 * 5 ms (timer.device) while the PMU is busy, and returns the number of
 * bytes read (negative or 0 on failure).
 *
 * Because this interface is undocumented, native_init() only uses it if
 * the resource identifies itself as "pmu 50.x" with the expected jump
 * table size; any other version falls back to CMD.
 */

#include <exec/libraries.h>
#include <exec/resident.h>
#include <emul/emulinterface.h>
#include <emul/emulregs.h>

#define PMU_LVO_OBTAIN   (-6)
#define PMU_LVO_RELEASE  (-12)
#define PMU_LVO_SETATTR  (-18)
#define PMU_LVO_READ     (-30)

#define PMUI2C_BUS       0x504D5501UL
#define PMUI2C_ADDR      0x504D5502UL
#define PMUI2C_SUB       0x504D5503UL
#define PMUI2C_MODE      0x504D5504UL

#define PMU_UNIT         1      /* unit seen in use for this sensor */
#define PMU_I2C_MODE_COMBINED 2

static struct Library *PMUBase = NULL;

static APTR pmu_obtain(ULONG unit)
{
    REG_D0 = unit;
    REG_A6 = (ULONG)PMUBase;
    return (APTR)(*MyEmulHandle->EmulCallDirectOS)(PMU_LVO_OBTAIN);
}

static void pmu_release(APTR h)
{
    REG_A0 = (ULONG)h;
    REG_A6 = (ULONG)PMUBase;
    (*MyEmulHandle->EmulCallDirectOS)(PMU_LVO_RELEASE);
}

static LONG pmu_setattr(APTR h, ULONG tag, ULONG value)
{
    REG_A0 = (ULONG)h;
    REG_D0 = tag;
    REG_D1 = value;
    REG_A6 = (ULONG)PMUBase;
    return (LONG)(*MyEmulHandle->EmulCallDirectOS)(PMU_LVO_SETATTR);
}

static LONG pmu_read(APTR h, UBYTE *buf, LONG len)
{
    REG_A0 = (ULONG)h;
    REG_A1 = (ULONG)buf;
    REG_D0 = (ULONG)len;
    REG_A6 = (ULONG)PMUBase;
    return (LONG)(*MyEmulHandle->EmulCallDirectOS)(PMU_LVO_READ);
}

/* "pmu 50.2 (3.11.2018) ..." -> TRUE for any "pmu 50." */
static BOOL pmu_version_ok(void)
{
    struct Resident *res = FindResident("pmu.resource");
    const char *id, *want = "pmu 50.";

    if (res == NULL || res->rt_IdString == NULL)
        return FALSE;
    for (id = (const char *)res->rt_IdString; *want; id++, want++)
        if (*id != *want)
            return FALSE;
    return (BOOL)(PMUBase->lib_NegSize >= 6 * 6);
}

static BOOL pmu_open(void)
{
    PMUBase = (struct Library *)OpenResource("pmu.resource");
    if (PMUBase == NULL) {
        if (verbose)
            Printf("maxtempd: pmu.resource not found\n");
        return FALSE;
    }
    if (!pmu_version_ok()) {
        Printf("maxtempd: unknown pmu.resource version, native reader off\n");
        PMUBase = NULL;
        return FALSE;
    }
    return TRUE;
}

/*
 * Read one register of an I2C device behind the PMU. The unit is held
 * only for this one transfer, so other PMU users are never blocked long.
 */
static BOOL pmu_i2c_read_reg(UBYTE bus, UBYTE addr8, UBYTE reg, UBYTE *value)
{
    APTR h;
    UBYTE b = 0;
    LONG n;

    if (PMUBase == NULL)
        return FALSE;
    h = pmu_obtain(PMU_UNIT);
    if (h == NULL)
        return FALSE;
    pmu_setattr(h, PMUI2C_BUS, bus);
    pmu_setattr(h, PMUI2C_ADDR, addr8);
    pmu_setattr(h, PMUI2C_SUB, reg);
    pmu_setattr(h, PMUI2C_MODE, PMU_I2C_MODE_COMBINED);
    n = pmu_read(h, &b, 1);
    pmu_release(h);

    if (n != 1)
        return FALSE;
    *value = b;
    return TRUE;
}

/* ------------------------------------------------------------------------ */
/* MAX6642                                                                  */
/* ------------------------------------------------------------------------ */

#define MAX_BUS          1      /* PMU I2C bus, from temp-monitor@190 */
#define MAX_ADDR         0x90   /* 8-bit address (7-bit 0x48) */

#define MAX_REG_LOCAL    0x00
#define MAX_REG_REMOTE   0x01
#define MAX_REG_STATUS   0x02
#define MAX_REG_REMOTE_X 0x10
#define MAX_REG_LOCAL_X  0x11
#define MAX_REG_MAN_ID   0xFE
#define MAXIM_ID         0x4D

#define MAX_ST_OPEN      0x04   /* remote diode open: remote value invalid */

/* Plausible range; anything outside is treated as a bad read. */
#define TEMP_MIN         1.0
#define TEMP_MAX         130.0

static BOOL max_read(UBYTE reg, UBYTE *v)
{
    return pmu_i2c_read_reg(MAX_BUS, MAX_ADDR, reg, v);
}

/*
 * How many registers one sample reads (READS=2|4|7). Each register read is
 * one full PMU I2C transfer, and that is where the CPU time goes, so this
 * is the main knob for the load:
 *   2  high bytes only: whole degrees
 *   4  high + extension bytes: 0.25 C steps (default)
 *   7  status (remote diode) + high/extension/high again per channel, which
 *      catches a conversion finishing between the two bytes
 */
static LONG reads_per_sample = 4;

static BOOL temp_ok(DOUBLE t)
{
    return (BOOL)(t >= TEMP_MIN && t <= TEMP_MAX);
}

/* One channel; the scale matches the CMD reader: ((hi << 8) | ext) / 256. */
static BOOL max_read_temp(UBYTE reg_hi, UBYTE reg_ext, DOUBLE *result)
{
    UBYTE hi, ext = 0, hi2;
    int tries;

    if (reads_per_sample <= 2) {
        if (!max_read(reg_hi, &hi))
            return FALSE;
        *result = (DOUBLE)hi;
        return temp_ok(*result);
    }
    if (reads_per_sample < 7) {
        if (!max_read(reg_hi, &hi) || !max_read(reg_ext, &ext))
            return FALSE;
        *result = (DOUBLE)hi + (DOUBLE)(ext & 0xc0) / 256.0;
        return temp_ok(*result);
    }
    for (tries = 0; tries < 2; tries++) {
        if (!max_read(reg_hi, &hi) || !max_read(reg_ext, &ext) ||
            !max_read(reg_hi, &hi2))
            return FALSE;
        if (hi == hi2) {
            *result = (DOUBLE)hi + (DOUBLE)(ext & 0xc0) / 256.0;
            return temp_ok(*result);
        }
    }
    return FALSE;
}

/* Called once at start-up: is a MAX6642 really there? */
static BOOL native_init(void)
{
    UBYTE id;

    if (!pmu_open())
        return FALSE;
    if (!max_read(MAX_REG_MAN_ID, &id)) {
        Printf("maxtempd: PMU I2C bus %ld addr 0x%02lx does not answer\n",
               (LONG)MAX_BUS, (LONG)MAX_ADDR);
        PMUBase = NULL;
        return FALSE;
    }
    if (id != MAXIM_ID) {
        Printf("maxtempd: manufacturer id 0x%02lx, not a MAX6642 (0x4d)\n",
               (LONG)id);
        PMUBase = NULL;
        return FALSE;
    }
    return TRUE;
}

/*
 * Returns TRUE if both values were read; otherwise the last good values
 * stay. With READS=7 the status register is checked first (remote diode
 * open); with fewer reads an open diode shows up as an out-of-range value
 * and is rejected by temp_ok().
 */
static BOOL native_sample(DOUBLE *local, DOUBLE *remote)
{
    UBYTE status = 0;
    DOUBLE l = 0.0, r;

    if (reads_per_sample >= 7 && !max_read(MAX_REG_STATUS, &status))
        return FALSE;
    if (status & MAX_ST_OPEN) {
        if (verbose)
            Printf("maxtempd: remote diode open (status 0x%02lx)\n",
                   (LONG)status);
        return FALSE;
    }
    if (!cpu_only && !max_read_temp(MAX_REG_LOCAL, MAX_REG_LOCAL_X, &l))
        return FALSE;
    if (!max_read_temp(MAX_REG_REMOTE, MAX_REG_REMOTE_X, &r))
        return FALSE;
    if (!cpu_only)
        *local = l;
    *remote = r;
    return TRUE;
}

/* ------------------------------------------------------------------------ */
/* External reader (CMD), optional fallback                                 */
/* ------------------------------------------------------------------------ */

/* Run the reader with its output redirected to TMP_FILE. */
static BOOL run_reader(CONST_STRPTR cmd)
{
    BPTR in, out;
    LONG rc;

    in = Open("NIL:", MODE_OLDFILE);
    out = Open(TMP_FILE, MODE_NEWFILE);
    if (in == 0 || out == 0) {
        if (in) Close(in);
        if (out) Close(out);
        return FALSE;
    }

    /* Synchronous System(): the handles stay ours and must be closed here. */
    rc = SystemTags(cmd,
                    SYS_Input,  (IPTR)in,
                    SYS_Output, (IPTR)out,
                    TAG_DONE);

    Close(out);
    Close(in);
    return (BOOL)(rc == 0);
}

/* Read TMP_FILE into buf (NUL terminated). */
static BOOL read_output(char *buf, LONG size)
{
    BPTR fh;
    LONG len;

    fh = Open(TMP_FILE, MODE_OLDFILE);
    if (fh == 0)
        return FALSE;
    len = Read(fh, buf, size - 1);
    Close(fh);
    if (len <= 0)
        return FALSE;
    buf[len] = '\0';
    return TRUE;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/*
 * Find a line like " reg00: 47.75°C [0x2fc0] (local temperature)" and return
 * the bracketed 16-bit raw value divided by 256. The raw value is used
 * instead of the printed decimal so the degree sign's encoding does not
 * matter: 0x2fc0 / 256 = 47.75.
 */
static BOOL parse_reg(const char *buf, const char *key, DOUBLE *result)
{
    const char *p, *k;
    ULONG raw = 0;
    int digits = 0, d;

    for (p = buf; *p; p++) {
        for (k = key; *k && p[k - key] == *k; k++)
            ;
        if (*k == '\0')
            break;
    }
    if (*p == '\0')
        return FALSE;

    /* Look for "[0x" on the same line. */
    for (; *p && *p != '\n'; p++) {
        if (p[0] == '[' && p[1] == '0' && (p[2] == 'x' || p[2] == 'X'))
            break;
    }
    if (*p != '[')
        return FALSE;

    for (p += 3; (d = hex_digit(*p)) >= 0 && digits < 8; p++, digits++)
        raw = (raw << 4) | (ULONG)d;

    if (digits == 0 || *p != ']')
        return FALSE;

    *result = (DOUBLE)raw / 256.0;
    return TRUE;
}

/* Returns TRUE if both values were read. */
static BOOL cmd_sample(CONST_STRPTR cmd, char *buf, DOUBLE *local,
                       DOUBLE *remote)
{
    DOUBLE l = 0.0, r;

    if (!run_reader(cmd))
        return FALSE;
    if (!read_output(buf, BUF_SIZE))
        return FALSE;
    if (!parse_reg(buf, "reg01:", &r))
        return FALSE;
    if (!cpu_only && !parse_reg(buf, "reg00:", &l))
        return FALSE;
    *remote = r;
    if (!cpu_only)
        *local = l;
    return TRUE;
}

/* ------------------------------------------------------------------------ */
/* sensors.library                                                          */
/* ------------------------------------------------------------------------ */

static APTR add_temp_sensor(LONG placement, LONG interval, DOUBLE *value)
{
    struct TagItem tags[] = {
        { SENSORS_Class,                   (IPTR)SensorClass_Custom },
        { SENSORS_Type,                    (IPTR)SensorType_Temperature },
        { SENSORS_SensorPlacement,         (IPTR)placement },
        { SENSORS_UpdateFrequency,         (IPTR)(interval * 1000) },
        { SENSORS_DataIsDOUBLE,            TRUE },
        { SENSORS_Temperature_Temperature, (IPTR)value },
        { TAG_DONE,                        0 }
    };
    return AddSensor(tags);
}

static void set_temp(APTR sensor, DOUBLE *value)
{
    struct TagItem tags[] = {
        { SENSORS_Temperature_Temperature, (IPTR)value },
        { TAG_DONE,                        0 }
    };
    SetSensorAttr(sensor, tags);
}

/* ------------------------------------------------------------------------ */
/* Main loop                                                                */
/* ------------------------------------------------------------------------ */

enum { READER_AUTO, READER_NATIVE, READER_CMD };

static BOOL use_native = FALSE;

/*
 * VERBOSE only: wall-clock time of each sample, from timer.device
 * (TR_GETSYSTIME through DoIO, so no TimerBase is needed).
 */
static struct MsgPort *time_port = NULL;
static struct timerequest *time_req = NULL;

static BOOL time_open(void)
{
    time_port = CreateMsgPort();
    if (time_port == NULL)
        return FALSE;
    time_req = (struct timerequest *)
        CreateIORequest(time_port, sizeof(struct timerequest));
    if (time_req == NULL)
        return FALSE;
    if (OpenDevice("timer.device", UNIT_MICROHZ,
                   (struct IORequest *)time_req, 0) != 0) {
        DeleteIORequest((struct IORequest *)time_req);
        time_req = NULL;
        return FALSE;
    }
    return TRUE;
}

static void time_close(void)
{
    if (time_req) {
        CloseDevice((struct IORequest *)time_req);
        DeleteIORequest((struct IORequest *)time_req);
    }
    if (time_port)
        DeleteMsgPort(time_port);
}

/* Milliseconds since some fixed point (wraps after ~49 days, fine here). */
static ULONG time_ms(void)
{
    if (time_req == NULL)
        return 0;
    time_req->tr_node.io_Command = TR_GETSYSTIME;
    DoIO((struct IORequest *)time_req);
    return time_req->tr_time.tv_secs * 1000UL +
           time_req->tr_time.tv_micro / 1000UL;
}

static BOOL sample(CONST_STRPTR cmd, char *buf, DOUBLE *local, DOUBLE *remote)
{
    ULONG t0 = 0, t1;
    BOOL ok;

    if (verbose)
        t0 = time_ms();
    if (use_native)
        ok = native_sample(local, remote);
    else
        ok = cmd_sample(cmd, buf, local, remote);
    /*
     * The range check (temp_ok) has already been done on the raw value, so
     * an open diode is still caught; the correction is applied afterwards.
     */
    if (ok)
        *remote += cpu_offset;
    if (verbose && time_req) {
        t1 = time_ms();
        if (use_native)
            Printf("maxtempd: sample took %ld ms (%ld register reads)\n",
                   (LONG)(t1 - t0),
                   cpu_only ? reads_per_sample / 2 + (reads_per_sample & 1)
                            : reads_per_sample);
        else
            Printf("maxtempd: sample took %ld ms\n", (LONG)(t1 - t0));
    }
    return ok;
}

/* Sleep for the given seconds, waking every second to check Ctrl-C. */
static BOOL sleep_breakable(LONG seconds)
{
    LONG i;
    for (i = 0; i < seconds; i++) {
        if (SetSignal(0, 0) & SIGBREAKF_CTRL_C)
            return FALSE;
        Delay(50);
    }
    return (BOOL)!(SetSignal(0, 0) & SIGBREAKF_CTRL_C);
}

/*
 * Printf has no %f: hundredths of a degree, rounded, with the sign kept
 * separately so values between -1 and 0 print correctly.
 */
static LONG centi(DOUBLE v)
{
    return (LONG)(v < 0.0 ? v * 100.0 - 0.5 : v * 100.0 + 0.5);
}

static CONST_STRPTR centi_sign(LONG c)
{
    return c < 0 ? "-" : "";
}

static void print_temps(DOUBLE local, DOUBLE remote)
{
    LONG l = centi(local), r = centi(remote);
    LONG ra = r < 0 ? -r : r;

    if (cpu_only)
        Printf("remote %s%ld.%02ld C\n",
               (IPTR)centi_sign(r), ra / 100, ra % 100);
    else
        Printf("local %ld.%02ld C  remote %s%ld.%02ld C\n",
               l / 100, l % 100, (IPTR)centi_sign(r), ra / 100, ra % 100);
}

/*
 * Parse "1.5", "-2", "+0.75", "-1,25" (decimal point or comma, at most two
 * decimals) without floating-point library calls. FALSE if malformed or
 * outside -CPU_OFFSET_MAX .. +CPU_OFFSET_MAX.
 */
static BOOL parse_offset(CONST_STRPTR s, DOUBLE *result)
{
    LONG whole = 0, frac = 0, fdigits = 0, digits = 0;
    BOOL neg = FALSE;
    DOUBLE v;

    if (*s == '+' || *s == '-')
        neg = (BOOL)(*s++ == '-');
    for (; *s >= '0' && *s <= '9'; s++, digits++) {
        if (digits >= 3)
            return FALSE;
        whole = whole * 10 + (*s - '0');
    }
    if (*s == '.' || *s == ',') {
        for (s++; *s >= '0' && *s <= '9'; s++, fdigits++) {
            if (fdigits >= 2)
                return FALSE;
            frac = frac * 10 + (*s - '0');
        }
        if (fdigits == 1)
            frac *= 10;
    }
    if (*s != '\0' || (digits == 0 && fdigits == 0))
        return FALSE;
    v = (DOUBLE)whole + (DOUBLE)frac / 100.0;
    if (v > CPU_OFFSET_MAX)
        return FALSE;
    *result = neg ? -v : v;
    return TRUE;
}

/* ASCII case-insensitive compare, avoids needing utility.library. */
static BOOL same_word(CONST_STRPTR a, CONST_STRPTR b)
{
    for (; *a && *b; a++, b++) {
        char x = *a, y = *b;
        if (x >= 'a' && x <= 'z') x -= 'a' - 'A';
        if (y >= 'a' && y <= 'z') y -= 'a' - 'A';
        if (x != y)
            return FALSE;
    }
    return (BOOL)(*a == *b);
}

static LONG parse_reader(CONST_STRPTR s)
{
    if (s == NULL || same_word(s, "AUTO")) return READER_AUTO;
    if (same_word(s, "NATIVE"))            return READER_NATIVE;
    if (same_word(s, "CMD"))               return READER_CMD;
    return -1;
}

int main(void)
{
    enum { ARG_READER, ARG_CMD, ARG_INTERVAL, ARG_READS, ARG_CPUONLY,
           ARG_CPUOFFSET, ARG_VERBOSE, ARG_COUNT };
    IPTR args[ARG_COUNT] = { 0, 0, 0, 0, 0, 0, 0 };
    struct RDArgs *rda;
    CONST_STRPTR cmd = NULL;
    LONG interval = DEFAULT_INTERVAL;
    LONG reader;
    APTR s_local = NULL, s_remote = NULL;
    DOUBLE local = 0.0, remote = 0.0;
    static char buf[BUF_SIZE];
    int ret = RETURN_FAIL;
    LONG attempt;

    rda = ReadArgs("READER/K,CMD/K,INTERVAL/K/N,READS/K/N,CPUONLY/S,"
                   "CPUOFFSET/K,VERBOSE/S", (LONG *)args, NULL);
    if (rda == NULL) {
        PrintFault(IoErr(), "maxtempd");
        return RETURN_FAIL;
    }
    reader = parse_reader((CONST_STRPTR)args[ARG_READER]);
    if (reader < 0) {
        Printf("maxtempd: READER must be AUTO, NATIVE or CMD\n");
        FreeArgs(rda);
        return RETURN_FAIL;
    }
    if (args[ARG_CMD])
        cmd = (CONST_STRPTR)args[ARG_CMD];
    if (args[ARG_INTERVAL])
        interval = *(LONG *)args[ARG_INTERVAL];
    if (interval < MIN_INTERVAL)
        interval = MIN_INTERVAL;
    if (args[ARG_READS]) {
        reads_per_sample = *(LONG *)args[ARG_READS];
        if (reads_per_sample != 2 && reads_per_sample != 4 &&
            reads_per_sample != 7) {
            Printf("maxtempd: READS must be 2, 4 or 7\n");
            FreeArgs(rda);
            return RETURN_FAIL;
        }
    }
    cpu_only = (BOOL)(args[ARG_CPUONLY] != 0);
    if (args[ARG_CPUOFFSET] &&
        !parse_offset((CONST_STRPTR)args[ARG_CPUOFFSET], &cpu_offset)) {
        Printf("maxtempd: CPUOFFSET must be between -5.0 and +5.0 "
               "(e.g. CPUOFFSET=-1.5)\n");
        FreeArgs(rda);
        return RETURN_FAIL;
    }
    verbose = (BOOL)(args[ARG_VERBOSE] != 0);
    if (verbose && !time_open())
        Printf("maxtempd: timer.device not available, no timing output\n");

    SensorsBase = OpenLibrary("sensors.library", 0);
    if (SensorsBase == NULL) {
        Printf("maxtempd: cannot open sensors.library\n");
        goto out;
    }

    if (reader != READER_CMD) {
        use_native = native_init();
        if (!use_native && (reader == READER_NATIVE || cmd == NULL)) {
            Printf("maxtempd: native reader not available\n");
            goto out;
        }
    } else if (cmd == NULL) {
        Printf("maxtempd: READER=CMD needs CMD=<command>\n");
        goto out;
    }
    if (verbose)
        Printf("maxtempd: reader %s\n",
               (IPTR)(use_native ? "NATIVE (PMU I2C)" : "CMD"));

    /*
     * First sample before registering, so the sensors start with real data.
     * At boot the reader may not be usable yet, so retry a few times.
     */
    for (attempt = 1; ; attempt++) {
        if (sample(cmd, buf, &local, &remote))
            break;
        if (attempt >= START_RETRIES) {
            if (use_native)
                Printf("maxtempd: first read failed %ld times (NATIVE), giving up\n",
                       (LONG)START_RETRIES);
            else
                Printf("maxtempd: first read failed %ld times (CMD=%s), giving up\n",
                       (LONG)START_RETRIES, (IPTR)cmd);
            goto out;
        }
        if (verbose)
            Printf("maxtempd: first read failed (attempt %ld/%ld), retrying in %ld s\n",
                   attempt, (LONG)START_RETRIES, (LONG)START_RETRY_DELAY);
        if (!sleep_breakable(START_RETRY_DELAY)) {
            ret = RETURN_OK;
            goto out;
        }
    }
    if (verbose)
        print_temps(local, remote);

    /* remote = MPC7447A on-die diode, local = "CPU bottom site" (board) */
    s_remote = add_temp_sensor(SensorPlacement_Processor, interval, &remote);
    if (!cpu_only)
        s_local = add_temp_sensor(SensorPlacement_Mainboard, interval, &local);
    if (s_remote == NULL || (!cpu_only && s_local == NULL)) {
        Printf("maxtempd: AddSensor failed\n");
        goto out;
    }

    /* version + 6 skips "$VER: " */
    Printf("%s: running (%s%s), interval %ld s, Ctrl-C to quit\n",
           (IPTR)(version + 6), (IPTR)(use_native ? "native" : "cmd"),
           (IPTR)(cpu_only ? ", CPU only" : ""), interval);
    if (cpu_offset != 0.0) {
        LONG o = centi(cpu_offset), oa = o < 0 ? -o : o;
        Printf("maxtempd: CPU offset %s%ld.%02ld C\n",
               (IPTR)(o < 0 ? "-" : "+"), oa / 100, oa % 100);
    }

    while (sleep_breakable(interval)) {
        if (sample(cmd, buf, &local, &remote)) {
            set_temp(s_remote, &remote);
            if (s_local)
                set_temp(s_local, &local);
            if (verbose)
                print_temps(local, remote);
        } else if (verbose) {
            Printf("maxtempd: read failed, keeping last values\n");
        }
    }

    Printf("maxtempd: stopping\n");
    ret = RETURN_OK;

out:
    if (s_local)  RemoveSensor(s_local, NULL);
    if (s_remote) RemoveSensor(s_remote, NULL);
    if (SensorsBase) CloseLibrary(SensorsBase);
    time_close();
    DeleteFile(TMP_FILE);
    FreeArgs(rda);
    return ret;
}
