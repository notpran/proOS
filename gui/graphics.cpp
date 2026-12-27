/* proOS framebuffer renderer core (C++).
 *
 * This is the bottom of the render pipeline:
 *
 *   record:  compositor/shell/ui draw into off-screen gfx_surface_t objects
 *   execute: GraphicsCore rasterises fills/lines/blits into the backbuffer
 *   present: a graphics backend (see graphics_backend.h) pushes the
 *            backbuffer to the display:
 *              - Virtio-GPU backend: transfer + flush the backbuffer as
 *                a 2D resource backing store (no framebuffer copy).
 *              - Software/VBE backend: row-by-row copy into the VBE
 *                linear framebuffer (with colour packing when the
 *                mode is not native 32-bit).
 *
 * Virtio-GPU is probed first and falls back to software/VBE when no
 * accelerated device is present. The public API in graphics.h stays
 * C-linkage so the rest of the GUI remains plain C. */
#include "graphics.h"
#include "graphics_backend.h"

#include "memory.h"
#include "vbe.h"

#include <limits.h>

namespace {

/* Fast 32-bit block fill and copy helpers using x86 string instructions.
 * Noticeably faster than scalar loops in both QEMU TCG and real hardware. */
inline void fill_u32(uint32_t *dst, uint32_t value, uint32_t count)
{
    if (count == 0)
        return;
    __asm__ __volatile__("cld; rep stosl"
                         : "+D"(dst), "+c"(count)
                         : "a"(value)
                         : "memory");
}

inline void copy_u32(uint32_t *dst, const uint32_t *src, uint32_t count)
{
    if (count == 0)
        return;
    __asm__ __volatile__("cld; rep movsl"
                         : "+D"(dst), "+S"(src), "+c"(count)
                         :
                         : "memory");
}

/* Copy a rectangle of a surface into the VBE linear framebuffer. */
bool present_to_vbe_region(const gfx_surface_t &surface, int x, int y, int width, int height)
{
    uint32_t *front;
    int native_color;
    int64_t left = x;
    int64_t top = y;
    int64_t right = left + width;
    int64_t bottom = top + height;

    if (!surface.pixels || !vbe_available() || width <= 0 || height <= 0)
        return false;
    front = vbe_framebuffer();
    if (!front)
        return false;
    if (left < 0)
        left = 0;
    if (top < 0)
        top = 0;
    if (right > (int64_t)surface.width || right > (int64_t)vbe_width())
        right = left + ((int64_t)surface.width < (int64_t)vbe_width() ? (int64_t)surface.width
                                                                       : (int64_t)vbe_width()) -
                left;
    if (bottom > (int64_t)surface.height || bottom > (int64_t)vbe_height())
        bottom = top + ((int64_t)surface.height < (int64_t)vbe_height()
                            ? (int64_t)surface.height
                            : (int64_t)vbe_height()) -
                 top;
    if (right <= left || bottom <= top)
        return true;
    native_color = vbe_color_is_native();
    for (int64_t row = top; row < bottom; ++row)
    {
        uint8_t *dst_row = (uint8_t *)front + (size_t)row * vbe_pitch() +
                           (size_t)left * sizeof(uint32_t);
        const uint32_t *src = surface.pixels + (size_t)row * surface.stride + (size_t)left;
        uint32_t count = (uint32_t)(right - left);
        if (native_color)
        {
            copy_u32((uint32_t *)dst_row, src, count);
        }
        else
        {
            uint32_t *dst = (uint32_t *)dst_row;
            for (uint32_t col = 0; col < count; ++col)
                dst[col] = vbe_pack_color(src[col]);
        }
    }
    return true;
}

/* Copy a whole surface into the VBE linear framebuffer. */
bool present_to_vbe(const gfx_surface_t &surface)
{
    return present_to_vbe_region(surface, 0, 0, (int)surface.width, (int)surface.height);
}

struct SoftwareBackendState
{
    bool reserved;
};

int software_init(gfx_backend *backend)
{
    SoftwareBackendState *state;
    uint32_t width;
    uint32_t height;

    if (!backend || !vbe_available())
        return -1;
    width = vbe_width();
    height = vbe_height();
    if (width == 0 || height == 0 || width > (uint32_t)INT_MAX ||
        height > (uint32_t)INT_MAX || vbe_pitch() % sizeof(uint32_t) != 0 ||
        vbe_pitch() < width * (uint32_t)sizeof(uint32_t) ||
        (size_t)(vbe_pitch() / sizeof(uint32_t)) >
            (size_t)-1 / height / sizeof(uint32_t))
        return -1;
    state = (SoftwareBackendState *)kalloc_zero(sizeof(*state));
    if (!state)
        return -1;
    backend->state = state;
    backend->width = width;
    backend->height = height;
    backend->capabilities = GFX_BACKEND_CAP_REGION_PRESENT;
    return 0;
}

int software_attach_backbuffer(gfx_backend *backend, gfx_surface_t *surface)
{
    (void)backend;
    (void)surface;
    return 0;
}

int software_present(gfx_backend *backend, const gfx_surface_t *surface)
{
    if (!backend || !surface)
        return -1;
    return present_to_vbe(*surface) ? 0 : -1;
}

int software_present_region(gfx_backend *backend, const gfx_surface_t *surface,
                            int x, int y, int width, int height)
{
    if (!backend || !surface)
        return -1;
    return present_to_vbe_region(*surface, x, y, width, height) ? 0 : -1;
}

void software_destroy(gfx_backend *backend)
{
    if (!backend)
        return;
    kfree(backend->state);
    kfree(backend);
}

const gfx_backend_ops_t software_ops = {
    GFX_BACKEND_SOFTWARE_VBE,
    "software-vbe",
    software_init,
    software_attach_backbuffer,
    software_present,
    software_destroy,
    software_present_region,
};

class GraphicsCore {
public:
    bool init()
    {
        if (ready_)
            return true;

        /* Prefer the accelerated Virtio-GPU backend; fall back to the
         * software/VBE backend when no such device is present. */
        backend_ = gfx_backend_create_virtio_gpu();
        if (backend_ && gfx_backend_init(backend_) == 0 &&
            allocate_backbuffer(backend_->width, backend_->height, backend_->width) &&
            gfx_backend_attach_backbuffer(backend_, &backbuffer_) == 0)
        {
            finish_init_from_backend();
            ready_ = true;
            return true;
        }
        reset_after_failed_init();

        backend_ = gfx_backend_create_software_vbe();
        if (!backend_ || gfx_backend_init(backend_) < 0)
        {
            reset_after_failed_init();
            return false;
        }
        if (vbe_pitch() % sizeof(uint32_t) != 0)
        {
            reset_after_failed_init();
            return false;
        }
        if (!allocate_backbuffer(backend_->width, backend_->height,
                                 vbe_pitch() / sizeof(uint32_t)) ||
            gfx_backend_attach_backbuffer(backend_, &backbuffer_) < 0)
        {
            reset_after_failed_init();
            return false;
        }
        finish_init_from_backend();
        ready_ = true;
        return true;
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
        uint32_t count = (uint32_t)width;
        for (int row = 0; row < height; ++row)
        {
            uint32_t *dst = surface->pixels + (size_t)(y + row) * surface->stride + x;
            fill_u32(dst, color, count);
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
        blit_alpha(dst, src, dst_x, dst_y, 255u);
    }

    /* Blend a source surface onto a destination surface. Colors are packed
     * 0x00RRGGBB; opacity is the layer alpha (0 = transparent, 255 = opaque). */
    void blit_alpha(gfx_surface_t *dst, const gfx_surface_t *src, int dst_x, int dst_y,
                    uint8_t opacity)
    {
        int64_t source_x = 0;
        int64_t source_y = 0;
        int64_t target_x = dst_x;
        int64_t target_y = dst_y;
        int64_t width;
        int64_t height;

        if (opacity == 0 || !dst || !src || !dst->pixels || !src->pixels ||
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
            if (opacity == 255u)
            {
                copy_u32(out, in, (uint32_t)width);
            }
            else
            {
                uint32_t alpha = opacity;
                uint32_t inverse = 255u - alpha;
                for (int64_t col = 0; col < width; ++col)
                {
                    uint32_t src_pixel = in[col];
                    uint32_t dst_pixel = out[col];
                    uint32_t red = blend_channel((src_pixel >> 16) & 0xFFu,
                                                (dst_pixel >> 16) & 0xFFu, alpha, inverse);
                    uint32_t green = blend_channel((src_pixel >> 8) & 0xFFu,
                                                  (dst_pixel >> 8) & 0xFFu, alpha, inverse);
                    uint32_t blue = blend_channel(src_pixel & 0xFFu,
                                                 dst_pixel & 0xFFu, alpha, inverse);
                    out[col] = (red << 16) | (green << 8) | blue;
                }
            }
        }
    }

    void present()
    {
        if (!ready_)
            return;
        ++present_count_;
        if (backend_ && gfx_backend_present(backend_, &backbuffer_) == 0)
        {
            ++full_present_count_;
            return;
        }
        /* Fallback (e.g. Virtio submit failed but a VBE mode exists). */
        ++fallback_present_count_;
        (void)present_to_vbe(backbuffer_);
    }

    void present_region(int x, int y, int width, int height)
    {
        if (!ready_)
            return;
        if (!clip(&backbuffer_, &x, &y, &width, &height))
            return;
        ++present_count_;
        if (backend_ && gfx_backend_present_region(backend_, &backbuffer_, x, y, width,
                                                    height) == 0)
        {
            ++region_present_count_;
            return;
        }
        if (backend_ && gfx_backend_present(backend_, &backbuffer_) == 0)
        {
            ++full_present_count_;
            return;
        }
        ++fallback_present_count_;
        (void)present_to_vbe_region(backbuffer_, x, y, width, height);
    }

    void set_target_fps(uint32_t fps)
    {
        if (fps < 1u)
            fps = 1u;
        if (fps > 120u)
            fps = 120u;
        target_fps_ = fps;
    }

    uint32_t target_fps() const { return target_fps_; }

    void update_frame_stats(uint32_t actual_fps, uint32_t dropped_frames,
                            uint32_t last_frame_ticks)
    {
        actual_fps_ = actual_fps;
        dropped_frames_ = dropped_frames;
        last_frame_ticks_ = last_frame_ticks;
    }

    void fill_stats(gfx_stats_t *out) const
    {
        if (!out)
            return;
        out->width = framebuffer_.width;
        out->height = framebuffer_.height;
        out->pitch = framebuffer_.pitch;
        out->capabilities = backend_capabilities();
        out->present_count = present_count_;
        out->region_present_count = region_present_count_;
        out->full_present_count = full_present_count_;
        out->fallback_present_count = fallback_present_count_;
        out->target_fps = target_fps_;
        out->actual_fps = actual_fps_;
        out->dropped_frames = dropped_frames_;
        out->last_frame_ticks = last_frame_ticks_;
        out->double_buffered =
            (backend_capabilities() & GFX_BACKEND_CAP_DOUBLE_BUFFER) != 0 ? 1u : 0u;
    }

    uint32_t backend_capabilities() const { return backend_ ? backend_->capabilities : 0; }

    int backend_kind() const { return backend_ && backend_->ops ? (int)backend_->ops->kind : 0; }
    const char *backend_name() const
    {
        return backend_ && backend_->ops && backend_->ops->name ? backend_->ops->name : "software-vbe";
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
    /* Divide by 255 with a rounding shift; exact for the 0..65025 range. */
    static uint32_t blend_channel(uint32_t source, uint32_t target, uint32_t alpha,
                                  uint32_t inverse)
    {
        uint32_t sum = source * alpha + target * inverse + 127u;
        return (sum + (sum >> 8)) >> 8;
    }

    bool allocate_backbuffer(uint32_t width, uint32_t height, uint32_t stride)
    {
        size_t backbuffer_bytes;

        if (width == 0 || height == 0 || width > (uint32_t)INT_MAX ||
            height > (uint32_t)INT_MAX || stride < width ||
            (size_t)stride > (size_t)-1 / height / sizeof(uint32_t))
            return false;
        framebuffer_.address = vbe_available() ? (uint32_t)(uintptr_t)vbe_framebuffer() : 0;
        framebuffer_.width = width;
        framebuffer_.height = height;
        framebuffer_.pitch = stride * (uint32_t)sizeof(uint32_t);
        framebuffer_.bpp = 32;
        backbuffer_.width = width;
        backbuffer_.height = height;
        backbuffer_.stride = stride;
        backbuffer_bytes = (size_t)stride * height * sizeof(uint32_t);
        backbuffer_.pixels = (uint32_t *)kalloc_zero(backbuffer_bytes);
        return backbuffer_.pixels != nullptr;
    }

    void finish_init_from_backend()
    {
        if (backend_ && backend_->ops)
            backbuffer_.backend_kind = (uint32_t)backend_->ops->kind;
    }

    void reset_after_failed_init()
    {
        if (backend_)
        {
            gfx_backend_destroy(backend_);
            backend_ = nullptr;
        }
        kfree(backbuffer_.pixels);
        backbuffer_ = gfx_surface_t{};
        framebuffer_ = framebuffer_t{};
    }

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
    gfx_backend *backend_ = nullptr;
    bool ready_ = false;
    uint32_t present_count_ = 0;
    uint32_t region_present_count_ = 0;
    uint32_t full_present_count_ = 0;
    uint32_t fallback_present_count_ = 0;
    uint32_t target_fps_ = 60u;
    uint32_t actual_fps_ = 0;
    uint32_t dropped_frames_ = 0;
    uint32_t last_frame_ticks_ = 0;
};

GraphicsCore core;

} // namespace

extern "C" {

gfx_backend *gfx_backend_create_software_vbe(void)
{
    gfx_backend *backend = (gfx_backend *)kalloc_zero(sizeof(*backend));
    if (!backend)
        return nullptr;
    backend->ops = &software_ops;
    return backend;
}

int gfx_backend_init(gfx_backend *backend)
{
    return backend && backend->ops && backend->ops->init ? backend->ops->init(backend) : -1;
}

int gfx_backend_attach_backbuffer(gfx_backend *backend, gfx_surface_t *surface)
{
    if (!backend || !surface)
        return -1;
    if (!backend->ops || !backend->ops->attach_backbuffer)
        return 0;
    return backend->ops->attach_backbuffer(backend, surface);
}

int gfx_backend_present(gfx_backend *backend, const gfx_surface_t *surface)
{
    return backend && backend->ops && backend->ops->present && surface
               ? backend->ops->present(backend, surface)
               : -1;
}

int gfx_backend_present_region(gfx_backend *backend, const gfx_surface_t *surface,
                               int x, int y, int width, int height)
{
    return backend && backend->ops && backend->ops->present_region && surface
               ? backend->ops->present_region(backend, surface, x, y, width, height)
               : -1;
}

void gfx_backend_destroy(gfx_backend *backend)
{
    if (backend && backend->ops && backend->ops->destroy)
        backend->ops->destroy(backend);
    else
        kfree(backend);
}

int gfx_init(void) { return core.init() ? 0 : -1; }
int gfx_backend_kind(void) { return core.backend_kind(); }
const char *gfx_backend_name(void) { return core.backend_name(); }
uint32_t gfx_backend_capabilities(void) { return core.backend_capabilities(); }
int gfx_supports_virgl(void)
{
    return (core.backend_capabilities() & GFX_BACKEND_CAP_VIRGL) != 0 ? 1 : 0;
}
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
void gfx_blit_alpha(gfx_surface_t *dst, const gfx_surface_t *src, int dst_x, int dst_y, uint8_t opacity)
{
    core.blit_alpha(dst, src, dst_x, dst_y, opacity);
}
void gfx_present(void) { core.present(); }
void gfx_present_rect(int x, int y, int width, int height)
{
    core.present_region(x, y, width, height);
}
void gfx_get_stats(gfx_stats_t *out) { core.fill_stats(out); }
void gfx_set_target_fps(uint32_t fps) { core.set_target_fps(fps); }
uint32_t gfx_target_fps(void) { return core.target_fps(); }
void gfx_update_frame_stats(uint32_t actual_fps, uint32_t dropped_frames,
                            uint32_t last_frame_ticks)
{
    core.update_frame_stats(actual_fps, dropped_frames, last_frame_ticks);
}
gfx_surface_t *gfx_surface_create(uint32_t width, uint32_t height)
{
    return core.create_surface(width, height);
}
void gfx_surface_destroy(gfx_surface_t *surface) { core.destroy_surface(surface); }

} // extern "C"
