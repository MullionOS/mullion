/*
 * The PCI attachment a BSD driver is handed, over this kernel's own
 * `struct pci_dev`: a tag IS the pci_dev, and the chipset tag is unused.
 * Legacy INTx only - pci_intr_map_msi refuses, which is what makes the
 * drivers fall back to pci_intr_map.
 *
 * Copyright (c) 2026 the Mullion authors. MIT licence, as the tree.
 */
#ifndef WIFI_DEV_PCI_PCIVAR_H
#define WIFI_DEV_PCI_PCIVAR_H
#include "bsd.h"
#include <dev/pci/pcireg.h>

struct pci_dev;
typedef void *pci_chipset_tag_t;
typedef struct pci_dev *pcitag_t;
/* A line, or since December 2026 an MSI-X table entry of the device in
   ih_tag - ih_msix is -1 for a line. */
typedef struct { int ih_irq; int ih_msix; struct pci_dev *ih_tag; }
        pci_intr_handle_t;

struct pci_attach_args {
    pci_chipset_tag_t pa_pc;
    pcitag_t          pa_tag;
    pcireg_t          pa_id;
    pcireg_t          pa_class;
    int               pa_flags;     /* no MSI here: see em(4) */
    bus_dma_tag_t     pa_dmat;
    bus_space_tag_t   pa_memt;
    int               pa_intrline;
};

struct pci_matchid { uint16_t pm_vid, pm_pid; };

pcireg_t pci_conf_read(pci_chipset_tag_t pc, pcitag_t tag, int reg);
void     pci_conf_write(pci_chipset_tag_t pc, pcitag_t tag, int reg,
                        pcireg_t v);
int      pci_get_capability(pci_chipset_tag_t pc, pcitag_t tag, int cap,
                            int *offset, pcireg_t *value);
pcireg_t pci_mapreg_type(pci_chipset_tag_t pc, pcitag_t tag, int reg);
int      pci_mapreg_map(struct pci_attach_args *pa, int reg, pcireg_t type,
                        int flags, bus_space_tag_t *tagp,
                        bus_space_handle_t *handlep, bus_addr_t *basep,
                        bus_size_t *sizep, bus_size_t maxsize);
int      pci_intr_map_msi(struct pci_attach_args *pa, pci_intr_handle_t *ih);
int      pci_intr_map_msix(struct pci_attach_args *pa, int vec,
                           pci_intr_handle_t *ih);
int      pci_intr_map(struct pci_attach_args *pa, pci_intr_handle_t *ih);
int      pci_intr_msix_count(struct pci_attach_args *pa);
struct cpu_info;
void    *pci_intr_establish_cpu(pci_chipset_tag_t pc, pci_intr_handle_t ih,
                                int level, struct cpu_info *ci,
                                int (*fn)(void *), void *arg,
                                const char *name);
int      pci_set_powerstate(pci_chipset_tag_t pc, pcitag_t tag, int state);
const char *pci_intr_string(pci_chipset_tag_t pc, pci_intr_handle_t ih);
void    *pci_intr_establish(pci_chipset_tag_t pc, pci_intr_handle_t ih,
                            int level, int (*fn)(void *), void *arg,
                            const char *name);
void     pci_intr_disestablish(pci_chipset_tag_t pc, void *cookie);
int      pci_matchbyid(struct pci_attach_args *pa,
                       const struct pci_matchid *ids, int n);
#define PCI_FLAGS_MSI_ENABLED 0x20
#endif
