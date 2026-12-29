#pragma once

#include "starfox/render/software_renderer.hpp"
#include <memory>
#include <stdexcept>

namespace starfox::render {

// Isolate actual opaque writes before forcing unlit ownership. Comparing ink
// values loses black/same-colour foreground writes, and a layer override at
// model entry is insufficient because textured faces choose their own layer.
// Scratch is reusable private storage, never the target itself. Callers that
// record commands must flush them as emissive when composing GPU receivers.
template<class Draw>
inline void draw_unlit_pass(Framebuffer& target,SurfaceBuffer* surfaces,
    std::unique_ptr<Framebuffer>& scratch,Draw draw,bool clear=false) {
    if(scratch.get()==&target)throw std::invalid_argument{"Unlit model scratch aliases its target"};
    if(!scratch || scratch->width()!=target.width() || scratch->height()!=target.height()
        || scratch->draw_scale()!=target.draw_scale())
        scratch=std::make_unique<Framebuffer>(target.width(),target.height(),target.draw_scale());
    auto& ink=*scratch;
    ink.record_to(nullptr);ink.clear_layer_override();
    if(!ink.tracks_write_coverage())ink.begin_write_coverage();
    else std::fill_n(ink.write_coverage_data(),ink.pixels().size(),std::uint8_t{0});
    ink.clear_dither_pairs();
    draw(ink);
    if(clear && surfaces)surfaces->clear();
    const auto coverage=ink.write_coverage();
    const auto pairs=ink.dither_pairs();
    const auto width=ink.stored_width();
    const auto invalidate=[&](unsigned x,unsigned y) {
        if(surfaces && x<surfaces->width() && y<surfaces->height())
            surfaces->writable_samples()[std::size_t(y)*surfaces->width()+x]={};
    };
    if(auto* commands=target.command_buffer()) {
        // Emit final opaque inks, never writes behind the recorder. Constant
        // and checker runs share the exact stored-frame parity of the source.
        // Raw tag3 commands preserve visible dither but intentionally clear
        // material-pair provenance: existing replay/GPU formats retain pairs
        // only for lit tag0, and unlit layers never resolve those pairs.
        for(unsigned y=0;y<ink.stored_height();++y)for(unsigned x=0;x<width;) {
            const auto at=std::size_t(y)*width+x;
            if(!coverage[at]){++x;continue;}
            const auto colour=ink.pixels()[at];
            unsigned end=x+1;
            while(end<width && coverage[std::size_t(y)*width+end]
                && ink.pixels()[std::size_t(y)*width+end]==colour)++end;
            unsigned even=colour,odd=colour,dither_scale=1;
            if(!pairs.empty() && (pairs[at]&256U) && std::uint8_t(pairs[at])!=colour) {
                for(unsigned scale:{1U,target.draw_scale()}) {
                    const bool odd_start=((x/scale)^(y/scale))&1U;
                    const unsigned a=odd_start?std::uint8_t(pairs[at]):colour;
                    const unsigned b=odd_start?colour:std::uint8_t(pairs[at]);
                    auto last=x+1;
                    while(last<width && coverage[std::size_t(y)*width+last]
                        && ink.pixels()[std::size_t(y)*width+last]==((((last/scale)^(y/scale))&1U)?b:a))++last;
                    if(last>end){end=last;even=a;odd=b;dither_scale=scale;}
                }
            }
            RasterCommand command;
            command.left=int(x);command.right=int(end);command.top=int(y);command.bottom=int(y)+1;
            command.even=even;command.odd=odd;command.dither=even!=odd;command.reserved0=dither_scale;
            command.tag=std::uint32_t(PixelLayer::world_geometry);commands->add(command);
            for(auto column=x;column<end;++column)invalidate(column,y);
            x=end;
        }
        return;
    }
    if(!pairs.empty())target.enable_dither_pairs(true);
    const ScopedLayer unlit{target,PixelLayer::world_geometry};
    for(unsigned y=0;y<ink.stored_height();++y)for(unsigned x=0;x<width;++x) {
        const auto at=std::size_t(y)*width+x;
        if(!coverage[at])continue;
        target.set_stored(x,y,ink.pixels()[at],PixelLayer::world_geometry);
        // set_stored clears stale alternate inks before the new pair is copied.
        if(!pairs.empty() && (pairs[at]&256U))target.set_dither_alternate(at,std::uint8_t(pairs[at]));
        invalidate(x,y);
    }
}

inline void draw_unlit_model(const SoftwareRenderer& renderer,const assets::Shape& shape,
    const RenderPose& pose,Framebuffer& target,SurfaceBuffer* surfaces,
    std::unique_ptr<Framebuffer>& scratch,bool clear=false) {
    draw_unlit_pass(target,surfaces,scratch,[&](Framebuffer& ink) {
        renderer.draw(shape,pose,ink,clear,nullptr);
    },clear);
}

} // namespace starfox::render
