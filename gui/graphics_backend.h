#ifndef GUI_GRAPHICS_BACKEND_H
#define GUI_GRAPHICS_BACKEND_H

#include <stdint.h>

#include "graphics.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Graphics backend abstraction.
 *
 * GraphicsCore (the rasteriser) draws into a CPU backbuffer surface.
 * A backend owns *presenting* that surface to a display:
 *
 *   GFX_BACKEND_SOFTWARE_VBE - row-by-row copy into the VBE linear
 *                              framebuffer (legacy fallback path).
 *   GFX_BACKEND_VIRTIO_GPU   - attach the backbuffer to a Virtio-GPU
 *                              2D resource and transfer + flush it to
 *                              the host scanout (hardware accelerated
 *                              present, no framebuffer copy).
 *
 * Backends are tried in order by GraphicsCore: Virtio-GPU first, then
 * software/VBE. The ops table below is the common interface every
 * backend implements.
 */
struct gfx_backend;

typedef struct gfx_backend_ops
{
    enum gfx_backend_kind kind;
    const char *name;
    /* Probe hardware, negotiate the mode. Sets backend width/height. */
    int (*init)(struct gfx_backend *backend);
    /* Bind the front (backbuffer) surface to the device, if needed. */
    int (*attach_backbuffer)(struct gfx_backend *backend, gfx_surface_t *surface);
    /* Present the backbuffer contents to the display. */
    int (*present)(struct gfx_backend *backend, const gfx_surface_t *surface);
    void (*destroy)(struct gfx_backend *backend);
    /* Present only a rectangle (damage region). May be NULL. */
    int (*present_region)(struct gfx_backend *backend, const gfx_surface_t *surface,
                          int x, int y, int width, int height);
} gfx_backend_ops_t;

struct gfx_backend
{
    const gfx_backend_ops_t *ops;
    void *state;
    uint32_t width;
    uint32_t height;
    uint32_t capabilities; /* GFX_BACKEND_CAP_* bits, set by init() */
};

/* Backend constructors (defined by each backend's translation unit). */
struct gfx_backend *gfx_backend_create_software_vbe(void);
struct gfx_backend *gfx_backend_create_virtio_gpu(void);

/* Small helpers used by GraphicsCore. */
int gfx_backend_init(struct gfx_backend *backend);
int gfx_backend_attach_backbuffer(struct gfx_backend *backend, gfx_surface_t *surface);
int gfx_backend_present(struct gfx_backend *backend, const gfx_surface_t *surface);
int gfx_backend_present_region(struct gfx_backend *backend, const gfx_surface_t *surface,
                               int x, int y, int width, int height);
void gfx_backend_destroy(struct gfx_backend *backend);

#ifdef __cplusplus
}
#endif

#endif
