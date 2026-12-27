/*
 * power.c - batteries, the AC adapter and the lid, milestone 40.
 *
 * Found by their ids - PNP0C0A a control method battery, ACPI0003 an AC
 * adapter, PNP0C0D a lid - and read through their methods: _STA for
 * whether a battery is there, _BIX or the older _BIF for what it holds
 * when full and where its warning and low levels are, _BST for what it
 * holds now and whether it charges, _PSR for the AC adapter and _LID
 * for the lid. Each has a notify handler, which ACPICA runs on the
 * worker, so it may read the methods there; and the worker reads them all
 * every thirty seconds besides, because many machines let the charge
 * fall without saying so. What was read goes to the kernel through
 * power_report (include/power.h).
 *
 * Nothing acts on the lid yet - there is no suspend to go to - and the
 * kernel turns a fall to critical into the warning Program Manager says.
 *
 * **And the thermal zones**, for the Task List: every ThermalZone in the
 * namespace, its _TMP in tenths of a kelvin read every two seconds and
 * handed over through sensor_zone (include/sensors.h). The battery is
 * still read every thirty, on the fifteenth of those.
 */

#include "acpi.h"
#include "acclib.h"
#include "acpibridge.h"
#include "power.h"
#include "sensors.h"
#include "glue.h"

#define MAX_BAT     2
#define UNKNOWN     0xFFFFFFFFu

static ACPI_HANDLE g_bat[MAX_BAT], g_adp, g_lid;
static int         g_nbat;
static int         g_info[MAX_BAT];         /* full/warn/low read */
static UINT32      g_full[MAX_BAT], g_warn[MAX_BAT], g_low[MAX_BAT];
static unsigned    g_events;
static int         g_lid_last = -1;

#define MAX_TZ      8
static ACPI_HANDLE g_tz[MAX_TZ];
static int         g_ntz;
static unsigned    g_ticks;

static int eval_int(ACPI_HANDLE h, const char *m, UINT64 *v)
{
    ACPI_OBJECT obj;
    ACPI_BUFFER buf = { sizeof obj, &obj };

    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(h, (char *)m, NULL, &buf,
                                             ACPI_TYPE_INTEGER)))
        return -1;
    *v = obj.Integer.Value;
    return 0;
}

/* A package of integers into out[]; strings and the rest become UNKNOWN. */
static int eval_pkg(ACPI_HANDLE h, const char *m, UINT32 *out, int max)
{
    ACPI_BUFFER buf = { ACPI_ALLOCATE_BUFFER, NULL };
    ACPI_OBJECT *p;
    int i, n = -1;

    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(h, (char *)m, NULL, &buf,
                                             ACPI_TYPE_PACKAGE)))
        return -1;
    p = buf.Pointer;
    if (p) {
        n = (int)p->Package.Count;
        for (i = 0; i < max; i++)
            out[i] = i < n && p->Package.Elements[i].Type == ACPI_TYPE_INTEGER
                     ? (UINT32)p->Package.Elements[i].Integer.Value : UNKNOWN;
        AcpiOsFree(p);
    }
    return n;
}

static int valid(UINT32 v) { return v && v != UNKNOWN; }

/* _BIX is _BIF with a revision in front; either gives the full charge -
   the last one if the battery knows it, else its design - and the two
   levels the firmware wants a warning at. */
static void read_info(int i)
{
    UINT32 v[8];
    int off = 1;

    if (eval_pkg(g_bat[i], "_BIX", v, 8) < 8) {
        off = 0;
        if (eval_pkg(g_bat[i], "_BIF", v, 8) < 7) return;
    }
    g_full[i] = valid(v[off + 2]) ? v[off + 2] : v[off + 1];
    g_warn[i] = v[off + 5];
    g_low[i]  = v[off + 6];
    g_info[i] = valid(g_full[i]);
}

static void refresh(void)
{
    struct power_status st;
    UINT64 sta, x;
    UINT32 b[4], full = 0, rem = 0;
    int i, crit = 0, low = 0, any_rem = 0;

    st.acpi = 1;
    st.ac = -1;
    st.batteries = 0;
    st.percent = -1;
    st.charging = 0;
    st.level = POWER_HIGH;
    st.lid = -1;
    st.battery_events = g_events;
    st.lid_events = 0;

    for (i = 0; i < g_nbat; i++) {
        if (eval_int(g_bat[i], "_STA", &sta) == 0 && !(sta & 0x10)) {
            g_info[i] = 0;                  /* taken out: read it afresh */
            continue;
        }
        st.batteries++;
        if (!g_info[i]) read_info(i);
        if (!g_info[i] || eval_pkg(g_bat[i], "_BST", b, 4) < 4) continue;
        if (b[0] & 2) st.charging = 1;
        if (b[0] & 4) crit = 1;
        if (b[2] == UNKNOWN) continue;
        any_rem = 1;
        rem += b[2];
        full += g_full[i];
        if (valid(g_low[i])  && b[2] <= g_low[i])  crit = 1;
        if (valid(g_warn[i]) && b[2] <= g_warn[i]) low = 1;
    }
    if (any_rem && full) {
        UINT64 pc = (UINT64)rem * 100 / full;
        st.percent = pc > 100 ? 100 : (int)pc;
    }
    st.level = crit ? POWER_CRITICAL : low ? POWER_LOW : POWER_HIGH;
    if (g_adp && eval_int(g_adp, "_PSR", &x) == 0) st.ac = x ? 1 : 0;
    if (g_lid && eval_int(g_lid, "_LID", &x) == 0) st.lid = x ? 1 : 0;
    power_report(&st);
}

static void read_zones(void)
{
    int i;

    for (i = 0; i < g_ntz; i++) {
        UINT64 k;
        char nm[8];
        ACPI_BUFFER b = { sizeof nm, nm };

        nm[0] = 0;
        AcpiGetName(g_tz[i], ACPI_SINGLE_NAME, &b);
        nm[4] = 0;
        if (eval_int(g_tz[i], "_TMP", &k) == 0 && k > 0 && k < 6000)
            sensor_zone(i, nm, (int)k - 2732);
    }
}

static void periodic(void *ctx)
{
    (void)ctx;
    read_zones();
    if (++g_ticks % 15 == 0) refresh();
}

static ACPI_STATUS found_tz(ACPI_HANDLE h, UINT32 l, void *c, void **r)
{
    int i;

    (void)l; (void)c; (void)r;
    for (i = 0; i < g_ntz; i++) if (g_tz[i] == h) return AE_OK;
    if (g_ntz < MAX_TZ) g_tz[g_ntz++] = h;
    return AE_OK;
}

static void notified(ACPI_HANDLE dev, UINT32 value, void *ctx)
{
    int i;

    (void)ctx;
    for (i = 0; i < g_nbat; i++)
        if (dev == g_bat[i]) {
            g_events++;
            if (value == 0x81) g_info[i] = 0;   /* information changed */
        }
    if (dev == g_adp) g_events++;
    refresh();
    if (dev == g_lid) {
        UINT64 x;

        if (eval_int(g_lid, "_LID", &x) == 0 && (int)(x != 0) != g_lid_last) {
            g_lid_last = x != 0;
            power_lid_event(g_lid_last);
        }
    }
}

static void watch(ACPI_HANDLE h)
{
    AcpiInstallNotifyHandler(h, ACPI_DEVICE_NOTIFY, notified, NULL);
}

static ACPI_STATUS found_bat(ACPI_HANDLE h, UINT32 l, void *c, void **r)
{
    int i;

    (void)l; (void)c; (void)r;
    for (i = 0; i < g_nbat; i++) if (g_bat[i] == h) return AE_OK;
    if (g_nbat < MAX_BAT) { g_bat[g_nbat++] = h; watch(h); }
    return AE_OK;
}

static ACPI_STATUS found_adp(ACPI_HANDLE h, UINT32 l, void *c, void **r)
{
    (void)l; (void)c; (void)r;
    if (!g_adp) { g_adp = h; watch(h); }
    return AE_OK;
}

static ACPI_STATUS found_lid(ACPI_HANDLE h, UINT32 l, void *c, void **r)
{
    UINT64 x;

    (void)l; (void)c; (void)r;
    if (!g_lid) {
        g_lid = h;
        watch(h);
        if (eval_int(h, "_LID", &x) == 0) g_lid_last = x != 0;
    }
    return AE_OK;
}

void power_scan(void)
{
    struct power_status st;

    AcpiGetDevices("PNP0C0A", found_bat, NULL, NULL);
    AcpiGetDevices("ACPI0003", found_adp, NULL, NULL);
    AcpiGetDevices("PNP0C0D", found_lid, NULL, NULL);
    AcpiWalkNamespace(ACPI_TYPE_THERMAL, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX,
                      found_tz, NULL, NULL, NULL);
    sensor_zones(g_ntz);
    read_zones();
    refresh();
    power_get(&st);
    AcpiOsPrintf("power: %d batter%s, %s, lid %s\n", g_nbat,
                 g_nbat == 1 ? "y" : "ies", !g_adp ? "no AC adapter"
                 : st.ac == 1 ? "on AC" : st.ac == 0 ? "on battery"
                 : "AC unknown",
                 st.lid < 0 ? "none" : st.lid ? "open" : "closed");
    if (st.percent >= 0)
        AcpiOsPrintf("power: %d per cent%s\n", st.percent,
                     st.charging ? ", charging" : "");
    if (g_ntz) AcpiOsPrintf("power: %d thermal zone%s\n", g_ntz,
                            g_ntz == 1 ? "" : "s");
    acb_worker_every(periodic, 2000);
}

/* ---- the self-check, on the test table ---------------------------- */

extern const unsigned char g_pwrtest_ssdt[];

static void tset(UINT64 state, UINT64 rem, UINT64 ac)
{
    ACPI_OBJECT a[3];
    ACPI_OBJECT_LIST l = { 3, a };

    a[0].Type = a[1].Type = a[2].Type = ACPI_TYPE_INTEGER;
    a[0].Integer.Value = state;
    a[1].Integer.Value = rem;
    a[2].Integer.Value = ac;
    AcpiEvaluateObject(NULL, "\\_SB.TSET", &l, NULL);
    AcpiOsWaitEventsComplete();
}

static void tlid(UINT64 open)
{
    ACPI_OBJECT a;
    ACPI_OBJECT_LIST l = { 1, &a };

    a.Type = ACPI_TYPE_INTEGER;
    a.Integer.Value = open;
    AcpiEvaluateObject(NULL, "\\_SB.TLID", &l, NULL);
    AcpiOsWaitEventsComplete();
}

/*
 * A battery, an AC adapter and a lid out of tools/mkacpitest.py's table,
 * which QEMU's firmware has none of. Eight bits: the table loaded; all
 * three found; the first reading - 12 per cent, discharging, on battery,
 * lid open; a status change sent by Notify reaching the reading - 75 per
 * cent, charging, on AC; the event counted; down to critical raising the
 * warning once and only once; the lid closing heard; and opening again.
 */
void acpica_power_selftest(void)
{
    static const char *const what[] = {
        "the test table loaded", "a battery, an AC adapter and a lid",
        "the first reading", "a Notify reaching the reading",
        "the status events counted", "one critical warning",
        "the lid closing", "the lid opening", "the thermal zone at 40.0 C",
    };
    struct power_status st;
    unsigned bits = 0, i, ev0, lid0;
    UINT32 idx;

    if (ACPI_SUCCESS(AcpiLoadTable((ACPI_TABLE_HEADER *)g_pwrtest_ssdt,
                                   &idx)))
        bits |= 1u << 0;
    power_scan();
    if (g_nbat >= 1 && g_adp && g_lid) bits |= 1u << 1;

    power_get(&st);
    if (st.percent == 12 && !st.charging && st.ac == 0 && st.lid == 1 &&
        st.level == POWER_HIGH && st.batteries == 1)
        bits |= 1u << 2;
    ev0 = st.battery_events;
    lid0 = st.lid_events;
    power_take_warning();

    tset(2, 36000, 1);
    power_get(&st);
    if (st.percent == 75 && st.charging && st.ac == 1) bits |= 1u << 3;
    if (st.battery_events >= ev0 + 2) bits |= 1u << 4;

    tset(1, 2000, 0);                   /* 4 per cent, under _BIF's low */
    i = (unsigned)power_take_warning();
    tset(1, 1900, 0);                   /* still critical: no second one */
    if (i == 1 && !power_take_warning()) {
        power_get(&st);
        if (st.level == POWER_CRITICAL) bits |= 1u << 5;
    }

    tlid(0);
    power_get(&st);
    if (st.lid == 0 && st.lid_events == lid0 + 1) bits |= 1u << 6;
    tlid(1);
    power_get(&st);
    if (st.lid == 1 && st.lid_events == lid0 + 2) bits |= 1u << 7;

    tset(1, 6000, 0);                   /* back as it began */
    power_take_warning();

    {
        struct sensor_reading sr[SENSORS_MAX];
        int n = sensors_get(sr, SENSORS_MAX), k;

        for (k = 0; k < n; k++)
            if (sr[k].name[0] == 'T' && sr[k].name[1] == 'Z'
                && sr[k].name[2] == '0' && sr[k].name[3] == '0'
                && sr[k].tenths_c == 400) bits |= 1u << 8;
    }

    for (i = 0; i < 9; i++)
        if (!(bits & (1u << i))) AcpiOsPrintf("power: %s WRONG\n", what[i]);
    AcpiOsPrintf("power selftest %s, %u of 511\n",
                 bits == 511 ? "OK" : "WRONG", bits);
}
