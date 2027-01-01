#include "ao_render_target.hpp"

namespace nodehammer::viewer {

bool ColorRenderTarget::create(uint32_t w, uint32_t h, sg_pixel_format fmt, const char *label) {
    destroy();
    if (w == 0 || h == 0 || fmt == SG_PIXELFORMAT_NONE) {
        return false;
    }

    sg_image_desc cdesc{};
    cdesc.usage.color_attachment = true;
    cdesc.width = static_cast<int>(w);
    cdesc.height = static_cast<int>(h);
    cdesc.pixel_format = fmt;
    cdesc.sample_count = 1;
    cdesc.label = label;
    color = sg_make_image(&cdesc);
    if (sg_query_image_state(color) != SG_RESOURCESTATE_VALID) {
        destroy();
        return false;
    }

    sg_view_desc att_desc{};
    att_desc.color_attachment.image = color;
    att_desc.label = "color_attachment_view";
    color_attachment_view = sg_make_view(&att_desc);
    if (sg_query_view_state(color_attachment_view) != SG_RESOURCESTATE_VALID) {
        destroy();
        return false;
    }

    sg_view_desc tex_desc{};
    tex_desc.texture.image = color;
    tex_desc.label = "color_texture_view";
    color_texture_view = sg_make_view(&tex_desc);
    if (sg_query_view_state(color_texture_view) != SG_RESOURCESTATE_VALID) {
        destroy();
        return false;
    }

    width = w;
    height = h;
    color_format = fmt;
    return true;
}

void AoRenderTarget::create(uint32_t w, uint32_t h, sg_pixel_format fmt) {
    if (!ColorRenderTarget::create(w, h, fmt, "ao_color")) {
        destroy();
        return;
    }
    if (sampler.id != SG_INVALID_ID) {
        return;
    }

    sg_sampler_desc sdesc{};
    // Upsample reduced-resolution occlusion linearly during compositing.
    sdesc.min_filter = SG_FILTER_LINEAR;
    sdesc.mag_filter = SG_FILTER_LINEAR;
    sdesc.wrap_u = SG_WRAP_CLAMP_TO_EDGE;
    sdesc.wrap_v = SG_WRAP_CLAMP_TO_EDGE;
    sdesc.wrap_w = SG_WRAP_CLAMP_TO_EDGE;
    sdesc.label = "ao_sampler";
    sampler = sg_make_sampler(&sdesc);
    if (sg_query_sampler_state(sampler) != SG_RESOURCESTATE_VALID) {
        destroy();
    }
}

void AoRenderTarget::destroy() {
    if (sampler.id != SG_INVALID_ID) {
        sg_destroy_sampler(sampler);
        sampler = sg_sampler{};
    }
    ColorRenderTarget::destroy();
}

void ColorRenderTarget::destroy() {
    if (color_attachment_view.id != SG_INVALID_ID) {
        sg_destroy_view(color_attachment_view);
        color_attachment_view = sg_view{};
    }
    if (color_texture_view.id != SG_INVALID_ID) {
        sg_destroy_view(color_texture_view);
        color_texture_view = sg_view{};
    }
    if (color.id != SG_INVALID_ID) {
        sg_destroy_image(color);
        color = sg_image{};
    }
    width = 0;
    height = 0;
}

bool ColorRenderTarget::matches(uint32_t w, uint32_t h, sg_pixel_format fmt) const {
    return color.id != SG_INVALID_ID && width == w && height == h && color_format == fmt;
}

sg_attachments ColorRenderTarget::passAttachments() const {
    sg_attachments a{};
    a.colors[0] = color_attachment_view;
    return a;
}

sg_pixel_format pickAoColorFormat() {
    // The GTAO and bilateral passes store only a scalar. Keep half-float
    // precision for both without allocating unused colour channels.
    constexpr sg_pixel_format formats[] = {SG_PIXELFORMAT_R16F, SG_PIXELFORMAT_RGBA16F};
    for (const auto format : formats) {
        const auto info = sg_query_pixelformat(format);
        if (info.render && info.sample && info.filter) {
            return format;
        }
    }
    return SG_PIXELFORMAT_RGBA8;
}

} // namespace nodehammer::viewer
