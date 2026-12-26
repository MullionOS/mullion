/* tcp_var.h, which em(4) includes for two statistics counters it
   bumps on segmentation offload; nothing here offers that. */
#include "bsd.h"
enum { tcps_outpkttso, tcps_outbadtso };
#define tcpstat_inc(c)    do { } while (0)
#define tcpstat_add(c, n) do { (void)(n); } while (0)
