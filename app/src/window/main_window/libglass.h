/*
 * libglass.h — Header-only C99 / C++20 client ABI for the libglass
 * real-time Hyprland Liquid Glass compositor engine.
 *
 * Shared memory segment: /dev/shm/libglass-<euid> (via POSIX shm_open)
 *
 * Any Wayland/XWayland application (C, C++, GTK, Qt, Rust, Zig, ...) can
 * publish 1..N live Liquid Glass regions in window-local logical coordinates.
 * The Hyprland compositor plugin (`libglass_hypr.so`) automatically detects
 * active PIDs, attaches a DECORATION_LAYER_UNDER pass, and composites uniform
 * Gaussian optical frost + C^2 Snell edge refraction + per-corner Apple
 * continuous-corner SDF + focus-aware hairline rim directly onto the live
 * framebuffer at full monitor refresh rate (up to 240+ Hz, zero CPU copies).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef LIBGLASS_H
#define LIBGLASS_H

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIBGLASS_MAGIC          0x4C474C53u /* "LGLS" */
#define LIBGLASS_VERSION        1u
#define LIBGLASS_MAX_REGIONS    64u

/* Protocol capability bits advertised by the compositor plugin */
#define LIBGLASS_CAP_UNIFORM_BLUR    (1u << 0)
#define LIBGLASS_CAP_PER_CORNER_SDF  (1u << 1)
#define LIBGLASS_CAP_MULTI_REGION    (1u << 2)
#define LIBGLASS_CAP_WORKSPACE_SYNC  (1u << 3)
#define LIBGLASS_CAP_POPUP_GLASS     (1u << 4)

/* Region behavior flags */
#define LIBGLASS_FLAG_ACTIVE         (1u << 0) /* Region is visible & rendered */
#define LIBGLASS_FLAG_LIGHT          (1u << 1) /* Light-mode optics (default: dark crystal) */
#define LIBGLASS_FLAG_SHADOW         (1u << 2) /* Soft canvas-edge-faded drop shadow */
#define LIBGLASS_FLAG_FOCUS_RIM      (1u << 3) /* Dim hairline rim when window is unfocused */
#define LIBGLASS_FLAG_NO_RIM         (1u << 4) /* Disable specular hairline rim */
#define LIBGLASS_FLAG_MAGNIFY        (1u << 5) /* Subtle floating-lens optical magnification */
#define LIBGLASS_FLAG_EDGE_EXPAND    (1u << 6) /* Tuck +2px on right edge (flush sidebar divider) */
#define LIBGLASS_FLAG_POPUP_GLASS    (1u << 7) /* Render Liquid Glass behind xdg_popups of window */

typedef enum LibGlassMaterial {
    LIBGLASS_MATERIAL_HUD     = 0, /* Floating HUD / launcher (Spotlight, command palette) */
    LIBGLASS_MATERIAL_POPOVER = 1, /* Compact flyout / OSD / menu */
    LIBGLASS_MATERIAL_SIDEBAR = 2, /* Translucent browser / app sidebar */
    LIBGLASS_MATERIAL_WINDOW  = 3, /* Full translucent window (terminal, music player) */
    LIBGLASS_MATERIAL_CUSTOM  = 4
} LibGlassMaterial;

/*
 * Single glass region published by a client window.
 * Exact size: 128 bytes (2 cache lines, 4-byte aligned, zero implicit padding).
 */
typedef struct LibGlassRegion {
    int32_t  pid;             /* Owning process PID (0 = unused slot) */
    uint32_t surface_id;      /* App-defined region ID (supports multiple regions per PID) */
    uint32_t seq;             /* Even = stable, odd = writer updating (seqlock) */
    uint32_t flags;           /* LIBGLASS_FLAG_* bitmask */

    float    win_w;           /* Window width in logical px (0 = match any window of PID) */
    float    win_h;           /* Window height in logical px (0 = match any window of PID) */
    float    x;               /* Region X relative to window top-left (logical px) */
    float    y;               /* Region Y relative to window top-left (logical px) */
    float    w;               /* Region width (logical px) */
    float    h;               /* Region height (logical px) */

    float    radii[4];        /* Corner radii [TL, TR, BR, BL] in logical px (<0 = window rounding) */
    float    shape_n;         /* <=2.02 semicircular capsule; >2.02 Apple continuous corner */
    float    opacity;         /* Overall glass opacity [0..1] */
    float    scale;           /* Optical scale around region center (1.0 default) */
    float    blur_sigma;      /* Uniform Gaussian blur sigma in logical px (e.g. 6.0) */

    float    tint[4];         /* RGBA tint (dark optical crystal uses RGB=(0,0,0), A=absorption) */
    float    bevel_w;         /* Curved-lip Snell refraction bevel width in logical px */
    float    refract_px;      /* Snell refraction thickness in logical px */
    float    spec_power;      /* 360-degree hairline rim intensity */
    float    shadow_strength; /* Drop shadow multiplier [0..1] (requires LIBGLASS_FLAG_SHADOW) */

    float    adaptive_max;    /* Max adaptive legibility absorption over bright backdrops */
    float    saturation;      /* Backdrop saturation boost (1.0 = neutral, 1.18 = vibrant) */
    float    canvas_pad;      /* Extra canvas margin for shadow/refraction (logical px) */
    uint32_t material;        /* LibGlassMaterial preset tag */
    uint32_t reserved[2];     /* Reserved for future ABI-compatible extensions (must be 0) */
} LibGlassRegion;

typedef struct LibGlassShm {
    uint32_t       magic;         /* LIBGLASS_MAGIC */
    uint32_t       version;       /* LIBGLASS_VERSION */
    uint32_t       plugin_alive;  /* 1 while libglass_hypr.so is loaded, 0 when unloaded */
    uint32_t       region_count;  /* LIBGLASS_MAX_REGIONS */
    uint32_t       protocol_caps; /* LIBGLASS_CAP_* */
    uint32_t       reserved[11];  /* Pad header to 64 bytes */
    LibGlassRegion regions[LIBGLASS_MAX_REGIONS];
} LibGlassShm;

#if defined(__cplusplus)
static_assert(sizeof(LibGlassRegion) == 128, "LibGlassRegion ABI size mismatch");
static_assert(offsetof(LibGlassShm, regions) == 64, "LibGlassShm header size mismatch");
static_assert(sizeof(LibGlassShm) == 64 + 128 * LIBGLASS_MAX_REGIONS, "LibGlassShm size mismatch");
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(LibGlassRegion) == 128, "LibGlassRegion ABI size mismatch");
_Static_assert(offsetof(LibGlassShm, regions) == 64, "LibGlassShm header size mismatch");
_Static_assert(sizeof(LibGlassShm) == 64 + 128 * LIBGLASS_MAX_REGIONS, "LibGlassShm size mismatch");
#endif

typedef struct LibGlassClient {
    int          fd;
    LibGlassShm* shm;
} LibGlassClient;

static inline void libglass_shm_name(char* buf, size_t len) {
    snprintf(buf, len, "/libglass-%u", (unsigned)geteuid());
}

static inline LibGlassRegion libglass_region_preset(LibGlassMaterial material, bool is_light) {
    LibGlassRegion r;
    memset(&r, 0, sizeof(r));
    r.pid         = (int32_t)getpid();
    r.scale       = 1.0f;
    r.opacity     = 1.0f;
    r.shape_n     = 2.32f;
    r.material    = (uint32_t)material;
    r.flags       = LIBGLASS_FLAG_ACTIVE | (is_light ? LIBGLASS_FLAG_LIGHT : 0u);

    if (is_light) {
        r.tint[0] = 0.96f;
        r.tint[1] = 0.97f;
        r.tint[2] = 0.99f;
    } else {
        /* Pure optical smoked crystal: absorbs bright light without gray haze on OLED black */
        r.tint[0] = 0.0f;
        r.tint[1] = 0.0f;
        r.tint[2] = 0.0f;
    }

    switch (material) {
        case LIBGLASS_MATERIAL_HUD:
            r.flags          |= LIBGLASS_FLAG_SHADOW | LIBGLASS_FLAG_MAGNIFY;
            r.radii[0] = r.radii[1] = r.radii[2] = r.radii[3] = 26.0f;
            r.blur_sigma      = 6.0f;
            r.tint[3]         = is_light ? 0.48f : 0.44f;
            r.bevel_w         = 14.0f;
            r.refract_px      = 11.5f;
            r.spec_power      = is_light ? 0.54f : 0.42f;
            r.shadow_strength = 1.0f;
            r.adaptive_max    = is_light ? 0.18f : 0.24f;
            r.saturation      = 1.18f;
            r.canvas_pad      = 48.0f;
            break;

        case LIBGLASS_MATERIAL_POPOVER:
            r.flags          |= LIBGLASS_FLAG_SHADOW | LIBGLASS_FLAG_MAGNIFY;
            r.radii[0] = r.radii[1] = r.radii[2] = r.radii[3] = 16.0f;
            r.blur_sigma      = 4.2f;
            r.tint[3]         = is_light ? 0.42f : 0.30f;
            r.bevel_w         = 16.0f;
            r.refract_px      = 12.5f;
            r.spec_power      = is_light ? 0.50f : 0.40f;
            r.shadow_strength = 1.0f;
            r.adaptive_max    = is_light ? 0.18f : 0.26f;
            r.saturation      = 1.20f;
            r.canvas_pad      = 36.0f;
            break;

        case LIBGLASS_MATERIAL_SIDEBAR:
            r.flags          |= LIBGLASS_FLAG_EDGE_EXPAND;
            r.radii[0]        = -1.0f; /* Inherit Hyprland window rounding on outer corners */
            r.radii[1]        = 0.0f;  /* Square inner divider edge */
            r.radii[2]        = 0.0f;
            r.radii[3]        = -1.0f;
            r.blur_sigma      = 6.4f;
            r.tint[3]         = is_light ? 0.58f : 0.44f;
            r.bevel_w         = 10.0f;
            r.refract_px      = 8.5f;
            r.spec_power      = is_light ? 0.40f : 0.14f;
            r.shadow_strength = 0.0f;
            r.adaptive_max    = is_light ? 0.20f : 0.26f;
            r.saturation      = 1.12f;
            r.canvas_pad      = 0.0f;
            break;

        case LIBGLASS_MATERIAL_WINDOW:
        default:
            r.flags          |= LIBGLASS_FLAG_FOCUS_RIM;
            r.radii[0] = r.radii[1] = r.radii[2] = r.radii[3] = -1.0f;
            r.blur_sigma      = 6.8f;
            r.tint[3]         = is_light ? 0.52f : 0.46f;
            r.bevel_w         = 15.0f;
            r.refract_px      = 13.5f;
            r.spec_power      = is_light ? 0.50f : 0.46f;
            r.shadow_strength = 0.0f;
            r.adaptive_max    = is_light ? 0.20f : 0.30f;
            r.saturation      = 1.16f;
            r.canvas_pad      = 0.0f;
            break;
    }

    return r;
}

static inline bool libglass_open(LibGlassClient* client) {
    if (!client) return false;
    client->fd  = -1;
    client->shm = NULL;

    char name[64];
    libglass_shm_name(name, sizeof(name));

    int fd = shm_open(name, O_RDWR, 0600);
    if (fd < 0) {
        const char* hypr_sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
        if (!hypr_sig || hypr_sig[0] == '\0') {
            return false;
        }
        fd = shm_open(name, O_RDWR | O_CREAT, 0600);
        if (fd < 0) return false;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(LibGlassShm)) {
        if (ftruncate(fd, (off_t)sizeof(LibGlassShm)) != 0) {
            close(fd);
            return false;
        }
    }

    void* ptr = mmap(NULL, sizeof(LibGlassShm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        close(fd);
        return false;
    }

    LibGlassShm* shm = (LibGlassShm*)ptr;
    uint32_t magic   = __atomic_load_n(&shm->magic, __ATOMIC_ACQUIRE);
    uint32_t version = __atomic_load_n(&shm->version, __ATOMIC_ACQUIRE);
    if (magic != LIBGLASS_MAGIC || version != LIBGLASS_VERSION) {
        memset(shm, 0, sizeof(LibGlassShm));
        shm->region_count = LIBGLASS_MAX_REGIONS;
        __atomic_store_n(&shm->version, LIBGLASS_VERSION, __ATOMIC_RELEASE);
        __atomic_store_n(&shm->magic, LIBGLASS_MAGIC, __ATOMIC_RELEASE);
    }

    client->fd  = fd;
    client->shm = shm;
    return true;
}

static inline void libglass_close(LibGlassClient* client) {
    if (!client) return;
    if (client->shm) {
        munmap(client->shm, sizeof(LibGlassShm));
        client->shm = NULL;
    }
    if (client->fd >= 0) {
        close(client->fd);
        client->fd = -1;
    }
}

static inline bool libglass_plugin_alive(const LibGlassClient* client) {
    if (!client || !client->shm) return false;
    return __atomic_load_n(&client->shm->magic, __ATOMIC_ACQUIRE) == LIBGLASS_MAGIC
        && __atomic_load_n(&client->shm->version, __ATOMIC_ACQUIRE) == LIBGLASS_VERSION
        && __atomic_load_n(&client->shm->plugin_alive, __ATOMIC_ACQUIRE) == 1u;
}

static inline int libglass_alloc_slot(LibGlassClient* client, uint32_t surface_id) {
    if (!client || !client->shm) return -1;
    int32_t self_pid = (int32_t)getpid();

    /* Reuse existing slot for (self_pid, surface_id) if present */
    for (uint32_t i = 0; i < LIBGLASS_MAX_REGIONS; ++i) {
        LibGlassRegion* r = &client->shm->regions[i];
        if (__atomic_load_n(&r->pid, __ATOMIC_ACQUIRE) == self_pid
            && __atomic_load_n(&r->surface_id, __ATOMIC_ACQUIRE) == surface_id) {
            return (int)i;
        }
    }

    /* Claim free slot or reap dead PID slot */
    for (uint32_t i = 0; i < LIBGLASS_MAX_REGIONS; ++i) {
        LibGlassRegion* r = &client->shm->regions[i];
        int32_t cur_pid = __atomic_load_n(&r->pid, __ATOMIC_ACQUIRE);
        if (cur_pid != 0 && cur_pid != self_pid) {
            if (kill((pid_t)cur_pid, 0) == 0 || errno != ESRCH) {
                continue;
            }
        }
        int32_t expected = cur_pid;
        if (__atomic_compare_exchange_n(&r->pid, &expected, self_pid, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&r->surface_id, surface_id, __ATOMIC_RELEASE);
            __atomic_store_n(&r->flags, 0u, __ATOMIC_RELEASE);
            return (int)i;
        }
    }
    return -1;
}

static inline bool libglass_update_slot(LibGlassClient* client, int slot, const LibGlassRegion* in) {
    if (!client || !client->shm || !in || slot < 0 || (uint32_t)slot >= LIBGLASS_MAX_REGIONS) {
        return false;
    }
    LibGlassRegion* dst = &client->shm->regions[slot];
    uint32_t seq = __atomic_load_n(&dst->seq, __ATOMIC_RELAXED);
    if ((seq & 1u) != 0u) seq += 1u;

    /* Begin seqlock write (odd) — full release fence prevents ARM64 store reordering above seq */
    __atomic_store_n(&dst->seq, seq + 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);

    dst->pid             = (in->pid != 0) ? in->pid : (int32_t)getpid();
    dst->surface_id      = in->surface_id;
    dst->flags           = in->flags;
    dst->win_w           = in->win_w;
    dst->win_h           = in->win_h;
    dst->x               = in->x;
    dst->y               = in->y;
    dst->w               = in->w;
    dst->h               = in->h;
    dst->radii[0]        = in->radii[0];
    dst->radii[1]        = in->radii[1];
    dst->radii[2]        = in->radii[2];
    dst->radii[3]        = in->radii[3];
    dst->shape_n         = in->shape_n;
    dst->opacity         = in->opacity;
    dst->scale           = (in->scale > 0.01f) ? in->scale : 1.0f;
    dst->blur_sigma      = in->blur_sigma;
    dst->tint[0]         = in->tint[0];
    dst->tint[1]         = in->tint[1];
    dst->tint[2]         = in->tint[2];
    dst->tint[3]         = in->tint[3];
    dst->bevel_w         = in->bevel_w;
    dst->refract_px      = in->refract_px;
    dst->spec_power      = in->spec_power;
    dst->shadow_strength = in->shadow_strength;
    dst->adaptive_max    = in->adaptive_max;
    dst->saturation      = (in->saturation > 0.01f) ? in->saturation : 1.0f;
    dst->canvas_pad      = in->canvas_pad;
    dst->material        = in->material;
    dst->reserved[0]     = 0u;
    dst->reserved[1]     = 0u;

    /* Commit seqlock write (even) */
    __atomic_store_n(&dst->seq, seq + 2u, __ATOMIC_RELEASE);
    return true;
}

static inline void libglass_clear_slot(LibGlassClient* client, int slot) {
    if (!client || !client->shm || slot < 0 || (uint32_t)slot >= LIBGLASS_MAX_REGIONS) {
        return;
    }
    LibGlassRegion* dst = &client->shm->regions[slot];
    uint32_t seq = __atomic_load_n(&dst->seq, __ATOMIC_RELAXED);
    if ((seq & 1u) != 0u) seq += 1u;
    __atomic_store_n(&dst->seq, seq + 1u, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    dst->flags   = 0u;
    dst->opacity = 0.0f;
    dst->w       = 0.0f;
    dst->h       = 0.0f;
    __atomic_store_n(&dst->pid, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&dst->seq, seq + 2u, __ATOMIC_RELEASE);
}

#ifdef __cplusplus
}
#endif

#endif /* LIBGLASS_H */
