#ifndef WIN311_SENSORS_H
#define WIN311_SENSORS_H

/*
 * sensors.h - temperatures, for the Task List.
 *
 * Two sources. The firmware's ACPI thermal zones, whose _TMP the ACPICA
 * worker evaluates every two seconds and reports here (src/acpica/glue/
 * power.c); and the processor's own sensor, read when asked - Intel's
 * digital thermal sensor MSRs, or AMD's reported temperature through
 * PCI configuration space - only where the processor says it has one,
 * and never under a hypervisor, which would have to emulate the MSR.
 *
 * Plain C types and no includes: the ACPICA glue includes this too, and
 * its headers and the kernel's cannot share a file.
 */

#define SENSORS_MAX     9   /* the processor and eight zones */

struct sensor_reading {
    char name[16];          /* "CPU", or the zone's ACPI name */
    int  tenths_c;          /* tenths of a degree Celsius */
};

/* The ACPI side: how many zones there are, and one zone's reading in
   tenths of a degree Celsius. NAME is its four-character ACPI name. */
void sensor_zones(int count);
void sensor_zone(int index, const char *name, int tenths_c);

/* Everything known now: the processor first, then the zones. How many
   were written into OUT. */
int  sensors_get(struct sensor_reading *out, int max);

/* The processor's own temperature in tenths of a degree: 0, or -1 when
   this processor has no sensor this kernel reads. */
int  cpu_temperature(int *tenths_c);

#endif
