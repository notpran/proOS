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

/* Pixel formats stored in gfx_surface_t.pixels (one uint32_t per
 * pixel, row-major, top-left origin, stride in pixels):
 *   XRGB8888: value 0x00RRGGBB (alpha ignored; in memory on
 *             little-endian: B, G, R, X) -> Virtio-GPU B8G8R8X8_UNORM
 *   ARGB8888: value 0xAARRGGBB          -> Virtio-GPU B8G8R8A8_UNORM
 * The software/VBE backend repacks channels to the VBE mode masks. */
enum gfx_pixel_format
{
    GFX_PIXEL_FORMAT_XRGB8888 = 0,
    GFX_PIXEL_FORMAT_ARGB8888 = 1
};

#define GFX_BACKEND_CAP_VIRGL 0x00000001u
#define GFX_BACKEND_CAP_REGION_PRESENT 0x00000002u
#define GFX_BACKEND_CAP_DOUBLE_BUFFER 0x00000004u

typedef struct
{
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t capabilities;
    uint32_t present_count;
    uint32_t region_present_count;
    uint32_t full_present_count;
    uint32_t fallback_present_count;
    uint32_t target_fps;
    uint32_t actual_fps;
    uint32_t dropped_frames;
    uint32_t last_frame_ticks;
    uint8_t double_buffered;
} gfx_stats_t;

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
    uint32_t format; /* enum gfx_pixel_format */
} gfx_surface_t;

int gfx_init(void);
int gfx_backend_kind(void);
const char *gfx_backend_name(void);
uint32_t gfx_backend_capabilities(void);
int gfx_supports_virgl(void);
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
/* Present only a rectangle of the backbuffer (damage region). Falls
 * back to a full present when the backend has no region support. */
void gfx_present_rect(int x, int y, int width, int height);
void gfx_get_stats(gfx_stats_t *out);
void gfx_set_target_fps(uint32_t fps);
uint32_t gfx_target_fps(void);
void gfx_update_frame_stats(uint32_t actual_fps, uint32_t dropped_frames,
                            uint32_t last_frame_ticks);

gfx_surface_t *gfx_surface_create(uint32_t width, uint32_t height);
void gfx_surface_destroy(gfx_surface_t *surface);

#ifdef __cplusplus
}
#endif

#endif
