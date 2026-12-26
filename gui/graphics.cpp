/* proOS framebuffer renderer core (C++).
 *
 * This is the bottom of the render pipeline:
 *
 *   record:  compositor/shell/ui draw into off-screen gfx_surface_t objects
 *   execute: GraphicsCore rasterises fills/lines/blits into the backbuffer
 *   present: backbuffer is copied to the VBE linear framebuffer (with
 *            colour packing when the mode is not native 32-bit)
 *
 * There is no GPU behind this yet (no stdvga/qxl/virtio-gpu driver), so
 * this stage is a software rasteriser in the same shape a future hardware
 * backend would plug into; see docs/render-pipeline.md. The public API in
 * graphics.h stays C-linkage so the rest of the GUI remains plain C. */
#include "graphics.h"

#include "memory.h"
#include "vbe.h"

#include <limits.h>

namespace {

class GraphicsCore {
public:
    bool init()
    {
        size_t backbuffer_bytes;
        if (ready_)
            return true;
        if (!vbe_available())
            return false;

        framebuffer_.address = (uint32_t)(uintptr_t)vbe_framebuffer();
        framebuffer_.width = vbe_width();
        framebuffer_.height = vbe_height();
        framebuffer_.pitch = vbe_pitch();
        framebuffer_.bpp = 32;
        if (framebuffer_.width == 0 || framebuffer_.height == 0 ||
            framebuffer_.width > (uint32_t)INT_MAX ||
            framebuffer_.height > (uint32_t)INT_MAX ||
            framebuffer_.width > UINT32_MAX / sizeof(uint32_t) ||
            framebuffer_.pitch % sizeof(uint32_t) != 0 ||
            framebuffer_.pitch < framebuffer_.width * (uint32_t)sizeof(uint32_t) ||
            (size_t)(framebuffer_.pitch / sizeof(uint32_t)) >
                (size_t)-1 / framebuffer_.height / sizeof(uint32_t))
            return false;
        backbuffer_.width = framebuffer_.width;
        backbuffer_.height = framebuffer_.height;
        backbuffer_.stride = framebuffer_.pitch / sizeof(uint32_t);
        backbuffer_bytes = (size_t)backbuffer_.stride * backbuffer_.height * sizeof(uint32_t);
        backbuffer_.pixels = (uint32_t *)kalloc_zero(backbuffer_bytes);
        ready_ = backbuffer_.pixels != nullptr;
        return ready_;
    }

    const framebuffer_t *framebuffer() const { return ready_ ? &framebuffer_ : nullptr; }
    gfx_surface_t *backbuffer() { return ready_ ? &backbuffer_ : nullptr; }

    void clear(uint32_t color) { fill_rect(&backbuffer_, 0, 0, (int)backbuffer_.width,
                                           (int)backbuffer_.height, color); }

    void put_pixel(gfx_surface_t *surface, int x, int y, uint32_t color)
    {
        if (!surface || !surface->pixels || surface->stride < surface->width || x < 0 || y < 0 ||
            (uint32_t)x >= surface->width || (uint32_t)y >= surface->height)
            return;
        surface->pixels[(size_t)y * surface->stride + (size_t)x] = color;
    }

    void fill_rect(gfx_surface_t *surface, int x, int y, int width, int height, uint32_t color)
    {
        if (!clip(surface, &x, &y, &width, &height))
            return;
        for (int row = 0; row < height; ++row)
        {
            uint32_t *dst = surface->pixels + (size_t)(y + row) * surface->stride + x;
            for (int col = 0; col < width; ++col)
                dst[col] = color;
        }
    }

    void draw_rect(gfx_surface_t *surface, int x, int y, int width, int height, uint32_t color)
    {
        int64_t right = (int64_t)x + width - 1;
        int64_t bottom = (int64_t)y + height - 1;
        fill_rect(surface, x, y, width, 1, color);
        if (bottom >= (int64_t)-2147483648LL && bottom <= 2147483647LL)
            fill_rect(surface, x, (int)bottom, width, 1, color);
        fill_rect(surface, x, y, 1, height, color);
        if (right >= (int64_t)-2147483648LL && right <= 2147483647LL)
            fill_rect(surface, (int)right, y, 1, height, color);
    }

    void draw_line(gfx_surface_t *surface, int x0, int y0, int x1, int y1, uint32_t color)
    {
        int64_t current_x = x0;
        int64_t current_y = y0;
        int64_t target_x = x1;
        int64_t target_y = y1;
        int64_t dx = target_x > current_x ? target_x - current_x : current_x - target_x;
        int64_t sx = current_x < target_x ? 1 : -1;
        int64_t dy = target_y > current_y ? current_y - target_y : target_y - current_y;
        int64_t sy = current_y < target_y ? 1 : -1;
        int64_t error = dx + dy;
        for (;;)
        {
            if (surface && surface->pixels && current_x >= 0 && current_y >= 0 &&
                (uint64_t)current_x < surface->width && (uint64_t)current_y < surface->height)
                surface->pixels[(size_t)current_y * surface->stride + (size_t)current_x] = color;
            if (current_x == target_x && current_y == target_y)
                break;
            int64_t twice = 2 * error;
            if (twice >= dy)
            {
                error += dy;
                current_x += sx;
            }
            if (twice <= dx)
            {
                error += dx;
                current_y += sy;
            }
        }
    }

    void blit(gfx_surface_t *dst, const gfx_surface_t *src, int dst_x, int dst_y)
    {
        int64_t source_x = 0;
        int64_t source_y = 0;
        int64_t target_x = dst_x;
        int64_t target_y = dst_y;
        int64_t width;
        int64_t height;

        if (!dst || !src || !dst->pixels || !src->pixels ||
            dst->stride < dst->width || src->stride < src->width)
            return;
        width = src->width;
        height = src->height;
        if (target_x < 0)
        {
            source_x = -target_x;
            width -= source_x;
            target_x = 0;
        }
        if (target_y < 0)
        {
            source_y = -target_y;
            height -= source_y;
            target_y = 0;
        }
        if (target_x >= (int64_t)dst->width || target_y >= (int64_t)dst->height || width <= 0 || height <= 0)
            return;
        if (width > (int64_t)dst->width - target_x)
            width = (int64_t)dst->width - target_x;
        if (height > (int64_t)dst->height - target_y)
            height = (int64_t)dst->height - target_y;

        for (int64_t row = 0; row < height; ++row)
        {
            uint32_t *out = dst->pixels + (size_t)(target_y + row) * dst->stride + (size_t)target_x;
            const uint32_t *in = src->pixels + (size_t)(source_y + row) * src->stride + (size_t)source_x;
            for (int64_t col = 0; col < width; ++col)
                out[col] = in[col];
        }
    }

    void present()
    {
        int native_color;
        if (!ready_)
            return;
        uint32_t *front = vbe_framebuffer();
        if (!front)
            return;
        native_color = vbe_color_is_native();
        for (uint32_t row = 0; row < framebuffer_.height; ++row)
        {
            uint32_t *dst = (uint32_t *)((uint8_t *)front + (size_t)row * framebuffer_.pitch);
            const uint32_t *src = backbuffer_.pixels + (size_t)row * backbuffer_.stride;
            for (uint32_t col = 0; col < framebuffer_.width; ++col)
                dst[col] = native_color ? src[col] : vbe_pack_color(src[col]);
        }
    }

    gfx_surface_t *create_surface(uint32_t width, uint32_t height)
    {
        gfx_surface_t *surface;
        if (width == 0 || height == 0 ||
            width > (uint32_t)INT_MAX || height > (uint32_t)INT_MAX)
            return nullptr;
        if ((size_t)width > (size_t)-1 / height / sizeof(uint32_t))
            return nullptr;
        surface = (gfx_surface_t *)kalloc_zero(sizeof(*surface));
        if (!surface)
            return nullptr;
        surface->pixels = (uint32_t *)kalloc_zero((size_t)width * height * sizeof(uint32_t));
        if (!surface->pixels)
        {
            kfree(surface);
            return nullptr;
        }
        surface->width = width;
        surface->height = height;
        surface->stride = width;
        return surface;
    }

    void destroy_surface(gfx_surface_t *surface)
    {
        if (!surface)
            return;
        kfree(surface->pixels);
        kfree(surface);
    }

private:
    bool clip(const gfx_surface_t *surface, int *x, int *y, int *width, int *height) const
    {
        int64_t left;
        int64_t top;
        int64_t right;
        int64_t bottom;
        if (!surface || !surface->pixels || !x || !y || !width || !height)
            return false;
        if (surface->stride < surface->width || *width <= 0 || *height <= 0)
            return false;

        left = *x;
        top = *y;
        right = left + *width;
        bottom = top + *height;
        if (right <= 0 || bottom <= 0 || left >= (int64_t)surface->width ||
            top >= (int64_t)surface->height)
            return false;

        if (left < 0)
            left = 0;
        if (top < 0)
            top = 0;
        if (right > (int64_t)surface->width)
            right = surface->width;
        if (bottom > (int64_t)surface->height)
            bottom = surface->height;

        *x = (int)left;
        *y = (int)top;
        *width = (int)(right - left);
        *height = (int)(bottom - top);
        return *width > 0 && *height > 0;
    }

    framebuffer_t framebuffer_{};
    gfx_surface_t backbuffer_{};
    bool ready_ = false;
};

GraphicsCore core;

} // namespace

extern "C" {

int gfx_init(void) { return core.init() ? 0 : -1; }
const framebuffer_t *gfx_framebuffer(void) { return core.framebuffer(); }
gfx_surface_t *gfx_backbuffer(void) { return core.backbuffer(); }
void gfx_clear(uint32_t color) { core.clear(color); }
void gfx_put_pixel(gfx_surface_t *surface, int x, int y, uint32_t color)
{
    core.put_pixel(surface, x, y, color);
}
void gfx_fill_rect(gfx_surface_t *surface, int x, int y, int width, int height, uint32_t color)
{
    core.fill_rect(surface, x, y, width, height, color);
}
void gfx_draw_rect(gfx_surface_t *surface, int x, int y, int width, int height, uint32_t color)
{
    core.draw_rect(surface, x, y, width, height, color);
}
void gfx_draw_line(gfx_surface_t *surface, int x0, int y0, int x1, int y1, uint32_t color)
{
    core.draw_line(surface, x0, y0, x1, y1, color);
}
void gfx_blit(gfx_surface_t *dst, const gfx_surface_t *src, int dst_x, int dst_y)
{
    core.blit(dst, src, dst_x, dst_y);
}
void gfx_present(void) { core.present(); }
gfx_surface_t *gfx_surface_create(uint32_t width, uint32_t height)
{
    return core.create_surface(width, height);
}
void gfx_surface_destroy(gfx_surface_t *surface) { core.destroy_surface(surface); }

} // extern "C"
