/* Qualcomm PMIC arbiter registers shared by the kernel and RAM diagnostic loader.
 * See spmi.h for the versions, mappings and Linux source. */
#ifndef HAKIOS_SPMI_REGS_H
#define HAKIOS_SPMI_REGS_H

#define ARB_CORE_SIZE           0x1100UL
#define ARB_CNFG_SIZE           0x1000UL
#define ARB_OBSERVER_SIZE       0x10000UL       /* one system's part of the observer block */
#define ARB_OBSERVER_CHANNEL    0x80UL          /* one channel's part of that */
#define ARB_WRITE_CHANNEL       0x10000UL       /* one channel's part of the channels block */
#define ARB_WRITE_SIZE          0x1000UL        /* ... of which its registers are the beginning */

#define ARB_VERSION             0x000
#define ARB_VERSION_5           0x50000000u     /* what is here is version 5's; 7 moved things again */
#define ARB_VERSION_7           0x70000000u
#define ARB_V7_CORE_SIZE        0x2800UL        /* the version, the two counts, and the table of channels at 0x2000 */
#define ARB_V7_FEATURES1        0x008           /* [10:0] the number of channels of the second bus */
#define ARB_V7_CHANNEL(n)       (0x2000 + 4 * (n))      /* core: the word ARB_CHANNEL(n) is in version 5 */
#define ARB_V7_OBSERVER_SIZE    0x8000UL        /* one system's part of the observer block */
#define ARB_V7_OBSERVER_CHANNEL 0x20UL
#define ARB_V7_WRITE_CHANNEL    0x1000UL
#define ARB_FEATURES            0x004           /* [10:0] the number of channels */
#define ARB_CHANNEL(n)          (0x900 + 4 * (n))       /* core: [19:8] slave and peripheral, [24] interrupts go to the owner */
#define ARB_CHANNEL_INTERRUPTS  (1u << 24)
#define ARB_OWNER(n)            (0x700 + 4 * (n))       /* cnfg: [2:0] the system that may write through channel n */
#define ARB_MAX_CHANNELS        512
#define ARB_VERSION_8           0x80000000u
#define ARB_V8_TABLE_SIZE       0x8000UL        /* channel-map and cnfg: 4 bytes a channel */
#define ARB_V8_OBSERVER_CHANNEL 0x20UL
#define ARB_V8_WRITE_CHANNEL    0x200UL

/* a channel's registers, in the observer block (reads) and in the channels block (writes) alike */
#define CHANNEL_COMMAND         0x00
#define CHANNEL_STATUS          0x08
#define CHANNEL_WDATA0          0x10            /* the bytes to write, the first in the lowest byte */
#define CHANNEL_WDATA1          0x14            /* ... the fifth to the eighth */
#define OBSERVER_DATA0          0x18            /* the bytes read, the first in the lowest byte */
#define OBSERVER_DATA1          0x1c
#define STATUS_DONE             0x1
#define STATUS_FAILURE          0x2
#define STATUS_DENIED           0x4
#define STATUS_DROPPED          0x8
#define COMMAND_WRITE           (0u << 27)      /* "extended register write long"; [11:4] register, [2:0] bytes - 1 */
#define COMMAND_READ            (1u << 27)      /* "extended register read long", the same fields */
#define ARB_TRANSFER_TIMEOUT_US 2000            /* a transfer takes some tens of microseconds */

#define SPMI_ID_OF(map)         (((map) >> 8) & 0xfff)

#endif
