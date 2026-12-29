#include "starfox/render/starfox2_frame.hpp"
#include "starfox/render/effects.hpp"
#include "starfox/render/global_enhancements.hpp"
#include "starfox/render/palette.hpp"
#include "starfox/render/pixel_filter.hpp"
#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value,const char* message) {if(!value)throw std::runtime_error(message);}
void word(starfox::simulation::SnesPpuState& p,unsigned address,unsigned value) {
    p.vram[(address*2)&65535]=std::uint8_t(value);
    p.vram[(address*2+1)&65535]=std::uint8_t(value>>8);
}
std::array<unsigned,3> rgb(const std::vector<std::uint8_t>& rgba,unsigned width,unsigned x,unsigned y) {
    const auto i=(std::size_t(y)*width+x)*4;
    return {rgba[i],rgba[i+1],rgba[i+2]};
}
}
int main() {
    using namespace starfox;
    try {
        simulation::SnesPpuState p;
        p.background_mode=1;p.main_screen=17;p.bg1_screen_base=0x1000;
        p.bg1_character_base=0;p.object_select=0;
        p.cgram[1]=31;p.cgram[2]=31<<5;p.cgram[131]=31<<10;
        for(unsigned tile=0;tile<6;++tile)for(unsigned row=0;row<8;++row) {
            p.vram[tile*32+row*2]=tile==4?0:255;
            p.vram[tile*32+row*2+1]=tile>=4?255:0;
        }
        for(unsigned tile=0;tile<1024;++tile)word(p,0x1000+tile,4);
        word(p,0x1000+33,0);word(p,0x1000+34,2);
        word(p,0x1000+65,1);word(p,0x1000+66,3);
        for(unsigned object=0;object<128;++object)p.oam[object*4+1]=224;
        p.oam[0]=8;p.oam[1]=8;p.oam[2]=5;p.oam[3]=0x30;
        render::Starfox2Compositor compositor;
        std::vector<std::uint8_t> rgba,scratch;
        compositor.draw(p,rgba);
        const auto native=rgba;
        require(rgb(rgba,256,16,8)==std::array<unsigned,3>{255,0,0},"Native bitmap changed");
        require(rgb(rgba,256,8,8)==std::array<unsigned,3>{0,0,255},"Native HUD priority changed");
        require(compositor.indexed_frame().layer_tags()[8*256+16]==1,"Unverified artwork was classified as geometry");

        simulation::Starfox2Screen screen;
        screen.width=screen.height=screen.visible_height=16;screen.x1=screen.y1=1;
        render::Starfox2FrameOptions options;options.bitmap_screen=&screen;
        compositor.draw(p,rgba,options);
        require(rgba==native,"Provenance altered source pixels");
        require(compositor.indexed_frame().layer_tags()[8*256+16]==0
            && compositor.indexed_frame().layer_tags()[8*256+8]==1
            && compositor.indexed_frame().layer_tags()[0]==1,"Bitmap/HUD/art provenance was lost");
        render::apply_effect(render::Effect::negative,compositor.indexed_frame(),rgba,scratch);
        require(rgb(rgba,256,16,8)==std::array<unsigned,3>{0,255,255}
            && rgb(rgba,256,8,8)==std::array<unsigned,3>{0,0,255},"Shared model effect failed to preserve HUD");
        compositor.draw(p,rgba,options);
        render::apply_global_enhancements(3U<<14,compositor.indexed_frame(),rgba,scratch,1.f);
        require(rgb(rgba,256,16,8)[0]<255 && rgb(rgba,256,8,8)==std::array<unsigned,3>{0,0,255},
            "Shared global effect failed to preserve HUD");
        compositor.draw(p,rgba,options);
        render::PixelFilterScratch filter_scratch;render::RowWorkers workers;
        const auto palette=render::decode_bgr555_palette(p.cgram);
        render::apply_two_d_filter(render::TwoDFilter::crt,compositor.indexed_frame(),palette,
            rgba,filter_scratch,workers,false,true);
        require(rgb(rgba,256,16,9)==std::array<unsigned,3>{255,0,0}
            && rgb(rgba,256,8,9)[2]<255,"Shared artwork filter touched geometry or missed HUD");

        word(p,0x1000+34,4);compositor.draw(p,rgba,options);
        require(compositor.indexed_frame().layer_tags()[8*256+16]==1,"Replaced menu tile retained a stale geometry tag");
        word(p,0x1000+34,2);
        p.source_scroll_enabled=true;p.source_scroll[0].fill(8);
        compositor.draw(p,rgba,options);
        require(compositor.indexed_frame().layer_tags()[8*256]==0,"Source HDMA scroll lost bitmap provenance");
        p.source_scroll_enabled=false;
        auto swapped=p;swapped.main_screen=18;swapped.bg2_screen_base=0x1000;
        swapped.bg2_screen_size=0;swapped.bg2_character_base=0;
        options.bitmap_background=0;compositor.draw(swapped,rgba,options);
        require(rgba==native && compositor.indexed_frame().layer_tags()[8*256+16]==0,
            "Automatic source BG1/BG2 swap lost exact bitmap provenance");
        options.bitmap_background=2;compositor.draw(swapped,rgba,options);
        require(rgba==native && compositor.indexed_frame().layer_tags()[8*256+16]==0,
            "Explicit source BG1/BG2 swap lost exact bitmap provenance");
        options.bitmap_background=1;screen.width=7;compositor.draw(p,rgba,options);
        require(rgba==native && compositor.indexed_frame().layer_tags()[8*256+16]==1,
            "Malformed source screen did not fail closed");
        screen.width=16;

        render::Framebuffer world{320,224,2};world.enable_layer_tags(true);world.begin_write_coverage();
        world.clear();std::fill_n(world.write_coverage_data(),world.pixels().size(),std::uint8_t{0});
        std::vector<std::uint8_t> world_rgba(world.pixels().size()*4,0);
        const auto paint=[&](unsigned x,unsigned y,unsigned ink,std::array<unsigned,3> colour) {
            for(unsigned dy=0;dy<2;++dy)for(unsigned dx=0;dx<2;++dx) {
                const auto i=std::size_t(y*2+dy)*640+x*2+dx;
                world.pixels()[i]=std::uint8_t(ink);world.mark_written(i);
                world.layer_tags()[i]=std::uint8_t(render::PixelLayer::three_d);
                for(unsigned c=0;c<3;++c)world_rgba[i*4+c]=std::uint8_t(colour[c]);
                world_rgba[i*4+3]=255;
            }
        };
        paint(48,8,0,{0,0,0});
        paint(40,8,2,{0,255,0});
        paint(1,8,1,{255,0,0});
        paint(33,8,1,{255,0,0});
        options.world_frame=&world;options.world_rgba=world_rgba;options.source_origin_x=32;
        compositor.draw(p,rgba,options);
        require(compositor.indexed_frame().width()==320 && compositor.indexed_frame().draw_scale()==2,
            "Host canvas dimensions or render scale changed");
        require(rgb(rgba,640,96,16)==std::array<unsigned,3>{0,0,0}
            && compositor.indexed_frame().layer_tags()[16*640+96]==0,"Opaque black host polygon lost coverage");
        require(rgb(rgba,640,80,16)==std::array<unsigned,3>{0,0,255},"Host geometry covered native HUD");
        require(rgb(rgba,640,2,16)==std::array<unsigned,3>{255,0,0},"Widescreen host geometry was clipped");
        require(rgb(rgba,640,66,16)==std::array<unsigned,3>{0,255,0},"Unverified native art was replaced by extended geometry");
        screen.blank_character=4;options.extend_bitmap_horizontal=true;compositor.draw(p,rgba,options);
        require(rgb(rgba,640,66,16)==std::array<unsigned,3>{255,0,0},"Verified source horizontal guard clipped extended geometry");
        word(p,0x1000+32,5);compositor.draw(p,rgba,options);
        require(rgb(rgba,640,66,16)==std::array<unsigned,3>{0,0,0},"Horizontal extension replaced arbitrary source artwork");
        word(p,0x1000+32,4);
        require(rgb(rgba,640,96,18)==std::array<unsigned,3>{255,0,0},"Partial scene capture removed native geometry");
        options.replace_bitmap=true;compositor.draw(p,rgba,options);
        require(rgb(rgba,640,96,18)==std::array<unsigned,3>{0,0,0},"Complete scene kept stale native geometry");

        std::vector<std::uint8_t> reference(16*16,1);
        options.reference_bitmap_pixels=reference;
        reference[8]=2;compositor.draw(p,rgba,options);
        require(rgb(rgba,640,96,16)==std::array<unsigned,3>{255,0,0}
            && compositor.indexed_frame().layer_tags()[16*640+96]==1,
            "Late native dialogue pixel was replaced by captured host geometry");
        reference[8]=1;compositor.draw(p,rgba,options);
        require(rgb(rgba,640,96,16)==std::array<unsigned,3>{0,0,0}
            && compositor.indexed_frame().layer_tags()[16*640+96]==0,
            "Matching source capture lost host geometry eligibility");
        paint(48,8,2,{0,255,0});
        p.vram[64]&=127;compositor.draw(p,rgba,options);
        require(rgb(rgba,640,96,16)==std::array<unsigned,3>{0,0,0}
            && compositor.indexed_frame().layer_tags()[16*640+96]==1,
            "Late native erase revealed stale host geometry");
        p.vram[64]=255;paint(48,8,0,{0,0,0});options.reference_bitmap_pixels={};

        p.source_raster_enabled=true;
        simulation::SourceRasterLine line;line.display=15;line.main=17;
        line.colour_math=1;line.fixed_colour=31<<5;p.source_raster.fill(line);
        compositor.draw(p,rgba,options);
        require(rgb(rgba,640,96,16)==std::array<unsigned,3>{0,255,0},"Source flash omitted host geometry");
        p.source_raster[8].display=0x80;compositor.draw(p,rgba,options);
        require(rgb(rgba,640,96,16)==std::array<unsigned,3>{0,0,0}
            && compositor.indexed_frame().layer_tags()[16*640+96]==1,"Forced blank retained effect eligibility");
        p.source_raster[8].display=15;p.source_raster[8].colour_window=0xc0;
        p.source_raster[8].colour_math=0;compositor.draw(p,rgba,options);
        render::apply_effect(render::Effect::negative,compositor.indexed_frame(),rgba,scratch);
        require(rgb(rgba,640,96,16)==std::array<unsigned,3>{0,0,0},"Model effect recoloured source clipped black");

        options={};p.source_raster_enabled=false;
        compositor.draw(p,rgba,options);
        require(rgba==native && compositor.indexed_frame().width()==256
            && compositor.indexed_frame().draw_scale()==1,"Native presentation did not reset after host composition");
        bool rejected=false;options.world_frame=&world;
        try{compositor.draw(p,rgba,options);}catch(const std::invalid_argument&){rejected=true;}
        require(rejected,"Mismatched host RGBA was accepted");
        std::cout<<"SF2 source provenance, shared model/global/filter effects, host geometry priority, coverage and source colour math passed\n";
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
