#include "starfox/render/visible_model_surfaces.hpp"
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace starfox::render;
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
bool same(const SurfaceSample& a,const SurfaceSample& b) {
    return a.normal_x==b.normal_x && a.normal_y==b.normal_y && a.normal_z==b.normal_z
        && a.depth==b.depth && a.palette_index==b.palette_index && a.valid==b.valid;
}
void fill(SurfaceBuffer& surfaces) {
    for(unsigned y=0;y<surfaces.height();++y)for(unsigned x=0;x<surfaces.width();++x)
        surfaces.set(x,y,{float(x+1),float(y+2),3.F,float(100+x+y*surfaces.width())},17);
}
}
int main() try {
    for(auto layer:{PixelLayer::three_d,PixelLayer::textured_geometry,PixelLayer::terrain_geometry})
        require(visible_model_receiver_layer(layer),"A physical model/terrain layer was rejected");
    for(auto layer:{PixelLayer::two_d,PixelLayer::background,PixelLayer::world_geometry,PixelLayer(255)})
        require(!visible_model_receiver_layer(layer),"A beam, HUD or unknown layer became a receiver");
    Framebuffer frame(6,5);frame.enable_layer_tags(true);frame.clear(17);
    SurfaceBuffer surfaces(4,3);fill(surfaces);
    std::vector<SurfaceSample> scratch;
    auto samples=visible_model_surface_samples(frame,surfaces,1,1,scratch);
    require(samples.data()==surfaces.samples().data() && scratch.empty(),"Fully visible surfaces paid for a scratch copy");
    frame.set_stored(2,1,17,PixelLayer::textured_geometry);frame.set_stored(3,1,17,PixelLayer::terrain_geometry);
    frame.set_stored(4,1,17,PixelLayer::world_geometry); // Same-colour beam over stale normals.
    frame.set_stored(1,2,17,PixelLayer::two_d);frame.set_stored(2,2,17,PixelLayer::background);
    frame.set_stored(3,2,18);surfaces.invalidate(3,1);
    frame.layer_tags()[std::size_t(3)*6+1]=255;
    const auto original=std::vector<SurfaceSample>(surfaces.samples().begin(),surfaces.samples().end());
    const auto pixels=frame.pixels(),tags=frame.layer_tags();
    samples=visible_model_surface_samples(frame,surfaces,1,1,scratch);
    constexpr std::array<bool,12> valid{true,true,true,false,false,false,false,false,false,true,true,true};
    require(samples.size()==original.size() && samples.data()==scratch.data(),"Sanitized upload has the wrong extent/storage");
    for(unsigned i=0;i<valid.size();++i) {
        require(samples[i].valid==valid[i],"Layer, palette or validity ownership changed");
        auto expected=original[i];expected.valid=valid[i];
        require(same(samples[i],expected),"Sanitization altered a normal, depth or palette index");
        require(same(surfaces.samples()[i],original[i]),"Sanitization mutated original receiver samples");
    }
    require(frame.pixels()==pixels && frame.layer_tags()==tags && surfaces.minimum_x()==0
        && surfaces.minimum_y()==0 && surfaces.maximum_x()==4 && surfaces.maximum_y()==3,
        "Sanitization changed visible pixels, tags or conservative bounds");
    require(visible_model_surface_at(frame,surfaces,1,1,1,1)==&surfaces.get(0,0),"Offset receiver lookup lost its source sample");
    require(!visible_model_surface_at(frame,surfaces,4,1,1,1),"A same-colour beam inherited hidden model normals");
    require(!visible_model_surface_at(frame,surfaces,3,2,1,1),"A different visible palette inherited model normals");
    require(!visible_model_surface_at(frame,surfaces,-1,0) && !visible_model_surface_at(frame,surfaces,6,5),"Out-of-frame receiver accepted");
    require(!visible_model_surface_at(frame,surfaces,std::numeric_limits<std::int64_t>::min(),0,
        std::numeric_limits<std::int32_t>::max(),0),"Extreme receiver subtraction overflowed");
    const auto* retained=scratch.data();
    (void)visible_model_surface_samples(frame,surfaces,1,1,scratch);
    require(scratch.data()==retained,"Repeated sanitization did not reuse its scratch allocation");
    frame.clear(17);
    samples=visible_model_surface_samples(frame,surfaces,1,1,scratch);
    require(samples.data()==surfaces.samples().data(),"A previous occluder left stale sanitized validity");
    SurfaceBuffer clipped(4,3);fill(clipped);
    Framebuffer small(4,3);small.enable_layer_tags(true);small.clear(17);
    samples=visible_model_surface_samples(small,clipped,-1,-1,scratch);
    for(unsigned y=0;y<3;++y)for(unsigned x=0;x<4;++x)
        require(samples[y*4+x].valid==(x>=1 && y>=1),"Negative-offset clipping accepted an out-of-frame receiver");
    samples=visible_model_surface_samples(small,clipped,std::numeric_limits<std::int32_t>::max(),
        std::numeric_limits<std::int32_t>::min(),scratch);
    require(std::none_of(samples.begin(),samples.end(),[](const auto& sample){return sample.valid;}),"Extreme offsets wrapped into the visible frame");
    small.enable_layer_tags(false);
    require(visible_model_surface_at(small,clipped,0,0)!=nullptr,"Legacy untagged 3D receiver semantics changed");
    std::cout<<"Visible surface uploads: layers, palette, validity, offsets, immutable originals and scratch reuse passed\n";
    return 0;
} catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
