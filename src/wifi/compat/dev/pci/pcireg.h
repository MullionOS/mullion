/* The PCI configuration registers the Intel drivers name. Values from the
   PCI and PCI Express specifications. MIT licence, as the tree. */
#ifndef WIFI_DEV_PCI_PCIREG_H
#define WIFI_DEV_PCI_PCIREG_H
#include "bsd.h"
typedef uint32_t pcireg_t;
typedef uint16_t pci_vendor_id_t;
typedef uint16_t pci_product_id_t;
#define PCI_ID_REG                      0x00
#define PCI_COMMAND_STATUS_REG          0x04
#define PCI_COMMAND_IO_ENABLE           0x00000001
#define PCI_COMMAND_MEM_ENABLE          0x00000002
#define PCI_COMMAND_MASTER_ENABLE       0x00000004
#define PCI_COMMAND_INTERRUPT_DISABLE   0x00000400
#define PCI_VENDOR(id)   ((id) & 0xffff)
#define PCI_PRODUCT(id)  (((id) >> 16) & 0xffff)
#define PCI_REVISION(c)  ((c) & 0xff)
#define PCI_CLASS_REG    0x08
#define PCI_BAR0         0x10
#define PCI_MAPREG_START 0x10
#define PCI_PMCSR_STATE_D0 0x0000
#define PCI_MAPREG_TYPE_MEM             0x00000000
#define PCI_MAPREG_TYPE_IO              0x00000001
#define PCI_MAPREG_MEM_TYPE_32BIT       0x00000000
#define PCI_MAPREG_MEM_TYPE_64BIT       0x00000004
#define PCI_MAPREG_TYPE(mr)             ((mr) & 0x00000001)
#define PCI_MAPREG_MEM_TYPE(mr)         ((mr) & 0x00000006)
#define PCI_CAP_PWRMGMT    0x01
#define PCI_CAP_MSI        0x05
#define PCI_CAP_PCIEXPRESS 0x10
#define PCI_CAP_MSIX       0x11
#define PCI_PCIE_DCSR      0x08
#define PCI_PCIE_LCSR      0x10
#define PCI_PCIE_LCSR_ASPM_L0S 0x00000001
#define PCI_PCIE_LCSR_ASPM_L1  0x00000002
#define PCI_PCIE_DCSR2     0x28
#define PCI_PCIE_DCSR2_LTREN 0x00000400
#define PCI_MAPREG_END        0x28
#define PCI_SUBSYS_ID_REG     0x2c
#endif
