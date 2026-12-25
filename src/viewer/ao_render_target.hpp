#pragma once

#include <sokol_gfx.h>

#include <cstdint>

namespace nodehammer::viewer {

/// Single-sample color target for offscreen passes. The consumer supplies
/// its own sampler when reading the texture view.
struct ColorRenderTarget {
    sg_image color{};
    sg_view color_attachment_view{};
    sg_view color_texture_view{};
    uint32_t width{0};
    uint32_t height{0};
    sg_pixel_format color_format{SG_PIXELFORMAT_RGBA8};

    /// Replace the image and both views. Failure leaves the target empty.
    [[nodiscard]] bool create(uint32_t w, uint32_t h, sg_pixel_format fmt, const char *label);

    /// Release every sokol handle held. Idempotent.
    void destroy();

    /// True when the existing resources match the requested size and format.
    [[nodiscard]] bool matches(uint32_t w, uint32_t h, sg_pixel_format fmt) const;

    [[nodiscard]] sg_attachments passAttachments() const;
};

/// Raw or denoised GTAO output with a linear sampler. R stores ambient
/// occlusion (1.0 = unoccluded), GB the octahedral world-space bent normal.
struct AoRenderTarget : ColorRenderTarget {
    sg_sampler sampler{};

    void create(uint32_t w, uint32_t h, sg_pixel_format fmt);
    void destroy();
};

/// Prefer filterable RGBA16F for bent-normal precision, falling back to RGBA8.
[[nodiscard]] sg_pixel_format pickAoColorFormat();

} // namespace nodehammer::viewer
