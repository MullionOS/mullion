/*
 * version.c - which build this is. See include/version.h.
 */
#include "version.h"
#include "../../build/version.h"

const char *mullion_version(void) { return MULLION_VERSION; }
const char *mullion_build(void)   { return MULLION_BUILD; }
const char *mullion_commit(void)  { return MULLION_COMMIT; }

const char *mullion_identity(void)
{
    return "Mullion " MULLION_VERSION ", build " MULLION_BUILD
           " (" MULLION_COMMIT ")";
}
