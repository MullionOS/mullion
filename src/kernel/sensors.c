/*
 * sensors.c - temperatures for the Task List: the ACPI thermal zones the
 * worker reports, and the processor's own sensor read when asked. See
 * include/sensors.h.
 */

#include "types.h"
#include "sensors.h"
#include "io.h"

#define ZONES 8

static struct sensor_reading g_zone[ZONES];
static int g_nzones;

void sensor_zones(int count)
{
    g_nzones = count < 0 ? 0 : count > ZONES ? ZONES : count;
}

void sensor_zone(int index, const char *name, int tenths_c)
{
    uint64_t fl;
    int i;

    if (index < 0 || index >= ZONES) return;
    fl = irq_save();
    for (i = 0; i < 4 && name && name[i]; i++) g_zone[index].name[i] = name[i];
    g_zone[index].name[i] = 0;
    /* ACPI pads a short name with underscores: "TZ0_" reads as TZ0. */
    while (i > 1 && g_zone[index].name[i - 1] == '_')
        g_zone[index].name[--i] = 0;
    g_zone[index].tenths_c = tenths_c;
    irq_restore(fl);
}

int sensors_get(struct sensor_reading *out, int max)
{
    int n = 0, i, t;
    uint64_t fl;

    if (n < max && cpu_temperature(&t) == 0) {
        out[n].name[0] = 'C'; out[n].name[1] = 'P'; out[n].name[2] = 'U';
        out[n].name[3] = 0;
        out[n].tenths_c = t;
        n++;
    }
    fl = irq_save();
    for (i = 0; i < g_nzones && n < max; i++) out[n++] = g_zone[i];
    irq_restore(fl);
    return n;
}
