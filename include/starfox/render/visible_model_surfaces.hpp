#pragma once

#include "starfox/render/software_renderer.hpp"
#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace starfox::render {

inline constexpr bool visible_model_receiver_layer(PixelLayer layer) noexcept {
    return layer==PixelLayer::three_d || layer==PixelLayer::textured_geometry
        || layer==PixelLayer::terrain_geometry;
}

// Final indexed ownership matters even when an occluding beam/HUD happens to
// use the same palette ink. Untagged legacy frames retain their 3D meaning.
inline bool visible_model_surface_sample(const Framebuffer& frame,const SurfaceSample& sample,
    std::int64_t x,std::int64_t y) noexcept {
    if(!sample.valid || x<0 || y<0 || x>=std::int64_t(frame.stored_width()) || y>=std::int64_t(frame.stored_height()))return false;
    const auto index=std::size_t(y)*frame.stored_width()+std::size_t(x);
    if(index>=frame.pixels().size())return false;
    if(frame.layer_tags_enabled() && (index>=frame.layer_tags().size()
        || !visible_model_receiver_layer(static_cast<PixelLayer>(frame.layer_tags()[index]))))return false;
    return frame.pixels()[index]==sample.palette_index;
}

inline const SurfaceSample* visible_model_surface_at(const Framebuffer& frame,const SurfaceBuffer& surfaces,
    std::int64_t x,std::int64_t y,std::int32_t surface_x=0,std::int32_t surface_y=0) noexcept {
    // Bound global coordinates before subtraction, including extreme offsets.
    if(x<0 || y<0 || x>=std::int64_t(frame.stored_width()) || y>=std::int64_t(frame.stored_height()))return nullptr;
    const auto local_x=x-std::int64_t(surface_x),local_y=y-std::int64_t(surface_y);
    if(local_x<0 || local_y<0 || local_x>=std::int64_t(surfaces.width()) || local_y>=std::int64_t(surfaces.height()))return nullptr;
    const auto index=std::size_t(local_y)*surfaces.width()+std::size_t(local_x);
    if(index>=surfaces.samples().size())return nullptr;
    const auto& sample=surfaces.samples()[index];
    return visible_model_surface_sample(frame,sample,x,y)?&sample:nullptr;
}

// Borrow originals when every valid receiver is visible. Otherwise reuse one
// caller-owned copy, invalidating only its validity bytes. Neither samples nor
// conservative bounds of the original SurfaceBuffer are ever changed.
inline std::span<const SurfaceSample> visible_model_surface_samples(const Framebuffer& frame,
    const SurfaceBuffer& surfaces,std::int32_t surface_x,std::int32_t surface_y,
    std::vector<SurfaceSample>& scratch) {
    const auto source=surfaces.samples();bool copied=false;
    for(std::uint32_t y=0;y<surfaces.height();++y)for(std::uint32_t x=0;x<surfaces.width();++x) {
        const auto index=std::size_t(y)*surfaces.width()+x;
        if(!source[index].valid || visible_model_surface_sample(frame,source[index],
            std::int64_t(x)+surface_x,std::int64_t(y)+surface_y))continue;
        if(!copied) {
            // Grow to the requested sample count, retaining existing capacity
            // thereafter rather than creating a scratch copy for every pass.
            if(scratch.capacity()<source.size())std::vector<SurfaceSample>(source.begin(),source.end()).swap(scratch);
            else {scratch.resize(source.size());std::copy(source.begin(),source.end(),scratch.begin());}
            copied=true;
        }
        scratch[index].valid=false;
    }
    return copied?std::span<const SurfaceSample>(scratch):source;
}

}
