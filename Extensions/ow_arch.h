/*
 * ow_arch.h - OpenWindows cross-ISA architecture identifiers
 *
 * Shared by .owx/.owd/.owc/.owp/.owr/.owk/.kext/.kmod format headers.
 * Values are stable ABI IDs (do not renumber). Stored in uint8 or uint32
 * arch fields depending on format; uint8 formats use the low byte.
 */
#ifndef OW_ARCH_H
#define OW_ARCH_H

#include <stdint.h>

#define OW_ARCH_UNKNOWN   0x00000000u
#define OW_ARCH_X86       0x00000001u
#define OW_ARCH_X86_64    0x00000002u
#define OW_ARCH_ARM       0x00000003u
#define OW_ARCH_AARCH64   0x00000004u
#define OW_ARCH_ARM64     OW_ARCH_AARCH64 /* alias */
#define OW_ARCH_RISCV32   0x00000005u
#define OW_ARCH_RISCV64   0x00000006u
/* Cross-ISA / universal: image is not bound to one CPU ISA (e.g. data,
 * bytecode, or a container carrying per-ISA payloads). */
#define OW_ARCH_CROSS_ISA 0x000000FFu
#define OW_ARCH_ANY       OW_ARCH_CROSS_ISA /* alias */

static inline const char *ow_arch_name(uint32_t arch)
{
    switch (arch) {
    case OW_ARCH_X86:       return "x86";
    case OW_ARCH_X86_64:    return "x86_64";
    case OW_ARCH_ARM:       return "arm";
    case OW_ARCH_AARCH64:   return "aarch64";
    case OW_ARCH_RISCV32:   return "riscv32";
    case OW_ARCH_RISCV64:   return "riscv64";
    case OW_ARCH_CROSS_ISA: return "cross-isa";
    default:                return "unknown";
    }
}

#endif /* OW_ARCH_H */
