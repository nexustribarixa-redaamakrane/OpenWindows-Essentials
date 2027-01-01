/*
 * ow_distro.h - Distribution-Agnostic Identity & Theme Configuration
 *
 * Any OpenWindows distribution (base OpenWindows, OWdev, custom spins, OEM
 * builds) can override these macros via compiler flags (-DOW_DISTRO_NAME=...)
 * or by supplying its own header earlier in the include path — without
 * modifying any application or Desktop Suite component source.
 *
 * C99 freestanding. Zero dynamic heap allocation.
 */

#ifndef OW_DISTRO_H
#define OW_DISTRO_H

#include <stdint.h>

#ifndef OW_DISTRO_NAME
#define OW_DISTRO_NAME        "OpenWindows"
#endif

#ifndef OW_DISTRO_TAGLINE
#define OW_DISTRO_TAGLINE     "a clean-slate, non-POSIX, NT-like OS"
#endif

#ifndef OW_DISTRO_VERSION
#define OW_DISTRO_VERSION     "1.0.0"
#endif

#ifndef OW_DISTRO_EDITION
#define OW_DISTRO_EDITION     "Standard"
#endif

#ifndef OW_DISTRO_THEME
#define OW_DISTRO_THEME       "light"
#endif

/* Neutral grey default — distributions can supply any 0x00RRGGBB accent. */
#ifndef OW_DISTRO_ACCENT_RGB
#define OW_DISTRO_ACCENT_RGB  0x00707070u
#endif

#ifndef OW_DISTRO_BUILD
#define OW_DISTRO_BUILD       "20260117.4"
#endif

#ifndef OW_DISTRO_REVISION
#define OW_DISTRO_REVISION    "b41c7e2"
#endif

#ifndef OW_DISTRO_ARCH
#define OW_DISTRO_ARCH        "x86_64"
#endif

typedef struct {
    const char *name;
    const char *tagline;
    const char *version;
    const char *edition;
    const char *default_theme;
    uint32_t    default_accent_rgb;
    const char *build;
    const char *revision;
    const char *arch;
} ow_distro_info_t;

static inline ow_distro_info_t ow_distro_get_info(void)
{
    ow_distro_info_t info;
    info.name               = OW_DISTRO_NAME;
    info.tagline            = OW_DISTRO_TAGLINE;
    info.version            = OW_DISTRO_VERSION;
    info.edition            = OW_DISTRO_EDITION;
    info.default_theme      = OW_DISTRO_THEME;
    info.default_accent_rgb = OW_DISTRO_ACCENT_RGB;
    info.build              = OW_DISTRO_BUILD;
    info.revision           = OW_DISTRO_REVISION;
    info.arch               = OW_DISTRO_ARCH;
    return info;
}

#endif /* OW_DISTRO_H */
