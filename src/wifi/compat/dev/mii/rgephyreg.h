/*
 * The Realtek PHY registers em(4) programs on a board that pairs an
 * Intel MAC with a Realtek PHY: their numbers and the bits it sets,
 * which are the PHY's datasheet values. Written here rather than taken
 * with OpenBSD's rgephyreg.h, which carries a four-clause licence this
 * tree has not taken on. MIT licence, as the tree.
 */
#ifndef WIFI_DEV_MII_RGEPHYREG_H
#define WIFI_DEV_MII_RGEPHYREG_H
#define RGEPHY_CR               0x10    /* PHY specific control */
#define RGEPHY_CR_MDI_MASK      0x0060
#define RGEPHY_CR_ASSERT_CRS    0x0800
#define RGEPHY_SR               0x11    /* PHY specific status */
#define RGEPHY_LC               0x18    /* LED control */
#define RGEPHY_LC_RX            0x0002
#define RGEPHY_LC_DUPLEX        0x0004
#define RGEPHY_LC_LINK          0x0008
#define RGEPHY_LC_PULSE_42MS    0x2000
#define RGEPHY_LC_P2            0x1A    /* LED control, page 2 */
#define RGEPHY_PS               0x1F    /* page select */
#define RGEPHY_PS_PAGE_2        0x0002
#endif
