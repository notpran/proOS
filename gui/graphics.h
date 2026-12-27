#ifndef GUI_GRAPHICS_H
#define GUI_GRAPHICS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    uint32_t address;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
} framebuffer_t;

/* Present backends behind the common graphics interface. */
enum gfx_backend_kind
{
    GFX_BACKEND_SOFTWARE_VBE = 0,
    GFX_BACKEND_VIRTIO_GPU = 1
};

typedef struct
{
    uint32_t *pixels;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    /* Backend that owns/presents this surface (software for staging
     * surfaces; the active present backend for the backbuffer). */
    uint32_t backend_kind;
    void *backend_data;
} gfx_surface_t;

int gfx_init(void);
int gfx_backend_kind(void);
const char *gfx_backend_name(void);
const framebuffer_t *gfx_framebuffer(void);
gfx_surface_t *gfx_backbuffer(void);
void gfx_clear(uint32_t color);
void gfx_put_pixel(gfx_surface_t *surface, int x, int y, uint32_t color);
void gfx_fill_rect(gfx_surface_t *surface, int x, int y, int width, int height, uint32_t color);
void gfx_draw_rect(gfx_surface_t *surface, int x, int y, int width, int height, uint32_t color);
void gfx_draw_line(gfx_surface_t *surface, int x0, int y0, int x1, int y1, uint32_t color);
void gfx_blit(gfx_surface_t *dst, const gfx_surface_t *src, int dst_x, int dst_y);
void gfx_blit_alpha(gfx_surface_t *dst, const gfx_surface_t *src, int dst_x, int dst_y, uint8_t opacity);
void gfx_present(void);

gfx_surface_t *gfx_surface_create(uint32_t width, uint32_t height);
void gfx_surface_destroy(gfx_surface_t *surface);

#ifdef __cplusplus
}
#endif

#endif
