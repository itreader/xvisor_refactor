/**
 * @file drivers/net/ethernet/realtek/8139too.c
 * @brief 中文简要说明
 */
/*

    8139too.c: A RealTek RTL-8139 Fast Ethernet driver for Linux.

    Maintained by Jeff Garzik <jgarzik@pobox.com>
    Copyright 2000-2002 Jeff Garzik

    Much code comes from Donald Becker's rtl8139.c driver,
    versions 1.13 and older.  This driver was originally based
    on rtl8139.c version 1.07.  Header of rtl8139.c version 1.13:

    -----<snip>-----

            Written 1997-2001 by Donald Becker.
        This software may be used and distributed according to the
        terms of the GNU General Public License (GPL), incorporated
        herein by reference.  Drivers based on or derived from this
        code fall under the GPL and must retain the authorship,
        copyright and license notice.  This file is not a complete
        program and may only be used when the entire operating
        system is licensed under the GPL.

        This driver is for boards based on the RTL8129 and RTL8139
        PCI ethernet chips.

        The author may be reached as becker@scyld.com, or C/O Scyld
        Computing Corporation 410 Severn Ave., Suite 210 Annapolis
        MD 21403

        Support and updates available at
        http://www.scyld.com/network/rtl8139.html

        Twister-tuning table provided by Kinston
        <shangh@realtek.com.tw>.

    -----<snip>-----

    This software may be used and distributed according to the terms
    of the GNU General Public License, incorporated herein by reference.

    Contributors:

        Donald Becker - he wrote the original driver, kudos to him!
        (but please don't e-mail him for support, this isn't his driver)

        Tigran Aivazian - bug fixes, skbuff free cleanup

        Martin Mares - suggestions for PCI cleanup

        David S. Miller - PCI DMA and softnet updates

        Ernst Gill - fixes ported from BSD driver

        Daniel Kobras - identified specific locations of
            posted MMIO write bugginess

        Gerard Sharp - bug fix, testing and feedback

        David Ford - Rx ring wrap fix

        Dan DeMaggio - swapped RTL8139 cards with me, and allowed me
        to find and fix a crucial bug on older chipsets.

        Donald Becker/Chris Butterworth/Marcus Westergren -
        Noticed various Rx packet size-related buglets.

        Santiago Garcia Mantinan - testing and feedback

        Jens David - 2.2.x kernel backports

        Martin Dennett - incredibly helpful insight on undocumented
        features of the 8139 chips

        Jean-Jacques Michel - bug fix

        Tobias Ringstr�m - Rx interrupt status checking suggestion

        Andrew Morton - Clear blocked signals, avoid
        buffer overrun setting current->comm.

        Kalle Olavi Niemitalo - Wake-on-LAN ioctls

        Robert Kuebel - Save kernel thread from dying on any signal.

    Submitting bug reports:

        "rtl8139-diag -mmmaaavvveefN" output
        enable RTL8139_DEBUG below, and look at 'dmesg' or kernel log

*/

#define DRV_NAME    "8139too"
#define DRV_VERSION "0.9.27"

#include <asm-generic/pci-dma-compat.h>
#include <asm/io.h>
#include <asm/irq.h>
#include <asm/uaccess.h>
#include <linux/compiler.h>
#include <linux/completion.h>
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/etherdevice.h>
#include <linux/ethtool.h>
#include <linux/init.h>
#include <linux/ioport.h>
#include <linux/irqflags.h>
#include <linux/kernel.h>
#include <linux/mii.h>
#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/pci.h>
#include <linux/rtnetlink.h>
#include <linux/workqueue.h>
#include <vmm_compiler.h>
#include <vmm_modules.h>

#define RTL8139_DRIVER_NAME DRV_NAME " Fast Ethernet driver " DRV_VERSION
#define PFX                 DRV_NAME ": "

#define MODULE_DESC         "Realtek 8139 Fast Ethernet Driver"
#define MODULE_AUTHOR       "Himanshu Chauhan"
#define MODULE_LICENSE      "GPL"
#define MODULE_IPRIORITY    (VMM_NET_CLASS_IPRIORITY + 1)
#define MODULE_INIT         rtl8139_driver_init
#define MODULE_EXIT         rtl8139_driver_exit

#if 0
/* Default Message level */
#define RTL8139_DEF_MSG_ENABLE (NETIF_MSG_DRV | NETIF_MSG_PROBE | NETIF_MSG_LINK)
#else
#define RTL8139_DEF_MSG_ENABLE (0)
#endif

/* enable PIO instead of MMIO, if CONFIG_8139TOO_PIO is selected */
#ifdef CONFIG_8139TOO_PIO
#define USE_IO_OPS 1
#endif

/* define to 1, 2 or 3 to enable copious debugging info */
#define RTL8139_DEBUG 0

/* define to 1 to disable lightweight runtime debugging checks */
#undef RTL8139_NDEBUG

#if RTL8139_DEBUG
/* note: prints function name for you */
#define DPRINTK(fmt, args...) printk(KERN_DEBUG "%s: " fmt, __FUNCTION__, ##args)
#else
#define DPRINTK(fmt, args...)
#endif

#ifdef RTL8139_NDEBUG
#define assert(expr)                                                                                                                                 \
    do {                                                                                                                                             \
    } while (0)
#else
#define assert(expr)                                                                                                                                 \
    if (unlikely(!(expr))) {                                                                                                                         \
        printk(KERN_ERR "Assertion failed! %s,%s,%s,line=%d\n", #expr, __FILE__, __FUNCTION__, __LINE__);                                            \
    }
#endif

/* A few user-configurable values. */
/* media options */
#define MAX_UNITS 8
static int media[MAX_UNITS]       = {-1, -1, -1, -1, -1, -1, -1, -1};
static int full_duplex[MAX_UNITS] = {-1, -1, -1, -1, -1, -1, -1, -1};

#if 0
/* Maximum number of multicast addresses to filter (vs. Rx-all-multicast).
   The RTL chips use a 64 element hash table based on the Ethernet CRC.  */
static int multicast_filter_limit = 32;
#endif

/* bitmapped message enable number */
static int debug = -1;

/*
 * Receive ring size
 * Warning: 64K ring has hardware issues and may lock up.
 */
#if defined(CONFIG_SH_DREAMCAST)
#define RX_BUF_IDX 1 /* 16K ring */
#else
#define RX_BUF_IDX 2 /* 32K ring */
#endif
#define RX_BUF_LEN      (8192 << RX_BUF_IDX)
#define RX_BUF_PAD      16
#define RX_BUF_WRAP_PAD 2048 /* spare padding to handle lack of packet wrap */

#if RX_BUF_LEN == 65536
#define RX_BUF_TOT_LEN RX_BUF_LEN
#else
#define RX_BUF_TOT_LEN (RX_BUF_LEN + RX_BUF_PAD + RX_BUF_WRAP_PAD)
#endif

/* Number of Tx descriptor registers. */
#define NUM_TX_DESC        4

/* max supported ethernet frame size -- must be at least (dev->mtu+14+4).*/
#define MAX_ETH_FRAME_SIZE 1536

/* Size of the Tx bounce buffers -- must be at least (dev->mtu+14+4). */
#define TX_BUF_SIZE        MAX_ETH_FRAME_SIZE
#define TX_BUF_TOT_LEN     (TX_BUF_SIZE * NUM_TX_DESC)

/* PCI Tuning Parameters
   Threshold is bytes transferred to chip before transmission starts. */
#define TX_FIFO_THRESH     256 /* In bytes, rounded down to 32 byte units. */

/* The following settings are log_2(bytes)-4:  0 == 16 bytes .. 6==1024, 7==end of packet. */
#define RX_FIFO_THRESH     7 /* Rx buffer level before first PCI xfer.  */
#define RX_DMA_BURST       7 /* Maximum PCI burst, '6' is 1024 */
#define TX_DMA_BURST       6 /* Maximum PCI burst, '6' is 1024 */
#define TX_RETRY           8 /* 0-15.  retries = 16 + (TX_RETRY * 16) */

/* Operational parameters that usually are not changed. */
/* Time in jiffies before concluding the transmitter is hung. */
#define TX_TIMEOUT         (6 * HZ)

enum {
    HAS_MII_XCVR  = 0x010000,
    HAS_CHIP_XCVR = 0x020000,
    HAS_LNK_CHNG  = 0x040000,
};

#define RTL_NUM_STATS    4 /* number of ETHTOOL_GSTATS uint64_t's */
#define RTL_REGS_VER     1 /* version of reg. data in ETHTOOL_GREGS */
#define RTL_MIN_IO_SIZE  0x80
#define RTL8139B_IO_SIZE 256

#define RTL8129_CAPS     HAS_MII_XCVR
#define RTL8139_CAPS     HAS_CHIP_XCVR | HAS_LNK_CHNG

typedef enum {
    RTL8139 = 0,
    RTL8129,
} board_t;

/* indexed by board_t, above */
static struct {
    const char *name;
    uint32_t    hw_flags;
} board_info[] = {
    {"RealTek RTL8139", RTL8139_CAPS},
    {"RealTek RTL8129", RTL8129_CAPS},
};

static struct pci_device_id rtl8139_pci_tbl[] = {
    {0x10ec, 0x8139, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x10ec, 0x8138, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x1113, 0x1211, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x1500, 0x1360, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x4033, 0x1360, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x1186, 0x1300, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x1186, 0x1340, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x13d1, 0xab06, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x1259, 0xa117, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x1259, 0xa11e, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x14ea, 0xab06, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x14ea, 0xab07, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x11db, 0x1234, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x1432, 0x9130, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x02ac, 0x1012, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x018a, 0x0106, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x126c, 0x1211, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x1743, 0x8139, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
    {0x021b, 0x8139, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},

#ifdef CONFIG_SH_SECUREEDGE5410
    /* Bogus 8139 silicon reports 8129 without external PROM :-( */
    {0x10ec, 0x8129, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8139},
#endif
#ifdef CONFIG_8139TOO_8129
    {0x10ec, 0x8129, PCI_ANY_ID, PCI_ANY_ID, 0, 0, RTL8129},
#endif

    /* some crazy cards report invalid vendor ids like
     * 0x0001 here.  The other ids are valid and constant,
     * so we simply don't match on the main vendor id.
     */
    {PCI_ANY_ID, 0x8139, 0x10ec, 0x8139, 0, 0, RTL8139},
    {PCI_ANY_ID, 0x8139, 0x1186, 0x1300, 0, 0, RTL8139},
    {PCI_ANY_ID, 0x8139, 0x13d1, 0xab06, 0, 0, RTL8139},

    {
     0, }
};
MODULE_DEVICE_TABLE(pci, rtl8139_pci_tbl);

#ifdef CONFIG_8139TOO_ETHTOOL
static struct {
    const char str[ETH_GSTRING_LEN];
} ethtool_stats_keys[] = {
    {"early_rx"},
    {"tx_buf_mapped"},
    {"tx_timeouts"},
    {"rx_lost_in_ring"},
};
#endif

/* The rest of these values should never change. */

/* Symbolic offsets to registers. */
enum RTL8139_registers {
    MAC0            = 0,    /* Ethernet hardware address. */
    MAR0            = 8,    /* Multicast filter. */
    TxStatus0       = 0x10, /* Transmit status (Four 32bit registers). */
    TxAddr0         = 0x20, /* Tx descriptors (also four 32bit). */
    RxBuf           = 0x30,
    ChipCmd         = 0x37,
    RxBufPtr        = 0x38,
    RxBufAddr       = 0x3A,
    IntrMask        = 0x3C,
    IntrStatus      = 0x3E,
    TxConfig        = 0x40,
    RxConfig        = 0x44,
    Timer           = 0x48, /* A general-purpose counter. */
    RxMissed        = 0x4C, /* 24 bits valid, write clears. */
    Cfg9346         = 0x50,
    Config0         = 0x51,
    Config1         = 0x52,
    FlashReg        = 0x54,
    MediaStatus     = 0x58,
    Config3         = 0x59,
    Config4         = 0x5A, /* absent on RTL-8139A */
    HltClk          = 0x5B,
    MultiIntr       = 0x5C,
    TxSummary       = 0x60,
    BasicModeCtrl   = 0x62,
    BasicModeStatus = 0x64,
    NWayAdvert      = 0x66,
    NWayLPAR        = 0x68,
    NWayExpansion   = 0x6A,
    /* Undocumented registers, but required for proper operation. */
    FIFOTMS         = 0x70, /* FIFO Control and test. */
    CSCR            = 0x74, /* Chip Status and Configuration Register. */
    PARA78          = 0x78,
    PARA7c          = 0x7c, /* Magic transceiver parameter register. */
    Config5         = 0xD8, /* absent on RTL-8139A */
};

enum ClearBitMasks {
    MultiIntrClear = 0xF000,
    ChipCmdClear   = 0xE2,
    Config1Clear   = (1 << 7) | (1 << 6) | (1 << 3) | (1 << 2) | (1 << 1),
};

enum ChipCmdBits {
    CmdReset   = 0x10,
    CmdRxEnb   = 0x08,
    CmdTxEnb   = 0x04,
    RxBufEmpty = 0x01,
};

/* Interrupt register bits, using my own meaningful names. */
enum IntrStatusBits {
    PCIErr     = 0x8000,
    PCSTimeout = 0x4000,
    RxFIFOOver = 0x40,
    RxUnderrun = 0x20,
    RxOverflow = 0x10,
    TxErr      = 0x08,
    TxOK       = 0x04,
    RxErr      = 0x02,
    RxOK       = 0x01,

    RxAckBits  = RxFIFOOver | RxOverflow | RxOK,
};

enum TxStatusBits {
    TxHostOwns    = 0x2000,
    TxUnderrun    = 0x4000,
    TxStatOK      = 0x8000,
    TxOutOfWindow = 0x20000000,
    TxAborted     = 0x40000000,
    TxCarrierLost = 0x80000000,
};

enum RxStatusBits {
    RxMulticast = 0x8000,
    RxPhysical  = 0x4000,
    RxBroadcast = 0x2000,
    RxBadSymbol = 0x0020,
    RxRunt      = 0x0010,
    RxTooLong   = 0x0008,
    RxCRCErr    = 0x0004,
    RxBadAlign  = 0x0002,
    RxStatusOK  = 0x0001,
};

/* Bits in RxConfig. */
enum rx_mode_bits {
    AcceptErr       = 0x20,
    AcceptRunt      = 0x10,
    AcceptBroadcast = 0x08,
    AcceptMulticast = 0x04,
    AcceptMyPhys    = 0x02,
    AcceptAllPhys   = 0x01,
};

/* Bits in TxConfig. */
enum tx_config_bits {

    /* Interframe Gap Time. Only TxIFG96 doesn't violate IEEE 802.3 */
    TxIFGShift    = 24,
    TxIFG84       = (0 << TxIFGShift),     /* 8.4us / 840ns (10 / 100Mbps) */
    TxIFG88       = (1 << TxIFGShift),     /* 8.8us / 880ns (10 / 100Mbps) */
    TxIFG92       = (2 << TxIFGShift),     /* 9.2us / 920ns (10 / 100Mbps) */
    TxIFG96       = (3 << TxIFGShift),     /* 9.6us / 960ns (10 / 100Mbps) */

    TxLoopBack    = (1 << 18) | (1 << 17), /* enable loopback test mode */
    TxCRC         = (1 << 16),             /* DISABLE appending CRC to end of Tx packets */
    TxClearAbt    = (1 << 0),              /* Clear abort (WO) */
    TxDMAShift    = 8,                     /* DMA burst value (0-7) is shifted this many bits */
    TxRetryShift  = 4,                     /* TXRR value (0-15) is shifted this many bits */

    TxVersionMask = 0x7C800000,            /* mask out version bits 30-26, 23 */
};

/* Bits in Config1 */
enum Config1Bits {
    Cfg1_PM_Enable   = 0x01,
    Cfg1_VPD_Enable  = 0x02,
    Cfg1_PIO         = 0x04,
    Cfg1_MMIO        = 0x08,
    LWAKE            = 0x10, /* not on 8139, 8139A */
    Cfg1_Driver_Load = 0x20,
    Cfg1_LED0        = 0x40,
    Cfg1_LED1        = 0x80,
    SLEEP            = (1 << 1), /* only on 8139, 8139A */
    PWRDN            = (1 << 0), /* only on 8139, 8139A */
};

/* Bits in Config3 */
enum Config3Bits {
    Cfg3_FBtBEn    = (1 << 0), /* 1 = Fast Back to Back */
    Cfg3_FuncRegEn = (1 << 1), /* 1 = enable CardBus Function registers */
    Cfg3_CLKRUN_En = (1 << 2), /* 1 = enable CLKRUN */
    Cfg3_CardB_En  = (1 << 3), /* 1 = enable CardBus registers */
    Cfg3_LinkUp    = (1 << 4), /* 1 = wake up on link up */
    Cfg3_Magic     = (1 << 5), /* 1 = wake up on Magic Packet (tm) */
    Cfg3_PARM_En   = (1 << 6), /* 0 = software can set twister parameters */
    Cfg3_GNTSel    = (1 << 7), /* 1 = delay 1 clock from PCI GNT signal */
};

/* Bits in Config4 */
enum Config4Bits {
    LWPTN = (1 << 2), /* not on 8139, 8139A */
};

/* Bits in Config5 */
enum Config5Bits {
    Cfg5_PME_STS     = (1 << 0), /* 1 = PCI reset resets PME_Status */
    Cfg5_LANWake     = (1 << 1), /* 1 = enable LANWake signal */
    Cfg5_LDPS        = (1 << 2), /* 0 = save power when link is down */
    Cfg5_FIFOAddrPtr = (1 << 3), /* Realtek internal SRAM testing */
    Cfg5_UWF         = (1 << 4), /* 1 = accept unicast wakeup frame */
    Cfg5_MWF         = (1 << 5), /* 1 = accept multicast wakeup frame */
    Cfg5_BWF         = (1 << 6), /* 1 = accept broadcast wakeup frame */
};

enum RxConfigBits {
    /* rx fifo threshold */
    RxCfgFIFOShift    = 13,
    RxCfgFIFONone     = (7 << RxCfgFIFOShift),

    /* Max DMA burst */
    RxCfgDMAShift     = 8,
    RxCfgDMAUnlimited = (7 << RxCfgDMAShift),

    /* rx ring buffer length */
    RxCfgRcv8K        = 0,
    RxCfgRcv16K       = (1 << 11),
    RxCfgRcv32K       = (1 << 12),
    RxCfgRcv64K       = (1 << 11) | (1 << 12),

    /* Disable packet wrap at end of Rx buffer. (not possible with 64k) */
    RxNoWrap          = (1 << 7),
};

/* Twister tuning parameters from RealTek.
   Completely undocumented, but required to tune bad links on some boards. */
enum CSCRBits {
    CSCR_LinkOKBit      = 0x0400,
    CSCR_LinkChangeBit  = 0x0800,
    CSCR_LinkStatusBits = 0x0f000,
    CSCR_LinkDownOffCmd = 0x003c0,
    CSCR_LinkDownCmd    = 0x0f3c0,
};

enum Cfg9346Bits {
    Cfg9346_Lock   = 0x00,
    Cfg9346_Unlock = 0xC0,
};

typedef enum {
    CH_8139 = 0,
    CH_8139_K,
    CH_8139A,
    CH_8139A_G,
    CH_8139B,
    CH_8130,
    CH_8139C,
    CH_8100,
    CH_8100B_8139D,
    CH_8101,
} chip_t;

enum chip_flags {
    HasHltClk = (1 << 0),
    HasLWake  = (1 << 1),
};

#define HW_REVID(b30, b29, b28, b27, b26, b23, b22) (b30 << 30 | b29 << 29 | b28 << 28 | b27 << 27 | b26 << 26 | b23 << 23 | b22 << 22)
#define HW_REVID_MASK                               HW_REVID(1, 1, 1, 1, 1, 1, 1)

/* directly indexed by chip_t, above */
static const struct {
    const char *name;
    uint32_t    version; /* from RTL8139C/RTL8139D docs */
    uint32_t    flags;
} rtl_chip_info[] = {
    {
     "RTL-8139", HW_REVID(1, 0, 0, 0, 0, 0, 0),
     HasHltClk, },

    {
     "RTL-8139 rev K", HW_REVID(1, 1, 0, 0, 0, 0, 0),
     HasHltClk, },

    {
     "RTL-8139A", HW_REVID(1, 1, 1, 0, 0, 0, 0), HasHltClk, /* XXX undocumented? */
    },

    {
     "RTL-8139A rev G", HW_REVID(1, 1, 1, 0, 0, 1, 0), HasHltClk, /* XXX undocumented? */
    },

    {
     "RTL-8139B", HW_REVID(1, 1, 1, 1, 0, 0, 0),
     HasLWake, },

    {
     "RTL-8130", HW_REVID(1, 1, 1, 1, 1, 0, 0),
     HasLWake, },

    {
     "RTL-8139C", HW_REVID(1, 1, 1, 0, 1, 0, 0),
     HasLWake, },

    {
     "RTL-8100", HW_REVID(1, 1, 1, 1, 0, 1, 0),
     HasLWake, },

    {
     "RTL-8100B/8139D", HW_REVID(1, 1, 1, 0, 1, 0, 1),
     HasHltClk /* XXX undocumented? */
            | HasLWake,
     },

    {
     "RTL-8101", HW_REVID(1, 1, 1, 0, 1, 1, 1),
     HasLWake, },
};

struct rtl_extra_stats {
    uint64_t early_rx;
    uint64_t tx_buf_mapped;
    uint64_t tx_timeouts;
    uint64_t rx_lost_in_ring;
};

struct rtl8139_private {
    void __iomem           *mmio_addr;
    int                     drv_flags;
    struct pci_dev         *pci_dev;
    uint32_t                msg_enable;
    struct net_device_stats stats;
    unsigned char          *rx_ring;
    uint32_t                cur_rx; /* Index into the Rx buffer of next Rx pkt. */
    uint32_t                tx_flag;
    uint64_t                cur_tx;
    uint64_t                dirty_tx;
    unsigned char          *tx_buf[NUM_TX_DESC];           /* Tx bounce buffers */
    unsigned char          *rev_tx_bufs[NUM_TX_DESC];      /* Reverse mapping */
    unsigned char          *tx_bufs;                       /* Tx bounce buffer region. */
    dma_addr_t              rx_ring_dma;
    dma_addr_t              tx_bufs_dma;
    signed char             phys[4];                       /* MII device addresses. */
    char                    twistie, twist_row, twist_col; /* Twister tune state. */
    uint32_t                watchdog_fired : 1;
    uint32_t                default_port   : 4;            /* Last dev->if_port value. */
    uint32_t                have_thread    : 1;
    spinlock_t              lock;
    spinlock_t              rx_lock;
    chip_t                  chipset;
    uint32_t                rx_config;
    struct rtl_extra_stats  xstats;

#if 0
    struct work_struct thread;
#else
    struct delayed_work thread;
#endif

    struct mii_if_info mii;
    uint32_t           regs_len;
    uint64_t           fifo_copy_timeout;
};

#if 0
MODULE_AUTHOR ("Jeff Garzik <jgarzik@pobox.com>");
MODULE_DESCRIPTION ("RealTek RTL-8139 Fast Ethernet driver");
MODULE_LICENSE("GPL");
MODULE_VERSION(DRV_VERSION);

module_param(multicast_filter_limit, int, 0);
module_param_array(media, int, NULL, 0);
module_param_array(full_duplex, int, NULL, 0);
module_param(debug, int, 0);
MODULE_PARM_DESC (debug, "8139too bitmapped message enable number");
MODULE_PARM_DESC (multicast_filter_limit, "8139too maximum number of filtered multicast addresses");
MODULE_PARM_DESC (media, "8139too: Bits 4+9: force full duplex, bit 5: 100Mbps");
MODULE_PARM_DESC (full_duplex, "8139too: Force full duplex for board(s) (1)");
#endif

static int read_eeprom(void __iomem *ioaddr, int location, int addr_len);

static int  rtl8139_open(struct net_device *dev);
static int  mdio_read(struct net_device *dev, int phy_id, int location);
static void mdio_write(struct net_device *dev, int phy_id, int location, int val);
static void rtl8139_start_thread(struct rtl8139_private *tp);
static void rtl8139_tx_timeout(struct net_device *dev);
static void rtl8139_init_ring(struct net_device *dev);
static int  rtl8139_start_xmit(struct sk_buff *skb, struct net_device *dev);
static int  rtl8139_poll(struct net_device *dev, int *budget);
#ifdef CONFIG_NET_POLL_CONTROLLER
static void rtl8139_poll_controller(struct net_device *dev);
#endif
static irqreturn_t rtl8139_interrupt(int irq, void *dev_instance);
static int         rtl8139_close(struct net_device *dev);
#ifdef CONFIG_8139TOO_ETHTOOL
static int netdev_ioctl(struct net_device *dev, struct ifreq *rq, int cmd);
#endif
#if 0
static struct net_device_stats *rtl8139_get_stats (struct net_device *dev);
#endif
static void               rtl8139_set_rx_mode(struct net_device *dev);
static void               __set_rx_mode(struct net_device *dev);
static void               rtl8139_hw_start(struct net_device *dev);
static void               rtl8139_thread(struct work_struct *work);
static void               rtl8139_tx_timeout_task(struct work_struct *work);
static struct ethtool_ops rtl8139_ethtool_ops;

/* write MMIO register, with flush */
/* Flush avoids rtl8139 bug w/ posted MMIO writes */
#define RTL_W8_F(reg, val8)                                                                                                                          \
    do {                                                                                                                                             \
        iowrite8((val8), ioaddr + (reg));                                                                                                            \
        ioread8(ioaddr + (reg));                                                                                                                     \
    } while (0)
#define RTL_W16_F(reg, val16)                                                                                                                        \
    do {                                                                                                                                             \
        iowrite16((val16), ioaddr + (reg));                                                                                                          \
        ioread16(ioaddr + (reg));                                                                                                                    \
    } while (0)
#define RTL_W32_F(reg, val32)                                                                                                                        \
    do {                                                                                                                                             \
        iowrite32((val32), ioaddr + (reg));                                                                                                          \
        ioread32(ioaddr + (reg));                                                                                                                    \
    } while (0)

#define MMIO_FLUSH_AUDIT_COMPLETE 1
#if MMIO_FLUSH_AUDIT_COMPLETE

/* write MMIO register */
#define RTL_W8(reg, val8)   iowrite8((val8), ioaddr + (reg))
#define RTL_W16(reg, val16) iowrite16((val16), ioaddr + (reg))
#define RTL_W32(reg, val32) iowrite32((val32), ioaddr + (reg))

#else

/* write MMIO register, then flush */
#define RTL_W8  RTL_W8_F
#define RTL_W16 RTL_W16_F
#define RTL_W32 RTL_W32_F

#endif /* MMIO_FLUSH_AUDIT_COMPLETE */

/* read MMIO register */
#define RTL_R8(reg)  ioread8(ioaddr + (reg))
#define RTL_R16(reg) ioread16(ioaddr + (reg))
#define RTL_R32(reg) ((uint64_t)ioread32(ioaddr + (reg)))

static const uint16_t rtl8139_intr_mask      = PCIErr | PCSTimeout | RxUnderrun | RxOverflow | RxFIFOOver | TxErr | TxOK | RxErr | RxOK;

static const uint16_t rtl8139_norx_intr_mask = PCIErr | PCSTimeout | RxUnderrun | TxErr | TxOK | RxErr;

#if RX_BUF_IDX == 0
static const uint32_t rtl8139_rx_config = RxCfgRcv8K | RxNoWrap | (RX_FIFO_THRESH << RxCfgFIFOShift) | (RX_DMA_BURST << RxCfgDMAShift);
#elif RX_BUF_IDX == 1
static const uint32_t rtl8139_rx_config = RxCfgRcv16K | RxNoWrap | (RX_FIFO_THRESH << RxCfgFIFOShift) | (RX_DMA_BURST << RxCfgDMAShift);
#elif RX_BUF_IDX == 2
static const uint32_t rtl8139_rx_config = RxCfgRcv32K | RxNoWrap | (RX_FIFO_THRESH << RxCfgFIFOShift) | (RX_DMA_BURST << RxCfgDMAShift);
#elif RX_BUF_IDX == 3
static const uint32_t rtl8139_rx_config = RxCfgRcv64K | (RX_FIFO_THRESH << RxCfgFIFOShift) | (RX_DMA_BURST << RxCfgDMAShift);
#else
#error "Invalid configuration for 8139_RXBUF_IDX"
#endif

static const uint32_t rtl8139_tx_config = TxIFG96 | (TX_DMA_BURST << TxDMAShift) | (TX_RETRY << TxRetryShift);


/**
 * @brief 释放网卡占用的映射、PCI 区域与网络设备
 *
 * @details 从私有区取出 pci_dev；若已建立寄存器映射，PIO 模式下用
 *          ioport_unmap()、MMIO 模式下用 pci_iounmap() 解除；随后调用
 *          pci_release_regions() 释放 PCI 区域，free_netdev() 释放网络设备，
 *          并把驱动的私有数据指针清空。该函数可在尚未申请区域时安全调用。
 *
 * @param[in] dev 网络设备
 */


static void __rtl8139_cleanup_dev(struct net_device *dev)
{
    struct rtl8139_private *tp = netdev_private(dev);
    struct pci_dev         *pdev;

    assert(dev != NULL);
    assert(tp->pci_dev != NULL);
    pdev = tp->pci_dev;

#ifdef USE_IO_OPS

    if (tp->mmio_addr) {
        ioport_unmap(tp->mmio_addr);
    }

#else

    if (tp->mmio_addr) {
        pci_iounmap(pdev, tp->mmio_addr);
    }

#endif /* USE_IO_OPS */

    /* it's ok to call this even if we have no regions to free */
    pci_release_regions(pdev);

    free_netdev(dev);
    pci_set_drvdata(pdev, NULL);
}


/**
 * @brief 触发芯片软复位并等待完成
 *
 * @details 向 ChipCmd 写入 CmdReset 启动软复位，然后最多轮询 1000 次、
 *          每次插入 10 微秒延时并配合编译屏障，直到 CmdReset 位自清；
 *          超时后不再等待，函数不返回错误。
 *
 * @param[in] ioaddr 寄存器基址
 */


static void rtl8139_chip_reset(void __iomem *ioaddr)
{
    int i;

    /* Soft reset the chip. */
    RTL_W8(ChipCmd, CmdReset);

    /* Check that the chip has finished the reset. */
    for (i = 1000; i > 0; i--) {
        barrier();

        if ((RTL_R8(ChipCmd) & CmdReset) == 0) {
            break;
        }

        udelay(10);
    }
}


/**
 * @brief 初始化 PCI 板卡并识别芯片型号
 *
 * @details 分配以太网设备并把 pci_dev 记入私有区，使能 PCI 设备。按访问
 *          方式检查 0 号 I/O 区域或 1 号 MMIO 区域：类型必须匹配且长度不小于
 *          RTL_MIN_IO_SIZE，否则返回 -ENODEV。申请区域并打开总线主控后映射
 *          寄存器空间，写入 HltClk 唤醒旧芯片；若 TxConfig 读出全 1 则判定
 *          硬件无响应并返回 -EIO。用 TxConfig 中的版本位在 rtl_chip_info 中
 *          匹配芯片型号，未知型号按 RTL-8139 处理。对 8139B 及更新的芯片
 *          配置 PCI 电源管理唤醒相关位，旧芯片则清除 SLEEP 与 PWRDN。最后
 *          软复位芯片并通过 dev_out 返回设备。任一失败路径调用
 *          __rtl8139_cleanup_dev()，已申请区域时再关闭 PCI 设备。
 *
 * @param[in] pdev PCI 设备
 * @param[out] dev_out 成功时返回新分配的网络设备
 *
 * @return 成功返回 0，失败返回负错误码
 */


static int __devinit rtl8139_init_board(struct pci_dev *pdev, struct net_device **dev_out)
{
    void __iomem           *ioaddr;
    struct net_device      *dev;
    struct rtl8139_private *tp;
    uint8_t                 tmp8;
    int                     rc, disable_dev_on_err = 0;
    uint32_t                i;
#ifdef USE_IO_OPS
    uint64_t pio_start, pio_end, pio_flags, pio_len;
#else
    uint64_t mmio_start, mmio_end, mmio_flags, mmio_len;
#endif
    uint32_t version;

    assert(pdev != NULL);

    *dev_out = NULL;

    /* dev and private zeroed in alloc_etherdev */
    dev      = alloc_etherdev(sizeof(*tp));

    if (dev == NULL) {
        printk(KERN_ERR PFX "%s: Unable to alloc new net device\n", pci_name(pdev));
        return -ENOMEM;
    }

#if 0
    SET_MODULE_OWNER(dev);
#endif
    SET_NETDEV_DEV(dev, &pdev->dev);
    strlcpy(dev->name, "rtl8139", sizeof(dev->name));

    tp          = netdev_private(dev);
    tp->pci_dev = pdev;

    /* enable device (incl. PCI PM wakeup and hotplug setup) */
    rc          = pci_enable_device(pdev);

    if (rc) {
        goto err_out;
    }

#ifdef USE_IO_OPS
    pio_start = pci_resource_start(pdev, 0);
    pio_end   = pci_resource_end(pdev, 0);
    pio_flags = pci_resource_flags(pdev, 0);
    pio_len   = pci_resource_len(pdev, 0);
    /* shut of the compiler warning */
    (void)pio_end;
#else
    mmio_start = pci_resource_start(pdev, 1);
    mmio_end   = pci_resource_end(pdev, 1);
    mmio_flags = pci_resource_flags(pdev, 1);
    mmio_len   = pci_resource_len(pdev, 1);
#endif

    /* set this immediately, we need to know before
     * we talk to the chip directly */
    DPRINTK("PIO region size == 0x%02X\n", pio_len);
    DPRINTK("MMIO region size == 0x%02lX\n", mmio_len);

#ifdef USE_IO_OPS

    /* make sure PCI base addr 0 is PIO */
    if (!(pio_flags & IORESOURCE_IO)) {
        printk(KERN_ERR PFX "%s: region #0 not a PIO resource, aborting\n", pci_name(pdev));
        rc = -ENODEV;
        goto err_out;
    }

    /* check for weird/broken PCI region reporting */
    if (pio_len < RTL_MIN_IO_SIZE) {
        printk(KERN_ERR PFX "%s: Invalid PCI I/O region size(s), aborting\n", pci_name(pdev));
        rc = -ENODEV;
        goto err_out;
    }

#else

    /* make sure PCI base addr 1 is MMIO */
    if (!(mmio_flags & IORESOURCE_MEM)) {
        printk(KERN_ERR PFX "%s: region #1 not an MMIO resource, aborting\n", pci_name(pdev));
        rc = -ENODEV;
        goto err_out;
    }

    if (mmio_len < RTL_MIN_IO_SIZE) {
        printk(KERN_ERR PFX "%s: Invalid PCI mem region size(s), aborting\n", pci_name(pdev));
        rc = -ENODEV;
        goto err_out;
    }

#endif

    rc = pci_request_regions(pdev, "8139too");

    if (rc) {
        goto err_out;
    }

    disable_dev_on_err = 1;

    /* enable PCI bus-mastering */
    pci_set_master(pdev);

#ifdef USE_IO_OPS
    ioaddr = ioport_map(pio_start, pio_len);

    if (!ioaddr) {
        printk(KERN_ERR PFX "%s: cannot map PIO, aborting\n", pci_name(pdev));
        rc = -EIO;
        goto err_out;
    }

    dev->base_addr = pio_start;
    tp->mmio_addr  = ioaddr;
    tp->regs_len   = pio_len;
#else
    /* ioremap MMIO region */
    ioaddr = pci_iomap(pdev, 1, 0);

    if (ioaddr == NULL) {
        printk(KERN_ERR PFX "%s: cannot remap MMIO, aborting\n", pci_name(pdev));
        rc = -EIO;
        goto err_out;
    }

    dev->base_addr = (long)ioaddr;
    tp->mmio_addr  = ioaddr;
    tp->regs_len   = mmio_len;
#endif /* USE_IO_OPS */

    /* Bring old chips out of low-power mode. */
    RTL_W8(HltClk, 'R');

    /* check for missing/broken hardware */
    if (RTL_R32(TxConfig) == 0xFFFFFFFF) {
        printk(KERN_ERR PFX "%s: Chip not responding, ignoring board\n", pci_name(pdev));
        rc = -EIO;
        goto err_out;
    }

    /* identify chip attached to board */
    version = RTL_R32(TxConfig) & HW_REVID_MASK;

    for (i = 0; i < ARRAY_SIZE(rtl_chip_info); i++) {
        if (version == rtl_chip_info[i].version) {
            tp->chipset = i;
            goto match;
        }
    }

    /* if unknown chip, assume array element #0, original RTL-8139 in this case */
    printk(KERN_DEBUG PFX "%s: unknown chip version, assuming RTL-8139\n", pci_name(pdev));
    printk(KERN_DEBUG PFX "%s: TxConfig = 0x%lx\n", pci_name(pdev), RTL_R32(TxConfig));
    tp->chipset = 0;

match:
    DPRINTK("chipset id (%d) == index %d, '%s'\n", version, i, rtl_chip_info[i].name);

    if (tp->chipset >= CH_8139B) {
        uint8_t new_tmp8 = tmp8 = RTL_R8(Config1);
        DPRINTK("PCI PM wakeup\n");

        if ((rtl_chip_info[tp->chipset].flags & HasLWake) && (tmp8 & LWAKE)) {
            new_tmp8 &= ~LWAKE;
        }

        new_tmp8 |= Cfg1_PM_Enable;

        if (new_tmp8 != tmp8) {
            RTL_W8(Cfg9346, Cfg9346_Unlock);
            RTL_W8(Config1, tmp8);
            RTL_W8(Cfg9346, Cfg9346_Lock);
        }

        if (rtl_chip_info[tp->chipset].flags & HasLWake) {
            tmp8 = RTL_R8(Config4);

            if (tmp8 & LWPTN) {
                RTL_W8(Cfg9346, Cfg9346_Unlock);
                RTL_W8(Config4, tmp8 & ~LWPTN);
                RTL_W8(Cfg9346, Cfg9346_Lock);
            }
        }
    } else {
        DPRINTK("Old chip wakeup\n");
        tmp8 = RTL_R8(Config1);
        tmp8 &= ~(SLEEP | PWRDN);
        RTL_W8(Config1, tmp8);
    }

    rtl8139_chip_reset(ioaddr);

    *dev_out = dev;
    return 0;

err_out:
    __rtl8139_cleanup_dev(dev);

    if (disable_dev_on_err) {
        pci_disable_device(pdev);
    }

    return rc;
}

static const struct net_device_ops rtl8139_netdev_ops = {
    .ndo_open = rtl8139_open,
    .ndo_stop = rtl8139_close,
#if 0
    .ndo_get_stats      = rtl8139_get_stats,
#endif
    .ndo_change_mtu    = eth_change_mtu,
    .ndo_validate_addr = eth_validate_addr,
#if 0
    .ndo_set_mac_address    = rtl8139_set_mac_address,
#endif
    .ndo_start_xmit = rtl8139_start_xmit,
#if 0
    .ndo_set_multicast_list = rtl8139_set_rx_mode,
#endif
#if 0
    .ndo_do_ioctl       = netdev_ioctl,
#endif
    .ndo_tx_timeout = rtl8139_tx_timeout,
#ifdef CONFIG_NET_POLL_CONTROLLER
    .ndo_poll_controller = rtl8139_poll_controller,
#endif
};


/**
 * @brief PCI 驱动探测入口
 *
 * @details 递增全局板卡序号，对 8139C+ 增强型芯片打印建议改用 8139cp 的
 *          提示。调用 rtl8139_init_board() 完成板卡初始化，随后根据 EEPROM
 *          首字的 magic 值决定地址长度是 8 位还是 6 位，并连读 3 个 16 位
 *          字填充 MAC 地址。安装 netdev_ops、ethtool_ops、看门狗与 MTU，
 *          记录中断号、板卡能力标志、消息级别，初始化两把自旋锁与延时工作
 *          项，填好 mii_if_info 的回调与地址掩码并关闭载波。注册网络设备
 *          成功后保存驱动数据并打印板卡与 MAC 信息；在支持 8129 的配置下
 *          扫描 32 个 MII 地址寻找外部收发器，否则固定使用地址 32 表示
 *          芯片内置收发器。最后按模块参数设置强制速率/双工并可按需写入
 *          BMCR。注册失败时清理设备并关闭 PCI 设备。
 *
 * @param[in] pdev PCI 设备
 * @param[in] ent 匹配到的 PCI 设备 ID 表项，driver_data 为板卡类型
 *
 * @return 成功返回 0，失败返回负错误码
 */


static int __devinit rtl8139_init_one(struct pci_dev *pdev, const struct pci_device_id *ent)
{
    struct net_device      *dev = NULL;
    struct rtl8139_private *tp;
    int                     i, addr_len, option;
    void __iomem           *ioaddr;
    static int              board_idx = -1;
    uint8_t                 pci_rev;

    assert(pdev != NULL);
    assert(ent != NULL);

    board_idx++;

    /* when we're built into the kernel, the driver version message
     * is only printed if at least one 8139 board has been found
     */
#ifndef MODULE
    {
        static int printed_version;

        if (!printed_version++) {
            printk(KERN_INFO RTL8139_DRIVER_NAME "\n");
        }
    }
#endif

    pci_read_config_byte(pdev, PCI_REVISION_ID, &pci_rev);

    if (pdev->vendor == PCI_VENDOR_ID_REALTEK && pdev->devid == PCI_DEVICE_ID_REALTEK_8139 && pci_rev >= 0x20) {
        printk(KERN_INFO PFX "pci dev %s (id %04x:%04x rev %02x) is an enhanced 8139C+ chip\n", pci_name(pdev), pdev->vendor, pdev->devid, pci_rev);
        printk(KERN_INFO PFX "Use the \"8139cp\" driver for improved performance and stability.\n");
    }

    i = rtl8139_init_board(pdev, &dev);

    if (i < 0) {
        return i;
    }

    assert(dev != NULL);
    tp     = netdev_private(dev);

    ioaddr = tp->mmio_addr;
    assert(ioaddr != NULL);

    addr_len = read_eeprom(ioaddr, 0, 8) == 0x8129 ? 8 : 6;

    for (i = 0; i < 3; i++) {
        ((uint16_t *)(dev->dev_addr))[i] = le16_to_cpu(read_eeprom(ioaddr, i + 7, addr_len));
    }

#if 0
    /* FIXME: get the mac adress */
    memcpy(dev->perm_addr, dev->dev_addr, dev->addr_len);
#endif
    /* The Rtl8139-specific entries in the device structure. */
    dev->netdev_ops     = &rtl8139_netdev_ops;
    dev->ethtool_ops    = &rtl8139_ethtool_ops;
    dev->watchdog_timeo = TX_TIMEOUT;
    dev->mtu            = 1500;

#if 0
    /* note: the hardware is not capable of sg/csum/highdma, however
     * through the use of skb_copy_and_csum_dev we enable these
     * features
     */
    dev->features |= NETIF_F_SG | NETIF_F_HW_CSUM | NETIF_F_HIGHDMA;
#endif

    dev->irq       = pdev->irq;

    /* tp zeroed and aligned in alloc_etherdev */
    tp             = netdev_private(dev);

    /* note: tp->chipset set in rtl8139_init_board */
    tp->drv_flags  = board_info[ent->driver_data].hw_flags;
    tp->mmio_addr  = ioaddr;
    tp->msg_enable = (debug < 0 ? RTL8139_DEF_MSG_ENABLE : ((1 << debug) - 1));
    spin_lock_init(&tp->lock);
    spin_lock_init(&tp->rx_lock);
    INIT_DELAYED_WORK(&tp->thread, rtl8139_thread);
    tp->mii.dev          = dev;
    tp->mii.mdio_read    = mdio_read;
    tp->mii.mdio_write   = mdio_write;
    tp->mii.phy_id_mask  = 0x3f;
    tp->mii.reg_num_mask = 0x1f;

    /* Carrier starts down, phylib will bring it up */
    netif_carrier_off(dev);

    /* dev is fully set up and ready to use now */
    DPRINTK("about to register device named %s (%p)...\n", dev->name, dev);
    i = register_netdev(dev);

    if (i) {
        goto err_out;
    }

    pci_set_drvdata(pdev, dev);

    printk(
        KERN_INFO "%s: %s at 0x%" PRIPADDR ", "
                  "%2.2x:%2.2x:%2.2x:%2.2x:%2.2x:%2.2x, "
                  "IRQ %d\n",
        dev->name, board_info[ent->driver_data].name, dev->base_addr, dev->dev_addr[0], dev->dev_addr[1], dev->dev_addr[2], dev->dev_addr[3],
        dev->dev_addr[4], dev->dev_addr[5], dev->irq);

    printk(KERN_DEBUG "%s:  Identified 8139 chip type '%s'\n", dev->name, rtl_chip_info[tp->chipset].name);

    /* Find the connected MII xcvrs.
       Doing this in open() would allow detecting external xcvrs later, but
       takes too much time. */
#ifdef CONFIG_8139TOO_8129

    if (tp->drv_flags & HAS_MII_XCVR) {
        int phy, phy_idx = 0;

        for (phy = 0; phy < 32 && phy_idx < sizeof(tp->phys); phy++) {
            int mii_status = mdio_read(dev, phy, 1);

            if (mii_status != 0xffff && mii_status != 0x0000) {
                uint16_t advertising = mdio_read(dev, phy, 4);
                tp->phys[phy_idx++]  = phy;
                printk(
                    KERN_INFO "%s: MII transceiver %d status 0x%4.4x "
                              "advertising %4.4x.\n",
                    dev->name, phy, mii_status, advertising);
            }
        }

        if (phy_idx == 0) {
            printk(
                KERN_INFO "%s: No MII transceivers found!  Assuming SYM "
                          "transceiver.\n",
                dev->name);
            tp->phys[0] = 32;
        }
    } else
#endif
        tp->phys[0] = 32;

    tp->mii.phy_id = tp->phys[0];

    /* The lower four bits are the media type. */
    option         = (board_idx >= MAX_UNITS) ? 0 : media[board_idx];

    if (option > 0) {
        tp->mii.full_duplex = (option & 0x210) ? 1 : 0;
        tp->default_port    = option & 0xFF;

        if (tp->default_port) {
            tp->mii.force_media = 1;
        }
    }

    if (board_idx < MAX_UNITS && full_duplex[board_idx] > 0) {
        tp->mii.full_duplex = full_duplex[board_idx];
    }

    if (tp->mii.full_duplex) {
        printk(KERN_INFO "%s: Media type forced to Full Duplex.\n", dev->name);
        /* Changing the MII-advertised media because might prevent
           re-connection. */
        tp->mii.force_media = 1;
    }

    if (tp->default_port) {
        printk(KERN_INFO "  Forcing %dMbps %s-duplex operation.\n", (option & 0x20 ? 100 : 10), (option & 0x10 ? "full" : "half"));
        mdio_write(
            dev, tp->phys[0], 0,
            ((option & 0x20) ? 0x2000 : 0) |     /* 100Mbps? */
                ((option & 0x10) ? 0x0100 : 0)); /* Full duplex? */
    }

#if 0

    /* Put the chip into low-power mode. */
    if (rtl_chip_info[tp->chipset].flags & HasHltClk)
        RTL_W8 (HltClk, 'H');   /* 'R' would leave the clock running. */

#endif

    return 0;

err_out:
    __rtl8139_cleanup_dev(dev);
    pci_disable_device(pdev);
    return i;
}


/**
 * @brief PCI 驱动移除入口
 *
 * @details 取回网络设备，注销后调用 __rtl8139_cleanup_dev() 释放映射、
 *          PCI 区域与网络设备，最后关闭 PCI 设备。
 *
 * @param[in] pdev PCI 设备
 */


static void rtl8139_remove_one(struct pci_dev *pdev)
{
    struct net_device *dev = pci_get_drvdata(pdev);

    assert(dev != NULL);

    unregister_netdev(dev);

    __rtl8139_cleanup_dev(dev);
    pci_disable_device(pdev);
}

/* Serial EEPROM section. */

/*  EEPROM_Ctrl bits. */
#define EE_SHIFT_CLK   0x04 /* EEPROM shift clock. */
#define EE_CS          0x08 /* EEPROM chip select. */
#define EE_DATA_WRITE  0x02 /* EEPROM chip data in. */
#define EE_WRITE_0     0x00
#define EE_WRITE_1     0x02
#define EE_DATA_READ   0x01 /* EEPROM chip data out. */
#define EE_ENB         (0x80 | EE_CS)

/* Delay between EEPROM clock transitions.
   No extra delay is needed with 33Mhz PCI, but 66Mhz may change this.
 */

#define eeprom_delay() RTL_R32(Cfg9346)

/* The EEPROM commands include the alway-set leading bit. */
#define EE_WRITE_CMD   (5)
#define EE_READ_CMD    (6)
#define EE_ERASE_CMD   (7)


/**
 * @brief 通过位操作读取 93C46 串行 EEPROM 的一个 16 位字
 *
 * @details 先拉低片选再拉高以产生起始条件，然后从最高位开始逐位输出
 *          读命令（读命令码与地址拼接），每位都在时钟上升沿前后各插入
 *          一次 EEPROM 延时；命令发完后释放数据线，再移位读入 16 位数据，
 *          最后拉低片选结束访问。
 *
 * @param[in] ioaddr 寄存器基址
 * @param[in] location EEPROM 字地址
 * @param[in] addr_len 地址位数
 *
 * @return 读到的 16 位数据
 */


static int __devinit read_eeprom(void __iomem *ioaddr, int location, int addr_len)
{
    int      i;
    unsigned retval   = 0;
    int      read_cmd = location | (EE_READ_CMD << addr_len);

    RTL_W8(Cfg9346, EE_ENB & ~EE_CS);
    RTL_W8(Cfg9346, EE_ENB);
    eeprom_delay();

    /* Shift the read command bits out. */
    for (i = 4 + addr_len; i >= 0; i--) {
        int dataval = (read_cmd & (1 << i)) ? EE_DATA_WRITE : 0;
        RTL_W8(Cfg9346, EE_ENB | dataval);
        eeprom_delay();
        RTL_W8(Cfg9346, EE_ENB | dataval | EE_SHIFT_CLK);
        eeprom_delay();
    }

    RTL_W8(Cfg9346, EE_ENB);
    eeprom_delay();

    for (i = 16; i > 0; i--) {
        RTL_W8(Cfg9346, EE_ENB | EE_SHIFT_CLK);
        eeprom_delay();
        retval = (retval << 1) | ((RTL_R8(Cfg9346) & EE_DATA_READ) ? 1 : 0);
        RTL_W8(Cfg9346, EE_ENB);
        eeprom_delay();
    }

    /* Terminate the EEPROM access. */
    RTL_W8(Cfg9346, ~EE_CS);
    eeprom_delay();

    return retval;
}

/* MII serial management: mostly bogus for now. */
/* Read and write the MII management registers using software-generated
   serial MDIO protocol.
   The maximum data clock rate is 2.5 Mhz.  The minimum timing is usually
   met by back-to-back PCI I/O cycles, but we insert a delay to avoid
   "overclocking" issues. */
#define MDIO_DIR      0x80
#define MDIO_DATA_OUT 0x04
#define MDIO_DATA_IN  0x02
#define MDIO_CLK      0x01
#define MDIO_WRITE0   (MDIO_DIR)
#define MDIO_WRITE1   (MDIO_DIR | MDIO_DATA_OUT)

#define mdio_delay()  RTL_R8(Config4)

static char mii_2_8139_map[8] = {BasicModeCtrl, BasicModeStatus, 0, 0, NWayAdvert, NWayLPAR, NWayExpansion, 0};

#ifdef CONFIG_8139TOO_8129

/**
 * @brief 同步 MII 管理接口
 *
 * @details 仅在 CONFIG_8139TOO_8129 下编译。循环 33 次向 Config4 输出
 *          写 1 电平并在每次输出后配合时钟翻转与延时，用连续的 1 位把
 *          MDIO 从任意状态拉回空闲。
 *
 * @param[in] ioaddr 寄存器基址
 */

static void mdio_sync(void __iomem *ioaddr)
{
    int i;

    for (i = 32; i >= 0; i--) {
        RTL_W8(Config4, MDIO_WRITE1);
        mdio_delay();
        RTL_W8(Config4, MDIO_WRITE1 | MDIO_CLK);
        mdio_delay();
    }
}
#endif


/**
 * @brief 读取 MII 寄存器
 *
 * @details phy_id 大于 31 表示使用 8139 芯片内置寄存器：location 小于 8
 *          且映射表项非 0 时读对应寄存器，否则返回 0。否则在
 *          CONFIG_8139TOO_8129 下先同步接口，逐位输出读命令，再移位读入
 *          20 位并右移 1 位取出 16 位数据；未启用该配置时返回初值 0。
 *
 * @param[in] dev 网络设备
 * @param[in] phy_id PHY 地址，大于 31 表示芯片内置寄存器
 * @param[in] location 寄存器号
 *
 * @return 读到的 16 位值
 */


static int mdio_read(struct net_device *dev, int phy_id, int location)
{
    struct rtl8139_private *tp     = netdev_private(dev);
    int                     retval = 0;
#ifdef CONFIG_8139TOO_8129
    void __iomem *ioaddr  = tp->mmio_addr;
    int           mii_cmd = (0xf6 << 10) | (phy_id << 5) | location;
    int           i;
#endif

    if (phy_id > 31) { /* Really a 8139.  Use internal registers. */
        void __iomem *ioaddr = tp->mmio_addr;
        return location < 8 && mii_2_8139_map[location] ? RTL_R16(mii_2_8139_map[location]) : 0;
    }

#ifdef CONFIG_8139TOO_8129
    mdio_sync(ioaddr);

    /* Shift the read command bits out. */
    for (i = 15; i >= 0; i--) {
        int dataval = (mii_cmd & (1 << i)) ? MDIO_DATA_OUT : 0;

        RTL_W8(Config4, MDIO_DIR | dataval);
        mdio_delay();
        RTL_W8(Config4, MDIO_DIR | dataval | MDIO_CLK);
        mdio_delay();
    }

    /* Read the two transition, 16 data, and wire-idle bits. */
    for (i = 19; i > 0; i--) {
        RTL_W8(Config4, 0);
        mdio_delay();
        retval = (retval << 1) | ((RTL_R8(Config4) & MDIO_DATA_IN) ? 1 : 0);
        RTL_W8(Config4, MDIO_CLK);
        mdio_delay();
    }

#endif

    return (retval >> 1) & 0xffff;
}


/**
 * @brief 写入 MII 寄存器
 *
 * @details phy_id 大于 31 时操作芯片内置寄存器：location 为 0 时先解锁
 *          Cfg9346 再写 BasicModeCtrl 并重新上锁；其他寄存器在映射表项
 *          非 0 时直接写入，随后返回。否则在 CONFIG_8139TOO_8129 下同步
 *          接口，逐位输出 32 位写命令，再补两个时钟清除多余位；未启用该
 *          配置时函数不产生任何硬件访问。
 *
 * @param[in] dev 网络设备
 * @param[in] phy_id PHY 地址，大于 31 表示芯片内置寄存器
 * @param[in] location 寄存器号
 * @param[in] value 待写入的 16 位值
 */


static void mdio_write(struct net_device *dev, int phy_id, int location, int value)
{
    struct rtl8139_private *tp = netdev_private(dev);
#ifdef CONFIG_8139TOO_8129
    void __iomem *ioaddr  = tp->mmio_addr;
    int           mii_cmd = (0x5002 << 16) | (phy_id << 23) | (location << 18) | value;
    int           i;
#endif

    if (phy_id > 31) { /* Really a 8139.  Use internal registers. */
        void __iomem *ioaddr = tp->mmio_addr;

        if (location == 0) {
            RTL_W8(Cfg9346, Cfg9346_Unlock);
            RTL_W16(BasicModeCtrl, value);
            RTL_W8(Cfg9346, Cfg9346_Lock);
        } else if (location < 8 && mii_2_8139_map[location]) {
            RTL_W16(mii_2_8139_map[location], value);
        }

        return;
    }

#ifdef CONFIG_8139TOO_8129
    mdio_sync(ioaddr);

    /* Shift the command bits out. */
    for (i = 31; i >= 0; i--) {
        int dataval = (mii_cmd & (1 << i)) ? MDIO_WRITE1 : MDIO_WRITE0;
        RTL_W8(Config4, dataval);
        mdio_delay();
        RTL_W8(Config4, dataval | MDIO_CLK);
        mdio_delay();
    }

    /* Clear out extra bits. */
    for (i = 2; i > 0; i--) {
        RTL_W8(Config4, 0);
        mdio_delay();
        RTL_W8(Config4, MDIO_CLK);
        mdio_delay();
    }

#endif
}


/**
 * @brief 打开网络设备
 *
 * @details 先申请中断，失败直接返回。随后用 pci_alloc_consistent() 分配
 *          TX 与 RX 一致性缓冲区；任一失败时释放中断并释放已分配的缓冲区，
 *          返回 -ENOMEM。成功后根据 force_media 设定初始双工、计算 TX
 *          标志、初始化收发环与硬件，允许发送队列出包，最后启动媒体轮询
 *          线程。
 *
 * @param[in] dev 网络设备
 *
 * @return 成功返回 0，中断或内存申请失败返回负错误码
 */


static int rtl8139_open(struct net_device *dev)
{
    struct rtl8139_private *tp = netdev_private(dev);
    int                     retval;
#if 0
    void __iomem *ioaddr = tp->mmio_addr;
#endif

    retval = request_irq(dev->irq, rtl8139_interrupt, 0, dev->name, dev);

    if (retval) {
        return retval;
    }

    tp->tx_bufs = pci_alloc_consistent(tp->pci_dev, TX_BUF_TOT_LEN, &tp->tx_bufs_dma);
    tp->rx_ring = pci_alloc_consistent(tp->pci_dev, RX_BUF_TOT_LEN, &tp->rx_ring_dma);

    if (tp->tx_bufs == NULL || tp->rx_ring == NULL) {
        free_irq(dev->irq, dev);

        if (tp->tx_bufs) {
            pci_free_consistent(tp->pci_dev, TX_BUF_TOT_LEN, tp->tx_bufs, tp->tx_bufs_dma);
        }

        if (tp->rx_ring) {
            pci_free_consistent(tp->pci_dev, RX_BUF_TOT_LEN, tp->rx_ring, tp->rx_ring_dma);
        }

        return -ENOMEM;
    }

    tp->mii.full_duplex = tp->mii.force_media;
    tp->tx_flag         = (TX_FIFO_THRESH << 11) & 0x003f0000;

    rtl8139_init_ring(dev);
    rtl8139_hw_start(dev);
    netif_start_queue(dev);

#if 0

    if (netif_msg_ifup(tp))
        printk(KERN_DEBUG "%s: rtl8139_open() ioaddr %#lx IRQ %d"
               " GP Pins %2.2x %s-duplex.\n",
               dev->name, pci_resource_start (tp->pci_dev, 1),
               dev->irq, RTL_R8 (MediaStatus),
               tp->mii.full_duplex ? "full" : "half");

#endif

    rtl8139_start_thread(tp);

    return 0;
}


/**
 * @brief 检查链路状态
 *
 * @details 仅当 tp->phys[0] 大于等于 0 时调用 mii_check_media()，init_media
 *          用于区分初始化与运行期；没有可用 PHY 时什么也不做。
 *
 * @param[in] dev 网络设备
 * @param[in] init_media 非 0 表示初始化阶段的检查
 */


static void rtl_check_media(struct net_device *dev, uint32_t init_media)
{
    struct rtl8139_private *tp = netdev_private(dev);

    if (tp->phys[0] >= 0) {
        mii_check_media(&tp->mii, netif_msg_link(tp), init_media);
    }
}


/**
 * @brief 初始化并使能控制器
 *
 * @details 对带 HltClk 的旧芯片写 'R' 退出低功耗，软复位芯片；解锁配置
 *          寄存器后把 MAC 地址高低两个字写回 MAC0。先使能收发再设置传输
 *          阈值，写入 RX 配置（含广播与自身物理地址过滤）与 TX 配置，清零
 *          接收指针，检查一次媒体状态；8139B 及更新芯片关闭 Magic 包扫描。
 *          重新上锁后写入 RX 环 DMA 地址与 4 个 TX 缓冲区 DMA 地址，清零
 *          丢失计数，设置接收模式，清除 MultiIntr 中的提前接收中断位，
 *          确认收发已使能，最后打开全部中断掩码。
 *
 * @param[in] dev 网络设备
 */

static void rtl8139_hw_start(struct net_device *dev)
{
    struct rtl8139_private *tp     = netdev_private(dev);
    void __iomem           *ioaddr = tp->mmio_addr;
    uint32_t                i;
    uint8_t                 tmp;

    /* Bring old chips out of low-power mode. */
    if (rtl_chip_info[tp->chipset].flags & HasHltClk) {
        RTL_W8(HltClk, 'R');
    }

    rtl8139_chip_reset(ioaddr);

    /* unlock Config[01234] and BMCR register writes */
    RTL_W8_F(Cfg9346, Cfg9346_Unlock);
    /* Restore our idea of the MAC address. */
    RTL_W32_F(MAC0 + 0, cpu_to_le32(*(uint32_t *)(dev->dev_addr + 0)));
    RTL_W32_F(MAC0 + 4, cpu_to_le32(*(uint32_t *)(dev->dev_addr + 4)));

    /* Must enable Tx/Rx before setting transfer thresholds! */
    RTL_W8(ChipCmd, CmdRxEnb | CmdTxEnb);

    tp->rx_config = rtl8139_rx_config | AcceptBroadcast | AcceptMyPhys;
    RTL_W32(RxConfig, tp->rx_config);
    RTL_W32(TxConfig, rtl8139_tx_config);

    tp->cur_rx = 0;

    rtl_check_media(dev, 1);

    if (tp->chipset >= CH_8139B) {
        /* Disable magic packet scanning, which is enabled
         * when PM is enabled in Config1.  It can be reenabled
         * via ETHTOOL_SWOL if desired.  */
        RTL_W8(Config3, RTL_R8(Config3) & ~Cfg3_Magic);
    }

    DPRINTK("init buffer addresses\n");

    /* Lock Config[01234] and BMCR register writes */
    RTL_W8(Cfg9346, Cfg9346_Lock);

    /* init Rx ring buffer DMA address */
    RTL_W32_F(RxBuf, tp->rx_ring_dma);

    /* init Tx buffer DMA addresses */
    for (i = 0; i < NUM_TX_DESC; i++) {
        RTL_W32_F(TxAddr0 + (i * 4), tp->tx_bufs_dma + (tp->tx_buf[i] - tp->tx_bufs));
    }

    RTL_W32(RxMissed, 0);

    rtl8139_set_rx_mode(dev);

    /* no early-rx interrupts */
    RTL_W16(MultiIntr, RTL_R16(MultiIntr) & MultiIntrClear);

    /* make sure RxTx has started */
    tmp = RTL_R8(ChipCmd);

    if ((!(tmp & CmdRxEnb)) || (!(tmp & CmdTxEnb))) {
        RTL_W8(ChipCmd, CmdRxEnb | CmdTxEnb);
    }

    /* Enable all known interrupts by setting the interrupt mask. */
    RTL_W16(IntrMask, rtl8139_intr_mask);
}


/**
 * @brief 复位收发环索引并划分发送缓冲区
 *
 * @details 把 cur_rx、cur_tx、dirty_tx 全部清零，并把整块发送缓冲区按
 *          TX_BUF_SIZE 切分，依次让 tx_buf[i] 指向第 i 个槽位。
 *
 * @param[in] dev 网络设备
 */

static void rtl8139_init_ring(struct net_device *dev)
{
    struct rtl8139_private *tp = netdev_private(dev);
    int                     i;

    tp->cur_rx   = 0;
    tp->cur_tx   = 0;
    tp->dirty_tx = 0;

    for (i = 0; i < NUM_TX_DESC; i++) {
        tp->tx_buf[i] = &tp->tx_bufs[i * TX_BUF_SIZE];
    }
}

/* This must be global for CONFIG_8139TOO_TUNE_TWISTER case */
static int next_tick = 3 * HZ;

#ifndef CONFIG_8139TOO_TUNE_TWISTER

/**
 * @brief Twister 调谐的空实现（默认配置）
 *
 * @details 未定义 CONFIG_8139TOO_TUNE_TWISTER 时提供，参数不被使用，函数
 *          体为空；定义该配置后由下方同名函数实现完整的五状态调谐机。
 *
 * @param[in] dev 网络设备
 * @param[in] tp 网卡私有数据
 */


static inline void rtl8139_tune_twister(struct net_device *dev, struct rtl8139_private *tp) {}
#else
enum TwisterParamVals {
    PARA78_default = 0x78fa8388,
    PARA7c_default = 0xcb38de43, /* param[0][3] */
    PARA7c_xxx     = 0xcb38de43,
};

static const uint64_t param[4][4] = {
    {0xcb39de43, 0xcb39ce43, 0xfb38de03, 0xcb38de43},
    {0xcb39de43, 0xcb39ce43, 0xcb39ce83, 0xcb39ce83},
    {0xcb39de43, 0xcb39ce43, 0xcb39ce83, 0xcb39ce83},
    {0xbb39de43, 0xbb39ce43, 0xbb39ce83, 0xbb39ce83}
};


/**
 * @brief 按电缆长度调谐 twister 参数
 *
 * @details 仅在 CONFIG_8139TOO_TUNE_TWISTER 下编译，是一个状态机：
 *          状态 1 检查链路是否建立，有链路则写链路断开关闭命令并转入
 *          状态 2，否则写入默认参数并退出；状态 2 根据 CSCR 的链路状态位
 *          选择参数表行号，转入状态 3；状态 3 每 100 毫秒输出一个参数，
 *          输出满 4 个后，长电缆进入状态 4、否则结束；状态 4 复查链路
 *          状态，正常则结束，否则改用备用参数进入状态 5；状态 5 恢复
 *          默认参数并按短电缆行重新调谐。每次状态迁移都会更新 next_tick。
 *
 * @param[in] dev 网络设备
 * @param[in] tp 网卡私有数据
 */


static void rtl8139_tune_twister(struct net_device *dev, struct rtl8139_private *tp)
{
    int           linkcase;
    void __iomem *ioaddr = tp->mmio_addr;

    /* This is a complicated state machine to configure the "twister" for
       impedance/echos based on the cable length.
       All of this is magic and undocumented.
     */
    switch (tp->twistie) {
        case 1:
            if (RTL_R16(CSCR) & CSCR_LinkOKBit) {
                /* We have link beat, let us tune the twister. */
                RTL_W16(CSCR, CSCR_LinkDownOffCmd);
                tp->twistie = 2; /* Change to state 2. */
                next_tick   = HZ / 10;
            } else {
                /* Just put in some reasonable defaults for when beat returns. */
                RTL_W16(CSCR, CSCR_LinkDownCmd);
                RTL_W32(FIFOTMS, 0x20); /* Turn on cable test mode. */
                RTL_W32(PARA78, PARA78_default);
                RTL_W32(PARA7c, PARA7c_default);
                tp->twistie = 0;        /* Bail from future actions. */
            }

            break;

        case 2:
            /* Read how long it took to hear the echo. */
            linkcase = RTL_R16(CSCR) & CSCR_LinkStatusBits;

            if (linkcase == 0x7000) {
                tp->twist_row = 3;
            } else if (linkcase == 0x3000) {
                tp->twist_row = 2;
            } else if (linkcase == 0x1000) {
                tp->twist_row = 1;
            } else {
                tp->twist_row = 0;
            }

            tp->twist_col = 0;
            tp->twistie   = 3; /* Change to state 2. */
            next_tick     = HZ / 10;
            break;

        case 3:

            /* Put out four tuning parameters, one per 100msec. */
            if (tp->twist_col == 0) {
                RTL_W16(FIFOTMS, 0);
            }

            RTL_W32(PARA7c, param[(int)tp->twist_row][(int)tp->twist_col]);
            next_tick = HZ / 10;

            if (++tp->twist_col >= 4) {
                /* For short cables we are done.
                   For long cables (row == 3) check for mistune. */
                tp->twistie = (tp->twist_row == 3) ? 4 : 0;
            }

            break;

        case 4:

            /* Special case for long cables: check for mistune. */
            if ((RTL_R16(CSCR) & CSCR_LinkStatusBits) == 0x7000) {
                tp->twistie = 0;
                break;
            } else {
                RTL_W32(PARA7c, 0xfb38de03);
                tp->twistie = 5;
                next_tick   = HZ / 10;
            }

            break;

        case 5:
            /* Retune for shorter cable (column 2). */
            RTL_W32(FIFOTMS, 0x20);
            RTL_W32(PARA78, PARA78_default);
            RTL_W32(PARA7c, PARA7c_default);
            RTL_W32(FIFOTMS, 0x00);
            tp->twist_row = 2;
            tp->twist_col = 0;
            tp->twistie   = 3;
            next_tick     = HZ / 10;
            break;

        default:
            /* do nothing */
            break;
    }
}
#endif /* CONFIG_8139TOO_TUNE_TWISTER */


/**
 * @brief 执行一次媒体状态轮询
 *
 * @details 读取链路伙伴的能力寄存器；未强制媒体且读值不是 0xffff 时，
 *          根据 100M 全双工位或 10/100 能力位判断对端双工，与当前记录
 *          不同时更新并打印提示（链路伙伴能力为 0 时提示链路断开）。随后
 *          把 next_tick 设为 60 秒并调用 twister 调谐，最后输出若干寄存器
 *          调试信息。
 *
 * @param[in] dev 网络设备
 * @param[in] tp 网卡私有数据
 * @param[in] ioaddr 寄存器基址（本函数未直接使用）
 */


static inline void rtl8139_thread_iter(struct net_device *dev, struct rtl8139_private *tp, void __iomem *ioaddr)
{
    int mii_lpa;

    mii_lpa = mdio_read(dev, tp->phys[0], MII_LPA);

    if (!tp->mii.force_media && mii_lpa != 0xffff) {
        int duplex = (mii_lpa & LPA_100FULL) || (mii_lpa & 0x01C0) == 0x0040;

        if (tp->mii.full_duplex != duplex) {
            tp->mii.full_duplex = duplex;

            if (mii_lpa) {
                printk(
                    KERN_INFO "%s: Setting %s-duplex based on MII #%d link"
                              " partner ability of %4.4x.\n",
                    dev->name, tp->mii.full_duplex ? "full" : "half", tp->phys[0], mii_lpa);
            } else {
                printk(KERN_INFO "%s: media is unconnected, link down, or incompatible connection\n", dev->name);
            }

#if 0
            RTL_W8 (Cfg9346, Cfg9346_Unlock);
            RTL_W8 (Config1, tp->mii.full_duplex ? 0x60 : 0x20);
            RTL_W8 (Cfg9346, Cfg9346_Lock);
#endif
        }
    }

    next_tick = HZ * 60;

    rtl8139_tune_twister(dev, tp);

    DPRINTK("%s: Media selection tick, Link partner %4.4x.\n", dev->name, RTL_R16(NWayLPAR));
    DPRINTK("%s:  Other registers are IntMask %4.4x IntStatus %4.4x\n", dev->name, RTL_R16(IntrMask), RTL_R16(IntrStatus));
    DPRINTK("%s:  Chip config %2.2x %2.2x.\n", dev->name, RTL_R8(Config0), RTL_R8(Config1));
}


/**
 * @brief 延时工作项，处理看门狗或周期性媒体轮询
 *
 * @details 由 work 反查私有数据。若 watchdog_fired 置起，则清除标志并
 *          调用 rtl8139_tx_timeout_task()；否则因为获取 RTNL 锁的媒体轮询
 *          分支被条件编译屏蔽，走快速重试分支把延时缩短为半个节拍。最后
 *          重新调度本工作项，因此该工作项会一直自我续期。
 *
 * @param[in] work 内嵌于 rtl8139_private 的延时工作项
 */


static void rtl8139_thread(struct work_struct *work)
{
    struct delayed_work    *dwork = to_delayed_work(work);
    struct rtl8139_private *tp    = container_of(dwork, struct rtl8139_private, thread);
#if 0
    struct net_device *dev = pci_get_drvdata(tp->pci_dev);
#endif

    uint64_t thr_delay = next_tick;

    if (tp->watchdog_fired) {
        tp->watchdog_fired = 0;
        rtl8139_tx_timeout_task(work);
#if 0
    } else if (rtnl_shlock_nowait() == 0) {
        rtl8139_thread_iter (dev, tp, tp->mmio_addr);
        rtnl_unlock ();
#endif
    } else {
        /* unlikely race.  mitigate with fast poll. */
        thr_delay = HZ / 2;
    }

    schedule_delayed_work(&tp->thread, thr_delay);
}


/**
 * @brief 启动媒体轮询工作项
 *
 * @details 清除 twistie 状态；对 8139 rev K 置为 1 以启用 twister 调谐，
 *          而对带 HAS_LNK_CHNG 能力、能自行上报链路变化的芯片直接返回、
 *          不启动轮询。其余情况置 have_thread 并按 next_tick 调度延时工作。
 *
 * @param[in] tp 网卡私有数据
 */


static void rtl8139_start_thread(struct rtl8139_private *tp)
{
    tp->twistie = 0;

    if (tp->chipset == CH_8139_K) {
        tp->twistie = 1;
    } else if (tp->drv_flags & HAS_LNK_CHNG) {
        return;
    }

    tp->have_thread = 1;

    schedule_delayed_work(&tp->thread, next_tick);
}


/**
 * @brief 停止媒体轮询工作项
 *
 * @details have_thread 置起时取消可自动续期的延时工作并清除标志；否则
 *          调用 flush_scheduled_work() 等待已排队的全局工作执行完毕。
 *
 * @param[in] tp 网卡私有数据
 */


static void rtl8139_stop_thread(struct rtl8139_private *tp)
{
    if (tp->have_thread) {
        cancel_rearming_delayed_work(&tp->thread);
        tp->have_thread = 0;
    } else {
        flush_scheduled_work();
    }
}


/**
 * @brief 清空发送队列索引
 *
 * @details 把 cur_tx 与 dirty_tx 置 0，使发送环回到初始位置；未发送的
 *          数据包不做统计，代码中保留了相应注释。
 *
 * @param[in] tp 网卡私有数据
 */


static inline void rtl8139_tx_clear(struct rtl8139_private *tp)
{
    tp->cur_tx   = 0;
    tp->dirty_tx = 0;

    /* XXX account for unsent Tx packets in tp->stats.tx_dropped */
}


/**
 * @brief 发送超时后的恢复处理
 *
 * @details 打印中断状态、队列索引与 4 个发送描述符状态，累加超时计数；
 *          若发送已使能则只保留接收使能位，停止发送。随后在 rx_lock 下
 *          关闭中断掩码，再在 tp->lock 下清空发送索引；若设备仍在运行，
 *          重新启动硬件并唤醒发送队列，最后释放 rx_lock。
 *
 * @param[in] work 内嵌于 rtl8139_private 的延时工作项
 */


static void rtl8139_tx_timeout_task(struct work_struct *work)
{
    struct delayed_work    *dwork = to_delayed_work(work);
    struct rtl8139_private *tp    = container_of(dwork, struct rtl8139_private, thread);
    struct net_device      *dev   = pci_get_drvdata(tp->pci_dev);

    void __iomem *ioaddr          = tp->mmio_addr;
    int           i;
    uint8_t       tmp8;

    printk(
        KERN_DEBUG "%s: Transmit timeout, status %2.2x %4.4x %4.4x "
                   "media %2.2x.\n",
        dev->name, RTL_R8(ChipCmd), RTL_R16(IntrStatus), RTL_R16(IntrMask), RTL_R8(MediaStatus));
    /* Emit info to figure out what went wrong. */
    printk(KERN_DEBUG "%s: Tx queue start entry %ld  dirty entry %ld.\n", dev->name, tp->cur_tx, tp->dirty_tx);

    for (i = 0; i < NUM_TX_DESC; i++) {
        printk(
            KERN_DEBUG "%s:  Tx descriptor %d is %8.8lx.%s\n", dev->name, i, RTL_R32(TxStatus0 + (i * 4)),
            i == tp->dirty_tx % NUM_TX_DESC ? " (queue head)" : "");
    }

    tp->xstats.tx_timeouts++;

    /* disable Tx ASAP, if not already */
    tmp8 = RTL_R8(ChipCmd);

    if (tmp8 & CmdTxEnb) {
        RTL_W8(ChipCmd, CmdRxEnb);
    }

    spin_lock(&tp->rx_lock);
    /* Disable interrupts by clearing the interrupt mask. */
    RTL_W16(IntrMask, 0x0000);

    /* Stop a shared interrupt from scavenging while we are. */
    spin_lock_irq(&tp->lock);
    rtl8139_tx_clear(tp);
    spin_unlock_irq(&tp->lock);

    /* ...and finally, reset everything */
    if (netif_running(dev)) {
        rtl8139_hw_start(dev);
        netif_wake_queue(dev);
    }

    spin_unlock(&tp->rx_lock);
}


/**
 * @brief 发送看门狗超时入口
 *
 * @details 未启动媒体线程时，把延时工作项重新初始化为
 *          rtl8139_tx_timeout_task 并按 next_tick 调度；已有线程时只置起
 *          watchdog_fired，由正在运行的 rtl8139_thread() 转去执行超时处理。
 *
 * @param[in] dev 网络设备
 */


static void rtl8139_tx_timeout(struct net_device *dev)
{
    struct rtl8139_private *tp = netdev_private(dev);

    if (!tp->have_thread) {
        INIT_DELAYED_WORK(&tp->thread, rtl8139_tx_timeout_task);
        schedule_delayed_work(&tp->thread, next_tick);
    } else {
        tp->watchdog_fired = 1;
    }
}


/**
 * @brief 把数据包拷贝到发送缓冲区并启动发送
 *
 * @details 计算当前发送槽位。包长小于 TX_BUF_SIZE 时，若不足以太网最小
 *          长度先清零整个最小帧缓冲区，再把 skb 内容与校验和拷入槽位并
 *          释放 skb；包长超限时直接释放 skb、累加 tx_dropped 并返回 0。
 *          随后在关中断的自旋锁内把长度（不小于 ETH_ZLEN）与 tx_flag 写入
 *          对应 TxStatus 寄存器，刷新 trans_start、递增 cur_tx，并用写屏障
 *          保证描述符先于索引更新；当已用槽位达到 NUM_TX_DESC 时停止发送
 *          队列。
 *
 * @param[in] skb 待发送的数据包
 * @param[in] dev 网络设备
 *
 * @return 恒返回 0（NETDEV_TX_OK），超长包同样视为已消费
 */


static int rtl8139_start_xmit(struct sk_buff *skb, struct net_device *dev)
{
    struct rtl8139_private *tp     = netdev_private(dev);
    void __iomem           *ioaddr = tp->mmio_addr;
    uint32_t                entry;
    uint32_t                len = skb_len(skb);

    /* Calculate the next Tx descriptor entry. */
    entry                       = tp->cur_tx % NUM_TX_DESC;

    /* Note: the chip doesn't have auto-pad! */
    if (likely(len < TX_BUF_SIZE)) {
        if (len < ETH_ZLEN) {
            memset(tp->tx_buf[entry], 0, ETH_ZLEN);
        }

        skb_copy_and_csum_dev(skb, tp->tx_buf[entry]);
        dev_kfree_skb(skb);
    } else {
        dev_kfree_skb(skb);
        tp->stats.tx_dropped++;
        return 0;
    }

    spin_lock_irq(&tp->lock);
    RTL_W32_F(TxStatus0 + (entry * sizeof(uint32_t)), tp->tx_flag | max(len, (uint32_t)ETH_ZLEN));

    dev->trans_start = jiffies;

    tp->cur_tx++;
    wmb();

    if ((tp->cur_tx - NUM_TX_DESC) == tp->dirty_tx) {
        netif_stop_queue(dev);
    }

    spin_unlock_irq(&tp->lock);

    if (netif_msg_tx_queued(tp)) {
        printk(KERN_DEBUG "%s: Queued Tx packet size %u to slot %d.\n", dev->name, len, entry);
    }

    return 0;
}


/**
 * @brief 回收已完成的发送描述符并更新统计
 *
 * @details 从 dirty_tx 开始逐个检查发送状态：若既未成功也未下溢或中止，
 *          说明尚未发送完成，立即停止回收。出现越窗或中止时累加发送错误，
 *          中止时清除中止位并回写中断状态；载波丢失与越窗分别累加对应
 *          统计。正常完成时，下溢会适当提高 TX FIFO 阈值，并按状态字中的
 *          碰撞计数、长度与包数累加统计。回收结束后若 dirty_tx 有推进，
 *          在内存屏障后写回并唤醒发送队列。调试构建下若索引相差超过描述
 *          符数量，会打印失步告警并强制修正。
 *
 * @param[in] dev 网络设备
 * @param[in] tp 网卡私有数据
 * @param[in] ioaddr 寄存器基址
 */


static void rtl8139_tx_interrupt(struct net_device *dev, struct rtl8139_private *tp, void __iomem *ioaddr)
{
    uint64_t dirty_tx, tx_left;

    assert(dev != NULL);
    assert(ioaddr != NULL);

    dirty_tx = tp->dirty_tx;
    tx_left  = tp->cur_tx - dirty_tx;

    while (tx_left > 0) {
        int entry = dirty_tx % NUM_TX_DESC;
        int txstatus;

        txstatus = RTL_R32(TxStatus0 + (entry * sizeof(uint32_t)));

        if (!(txstatus & (TxStatOK | TxUnderrun | TxAborted))) {
            break; /* It still hasn't been Txed */
        }

        /* Note: TxCarrierLost is always asserted at 100mbps. */
        if (txstatus & (TxOutOfWindow | TxAborted)) {
            /* There was an major error, log it. */
            if (netif_msg_tx_err(tp)) {
                printk(KERN_DEBUG "%s: Transmit error, Tx status %8.8x.\n", dev->name, txstatus);
            }

            tp->stats.tx_errors++;

            if (txstatus & TxAborted) {
                tp->stats.tx_aborted_errors++;
                RTL_W32(TxConfig, TxClearAbt);
                RTL_W16(IntrStatus, TxErr);
                wmb();
            }

            if (txstatus & TxCarrierLost) {
                tp->stats.tx_carrier_errors++;
            }

            if (txstatus & TxOutOfWindow) {
                tp->stats.tx_window_errors++;
            }
        } else {
            if (txstatus & TxUnderrun) {
                /* Add 64 to the Tx FIFO threshold. */
                if (tp->tx_flag < 0x00300000) {
                    tp->tx_flag += 0x00020000;
                }

                tp->stats.tx_fifo_errors++;
            }

            tp->stats.collisions += (txstatus >> 24) & 15;
            tp->stats.tx_bytes += txstatus & 0x7ff;
            tp->stats.tx_packets++;
        }

        dirty_tx++;
        tx_left--;
    }

#ifndef RTL8139_NDEBUG

    if (tp->cur_tx - dirty_tx > NUM_TX_DESC) {
        printk(KERN_ERR "%s: Out-of-sync dirty pointer, %ld vs. %ld.\n", dev->name, dirty_tx, tp->cur_tx);
        dirty_tx += NUM_TX_DESC;
    }

#endif /* RTL8139_NDEBUG */

    /* only wake the queue if we did work, and the queue is stopped */
    if (tp->dirty_tx != dirty_tx) {
        tp->dirty_tx = dirty_tx;
        mb();
        netif_wake_queue(dev);
    }
}


/**
 * @brief 处理接收错误并复位接收路径
 *
 * @details 累加 rx_errors；状态不含 OK 位时，按超长、坏符号/对齐、runt/
 *          超长、CRC 错误分别累加帧、长度与 CRC 错误；含 OK 位却走到这里
 *          则计入 rx_lost_in_ring。未定义 CONFIG_8139_OLD_RX_RESET 时，
 *          临时关闭再恢复接收使能，重写 RX 配置并把接收指针清零；定义该
 *          配置时按 RealTek 建议执行完整的停止/重启轮询、重新解锁配置、
 *          写回 RX 环地址并重建组播过滤。
 *
 * @param[in] rx_status 接收状态字
 * @param[in] dev 网络设备
 * @param[in] tp 网卡私有数据
 * @param[in] ioaddr 寄存器基址
 */

static void rtl8139_rx_err(uint32_t rx_status, struct net_device *dev, struct rtl8139_private *tp, void __iomem *ioaddr)
{
    uint8_t tmp8;
#ifdef CONFIG_8139_OLD_RX_RESET
    int tmp_work;
#endif

    if (netif_msg_rx_err(tp)) {
        printk(KERN_DEBUG "%s: Ethernet frame had errors, status %8.8x.\n", dev->name, rx_status);
    }

    tp->stats.rx_errors++;

    if (!(rx_status & RxStatusOK)) {
        if (rx_status & RxTooLong) {
            DPRINTK("%s: Oversized Ethernet frame, status %4.4x!\n", dev->name, rx_status);
            /* A.C.: The chip hangs here. */
        }

        if (rx_status & (RxBadSymbol | RxBadAlign)) {
            tp->stats.rx_frame_errors++;
        }

        if (rx_status & (RxRunt | RxTooLong)) {
            tp->stats.rx_length_errors++;
        }

        if (rx_status & RxCRCErr) {
            tp->stats.rx_crc_errors++;
        }
    } else {
        tp->xstats.rx_lost_in_ring++;
    }

#ifndef CONFIG_8139_OLD_RX_RESET
    tmp8 = RTL_R8(ChipCmd);
    RTL_W8(ChipCmd, tmp8 & ~CmdRxEnb);
    RTL_W8(ChipCmd, tmp8);
    RTL_W32(RxConfig, tp->rx_config);
    tp->cur_rx = 0;
#else
    /* Reset the receiver, based on RealTek recommendation. (Bug?) */

    /* disable receive */
    RTL_W8_F(ChipCmd, CmdTxEnb);
    tmp_work = 200;

    while (--tmp_work > 0) {
        udelay(1);
        tmp8 = RTL_R8(ChipCmd);

        if (!(tmp8 & CmdRxEnb)) {
            break;
        }
    }

    if (tmp_work <= 0) {
        printk(KERN_WARNING PFX "rx stop wait too long\n");
    }

    /* restart receive */
    tmp_work = 200;

    while (--tmp_work > 0) {
        RTL_W8_F(ChipCmd, CmdRxEnb | CmdTxEnb);
        udelay(1);
        tmp8 = RTL_R8(ChipCmd);

        if ((tmp8 & CmdRxEnb) && (tmp8 & CmdTxEnb)) {
            break;
        }
    }

    if (tmp_work <= 0) {
        printk(KERN_WARNING PFX "tx/rx enable wait too long\n");
    }

    /* and reinitialize all rx related registers */
    RTL_W8_F(Cfg9346, Cfg9346_Unlock);
    /* Must enable Tx/Rx before setting transfer thresholds! */
    RTL_W8(ChipCmd, CmdRxEnb | CmdTxEnb);

    tp->rx_config = rtl8139_rx_config | AcceptBroadcast | AcceptMyPhys;
    RTL_W32(RxConfig, tp->rx_config);
    tp->cur_rx = 0;

    DPRINTK("init buffer addresses\n");

    /* Lock Config[01234] and BMCR register writes */
    RTL_W8(Cfg9346, Cfg9346_Lock);

    /* init Rx ring buffer DMA address */
    RTL_W32_F(RxBuf, tp->rx_ring_dma);

    /* A.C.: Reset the multicast list. */
    __set_rx_mode(dev);
#endif
}

#if 1 /*RX_BUF_IDX == 3*/

/**
 * @brief 从环形缓冲区拷贝数据到 skb，处理尾部回绕
 *
 * @details 计算从 offset 到缓冲区末尾的剩余长度；若待拷贝长度超过该剩余
 *          长度，则先拷贝到末尾，再把剩余部分从缓冲区起始处拷入 skb 的
 *          后续位置，否则一次拷贝完成。
 *
 * @param[out] skb 目标数据包
 * @param[in] ring 环形缓冲区起始地址
 * @param[in] offset 拷贝起点在环中的偏移
 * @param[in] size 待拷贝字节数
 */


static __inline__ void wrap_copy(struct sk_buff *skb, const unsigned char *ring, uint32_t offset, uint32_t size)
{
    uint32_t left = RX_BUF_LEN - offset;

    if (size > left) {
        memcpy(skb_data(skb), ring + offset, left);
        memcpy(skb_data(skb) + left, ring, size - left);
    } else {
        memcpy(skb_data(skb), ring + offset, size);
    }
}
#endif


/**
 * @brief 确认接收相关中断并统计溢出
 *
 * @details 读取中断状态并与接收确认位掩码相与；若有置位，先对 FIFO 溢出
 *          与接收溢出累加 rx_errors，FIFO 溢出再单独累加 rx_fifo_errors，
 *          最后把接收确认位整体回写以清除。
 *
 * @param[in] tp 网卡私有数据
 */


static void rtl8139_isr_ack(struct rtl8139_private *tp)
{
    void __iomem *ioaddr = tp->mmio_addr;
    uint16_t      status;

    status = RTL_R16(IntrStatus) & RxAckBits;

    /* Clear out errors and receive interrupts */
    if (likely(status != 0)) {
        if (unlikely(status & (RxFIFOOver | RxOverflow))) {
            tp->stats.rx_errors++;

            if (status & RxFIFOOver) {
                tp->stats.rx_fifo_errors++;
            }
        }

        RTL_W16_F(IntrStatus, RxAckBits);
    }
}


/**
 * @brief 从接收环中取出数据包并上交协议栈
 *
 * @details 在设备运行、已处理数小于 budget 且接收缓冲区非空时循环：按
 *          cur_rx 取环内偏移，先读内存屏障，再从环中读出状态字与长度，
 *          包长为长度减 4。长度为 0xfff0 表示 DMA 拷贝尚未完成，首次记录
 *          两拍后的超时时间并退出，超时后按坏包复位接收路径。长度越界、
 *          小于 8 或状态异常时调用 rtl8139_rx_err() 并返回 -1。正常帧
 *          分配 pkt_size + 2 的 skb，失败时累加 rx_dropped；成功时预留
 *          2 字节、用 wrap_copy() 拷入负载、skb_put() 设置长度、累计字节与
 *          包数并调用 netif_rx() 上交。每处理一帧都按 4 字节对齐推进
 *          cur_rx、写回 RxBufPtr 并确认接收中断。循环结束后若无任何进展
 *          或仍处于提前接收状态则再确认一次中断，更新 cur_rx；若存在拷贝
 *          超时则把返回值置为 budget 以请求重新轮询。
 *
 * @param[in] dev 网络设备
 * @param[in] tp 网卡私有数据
 * @param[in] budget 本次最多处理的帧数
 *
 * @return 实际处理的帧数，出错返回 -1，需要重试时返回 budget
 */


static int rtl8139_rx(struct net_device *dev, struct rtl8139_private *tp, int budget)
{
    void __iomem  *ioaddr   = tp->mmio_addr;
    int            received = 0;
    unsigned char *rx_ring  = tp->rx_ring;
    uint32_t       cur_rx   = tp->cur_rx;
    uint32_t       rx_size  = 0;

    DPRINTK(
        "%s: In rtl8139_rx(), current %4.4x BufAddr %4.4x,"
        " free to %4.4x, Cmd %2.2x.\n",
        dev->name, (uint16_t)cur_rx, RTL_R16(RxBufAddr), RTL_R16(RxBufPtr), RTL_R8(ChipCmd));

    while (netif_running(dev) && received < budget && (RTL_R8(ChipCmd) & RxBufEmpty) == 0) {
        uint32_t        ring_offset = cur_rx % RX_BUF_LEN;
        uint32_t        rx_status;
        uint32_t        pkt_size;
        struct sk_buff *skb;

        rmb();

        /* read size+status of next frame from DMA ring buffer */
        rx_status = le32_to_cpu(*(uint32_t *)(rx_ring + ring_offset));
        rx_size   = rx_status >> 16;
        pkt_size  = rx_size - 4;

        if (netif_msg_rx_status(tp)) {
            printk(
                KERN_DEBUG "%s:  rtl8139_rx() status %4.4x, size %4.4x,"
                           " cur %4.4x.\n",
                dev->name, rx_status, rx_size, cur_rx);
        }

#if RTL8139_DEBUG > 2
        {
            int i;
            DPRINTK("%s: Frame contents ", dev->name);

            for (i = 0; i < 70; i++) {
                printk(" %2.2x", rx_ring[ring_offset + i]);
            }

            printk(".\n");
        }
#endif

        /* Packet copy from FIFO still in progress.
         * Theoretically, this should never happen
         * since EarlyRx is disabled.
         */
        if (unlikely(rx_size == 0xfff0)) {
            if (!tp->fifo_copy_timeout) {
                tp->fifo_copy_timeout = jiffies + 2;
            } else if (time_after(jiffies, tp->fifo_copy_timeout)) {
                DPRINTK("%s: hung FIFO. Reset.", dev->name);
                rx_size = 0;
                goto no_early_rx;
            }

            if (netif_msg_intr(tp)) {
                printk(KERN_DEBUG "%s: fifo copy in progress.", dev->name);
            }

            tp->xstats.early_rx++;
            break;
        }

    no_early_rx:
        tp->fifo_copy_timeout = 0;

        /* If Rx err or invalid rx_size/rx_status received
         * (which happens if we get lost in the ring),
         * Rx process gets reset, so we abort any further
         * Rx processing.
         */
        if (unlikely((rx_size > (MAX_ETH_FRAME_SIZE + 4)) || (rx_size < 8) || (!(rx_status & RxStatusOK)))) {
            rtl8139_rx_err(rx_status, dev, tp, ioaddr);
            received = -1;
            goto out;
        }

        /* Malloc up new buffer, compatible with net-2e. */
        /* Omit the four octet CRC from the length. */

        skb = dev_alloc_skb(pkt_size + 2);

        if (likely(skb)) {
#if 0
            skb->dev = dev;
#endif

            skb_reserve(skb, 2); /* 16 byte align the IP fields. */
#if RX_BUF_IDX == 3
            wrap_copy(skb, rx_ring, ring_offset + 4, pkt_size);
#else
#if 0
            eth_copy_and_sum (skb, &rx_ring[ring_offset + 4], pkt_size, 0);
#else
            wrap_copy(skb, rx_ring, ring_offset + 4, pkt_size);
#endif
#endif
            skb_put(skb, pkt_size);

#if 0
            skb->protocol = eth_type_trans (skb, dev);
#endif

            dev->last_rx = jiffies;
            tp->stats.rx_bytes += pkt_size;
            tp->stats.rx_packets++;

#if 0
            netif_receive_skb (skb);
#else
            netif_rx(skb, dev);
#endif
        } else {
            if (net_ratelimit()) {
                printk(KERN_WARNING "%s: Memory squeeze, dropping packet.\n", dev->name);
            }

            tp->stats.rx_dropped++;
        }

        received++;

        cur_rx = (cur_rx + rx_size + 4 + 3) & ~3;
        RTL_W16(RxBufPtr, (uint16_t)(cur_rx - 16));

        rtl8139_isr_ack(tp);
    }

    if (unlikely(!received || rx_size == 0xfff0)) {
        rtl8139_isr_ack(tp);
    }

#if RTL8139_DEBUG > 1
    DPRINTK(
        "%s: Done rtl8139_rx(), current %4.4x BufAddr %4.4x,"
        " free to %4.4x, Cmd %2.2x.\n",
        dev->name, cur_rx, RTL_R16(RxBufAddr), RTL_R16(RxBufPtr), RTL_R8(ChipCmd));
#endif

    tp->cur_rx = cur_rx;

    /*
     * The receive buffer should be mostly empty.
     * Tell NAPI to reenable the Rx irq.
     */
    if (tp->fifo_copy_timeout) {
        received = budget;
    }

out:
    return received;
}


/**
 * @brief 处理不常见的错误与链路变化中断
 *
 * @details 读取并清零 RxMissed 累计到 rx_missed_errors。若状态含接收下溢、
 *          链路确实变化且芯片支持链路变化上报，则重新检查媒体并从状态中
 *          清除下溢位。之后按状态分别累加接收错误、PCSTimeout 导致的长度
 *          错误与下溢导致的 FIFO 错误。PCIErr 置起时读取并回写 PCI 状态
 *          寄存器以清除错误，同时打印总线错误信息。
 *
 * @param[in] dev 网络设备
 * @param[in] tp 网卡私有数据
 * @param[in] ioaddr 寄存器基址
 * @param[in] status 中断状态字
 * @param[in] link_changed CSCR 中的链路变化标志
 */


static void rtl8139_weird_interrupt(struct net_device *dev, struct rtl8139_private *tp, void __iomem *ioaddr, int status, int link_changed)
{
    DPRINTK("%s: Abnormal interrupt, status %8.8x.\n", dev->name, status);

    assert(dev != NULL);
    assert(tp != NULL);
    assert(ioaddr != NULL);

    /* Update the error count. */
    tp->stats.rx_missed_errors += RTL_R32(RxMissed);
    RTL_W32(RxMissed, 0);

    if ((status & RxUnderrun) && link_changed && (tp->drv_flags & HAS_LNK_CHNG)) {
        rtl_check_media(dev, 0);
        status &= ~RxUnderrun;
    }

    if (status & (RxUnderrun | RxErr)) {
        tp->stats.rx_errors++;
    }

    if (status & PCSTimeout) {
        tp->stats.rx_length_errors++;
    }

    if (status & RxUnderrun) {
        tp->stats.rx_fifo_errors++;
    }

    if (status & PCIErr) {
        uint16_t pci_cmd_status;
        pci_read_config_word(tp->pci_dev, PCI_STATUS, &pci_cmd_status);
        pci_write_config_word(tp->pci_dev, PCI_STATUS, pci_cmd_status);

        printk(KERN_ERR "%s: PCI Bus error %4.4x.\n", dev->name, pci_cmd_status);
    }
}


/**
 * @brief 轮询式接收
 *
 * @details 在 rx_lock 保护下，若中断状态中存在接收确认位，则按当前预算
 *          调用 rtl8139_rx()；处理数大于 0 时从预算中扣除，并在未用尽
 *          预算时认为本轮工作完成。返回 1 表示仍需继续轮询。
 *
 * @param[in] dev 网络设备
 * @param[in,out] budget 剩余预算，处理后被扣减
 *
 * @return 需要继续轮询返回 1，否则返回 0
 */


static int rtl8139_poll(struct net_device *dev, int *budget)
{
    struct rtl8139_private *tp          = netdev_private(dev);
    void __iomem           *ioaddr      = tp->mmio_addr;
    int                     orig_budget = *budget;
    int                     done        = 1;

    spin_lock(&tp->rx_lock);

    if (likely(RTL_R16(IntrStatus) & RxAckBits)) {
        int work_done;

        work_done = rtl8139_rx(dev, tp, orig_budget);

        if (likely(work_done > 0)) {
            *budget -= work_done;
            done = (work_done < orig_budget);
        }
    }

    spin_unlock(&tp->rx_lock);

    return !done;
}

/* The interrupt handler does all of the Rx thread work and cleans up
   after the Tx thread. */

/**
 * @brief 主中断处理程序
 *
 * @details 在 tp->lock 保护下读取中断状态：与中断掩码相与为 0 视为共享
 *          中断，直接退出；状态全 1 视为硬件消失；设备未运行则关闭中断
 *          掩码后退出。若出现接收下溢，额外读取 CSCR 的链路变化位。先把
 *          除接收确认位与发送错误位以外的状态回写清除；状态含接收位时
 *          直接以 256 为预算调用 rtl8139_poll() 完成收包。随后处理 PCI
 *          错误、PCSTimeout、下溢与接收错误等异常事件，最后在发送完成或
 *          发送错误时回收描述符，并单独清除发送错误位。
 *
 * @param[in] irq 中断号
 * @param[in] dev_instance 注册中断时传入的网络设备
 *
 * @return 处理过中断返回 IRQ_HANDLED，未处理返回 IRQ_NONE
 */


static irqreturn_t rtl8139_interrupt(int irq, void *dev_instance)
{
    struct net_device      *dev    = (struct net_device *)dev_instance;
    struct rtl8139_private *tp     = netdev_private(dev);
    void __iomem           *ioaddr = tp->mmio_addr;
    uint16_t                status, ackstat;
    int                     link_changed = 0; /* avoid bogus "uninit" warning */
    int                     handled      = 0;
    int                     budget       = 256;

    spin_lock(&tp->lock);
    status = RTL_R16(IntrStatus);

    /* shared irq? */
    if (unlikely((status & rtl8139_intr_mask) == 0)) {
        goto out;
    }

    handled = 1;

    /* h/w no longer present (hotplug?) or major error, bail */
    if (unlikely(status == 0xFFFF)) {
        goto out;
    }

    /* close possible race's with dev_close */
    if (unlikely(!netif_running(dev))) {
        RTL_W16(IntrMask, 0);
        goto out;
    }

    /* Acknowledge all of the current interrupt sources ASAP, but
       an first get an additional status bit from CSCR. */
    if (unlikely(status & RxUnderrun)) {
        link_changed = RTL_R16(CSCR) & CSCR_LinkChangeBit;
    }

    ackstat = status & ~(RxAckBits | TxErr);

    if (ackstat) {
        RTL_W16(IntrStatus, ackstat);
    }

    /* Receive packets are processed by poll routine.
       If not running start it now. */
    if (status & RxAckBits) {
#if 0

        if (netif_rx_schedule_prep(dev)) {
            RTL_W16_F (IntrMask, rtl8139_norx_intr_mask);
            __netif_rx_schedule (dev);
        }

#else
        rtl8139_poll(dev, &budget);
#endif
    }

    /* Check uncommon events with one test. */
    if (unlikely(status & (PCIErr | PCSTimeout | RxUnderrun | RxErr))) {
        rtl8139_weird_interrupt(dev, tp, ioaddr, status, link_changed);
    }

    if (status & (TxOK | TxErr)) {
        rtl8139_tx_interrupt(dev, tp, ioaddr);

        if (status & TxErr) {
            RTL_W16(IntrStatus, TxErr);
        }
    }

out:
    spin_unlock(&tp->lock);

    DPRINTK("%s: exiting interrupt, intr_status=%#4.4x.\n", dev->name, RTL_R16(IntrStatus));
    return IRQ_RETVAL(handled);
}

#ifdef CONFIG_NET_POLL_CONTROLLER

/**
 * @brief 供 netconsole 使用的轮询式收包入口
 *
 * @details 仅在 CONFIG_NET_POLL_CONTROLLER 打开时编译。关闭中断后调用
 *          rtl8139_interrupt()，再重新使能中断。
 *
 * @param[in] dev 网络设备
 *
 * @note 调用 rtl8139_interrupt() 时多传了一个 NULL 参数，而该函数只接受
 *       两个参数；一旦打开该配置将无法编译。属代码现状，本批仅登记不改。
 */

static void rtl8139_poll_controller(struct net_device *dev)
{
    disable_irq(dev->irq);
    rtl8139_interrupt(dev->irq, dev, NULL);
    enable_irq(dev->irq);
}
#endif


/**
 * @brief 关闭网络设备
 *
 * @details 停止发送队列与媒体线程，在关中断的自旋锁内停止收发 DMA、关闭
 *          中断掩码并累计清零 RxMissed。解锁后同步中断并释放中断，清空
 *          发送索引，释放 RX 与 TX 一致性缓冲区并置空指针。最后解锁配置
 *          寄存器，对带 HltClk 的芯片写 'H' 进入低功耗。
 *
 * @param[in] dev 网络设备
 *
 * @return 恒返回 0
 */


static int rtl8139_close(struct net_device *dev)
{
    struct rtl8139_private *tp     = netdev_private(dev);
    void __iomem           *ioaddr = tp->mmio_addr;
    uint64_t                flags;

    netif_stop_queue(dev);

    rtl8139_stop_thread(tp);

    if (netif_msg_ifdown(tp)) {
        printk(KERN_DEBUG "%s: Shutting down ethercard, status was 0x%4.4x.\n", dev->name, RTL_R16(IntrStatus));
    }

    spin_lock_irq_save(&tp->lock, flags);

    /* Stop the chip's Tx and Rx DMA processes. */
    RTL_W8(ChipCmd, 0);

    /* Disable interrupts by clearing the interrupt mask. */
    RTL_W16(IntrMask, 0);

    /* Update the error counts. */
    tp->stats.rx_missed_errors += RTL_R32(RxMissed);
    RTL_W32(RxMissed, 0);

    spin_unlock_irq_restore(&tp->lock, flags);

    synchronize_irq(dev->irq); /* racy, but that's ok here */
    free_irq(dev->irq, dev);

    rtl8139_tx_clear(tp);

    pci_free_consistent(tp->pci_dev, RX_BUF_TOT_LEN, tp->rx_ring, tp->rx_ring_dma);
    pci_free_consistent(tp->pci_dev, TX_BUF_TOT_LEN, tp->tx_bufs, tp->tx_bufs_dma);
    tp->rx_ring = NULL;
    tp->tx_bufs = NULL;

    /* Green! Put the chip in low-power mode. */
    RTL_W8(Cfg9346, Cfg9346_Unlock);

    if (rtl_chip_info[tp->chipset].flags & HasHltClk) {
        RTL_W8(HltClk, 'H'); /* 'R' would leave the clock running. */
    }

    return 0;
}

#ifdef CONFIG_8139TOO_ETHTOOL
/* Get the ethtool Wake-on-LAN settings.  Assumes that wol points to
   kernel memory, *wol has been initialized as {ETHTOOL_GWOL}, and
   other threads or interrupts aren't messing with the 8139.  */

/**
 * @brief 读取 Wake-on-LAN 配置
 *
 * @details 在关中断的自旋锁内，若芯片支持 LAN 唤醒则把 supported 置为
 *          链路、Magic 包、单播、组播与广播唤醒，并根据 Config3 的链路
 *          唤醒/Magic 位与 Config5 的单播/组播/广播唤醒帧位填充 wolopts；
 *          不支持时两个字段保持调用者传入值不变。
 *
 * @param[in] dev 网络设备
 * @param[out] wol 返回唤醒能力与当前选项
 */


static void rtl8139_get_wol(struct net_device *dev, struct ethtool_wolinfo *wol)
{
    struct rtl8139_private *np     = netdev_private(dev);
    void __iomem           *ioaddr = np->mmio_addr;

    spin_lock_irq(&np->lock);

    if (rtl_chip_info[np->chipset].flags & HasLWake) {
        uint8_t cfg3   = RTL_R8(Config3);
        uint8_t cfg5   = RTL_R8(Config5);

        wol->supported = WAKE_PHY | WAKE_MAGIC | WAKE_UCAST | WAKE_MCAST | WAKE_BCAST;

        wol->wolopts   = 0;

        if (cfg3 & Cfg3_LinkUp) {
            wol->wolopts |= WAKE_PHY;
        }

        if (cfg3 & Cfg3_Magic) {
            wol->wolopts |= WAKE_MAGIC;
        }

        /* (KON)FIXME: See how netdev_set_wol() handles the
           following constants.  */
        if (cfg5 & Cfg5_UWF) {
            wol->wolopts |= WAKE_UCAST;
        }

        if (cfg5 & Cfg5_MWF) {
            wol->wolopts |= WAKE_MCAST;
        }

        if (cfg5 & Cfg5_BWF) {
            wol->wolopts |= WAKE_BCAST;
        }
    }

    spin_unlock_irq(&np->lock);
}

/* Set the ethtool Wake-on-LAN settings.  Return 0 or -errno.  Assumes
   that wol points to kernel memory and other threads or interrupts
   aren't messing with the 8139.  */

/**
 * @brief 设置 Wake-on-LAN 选项
 *
 * @details 先按芯片是否支持 LAN 唤醒计算允许的选项掩码，请求中包含不支持
 *          的位则返回 -EINVAL。在关中断的自旋锁内改写 Config3 的链路唤醒
 *          与 Magic 位（先解锁 Cfg9346 再上锁），再改写 Config5 的单播、
 *          组播与广播唤醒帧位（该寄存器无需解锁）。
 *
 * @param[in] dev 网络设备
 * @param[in] wol 期望的唤醒选项
 *
 * @return 成功返回 0，包含不支持的选项返回 -EINVAL
 */


static int rtl8139_set_wol(struct net_device *dev, struct ethtool_wolinfo *wol)
{
    struct rtl8139_private *np     = netdev_private(dev);
    void __iomem           *ioaddr = np->mmio_addr;
    uint32_t                support;
    uint8_t                 cfg3, cfg5;

    support = ((rtl_chip_info[np->chipset].flags & HasLWake) ? (WAKE_PHY | WAKE_MAGIC | WAKE_UCAST | WAKE_MCAST | WAKE_BCAST) : 0);

    if (wol->wolopts & ~support) {
        return -EINVAL;
    }

    spin_lock_irq(&np->lock);
    cfg3 = RTL_R8(Config3) & ~(Cfg3_LinkUp | Cfg3_Magic);

    if (wol->wolopts & WAKE_PHY) {
        cfg3 |= Cfg3_LinkUp;
    }

    if (wol->wolopts & WAKE_MAGIC) {
        cfg3 |= Cfg3_Magic;
    }

    RTL_W8(Cfg9346, Cfg9346_Unlock);
    RTL_W8(Config3, cfg3);
    RTL_W8(Cfg9346, Cfg9346_Lock);

    cfg5 = RTL_R8(Config5) & ~(Cfg5_UWF | Cfg5_MWF | Cfg5_BWF);

    /* (KON)FIXME: These are untested.  We may have to set the
       CRC0, Wakeup0 and LSBCRC0 registers too, but I have no
       documentation.  */
    if (wol->wolopts & WAKE_UCAST) {
        cfg5 |= Cfg5_UWF;
    }

    if (wol->wolopts & WAKE_MCAST) {
        cfg5 |= Cfg5_MWF;
    }

    if (wol->wolopts & WAKE_BCAST) {
        cfg5 |= Cfg5_BWF;
    }

    RTL_W8(Config5, cfg5); /* need not unlock via Cfg9346 */
    spin_unlock_irq(&np->lock);

    return 0;
}


/**
 * @brief 填充 ethtool 驱动信息
 *
 * @details driver 与 version 分别拷贝 DRV_NAME、DRV_VERSION，bus_info
 *          拷贝 PCI 设备名，regdump_len 设为寄存器空间长度。
 *
 * @param[in] dev 网络设备
 * @param[out] info 待填充的 ethtool_drvinfo
 */


static void rtl8139_get_drvinfo(struct net_device *dev, struct ethtool_drvinfo *info)
{
    struct rtl8139_private *np = netdev_private(dev);
    strcpy(info->driver, DRV_NAME);
    strcpy(info->version, DRV_VERSION);
    strcpy(info->bus_info, pci_name(np->pci_dev));
    info->regdump_len = np->regs_len;
}


/**
 * @brief 获取 MII 链路设置
 *
 * @details 在关中断的自旋锁内调用 mii_ethtool_gset() 填充 cmd。
 *
 * @param[in] dev 网络设备
 * @param[out] cmd 返回设置的 ethtool_cmd
 *
 * @return 恒返回 0
 */


static int rtl8139_get_settings(struct net_device *dev, struct ethtool_cmd *cmd)
{
    struct rtl8139_private *np = netdev_private(dev);
    spin_lock_irq(&np->lock);
    mii_ethtool_gset(&np->mii, cmd);
    spin_unlock_irq(&np->lock);
    return 0;
}


/**
 * @brief 设置 MII 链路参数
 *
 * @details 在关中断的自旋锁内调用 mii_ethtool_sset() 应用 cmd 中的速率、
 *          双工与自协商配置。
 *
 * @param[in] dev 网络设备
 * @param[in] cmd 待应用的 ethtool_cmd
 *
 * @return mii_ethtool_sset() 的结果，0 表示成功
 */


static int rtl8139_set_settings(struct net_device *dev, struct ethtool_cmd *cmd)
{
    struct rtl8139_private *np = netdev_private(dev);
    int                     rc;
    spin_lock_irq(&np->lock);
    rc = mii_ethtool_sset(&np->mii, cmd);
    spin_unlock_irq(&np->lock);
    return rc;
}


/**
 * @brief 重启自协商
 *
 * @details 直接调用 mii_nway_restart()，未加锁。
 *
 * @param[in] dev 网络设备
 *
 * @return 0 表示成功，负值表示失败
 */


static int rtl8139_nway_reset(struct net_device *dev)
{
    struct rtl8139_private *np = netdev_private(dev);
    return mii_nway_restart(&np->mii);
}


/**
 * @brief 查询链路是否连通
 *
 * @details 调用 mii_link_ok() 检测 MII 链路状态。
 *
 * @param[in] dev 网络设备
 *
 * @return 链路正常返回非 0，否则返回 0
 */


static uint32_t rtl8139_get_link(struct net_device *dev)
{
    struct rtl8139_private *np = netdev_private(dev);
    return mii_link_ok(&np->mii);
}


/**
 * @brief 读取消息级别
 *
 * @details 返回私有区保存的 msg_enable。
 *
 * @param[in] dev 网络设备
 *
 * @return 当前消息级别
 */


static uint32_t rtl8139_get_msglevel(struct net_device *dev)
{
    struct rtl8139_private *np = netdev_private(dev);
    return np->msg_enable;
}


/**
 * @brief 设置消息级别
 *
 * @details 把 datum 保存到私有区的 msg_enable。
 *
 * @param[in] dev 网络设备
 * @param[in] datum 新的消息级别
 */


static void rtl8139_set_msglevel(struct net_device *dev, uint32_t datum)
{
    struct rtl8139_private *np = netdev_private(dev);
    np->msg_enable             = datum;
}

/* TODO: we are too slack to do reg dumping for pio, for now */
#ifdef CONFIG_8139TOO_PIO
#define rtl8139_get_regs_len NULL
#define rtl8139_get_regs     NULL
#else

/**
 * @brief 返回寄存器转储长度
 *
 * @details MMIO 模式下返回初始化时记录的寄存器空间长度；PIO 模式下该
 *          函数被宏替换为 NULL，不参与编译。
 *
 * @param[in] dev 网络设备
 *
 * @return 寄存器空间字节数
 */


static int rtl8139_get_regs_len(struct net_device *dev)
{
    struct rtl8139_private *np = netdev_private(dev);
    return np->regs_len;
}


/**
 * @brief 转储寄存器内容
 *
 * @details 把 regs->version 置为 RTL_REGS_VER，然后在关中断的自旋锁内用
 *          memcpy_fromio() 按 regs->len 把寄存器空间整体复制到 regbuf。
 *
 * @param[in] dev 网络设备
 * @param[out] regs 寄存器描述，version 被写入
 * @param[out] regbuf 接收寄存器内容的缓冲区
 */


static void rtl8139_get_regs(struct net_device *dev, struct ethtool_regs *regs, void *regbuf)
{
    struct rtl8139_private *np = netdev_private(dev);

    regs->version              = RTL_REGS_VER;

    spin_lock_irq(&np->lock);
    memcpy_fromio(regbuf, np->mmio_addr, regs->len);
    spin_unlock_irq(&np->lock);
}
#endif /* CONFIG_8139TOO_MMIO */


/**
 * @brief 返回扩展统计项数量
 *
 * @details 固定返回 RTL_NUM_STATS（4 项）。
 *
 * @param[in] dev 网络设备（未使用）
 *
 * @return 统计项数量
 */


static int rtl8139_get_stats_count(struct net_device *dev)
{
    return RTL_NUM_STATS;
}


/**
 * @brief 返回扩展统计值
 *
 * @details 依次把 early_rx、tx_buf_mapped、tx_timeouts、rx_lost_in_ring
 *          四个计数器写入 data 的前 4 项，顺序与字符串表一致。
 *
 * @param[in] dev 网络设备
 * @param[in] stats ethtool 统计描述（未使用）
 * @param[out] data 接收统计值的数组
 */


static void rtl8139_get_ethtool_stats(struct net_device *dev, struct ethtool_stats *stats, uint64_t *data)
{
    struct rtl8139_private *np = netdev_private(dev);

    data[0]                    = np->xstats.early_rx;
    data[1]                    = np->xstats.tx_buf_mapped;
    data[2]                    = np->xstats.tx_timeouts;
    data[3]                    = np->xstats.rx_lost_in_ring;
}


/**
 * @brief 返回统计项名称字符串
 *
 * @details 不检查 stringset，直接把 ethtool_stats_keys 整表复制到 data。
 *
 * @param[in] dev 网络设备（未使用）
 * @param[in] stringset 字符串集合类型（未使用）
 * @param[out] data 接收字符串表
 */


static void rtl8139_get_strings(struct net_device *dev, uint32_t stringset, uint8_t *data)
{
    memcpy(data, ethtool_stats_keys, sizeof(ethtool_stats_keys));
}

static struct ethtool_ops rtl8139_ethtool_ops = {
    .get_drvinfo       = rtl8139_get_drvinfo,
    .get_settings      = rtl8139_get_settings,
    .set_settings      = rtl8139_set_settings,
    .get_regs_len      = rtl8139_get_regs_len,
    .get_regs          = rtl8139_get_regs,
    .nway_reset        = rtl8139_nway_reset,
    .get_link          = rtl8139_get_link,
    .get_msglevel      = rtl8139_get_msglevel,
    .set_msglevel      = rtl8139_set_msglevel,
    .get_wol           = rtl8139_get_wol,
    .set_wol           = rtl8139_set_wol,
    .get_strings       = rtl8139_get_strings,
    .get_stats_count   = rtl8139_get_stats_count,
    .get_ethtool_stats = rtl8139_get_ethtool_stats,
    .get_perm_addr     = ethtool_op_get_perm_addr,
};


/**
 * @brief 网络设备 ioctl 入口
 *
 * @details 仅在 CONFIG_8139TOO_ETHTOOL 下编译。设备未运行时返回 -EINVAL；
 *          否则在关中断的自旋锁内调用 generic_mii_ioctl() 处理 MII 命令。
 *          注意 ndo_do_ioctl 的注册被条件编译屏蔽，当前无法从网络栈到达。
 *
 * @param[in] dev 网络设备
 * @param[in,out] rq ifreq 结构，携带 MII 参数
 * @param[in] cmd ioctl 命令号
 *
 * @return 成功返回 0，设备未运行返回 -EINVAL，其余为底层错误码
 */


static int netdev_ioctl(struct net_device *dev, struct ifreq *rq, int cmd)
{
    struct rtl8139_private *np = netdev_private(dev);
    int                     rc;

    if (!netif_running(dev)) {
        return -EINVAL;
    }

    spin_lock_irq(&np->lock);
    rc = generic_mii_ioctl(&np->mii, if_mii(rq), cmd, NULL);
    spin_unlock_irq(&np->lock);

    return rc;
}
#endif /* CONFIG_8139TOO_ETHTOOL */

#if 0

/**
 * @brief 获取网络设备统计（未编译）
 *
 * @details 位于条件编译屏蔽块中，不参与编译。逻辑为：设备运行时在锁内
 *          累计 RxMissed 并清零，然后返回私有区中的 stats 结构指针。
 *
 * @param[in] dev 网络设备
 *
 * @return 指向私有区统计结构的指针
 */


static struct net_device_stats *rtl8139_get_stats (struct net_device *dev)
{
    struct rtl8139_private *tp = netdev_private(dev);
    void __iomem *ioaddr = tp->mmio_addr;
    uint64_t flags;

    if (netif_running(dev)) {
        spin_lock_irq_save (&tp->lock, flags);
        tp->stats.rx_missed_errors += RTL_R32 (RxMissed);
        RTL_W32 (RxMissed, 0);
        spin_unlock_irq_restore (&tp->lock, flags);
    }

    return &tp->stats;
}
#endif

/* Set or clear the multicast filter for this adaptor.
   This routine is not state sensitive and need not be SMP locked. */


/**
 * @brief 按设备标志设置接收过滤模式
 *
 * @details 混杂模式时打印提示，置广播、组播、自身物理地址与全部物理地址
 *          接收，并把哈希表全部置 1。IFF_ALLMULTI 时只置广播、组播与自身
 *          地址接收，哈希表同样全 1。其余情况本应只接收广播与自身地址，
 *          但代码实际还置了组播与全部物理地址接收，并清空哈希表。最后把
 *          模式与基础 RX 配置合并，变化时写回 RxConfig，并把 64 位组播
 *          哈希写入 MAR0。
 *
 * @param[in] dev 网络设备
 *
 * @note 非混杂且非全组播分支仍打开 AcceptAllPhys 与 AcceptMulticast，
 *       实际会接收所有单播和组播帧，组播过滤表不起作用。属代码现状，
 *       本批仅登记不改。
 */


static void __set_rx_mode(struct net_device *dev)
{
    struct rtl8139_private *tp     = netdev_private(dev);
    void __iomem           *ioaddr = tp->mmio_addr;
    uint32_t                mc_filter[2]; /* Multicast hash filter */
#if 0
    int i, rx_mode;
#else
    int rx_mode;
#endif
    uint32_t tmp;

    DPRINTK("%s:   rtl8139_set_rx_mode(%4.4x) done -- Rx config %8.8lx.\n", dev->name, dev->flags, RTL_R32(RxConfig));

    /* Note: do not reorder, GCC is clever about common statements. */
    if (dev->flags & IFF_PROMISC) {
        /* Unconditionally log net taps. */
        printk(KERN_NOTICE "%s: Promiscuous mode enabled.\n", dev->name);
        rx_mode      = AcceptBroadcast | AcceptMulticast | AcceptMyPhys | AcceptAllPhys;
        mc_filter[1] = mc_filter[0] = 0xffffffff;
#if 0
    } else if ((dev->mc_count > multicast_filter_limit)
               || (dev->flags & IFF_ALLMULTI)) {
#else
    } else if (dev->flags & IFF_ALLMULTI) {
#endif
        /* Too many to filter perfectly -- accept all multicasts. */
        rx_mode      = AcceptBroadcast | AcceptMulticast | AcceptMyPhys;
        mc_filter[1] = mc_filter[0] = 0xffffffff;
    } else {
#if 0
        struct dev_mc_list *mclist;
        rx_mode = AcceptBroadcast | AcceptMyPhys;
#endif
        rx_mode      = AcceptBroadcast | AcceptMulticast | AcceptMyPhys | AcceptAllPhys;

        mc_filter[1] = mc_filter[0] = 0;
#if 0

        for (i = 0, mclist = dev->mc_list; mclist && i < dev->mc_count;
                i++, mclist = mclist->next) {
            int bit_nr = ether_crc(ETH_ALEN, mclist->dmi_addr) >> 26;

            mc_filter[bit_nr >> 5] |= 1 << (bit_nr & 31);
            rx_mode |= AcceptMulticast;
        }

#endif
    }

    /* We can safely update without stopping the chip. */
    tmp = rtl8139_rx_config | rx_mode;

    if (tp->rx_config != tmp) {
        RTL_W32_F(RxConfig, tmp);
        tp->rx_config = tmp;
    }

    RTL_W32_F(MAR0 + 0, mc_filter[0]);
    RTL_W32_F(MAR0 + 4, mc_filter[1]);
}


/**
 * @brief 加锁后设置接收过滤模式
 *
 * @details 在关中断的自旋锁内调用 __set_rx_mode()。
 *
 * @param[in] dev 网络设备
 */


static void rtl8139_set_rx_mode(struct net_device *dev)
{
    uint64_t                flags;
    struct rtl8139_private *tp = netdev_private(dev);

    spin_lock_irq_save(&tp->lock, flags);
    __set_rx_mode(dev);
    spin_unlock_irq_restore(&tp->lock, flags);
}

#ifdef CONFIG_PM


/**
 * @brief 挂起设备
 *
 * @details 仅在 CONFIG_PM 下编译。先保存 PCI 配置；设备未运行时直接返回。
 *          否则把设备从设备模型摘除，在关中断的自旋锁内关闭中断、停止
 *          收发并累计清零 RxMissed，最后把 PCI 电源状态切到 D3hot。
 *
 * @param[in] pdev PCI 设备
 * @param[in] state 电源管理消息（未使用）
 *
 * @return 恒返回 0
 */


static int rtl8139_suspend(struct pci_dev *pdev, pm_message_t state)
{
    struct net_device      *dev    = pci_get_drvdata(pdev);
    struct rtl8139_private *tp     = netdev_private(dev);
    void __iomem           *ioaddr = tp->mmio_addr;
    uint64_t                flags;

    pci_save_state(pdev);

    if (!netif_running(dev)) {
        return 0;
    }

    netif_device_detach(dev);

    spin_lock_irq_save(&tp->lock, flags);

    /* Disable interrupts, stop Tx and Rx. */
    RTL_W16(IntrMask, 0);
    RTL_W8(ChipCmd, 0);

    /* Update the error counts. */
    tp->stats.rx_missed_errors += RTL_R32(RxMissed);
    RTL_W32(RxMissed, 0);

    spin_unlock_irq_restore(&tp->lock, flags);

    pci_set_power_state(pdev, PCI_D3hot);

    return 0;
}


/**
 * @brief 恢复设备
 *
 * @details 仅在 CONFIG_PM 下编译。先恢复 PCI 配置；设备未运行时直接返回。
 *          否则切回 D0，重新划分发送环、启动硬件，并把设备重新挂回设备
 *          模型。
 *
 * @param[in] pdev PCI 设备
 *
 * @return 恒返回 0
 */


static int rtl8139_resume(struct pci_dev *pdev)
{
    struct net_device *dev = pci_get_drvdata(pdev);

    pci_restore_state(pdev);

    if (!netif_running(dev)) {
        return 0;
    }

    pci_set_power_state(pdev, PCI_D0);
    rtl8139_init_ring(dev);
    rtl8139_hw_start(dev);
    netif_device_attach(dev);
    return 0;
}

#endif /* CONFIG_PM */

static struct pci_driver rtl8139_pci_driver = {
    .name     = DRV_NAME,
    .id_table = rtl8139_pci_tbl,
    .probe    = rtl8139_init_one,
    .remove   = rtl8139_remove_one,
#ifdef CONFIG_PM
    .suspend = rtl8139_suspend,
    .resume  = rtl8139_resume,
#endif /* CONFIG_PM */
};


/**
 * @brief 驱动模块初始化入口
 *
 * @details 以模块方式构建时先打印驱动版本，然后向 PCI 子系统注册
 *          rtl8139_pci_driver。
 *
 * @return PCI 驱动注册结果，0 表示成功
 */


static int __init rtl8139_driver_init(void)
{
    /* when we're a module, we always print a version message,
     * even if no 8139 board is found.
     */
#ifdef MODULE
    pr_info(RTL8139_DRIVER_NAME "\n");
#endif

    return pci_register_driver(&rtl8139_pci_driver);
}


/**
 * @brief 具体功能描述
 * @param[in] param 参数描述
 * @return 返回值描述
 */












static void __exit rtl8139_driver_exit(void)
{
    pci_unregister_driver(&rtl8139_pci_driver);
}

VMM_DECLARE_MODULE(MODULE_DESC, MODULE_AUTHOR, MODULE_LICENSE, MODULE_IPRIORITY, MODULE_INIT, MODULE_EXIT);
