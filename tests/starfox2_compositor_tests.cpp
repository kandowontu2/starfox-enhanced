#include "starfox/render/starfox2_frame.hpp"
#include "starfox/render/background_renderer.hpp"
#include "starfox/render/software_renderer.hpp"
#include "starfox/render/row_workers.hpp"
#include "starfox/simulation/wdc65816.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
void word(starfox::simulation::SnesPpuState& p,unsigned address,unsigned value) {
    p.vram[(address*2)&65535]=static_cast<std::uint8_t>(value);
    p.vram[(address*2+1)&65535]=static_cast<std::uint8_t>(value>>8);
}
}
int main() {
    using namespace starfox;
    try {
        // A one-pixel mosaic preserves every coordinate but uses the
        // original scalar drawer. Compare whole rows, including flipped
        // tiles, transparent holes and offsets crossing tile/page seams.
        {
            simulation::SnesPpuState ppu{};
            ppu.background_mode=2;ppu.source_scroll_enabled=true;
            unsigned seed=17;
            const auto next=[&] {seed=1664525U*seed+1013904223U;return seed;};
            for(auto& byte:ppu.vram)byte=std::uint8_t(next()>>24);
            for(auto& channel:ppu.source_scroll)for(auto& value:channel)
                value=std::int16_t(int(next()>>22)-512);
            std::array<std::uint16_t,4096> h{},v{};
            for(auto& entry:h)entry=std::uint16_t(next()>>16);
            for(auto& entry:v)entry=std::uint16_t(next()>>16);
            for(unsigned layer:{0U,1U})for(unsigned size=0;size<4;++size)
            for(bool large:{false,true})for(bool extend:{false,true})
            for(auto pass:{render::TilePriorityPass::low,render::TilePriorityPass::high}) {
                ppu.bg1_screen_size=ppu.bg2_screen_size=std::uint8_t(size);
                ppu.bg3_screen_size=std::uint8_t(3-size);
                ppu.bg1_tile_size_16=ppu.bg2_tile_size_16=large;
                ppu.bg3_tile_size_16=!large;
                render::Framebuffer grouped{399,32},scalar{399,32};
                const auto draw=[&](render::Framebuffer& out,unsigned mosaic) {
                    out.clear(217);out.begin_write_coverage();
                    ppu.mosaic=std::uint8_t(mosaic);
                    if(size&1)render::draw_mode2_scenery(ppu,out,layer,pass,71,extend,v,h);
                    else render::draw_mode2_scenery(ppu,out,layer,pass,71,extend,{});
                };
                draw(grouped,0);draw(scalar,1U<<layer);
                require(grouped.pixels()==scalar.pixels() &&
                    std::equal(grouped.write_coverage().begin(),grouped.write_coverage().end(),
                        scalar.write_coverage().begin()),"Mode 2 grouped fetch changed bitmap ink or coverage");
            }
        }
        // Bulk receiver writes must match serial set(), including conservative
        // overlay bounds after invalidation and later bounded clear().
        for(unsigned worker_count:{1U,4U})for(bool overlay:{false,true})for(bool normals:{false,true}) {
            constexpr unsigned width=37,height=67;
            render::SurfaceBuffer serial(width,height),bulk(width,height);
            const auto sample=[](unsigned x,unsigned y) {
                return render::SurfaceSample{float(x),float(y),float(int(x)-int(y)),float(x+3U*y),
                    std::uint8_t(x+11U*y),true};
            };
            for(auto* target:{&serial,&bulk}) {
                for(const auto xy:{std::array{0U,0U},std::array{width-1U,height-1U},std::array{width/2U,height/2U}})
                    target->set(xy[0],xy[1],sample(xy[0],xy[1]),217);
                if(!overlay)target->clear();
            }
            for(unsigned y=0;y<height;++y)for(unsigned x=0;x<width;++x) {
                const bool covered=!normals || (x+5U*y)%4U!=0;
                if(overlay && !covered)continue;
                if(overlay)serial.invalidate(x,y);
                if(normals && (x*3U+y)%7U<2U)serial.set(x,y,sample(x,y),std::uint8_t(x+11U*y));
            }
            std::vector<render::SurfaceBuffer::WrittenBounds> row_bounds(height);
            const auto samples=bulk.writable_samples();
            render::RowWorkers workers;workers.set_worker_count(worker_count);
            workers.parallel_rows(height,[&](unsigned first,unsigned last) {
                for(unsigned y=first;y<last;++y) {
                    render::SurfaceBuffer::WrittenBounds bounds;
                    for(unsigned x=0;x<width;++x) {
                        const bool covered=!normals || (x+5U*y)%4U!=0;
                        if(overlay && !covered)continue;
                        if(overlay)bulk.invalidate(x,y);
                        if(normals && (x*3U+y)%7U<2U) {
                            samples[std::size_t(y)*width+x]=sample(x,y);bounds.include(x,y);
                        }
                    }
                    row_bounds[y]=bounds;
                }
            });
            // Reverse reduction also verifies that the merged rectangle does
            // not depend on row scheduling or reduction order.
            for(auto row=row_bounds.rbegin();row!=row_bounds.rend();++row)bulk.merge_written_bounds(*row);
            const auto equal=[&] {
                require(serial.empty()==bulk.empty() && serial.minimum_x()==bulk.minimum_x()
                    && serial.minimum_y()==bulk.minimum_y() && serial.maximum_x()==bulk.maximum_x()
                    && serial.maximum_y()==bulk.maximum_y(),"Bulk receiver bounds differ from serial setters");
                for(std::size_t i=0;i<samples.size();++i) {
                    const auto& a=serial.samples()[i];const auto& b=bulk.samples()[i];
                    require(a.normal_x==b.normal_x && a.normal_y==b.normal_y && a.normal_z==b.normal_z
                        && a.depth==b.depth && a.palette_index==b.palette_index && a.valid==b.valid,
                        "Bulk receiver samples differ on skipped, invalidated or written pixels");
                }
            };
            equal();
            if(overlay && !normals)require(!bulk.empty(),"Overlay invalidation shrank conservative receiver bounds");
            serial.clear();bulk.clear();equal();
            require(bulk.empty(),"Bulk receiver clear retained written bounds");
        }
        simulation::SnesPpuState p;
        p.background_mode=1;p.main_screen=3;p.bg1_screen_base=0x1000;p.bg2_screen_base=0x1400;
        p.bg1_character_base=p.bg2_character_base=0;p.bg2_screen_size=0;
        for(unsigned row=0;row<8;++row){p.vram[row*2]=255;p.vram[32+row*2+1]=255;}
        for(unsigned tile=0;tile<1024;++tile){word(p,0x1000+tile,0);word(p,0x1400+tile,1);}
        p.cgram[1]=16;p.cgram[2]=31<<5;p.source_raster_enabled=true;
        simulation::SourceRasterLine line;line.display=15;line.main=1;line.sub=2;
        const auto setup=[&]{p.source_raster.fill(line);};
        render::Starfox2Compositor compositor;std::vector<std::uint8_t> rgba;
        const auto rgb=[&](unsigned x,unsigned y=0){const auto i=(y*256+x)*4;
            return std::array<unsigned,3>{rgba[i],rgba[i+1],rgba[i+2]};};
        setup();compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{132,0,0},"Plain main-screen colour changed");
        {
            auto candidate=p;
            simulation::SourceRasterLine fixed;fixed.display=15;fixed.main=3;
            fixed.colour_math=3;fixed.colour_window=0x10;
            candidate.source_raster.fill(fixed);
            require(render::starfox2_fixed_model_math_supported(candidate),"Fixed flash profile rejected");
            candidate.source_raster[9].colour_math=1;
            require(!render::starfox2_fixed_model_math_supported(candidate),"Ambiguous model math layer accepted");
            candidate.source_raster[9]=fixed;candidate.source_raster[9].colour_window|=2;
            require(!render::starfox2_fixed_model_math_supported(candidate),"Subscreen model math accepted");
            candidate.source_raster[9].colour_math=16;
            require(!render::starfox2_fixed_model_math_supported(candidate),"Subscreen-dependent OBJ artwork accepted");
            candidate.source_raster[9]=fixed;candidate.source_raster[9].colour_window|=0x40;
            require(!render::starfox2_fixed_model_math_supported(candidate),"Model clipping profile accepted");
            candidate.source_raster[9]=fixed;candidate.source_raster[9].display=14;
            require(render::starfox2_fixed_model_math_supported(candidate),"Faded fixed flash rejected");
            candidate.source_raster[9].display=0x80;
            require(render::starfox2_fixed_model_math_supported(candidate),"Forced-blank row rejected fixed flash profile");
        }
        {
            auto raster=p;
            simulation::SourceRasterLine hidden;hidden.display=15;
            raster.source_raster.fill(hidden);
            raster.source_raster[223].main=2;
            raster.source_raster[112].main=1;raster.source_raster[112].sub=2;
            raster.source_raster[112].colour_math=1;raster.source_raster[112].colour_window=2;
            compositor.draw(raster,rgba);
            require(rgb(0,0)==std::array<unsigned,3>{0,0,0}
                && rgb(0,112)==std::array<unsigned,3>{132,255,0}
                && rgb(0,223)==std::array<unsigned,3>{0,255,0},
                "Layer pruning lost a sparse scanline or subscreen-only background");
        }
        for(std::uint8_t level=1;level<=15;++level) {
            line.display=level;setup();p.source_raster[223].display=0x8f;
            require(render::starfox2_model_brightness(p)==level,"Uniform SF2 fade rejected");
            compositor.draw(p,rgba);
            const auto faded=render::apply_snes_brightness(render::decode_bgr555_palette(p.cgram),level);
            require(rgb(0)[0]==faded[1].r && rgb(0,223)[0]==0,"Model fade differs from PPU");
        }
        p.source_raster[32].display=12;
        require(!render::starfox2_model_brightness(p),"Scanline fade incorrectly used a uniform palette");
        p.source_raster[166].display=1;
        require(render::starfox2_model_brightness(p,64,166)==15,"Credits text fade forced a model readback");
        p.source_raster[165].display=13;
        require(!render::starfox2_model_brightness(p,64,166),"Last model row escaped brightness check");
        p.source_raster[165].display=15;p.source_raster[64].display=12;
        require(!render::starfox2_model_brightness(p,64,166),"First model row escaped brightness check");
        setup();
        auto& flash=p.source_raster[110];
        flash.colour_window=0x10;flash.colour_math=3;flash.window_select[2]=0x20;
        flash.window_edges={200,100,0,0};
        require(render::starfox2_model_brightness(p)==15,"Empty flash blocked GPU models");
        flash.window_edges[0]=100;
        require(!render::starfox2_model_brightness(p),"One-pixel flash lost");
        flash.window_select[2]=0x30;flash.window_edges[0]=200;
        require(!render::starfox2_model_brightness(p),"Inverted flash lost");
        line.colour_math=1;line.fixed_colour=3<<10;setup();compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{132,0,24},"Fixed additive flash failed");
        line.colour_math=0x41;line.fixed_colour=16;setup();compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{132,0,0},"Half-add clamped before division");
        line.colour_math=0x81;line.fixed_colour=8;setup();compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{66,0,0},"Fixed subtractive damage fade failed");
        line.colour_math=0x41;line.colour_window=2;setup();compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{66,123,0},"Subscreen half blend failed");
        line.sub=0;line.fixed_colour=16;setup();compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{255,0,0},"Transparent subscreen incorrectly halved fixed fallback");
        line.sub=2;line.colour_window=0x10;line.colour_math=1;line.fixed_colour=3<<10;
        line.window_select[2]=0x20;line.window_edges={64,127,96,159};
        setup();compositor.draw(p,rgba);
        require(rgb(0)[2]==0 && rgb(64)[2]==24 && rgb(127)[2]==24 && rgb(128)[2]==0,
            "Colour window did not bound the additive flash");
        line.colour_window=0xc0;line.colour_math=0;setup();compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{0,0,0},"Colour-window forced black failed");
        line.colour_window=0;line.main=3;line.main_window=1;line.window_select[0]=2;
        setup();compositor.draw(p,rgba);
        require(rgb(0)[0]==132 && rgb(64)[1]==255 && rgb(128)[0]==132,
            "Main layer window did not reveal the layer below");
        line.window_select[0]=10;line.background_window_logic=1;
        setup();compositor.draw(p,rgba);
        require(rgb(80)[0]==132 && rgb(112)[1]==255,"Window AND logic failed");
        line.background_window_logic=2;setup();compositor.draw(p,rgba);
        require(rgb(80)[1]==255 && rgb(112)[0]==132,"Window XOR logic failed");
        line.main=1;line.main_window=0;line.window_select={};setup();
        p.source_raster[30].display=0x80;p.source_raster[31].display=7;
        compositor.draw(p,rgba);
        require(rgb(0,30)[0]==0 && rgb(0,31)[0]==61 && rgb(0,32)[0]==132,
            "Per-scanline forced blank/brightness was lost");
        // The lower OAM index wins between sprites before BG priority applies.
        p.cgram[1]=31<<10;p.cgram[193]=31;p.cgram[194]=31<<5;p.object_select=0;
        for(unsigned object=0;object<128;++object)p.oam[object*4+1]=224;
        p.oam[0]=p.oam[1]=p.oam[2]=0;p.oam[3]=8;
        p.oam[4]=p.oam[5]=0;p.oam[6]=1;p.oam[7]=0x38;
        line.main=17;setup();compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{0,0,255},"OAM-index priority was replaced by OBJ priority");
        line.main=16;line.colour_math=16;line.fixed_colour=31<<10;
        setup();compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{255,0,255},"Eligible OBJ palette did not receive colour math");
        p.oam[3]=0;p.cgram[129]=31;
        compositor.draw(p,rgba);
        require(rgb(0)==std::array<unsigned,3>{255,0,0},"OBJ palettes zero through three received colour math");
        require(compositor.indexed_frame().get(0,0)==129
            && compositor.indexed_frame().layer_tags()[0]==static_cast<std::uint8_t>(render::PixelLayer::two_d),
            "Shared post-processing lost the main palette index or artwork tag");

        // A source-only frame at 1x is an independent image oracle for the
        // empty-host fast path. Exercise per-row brightness/blanking, both
        // screens, layer/colour windows, and fixed/subscreen half/subtraction.
        {
            auto raster=p;
            for(unsigned y=0;y<224;++y) {
                simulation::SourceRasterLine scan;scan.display=std::uint8_t(y%16U);
                if(y%31U==0)scan.display|=128U;
                scan.main=19;scan.sub=3;scan.main_window=std::uint8_t(1U<<(y%2U));
                scan.window_select={0xaa,0,0xa0};scan.window_edges={64,127,96,159};
                scan.background_window_logic=std::uint8_t((y%4U)*5U);
                scan.object_window_logic=std::uint8_t((y%4U)<<2U);
                scan.colour_window=std::uint8_t(((y%4U)<<4U)|((y%3U)<<6U)|(y%2U?2U:0U));
                scan.colour_math=std::uint8_t(0x53U|(y%2U?128U:0U));
                scan.fixed_colour=std::uint16_t((y%32U)|((31U-y%32U)<<5U)|(7U<<10U));
                raster.source_raster[y]=scan;
            }
            std::vector<std::uint8_t> native,scaled;
            compositor.draw(raster,native);
            const auto native_inks=compositor.indexed_frame().pixels();
            const auto native_tags=compositor.indexed_frame().layer_tags();
            const auto native_coverage=compositor.indexed_frame().write_coverage();
            const std::vector<std::uint8_t> expected_coverage(native_coverage.begin(),native_coverage.end());
            constexpr unsigned factor=3;
            render::Framebuffer empty{256,224,factor};empty.begin_write_coverage();
            // Uncovered storage must not become visible even when it contains
            // nonzero material indices or different subpixel overlay markers.
            std::fill(empty.pixels().begin(),empty.pixels().end(),std::uint8_t{193});
            std::vector<std::uint8_t> late(empty.pixels().size());
            for(std::size_t i=0;i<late.size();++i)late[i]=std::uint8_t(i%2U);
            render::Starfox2FrameOptions options;
            options.world_frame=&empty;options.late_model_pixels=late;
            compositor.draw(raster,scaled,options);
            const auto& output=compositor.indexed_frame();
            for(unsigned y=0;y<224*factor;++y)for(unsigned x=0;x<256*factor;++x) {
                const auto source=std::size_t(y/factor)*256+x/factor;
                const auto dest=std::size_t(y)*256*factor+x;
                require(std::equal(native.begin()+source*4,native.begin()+source*4+4,scaled.begin()+dest*4)
                    && output.pixels()[dest]==native_inks[source] && output.layer_tags()[dest]==native_tags[source]
                    && output.write_coverage()[dest]==expected_coverage[source],
                    "Empty host fast path changed scaled PPU colours, indices, ownership or coverage");
            }
        }

        // A source bitmap can occupy either BG plane. Its separate scrolling
        // scenery must continue through the verified guards and both margins.
        for(bool swapped:{false,true}) {
            simulation::SnesPpuState scene;
            scene.background_mode=1;scene.main_screen=3;
            scene.bg1_screen_size=scene.bg2_screen_size=0; // 32x32 tiles per plane
            scene.bg1_screen_base=swapped?0x1400:0x1000;
            scene.bg2_screen_base=swapped?0x1000:0x1400;
            scene.bg1_character_base=swapped?0x3000:0x4000;
            scene.bg2_character_base=swapped?0x4000:0x3000;
            scene.bg1_scroll_x=swapped?7:0;scene.bg2_scroll_x=swapped?0:7;
            scene.source_scroll_enabled=true;
            for(unsigned y=0;y<224;++y)scene.source_scroll[swapped?0:2][y]=7+y%3;
            scene.cgram[1]=0;scene.cgram[2]=31;scene.cgram[3]=31|(31<<5);
            scene.cgram[17]=31<<5;scene.cgram[18]=31<<10;
            simulation::Starfox2Screen screen;
            screen.width=224;screen.height=screen.visible_height=192;
            screen.x1=screen.y1=2;screen.blank_character=672;
            screen.palette1=0x2000; // high-priority model plane over scrolling scenery
            const auto tiles=simulation::starfox2_screen_tilemap(screen);
            for(unsigned tile=0;tile<1024;++tile) {
                word(scene,0x1000+tile,tiles[tile]);
                word(scene,0x1400+tile,0x400U+1U+(tile&1U));
            }
            for(unsigned row=0;row<8;++row) {
                scene.vram[0x6000+32+row*2]=255;
                scene.vram[0x6000+64+row*2+1]=255;
                scene.vram[0x8000+672*32+row*2]=255;
                scene.vram[0x8000+700*32+row*2+1]=255;
            }
            std::vector<std::uint8_t> source,scenery,wide;
            compositor.draw(scene,source);
            auto scenery_scene=scene;scenery_scene.main_screen=swapped?1:2;
            compositor.draw(scenery_scene,scenery);
            constexpr unsigned canvas=400,origin=72,scale=2,row=48;
            render::Framebuffer world{canvas,224,scale};world.begin_write_coverage();
            std::vector<std::uint8_t> world_rgba(world.pixels().size()*4,0);
            render::Starfox2FrameOptions options;
            options.bitmap_screen=&screen;options.world_frame=&world;options.world_rgba=world_rgba;
            options.source_origin_x=origin;options.extend_bitmap_horizontal=true;
            compositor.draw(scene,wide,options);
            for(unsigned sample_y:{0U,15U,16U,row,207U,208U,223U})
                for(unsigned x:{0U,origin-1,origin,origin+15,origin+16,origin+239,
                        origin+240,origin+255,origin+256,canvas-1}) {
                const auto actual=(std::size_t(sample_y*scale)*canvas*scale+x*scale)*4;
                const auto expected=(sample_y*256+((x+256-origin)&255U))*4;
                require(std::equal(scenery.begin()+expected,scenery.begin()+expected+4,wide.begin()+actual),
                    "Scenery height or scroll changed across the source bitmap surround or viewport edge");
            }
            for(unsigned y=16;y<208;++y)for(unsigned x=16;x<240;++x) {
                const auto actual=(std::size_t(y*scale)*canvas*scale+(x+origin)*scale)*4;
                const auto expected=(y*256+x)*4;
                require(std::equal(source.begin()+expected,source.begin()+expected+4,wide.begin()+actual),
                    "Widescreen scenery changed the native bitmap center");
            }
            {
                auto sky=options;
                sky.game_over=true;
                std::vector<std::uint8_t> expanded;
                compositor.draw(scene,expanded,sky);
                for(unsigned y=0;y<224*scale;++y) {
                    const auto begin=(y*canvas+origin+16)*scale*4;
                    require(std::equal(wide.begin()+begin,wide.begin()+begin+224*scale*4,
                        expanded.begin()+begin),"Game Over expansion overwrote the portrait");
                    for(unsigned x:{0U,canvas-1}) {
                        const auto k=(y*canvas+x)*scale*4;
                        require(!expanded[k] && !expanded[k+1] && !expanded[k+2],
                            "Game Over repeated the source tiles into deep space");
                    }
                }
                const auto game_over=expanded;
                sky.scroll_generation=1;sky.scroll_alpha=1;
                compositor.draw(scene,expanded,sky);
                auto nudged=scene;
                for(auto& value:nudged.source_scroll[swapped?0:2])++value;
                sky.scroll_generation=2;sky.scroll_alpha=.25;
                compositor.draw(nudged,expanded,sky);
                require(expanded==game_over,"Fractional scroll bypassed the Game Over cloud and space margins");
                auto scroll=options;
                scroll.scroll_generation=1;
                compositor.draw(scene,expanded,scroll);
                auto moved=scene;
                auto& channel=moved.source_scroll[swapped?0:2];
                for(auto& value:channel)value+=8;
                scroll.scroll_generation=2;scroll.scroll_alpha=.5;
                compositor.draw(moved,expanded,scroll);
                for(auto& value:channel)value-=4;
                std::vector<std::uint8_t> midpoint;
                compositor.draw(moved,midpoint,options);
                require(midpoint!=wide && expanded==midpoint,"Scenery missed its half-frame scroll");
                // The camera turned at campaign slice 5379. The accompanying
                // scroll arrived on slice 5380, still in generation 838.
                scroll.scroll_epoch++;
                scroll.scroll_alpha=1;
                compositor.draw(scene,expanded,scroll);
                ++scroll.scroll_generation;scroll.scroll_alpha=0;
                compositor.draw(scene,expanded,scroll);
                require(expanded==wide,"Scroll advanced before the transfer");
                for(auto& value:channel)value+=4;
                scroll.scroll_alpha=.5;
                compositor.draw(moved,expanded,scroll);
                require(expanded==midpoint,"Late scroll missed the active interpolation interval");
                ++scroll.scroll_generation;scroll.scroll_alpha=0;
                compositor.draw(moved,expanded,scroll);
                std::vector<std::uint8_t> endpoint;
                compositor.draw(moved,endpoint,options);
                require(expanded==endpoint,"Next camera pose rolled back a late scroll");
                for(auto& value:channel)value-=4;
                // A late PPU transfer can change the sky after the model
                // reaches its endpoint without publishing another draw job.
                scroll.scroll_generation=1;scroll.scroll_alpha=1;
                compositor.draw(scene,expanded,scroll);
                compositor.draw(moved,midpoint,scroll);
                for(auto& value:channel)value+=4;
                scroll.scroll_generation=2;scroll.scroll_alpha=0;
                compositor.draw(moved,expanded,scroll);
                require(midpoint!=wide && expanded==midpoint,
                    "Camera turn jumped back to stale scroll after a late transfer");
                // Mode 2 can move vertically with no Y register change.
                // Compare a fractional pose to an actual halfway BG3 table.
                auto tilted=scene;
                tilted.background_mode=2;tilted.bg3_screen_size=0;tilted.bg3_screen_base=0x2000;
                for(unsigned y=0;y<8;++y) {
                    tilted.vram[0x6000+32+y*2]=y<4?255:0;
                    tilted.vram[0x6000+33+y*2]=y<4?0:255;
                }
                const auto pitch=[&](unsigned amount) {
                    for(unsigned col=0;col<32;++col)
                        word(tilted,0x2000+32+col,(swapped?0x2000U:0x4000U)|amount);
                };
                scroll.scroll_generation=3;scroll.scroll_alpha=1;
                pitch(1021);compositor.draw(tilted,expanded,scroll);
                const auto start=expanded;
                scroll.scroll_generation=4;scroll.scroll_alpha=.5;
                pitch(1);compositor.draw(tilted,expanded,scroll);
                pitch(1023);compositor.draw(tilted,midpoint,options);
                require(expanded!=start && expanded==midpoint,"Mode 2 vertical scroll missed its wrapped midpoint");
                ++scroll.scroll_epoch;pitch(1);compositor.draw(tilted,expanded,scroll);
                compositor.draw(tilted,midpoint,options);
                require(expanded==midpoint,"Mode 2 vertical scroll carried across a camera cut");
                ++scroll.scroll_generation;scroll.scroll_alpha=0;
                compositor.draw(tilted,expanded,scroll);
                scroll.scroll_alpha=.5;pitch(1021);
                compositor.draw(tilted,expanded,scroll);
                pitch(1023);compositor.draw(tilted,midpoint,options);
                require(expanded==midpoint,"Late vertical offsets froze during a camera turn");
                // A four-tick turn can transfer roll halfway through the
                // model job. Its next two samples belong to the next job.
                render::Starfox2Compositor timed_reference;
                auto timed=scroll;
                timed.scroll_tick=timed.scroll_sample=1.;
                pitch(1021);compositor.draw(tilted,expanded,timed);
                ++timed.scroll_generation;
                timed.scroll_tick=timed.scroll_sample=1.0625;
                compositor.draw(tilted,expanded,timed);
                auto& pan=tilted.source_scroll[swapped?0:2];
                const auto original_pan=pan;
                for(unsigned frame=0;frame<=5;++frame) {
                    if(frame==2)++timed.scroll_generation;
                    timed.scroll_alpha=frame<2?.5+frame*.25:(frame-2)*.25;
                    timed.scroll_sample=timed.scroll_tick=1.09375+frame/64.;
                    pitch(1);pan=original_pan;
                    if(frame>=1)for(auto& value:pan)value+=8;
                    compositor.draw(tilted,expanded,timed);
                    pitch((1021+std::min(frame,4U))&1023U);pan=original_pan;
                    if(frame>=1)for(auto& value:pan)value+=2*(frame-1);
                    timed_reference.draw(tilted,midpoint,options);
                    require(expanded==midpoint,"Pan or tilt snapped when a model job split two camera transfers");
                }
            }
            {
                render::Starfox2Compositor reference;
                std::vector<std::uint8_t> current,expected,old;
                auto scroll=options;
                // These Astropolis transfers follow a model-camera cut by
                // one source slice. Their 10-bit jumps alias to small moves
                // in the 256-pixel scenery tilemap.
                for(const auto poses:{std::array{400,940},std::array{78,795},std::array{1025,507}}) {
                    auto camera=scene;
                    auto& horizontal=camera.source_scroll[swapped?0:2];
                    horizontal.fill(std::int16_t(poses[0]));
                    ++scroll.scroll_epoch;scroll.scroll_generation=100;scroll.scroll_alpha=1;
                    compositor.draw(camera,old,scroll);
                    ++scroll.scroll_generation;scroll.scroll_alpha=0;
                    compositor.draw(camera,current,scroll);
                    require(current==old,"Astropolis sky advanced before its camera transfer");
                    horizontal.fill(std::int16_t(poses[1]));
                    reference.draw(camera,expected,options);
                    scroll.scroll_alpha=.5;
                    compositor.draw(camera,current,scroll);
                    require(current==expected && current!=old,
                        "Late Astropolis camera cut blended through a repeated tilemap");
                    ++scroll.scroll_generation;scroll.scroll_alpha=0;
                    compositor.draw(camera,current,scroll);
                    require(current==expected,"Astropolis sky rolled back after a late camera cut");
                }
                auto camera=scene;
                auto& horizontal=camera.source_scroll[swapped?0:2];
                horizontal.fill(1021);
                ++scroll.scroll_epoch;scroll.scroll_generation=100;scroll.scroll_alpha=1;
                compositor.draw(camera,current,scroll);
                horizontal.fill(1);++scroll.scroll_generation;scroll.scroll_alpha=.5;
                compositor.draw(camera,current,scroll);
                horizontal.fill(1023);reference.draw(camera,expected,options);
                require(current==expected,"True 10-bit camera wrap was mistaken for a cut");
                // A single visible HDMA row can have a very different scroll
                // without changing the camera shared by the other rows.
                horizontal.fill(100);
                ++scroll.scroll_epoch;scroll.scroll_generation=100;scroll.scroll_alpha=1;
                compositor.draw(camera,current,scroll);
                horizontal.fill(104);horizontal[48]=600;
                ++scroll.scroll_generation;scroll.scroll_alpha=.5;
                compositor.draw(camera,current,scroll);
                horizontal.fill(102);reference.draw(camera,expected,options);
                const auto begin=std::size_t(64*scale)*canvas*scale*4;
                require(std::equal(current.begin()+begin,current.begin()+begin+canvas*scale*4,
                    expected.begin()+begin),"An isolated HDMA row reset the scenery camera pair");
            }
            // A one-pixel source move must traverse four distinct output
            // positions at 4x, including Mode 2 pitch stored only in BG3.
            // Compare against translated source ink, not another interpolator.
            for(unsigned mode:{1U,2U})for(unsigned axis:{0U,1U}) {
                auto fine=scene;
                fine.background_mode=std::uint8_t(mode);
                fine.source_scroll[swapped?0:2].fill(7);
                fine.bg3_screen_base=0x2000;fine.bg3_screen_size=0;
                for(unsigned y=0;y<8;++y)for(unsigned tile:{1U,2U}) {
                    const bool first=(y<4)==(tile==1);
                    fine.vram[0x6000+tile*32+y*2]=first?255:0;
                    fine.vram[0x6000+tile*32+y*2+1]=first?0:255;
                }
                word(fine,0x1000+6*32+6,0x2000U|700U);
                const auto pitch=[&](simulation::SnesPpuState& p,unsigned value) {
                    for(unsigned col=0;col<32;++col)
                        word(p,0x2000+32+col,(swapped?0x2000U:0x4000U)|value);
                };
                if(mode==2) {
                    pitch(fine,0);
                    if(!axis)for(unsigned col=0;col<32;++col)
                        word(fine,0x2000+32+col,(swapped?0x2000U:0x4000U)|(col/3U));
                }
                constexpr unsigned fine_scale=4;
                render::Framebuffer fine_world{canvas,224,fine_scale};fine_world.begin_write_coverage();
                auto fine_options=options;
                fine_options.world_frame=&fine_world;fine_options.world_rgba={};
                std::vector<std::uint8_t> start,current,previous;
                compositor.draw(fine,start,fine_options);
                fine_options.scroll_generation=1;fine_options.scroll_alpha=1;
                compositor.draw(fine,current,fine_options);
                auto moved=fine;
                if(mode==2 && axis==1)pitch(moved,1);
                else for(auto& value:moved.source_scroll[(swapped?0:2)+axis])++value;
                fine_options.scroll_generation=2;
                for(unsigned quarter=1;quarter<4;++quarter) {
                    fine_options.scroll_alpha=quarter/4.;
                    compositor.draw(moved,current,fine_options);
                    require(current!=start && current!=previous,"Scenery still moves in whole source pixels");
                    for(unsigned y=40*fine_scale;y<160*fine_scale;++y)
                        for(unsigned x=12*fine_scale;x<56*fine_scale;++x) {
                            const auto actual=(std::size_t(y)*canvas*fine_scale+x)*4;
                            const auto expected=(std::size_t(y+(axis?quarter:0))*canvas*fine_scale
                                +x+(axis?0:quarter))*4;
                            require(std::equal(current.begin()+actual,current.begin()+actual+4,start.begin()+expected),
                                "Fractional scenery changed source ink or Mode 2 column addressing");
                        }
                    for(unsigned y=48*fine_scale;y<56*fine_scale;++y)
                        for(unsigned x=(origin+48)*fine_scale;x<(origin+56)*fine_scale;++x) {
                            const auto k=(std::size_t(y)*canvas*fine_scale+x)*4;
                            require(std::equal(current.begin()+k,current.begin()+k+4,start.begin()+k),
                                "Fractional scenery moved native bitmap artwork");
                        }
                    const auto indices=compositor.indexed_frame().pixels();
                    auto resident=fine_options;resident.resident_models=true;resident.fixed_model_math=true;
                    auto palette=render::decode_bgr555_palette(moved.cgram);
                    require(compositor.draw_resident(moved,resident,palette)
                        && compositor.indexed_frame().pixels()==indices
                        && compositor.model_colour_math().size()==std::size_t(canvas)*224,
                        "Resident scenery discarded subpixels or changed native descriptor dimensions");
                    previous=current;
                }
                ++fine_options.scroll_epoch;fine_options.scroll_alpha=.5;
                compositor.draw(moved,current,fine_options);
                fine_options.scroll_generation=0;
                compositor.draw(moved,start,fine_options);
                require(current==start,"Fractional scenery crossed a camera cut");
            }
            // Mode 2 also moves through BG3's horizontal offset words while
            // the X registers stay fixed. Their eight-pixel source steps must
            // retain both native intermediate pixels and scaled subpixels.
            for(unsigned fine_scale:{1U,4U})for(unsigned initial:{0U,1016U}) {
                auto fine=scene;
                fine.background_mode=2;
                fine.source_scroll[swapped?0:2].fill(7);
                fine.bg3_screen_base=0x2000;fine.bg3_screen_size=0;
                const auto pan=[&](simulation::SnesPpuState& p,unsigned value) {
                    for(unsigned col=0;col<32;++col)
                        word(p,0x2000+col,(swapped?0x2000U:0x4000U)|value);
                };
                pan(fine,initial);
                render::Framebuffer fine_world{canvas,224,fine_scale};fine_world.begin_write_coverage();
                auto fine_options=options;
                fine_options.world_frame=&fine_world;fine_options.world_rgba={};
                std::vector<std::uint8_t> start,current,previous;
                fine_options.scroll_generation=1;fine_options.scroll_alpha=1;
                compositor.draw(fine,start,fine_options);
                auto moved=fine;pan(moved,(initial+8U)&1023U);
                fine_options.scroll_generation=2;
                const unsigned divisions=fine_scale==1?4U:32U;
                for(unsigned quarter=1;quarter<4;++quarter) {
                    fine_options.scroll_alpha=double(quarter)/divisions;
                    compositor.draw(moved,current,fine_options);
                    require(current!=start && current!=previous,
                        "Mode 2 horizontal table offsets still jump by eight source pixels");
                    const unsigned shift=8U*fine_scale*quarter/divisions;
                    for(unsigned y=40*fine_scale;y<160*fine_scale;++y)
                        for(unsigned x=12*fine_scale;x<56*fine_scale;++x) {
                            const auto actual=(std::size_t(y)*canvas*fine_scale+x)*4;
                            const auto expected=(std::size_t(y)*canvas*fine_scale+x+shift)*4;
                            require(std::equal(current.begin()+actual,current.begin()+actual+4,start.begin()+expected),
                                "Mode 2 horizontal table interpolation changed source ink or wrap direction");
                        }
                    previous=current;
                }
                // Endpoint, repeated pose and camera cuts retain the native
                // descriptor and must not carry any intermediate H offset.
                fine_options.scroll_alpha=1;
                compositor.draw(moved,current,fine_options);
                fine_options.scroll_generation=0;
                compositor.draw(moved,start,fine_options);
                require(current==start,"Mode 2 horizontal table endpoint changed native source ink");
            }
            word(scene,0x1000+(row/8)*32,0x2000U|700U);
            word(scene,0x1000+10,0x2000U|700U);
            compositor.draw(scene,wide,options);
            const auto artwork=(std::size_t(row*scale)*canvas*scale+origin*scale)*4;
            require(wide[artwork]==255 && wide[artwork+1]==0 && wide[artwork+2]==0,
                "Scenery continuation replaced artwork over a horizontal guard");
            const auto top_artwork=(origin+80U)*scale*4;
            require(wide[top_artwork]==255 && wide[top_artwork+1]==0 && wide[top_artwork+2]==0,
                "Scenery continuation replaced artwork over a top guard");
            // Blank surrounds are low priority; the model bitmap is high.
            // Geometry must keep the bitmap's priority through every join.
            for(unsigned sample_y:{0U,15U,16U,row,207U,208U,223U})
                for(unsigned x=0;x<canvas;++x)for(unsigned dy=0;dy<scale;++dy)
                    for(unsigned dx=0;dx<scale;++dx) {
                        const auto i=std::size_t(sample_y*scale+dy)*canvas*scale+x*scale+dx;
                        world.pixels()[i]=3;world.mark_written(i);
                        world_rgba[i*4]=world_rgba[i*4+1]=world_rgba[i*4+3]=255;
                    }
            compositor.draw(scene,wide,options);
            for(unsigned sample_y:{0U,15U,16U,row,207U,208U,223U})
                for(unsigned x:{0U,origin-1,origin+8,origin+15,origin+16,origin+239,
                        origin+240,origin+255,origin+256,canvas-1}) {
                    const auto actual=(std::size_t(sample_y*scale)*canvas*scale+x*scale)*4;
                    require(wide[actual]==255 && wide[actual+1]==255 && wide[actual+2]==0,
                        "Host model changed priority at a source bitmap guard or viewport join");
                }
            require(wide[artwork]==255 && wide[artwork+1]==0 && wide[artwork+2]==0
                && wide[top_artwork]==255 && wide[top_artwork+1]==0 && wide[top_artwork+2]==0,
                "Host model replaced arbitrary artwork in the bitmap surround");
            for(unsigned radio:{35U,139U,151U}) {
                auto dialog=options;dialog.radio_y=radio;dialog.replace_bitmap=true;
                const auto y=16+radio+4;
                for(unsigned x:{32U,33U,64U,65U,68U,178U,179U}) {
                    const auto i=(std::size_t(y*scale)*canvas+origin+16+x)*scale;
                    world.pixels()[i]=3;world.mark_written(i);
                    world_rgba[i*4]=world_rgba[i*4+1]=world_rgba[i*4+3]=255;
                }
                compositor.draw(scene,wide,dialog);
                for(unsigned x:{33U,64U,68U,178U}) {
                    const auto i=(std::size_t(y*scale)*canvas+origin+16+x)*scale*4;
                    require(wide[i]==255 && wide[i+1]==255,"Absent radio panel froze native geometry");
                }
                auto speaking=scene;
                const auto paint=[&](unsigned x,unsigned y,unsigned ink) {
                    const unsigned addr=0x8000+(x/8*24+y/8)*32+(y%8)*2;
                    for(unsigned bit=0;bit<4;++bit) {
                        auto& byte=speaking.vram[addr+bit%2+bit/2*16];
                        const unsigned mask=1U<<(7-x%8);
                        byte=static_cast<std::uint8_t>((byte&~mask)|((ink&(1U<<bit))?mask:0U));
                    }
                };
                const auto check_radio_lag=[&] {
                    // Live message state can clear while the displayed
                    // bitmap still contains an opening or closing panel.
                    for(unsigned hint:{0U,35U,139U,151U})if(hint!=radio) {
                        auto lagged_options=dialog;lagged_options.radio_y=hint;
                        std::vector<std::uint8_t> lagged;
                        compositor.draw(speaking,lagged,lagged_options);
                        require(lagged==wide,"Live WRAM radio position hid still-displayed portrait or text artwork");
                    }
                };
                for(unsigned yy=radio;yy<radio+40;++yy)
                    for(unsigned xx=33;xx<=64;++xx)paint(xx,yy,13);
                const auto face_sample=(std::size_t(y*scale)*canvas+origin+16+48)*scale;
                world.pixels()[face_sample]=3;world.mark_written(face_sample);
                world_rgba[face_sample*4]=world_rgba[face_sample*4+1]=world_rgba[face_sample*4+3]=255;
                compositor.draw(speaking,wide,dialog);
                require(wide[face_sample*4]==255 && wide[face_sample*4+1]==255,
                    "Solid wall matched a radio portrait after the message ended");
                for(unsigned h:{2U,10U,24U,40U}) {
                    speaking=scene;
                    const unsigned top=radio+20-h/2;
                    for(unsigned sy=0;sy<h;++sy) {
                        for(unsigned sx=33;sx<=64;++sx) {
                            const bool edge=sx==33 || sx==64;
                            const bool cap=sy==0 || sy+1==h;
                            if(h>2 && edge && cap)continue;
                            paint(sx,top+sy,h==2?(edge?12:13):(edge || cap?13:9));
                        }
                    }
                    const auto sample=[&](unsigned sx,unsigned sy) {
                        return (std::size_t((16+sy)*scale)*canvas+origin+16+sx)*scale;
                    };
                    for(unsigned sy=radio;sy<radio+40;++sy)for(unsigned sx:{33U,48U,64U}) {
                        const auto i=sample(sx,sy);
                        world.pixels()[i]=3;world.mark_written(i);
                        world_rgba[i*4]=world_rgba[i*4+1]=world_rgba[i*4+3]=255;
                    }
                    compositor.draw(speaking,wide,dialog);
                    check_radio_lag();
                    for(unsigned sy=radio;sy<radio+40;++sy)for(unsigned sx:{33U,48U,64U}) {
                        const auto i=sample(sx,sy)*4;
                        const bool corner=h>2 && sx!=48 && (sy==top || sy==top+h-1);
                        const bool face=sy>=top && sy<top+h && !corner;
                        require((wide[i]==255 && wide[i+1]==255)==!face,
                            "Animated portrait lost a row or covered surrounding geometry");
                    }
                }
                speaking=scene;
                for(unsigned yy=radio+1;yy<radio+39;++yy)
                    for(unsigned xx:{33U,64U})paint(xx,yy,13);
                for(unsigned xx:{34U,63U}) {
                    for(unsigned yy:{0U,1U,38U,39U})paint(xx,radio+yy,13);
                    paint(xx,radio+2,9);
                }
                for(unsigned xx=69;xx<177;++xx) {
                    paint(xx,radio-1,14);paint(xx,radio+39,14);
                }
                // MMESSAGE's right line is x178, while Mset_kado clears
                // x177 at the caps. Keep the notch and the outer line.
                paint(177,radio-1,0);paint(177,radio+39,0);
                paint(178,radio-1,14);paint(178,radio+39,14);
                paint(69,radio,14);paint(177,radio+38,14);
                // Solid white tunnel geometry immediately above the rule.
                for(unsigned xx=68;xx<=178;++xx)paint(xx,radio-2,14);
                const auto wall=(std::size_t((16+radio-2)*scale)*canvas+origin+16+100)*scale;
                world.pixels()[wall]=3;world.mark_written(wall);
                world_rgba[wall*4]=world_rgba[wall*4+1]=world_rgba[wall*4+3]=255;
                for(unsigned yy=radio;yy<radio+39;++yy)
                    for(unsigned xx:{68U,178U})paint(xx,yy,14);
                // The cap notches must reveal a covered host sample, rather
                // than the unrelated scrolling scenery behind an empty one.
                for(unsigned sy:{radio-1,radio+39})for(unsigned sx:{68U,69U,176U,177U,178U,179U}) {
                    const auto i=(std::size_t((16+sy)*scale)*canvas+origin+16+sx)*scale;
                    world.pixels()[i]=3;world.mark_written(i);
                    world_rgba[i*4]=world_rgba[i*4+1]=world_rgba[i*4+3]=255;
                }
                compositor.draw(speaking,wide,dialog);
                check_radio_lag();
                require(wide[wall*4]==255 && wide[wall*4+1]==255,
                    "White tunnel wall was mistaken for a continuation of the text box");
                for(unsigned sy:{radio-1,radio+39})for(unsigned sx:{68U,69U,176U,177U,178U,179U}) {
                    const auto i=(std::size_t((16+sy)*scale)*canvas+origin+16+sx)*scale*4;
                    const bool border=(sx>=69 && sx<177) || sx==178;
                    require((wide[i]==255 && wide[i+1]==255 && wide[i+2]==0)==!border,
                        "Radio cap lost its source notch or right vertical edge");
                }
                for(unsigned x:{32U,33U,64U,65U,68U,178U,179U}) {
                    const auto i=(std::size_t(y*scale)*canvas+origin+16+x)*scale*4;
                    const bool artwork=(x>=33 && x<65) || (x>=68 && x<=178);
                    require((wide[i]==255 && wide[i+1]==255 && wide[i+2]==0)==!artwork,
                        "Radio artwork hid animated geometry outside its bounds or lost priority");
                }
                for(unsigned sy:{radio-1,radio+39}) {
                    paint(177,sy,14);paint(178,sy,0);
                }
                compositor.draw(speaking,wide,dialog);
                for(unsigned sy:{radio-1,radio+39})for(unsigned sx:{69U,176U,177U,178U}) {
                    const auto i=(std::size_t((16+sy)*scale)*canvas+origin+16+sx)*scale*4;
                    require((wide[i]==255 && wide[i+1]==255 && wide[i+2]==0)==(sx==178),
                        "Post-title transmission lost its panel or covered the outer notch");
                }
            }
            std::fill_n(world.write_coverage_data(),world.pixels().size(),std::uint8_t{0});
            auto late=std::vector<std::uint8_t>(world.pixels().size());
            const auto center=(std::size_t(row*scale)*canvas+origin+128U)*scale;
            late[center]=1;
            options.late_model_pixels=late;options.resident_models=true;options.replace_bitmap=true;
            compositor.draw(scene,wide,options);
            const auto priority=compositor.indexed_frame().write_coverage();
            require(priority[center] && !priority[center+1] && priority[artwork/4] &&
                !priority[std::size_t(row*scale)*canvas*scale],
                "GPU geometry must respect late bitmap artwork and source plane order");
            auto palette=render::decode_bgr555_palette(scene.cgram);
            wide[center*4]=74;wide[center*4+1]=18;wide[center*4+2]=152;
            require(compositor.prepare_gpu_palette(wide,palette),"GPU palette rejected a free OBJ ink");
            const auto blended=palette[compositor.indexed_frame().pixels()[center]];
            require(blended.r==74 && blended.g==18 && blended.b==152 && palette[2].r==255,
                "GPU palette lost a blended pixel or replaced model inks");
            // The direct GPU path receives only uniform cartridge pixels.
            options.late_model_pixels={};
            // Fully covered software geometry is an independent oracle for
            // resident geometry's foreground mask, including both margins,
            // source guards and arbitrary artwork above the bitmap pass.
            world.enable_layer_tags(true);
            std::fill(world.layer_tags().begin(),world.layer_tags().end(),
                static_cast<std::uint8_t>(render::PixelLayer::world_geometry));
            std::fill_n(world.write_coverage_data(),world.pixels().size(),std::uint8_t{1});
            options.resident_models=false;
            compositor.draw(scene,wide,options);
            const auto software_tags=compositor.indexed_frame().layer_tags();
            std::fill_n(world.write_coverage_data(),world.pixels().size(),std::uint8_t{0});
            options.resident_models=true;
            compositor.draw(scene,wide,options);
            const auto resident_mask=compositor.indexed_frame().write_coverage();
            for(std::size_t i=0;i<resident_mask.size();++i)
                require(bool(resident_mask[i])==(software_tags[i]!=static_cast<std::uint8_t>(render::PixelLayer::world_geometry)),
                    "Resident geometry foreground differs from software priority traversal");
            auto indexed_scene=scene;
            indexed_scene.cgram[3]=1023;
            compositor.draw(indexed_scene,wide,options);
            const auto expected=wide;
            const auto coverage=compositor.indexed_frame().write_coverage();
            std::vector<std::uint8_t> mask(coverage.begin(),coverage.end());
            options.world_rgba={};
            compositor.draw(indexed_scene,wide,options);
            require(wide==expected && std::equal(mask.begin(),mask.end(),
                compositor.indexed_frame().write_coverage().begin()),
                "Native ink expansion changed scaled colour or GPU coverage");
            auto reference_palette=render::decode_bgr555_palette(indexed_scene.cgram);
            auto compact_palette=reference_palette;
            const bool mapped=compositor.prepare_gpu_palette(wide,reference_palette);
            const auto indices=compositor.indexed_frame().pixels();
            require(mapped && compositor.draw_resident(indexed_scene,options,compact_palette)
                && std::equal(compact_palette.begin(),compact_palette.end(),reference_palette.begin(),
                    [](auto a,auto b){return a.r==b.r && a.g==b.g && a.b==b.b && a.a==b.a;})
                && indices==compositor.indexed_frame().pixels()
                && std::equal(mask.begin(),mask.end(),compositor.indexed_frame().write_coverage().begin()),
                "Compact GPU artwork changed the uploaded palette, pixels or coverage");
            {
                auto border=indexed_scene;
                border.source_raster_enabled=true;
                for(unsigned y=0;y<224;++y) {
                    auto& line=border.source_raster[y];
                    line.display=y<14 || y>=208?128:15;line.main=3;
                }
                for(bool retired:{false,true}) {
                    auto candidate=border;
                    candidate.cgram[0]=candidate.cgram[2]=32767;
                    if(retired)for(unsigned tile=0;tile<1024;++tile)
                        word(candidate,0x1000+tile,0x2000U|700U);
                    compositor.draw(candidate,wide,options);
                    const auto mask=compositor.indexed_frame().write_coverage();
                    for(unsigned y=14*scale;y<16*scale;++y)for(unsigned x=0;x<canvas*scale;++x) {
                        const auto k=std::size_t(y)*canvas*scale+x;
                        require(mask[k] && !wide[k*4] && !wide[k*4+1] && !wide[k*4+2],
                            "Unblank or a retired tilemap exposed a stale white row above the playfield");
                    }
                    if(retired) {
                        const auto k=std::size_t(16*scale)*canvas*scale;
                        require(wide[k*4]==255 && wide[k*4+1]==255 && wide[k*4+2]==255,
                            "Top guard suppression extended into the visible source picture");
                    }
                }
            }
            {
                auto wipe=indexed_scene;
                wipe.source_raster_enabled=true;
                for(unsigned y=0;y<224;++y) {
                    auto& line=wipe.source_raster[y];
                    line.display=15;line.main=3;line.main_window=3;
                    line.window_select[0]=0x22;
                    line.window_edges={0,std::uint8_t(y==row?255:0),1,0};
                }
                compositor.draw(wipe,wide,options);
                const auto covers=compositor.indexed_frame().write_coverage();
                for(unsigned x:{0U,origin-1,origin+256,canvas-1}) {
                    const auto k=(row*scale*canvas+x)*scale;
                    require(covers[k] && !wide[k*4] && !wide[k*4+1] && !wide[k*4+2],
                        "A widescreen model escaped a closed wipe stripe");
                }
                // WIPEGAME.ASM uses two inverted windows (0xff), with
                // alternating eight-row bands. Empty windows close a band;
                // full-width windows open it. Check both compositing paths,
                // including the model-only margin fallback.
                for(unsigned y=0;y<224;++y) {
                    auto& line=wipe.source_raster[y];
                    line.window_select[0]=0xff;
                    line.window_edges=(y&8U)?std::array<std::uint8_t,4>{0,255,0,255}
                        :std::array<std::uint8_t,4>{128,127,128,127};
                }
                for(bool extend:{false,true})for(bool resident:{false,true}) {
                    auto wipe_options=options;
                    wipe_options.extend_bitmap_horizontal=extend;
                    wipe_options.resident_models=resident;
                    wipe_options.world_rgba=resident?std::span<const std::uint8_t>{}
                        :std::span<const std::uint8_t>{world_rgba};
                    std::fill_n(world.write_coverage_data(),world.pixels().size(),std::uint8_t(!resident));
                    compositor.draw(wipe,wide,wipe_options);
                    const auto mask=compositor.indexed_frame().write_coverage();
                    const auto tags=compositor.indexed_frame().layer_tags();
                    for(unsigned y:{row,row+8})for(unsigned x:{0U,origin-1,origin+128,origin+256,canvas-1}) {
                        const auto k=(std::size_t(y*scale)*canvas+x)*scale;
                        const bool closed=!(y&8U);
                        if(closed)require(mask[k] && !wide[k*4] && !wide[k*4+1] && !wide[k*4+2],
                            "Source inverse-window stripe exposed margin geometry");
                        else require(resident?!mask[k]:tags[k]==static_cast<std::uint8_t>(render::PixelLayer::world_geometry),
                            "Source stripe failed to reopen margin geometry");
                    }
                    auto retired=wipe;
                    for(auto& line:retired.source_raster)line.main=0;
                    compositor.draw(retired,wide,wipe_options);
                    const auto retired_mask=compositor.indexed_frame().write_coverage();
                    for(unsigned x:{0U,origin-1,origin+256,canvas-1}) {
                        const auto k=(std::size_t((row+8)*scale)*canvas+x)*scale;
                        require(retired_mask[k] && !wide[k*4] && !wide[k*4+1] && !wide[k*4+2],
                            "Retired bitmap plane exposed margin geometry");
                    }
                }
                // At campaign slice 15309, the wipe left {2,255} on row
                // 16, then {0,255} on row 17. Clamping margin samples to
                // source x=0 turned that two-pixel guard tail into a long
                // black top line. Scale only WIPEGAME's moving endpoints
                // across the opened picture, including both travel directions.
                for(const auto edges:{std::array<std::uint8_t,2>{2,255},
                        std::array<std::uint8_t,2>{0,248},std::array<std::uint8_t,2>{72,255},
                        std::array<std::uint8_t,2>{0,183},std::array<std::uint8_t,2>{128,127},
                        std::array<std::uint8_t,2>{16,239}})
                    for(bool resident:{false,true})for(bool white_flash:{false,true}) {
                    auto stripe=wipe;
                    stripe.cgram[0]=white_flash?32767:0;
                    for(auto& line:stripe.source_raster) {
                        line.main_window=31;line.sub=3;line.colour_window=2;line.colour_math=0x50;
                        line.window_select={255,255,15};line.window_edges={0,255,0,255};
                    }
                    stripe.source_raster[16].window_edges={edges[0],edges[1],edges[0],edges[1]};
                    auto stripe_options=options;
                    stripe_options.resident_models=resident;
                    stripe_options.world_rgba=resident?std::span<const std::uint8_t>{}
                        :std::span<const std::uint8_t>{world_rgba};
                    std::fill_n(world.write_coverage_data(),world.pixels().size(),std::uint8_t(!resident));
                    compositor.draw(stripe,wide,stripe_options);
                    const auto mask=compositor.indexed_frame().write_coverage();
                    const auto tags=compositor.indexed_frame().layer_tags();
                    for(unsigned x=0;x<canvas;++x) {
                        const auto k=(std::size_t(16*scale)*canvas+x)*scale;
                        // A normal 16..239 guard keeps native coordinates.
                        const auto wx=edges==std::array<std::uint8_t,2>{16,239}
                            ?unsigned(std::clamp(int(x)-int(origin),0,255)):16U+x*224U/canvas;
                        const bool closed=wx<edges[0] || wx>edges[1];
                        if(closed)require(mask[k] && wide[k*4]==(white_flash?255:0)
                            && wide[k*4+1]==wide[k*4] && wide[k*4+2]==wide[k*4],
                            "A moving stripe or normal guard exposed margin geometry");
                        else require(resident?!mask[k]:tags[k]==static_cast<std::uint8_t>(render::PixelLayer::world_geometry),
                            "A source wipe endpoint left a scanline across the wide picture");
                    }
                }
                std::fill_n(world.write_coverage_data(),world.pixels().size(),std::uint8_t{0});
            }
            {
                auto transition=indexed_scene;
                transition.main_screen=0;
                auto colours=render::decode_bgr555_palette(transition.cgram);
                require(compositor.draw_resident(transition,options,colours),
                    "Retired model plane forced a GPU readback");
                const auto opaque=compositor.indexed_frame().write_coverage();
                require(std::all_of(opaque.begin(),opaque.end(),[](auto v){return v!=0;}),
                    "Retired model plane exposed stale geometry");
            }
            {
                auto battle=indexed_scene;
                battle.main_screen|=16;
                battle.oam[0]=206;battle.oam[1]=173;battle.oam[2]=148;
                render::Starfox2HudLayout layout;
                simulation::Starfox2SceneFrame charge;
                charge.screen=screen;charge.bitmap_layers_valid=true;
                charge.native_pixels.resize(224*192);
                auto moved=options;moved.hud=&layout;moved.charge_source=&charge;
                const auto& out=compositor.indexed_frame();
                // Peppy/Slippy, Fox/Falco and Miyu/Fay use different source
                // widths. Every source pixel must leave the model plane.
                for(unsigned left:{198U,208U,223U}) {
                    std::fill(charge.native_pixels.begin(),charge.native_pixels.end(),0);
                    for(unsigned y=168;y<176;++y)for(unsigned x=left;x<240;++x)
                        if(render::starfox2_charge_pixel(x,y,left))charge.native_pixels[(y-16)*224+x-16]=10;
                    for(bool at_left_edge:{false,true}) {
                        layout.offsets[3].x=at_left_edge?-int(canvas):0;
                        const auto d=layout.destination(3,canvas);
                        require(render::starfox2_charge_left(charge)==left
                            && render::starfox2_move_charge(charge,battle,layout,canvas),"Missed pilot-dependent battle charge bar");
                        compositor.draw(battle,wide,moved);
                        for(unsigned y=168;y<176;++y)for(unsigned x=left;x<240;++x) {
                            if(!render::starfox2_charge_pixel(x,y,left))continue;
                            const int dest_x=d.x+int(x)-206,dest_y=d.y+int(y)-157;
                            require(dest_x>=0 && dest_x<int(canvas),"Left HUD clamp clipped the pilot's charge frame");
                            const auto old=(std::size_t(y*scale)*canvas+origin+x)*scale;
                            const auto dest=(std::size_t(dest_y*scale)*canvas+dest_x)*scale;
                            require(!out.write_coverage()[old],"Old charge bar punched a hole in a beam");
                            require(out.write_coverage()[dest] && out.pixels()[dest]==10,"Detached charge bar lost its HUD anchor");
                        }
                    }
                }
                layout.offsets[3].x=0;
                // Half-add radar over the model plane, including the moved
                // widescreen location. The backing artwork still supplies
                // the colour when no GPU model covers this pixel.
                battle.source_raster_enabled=true;
                for(auto& scan:battle.source_raster) {
                    scan.display=15;scan.main=19;scan.sub=7;
                    scan.colour_window=2;scan.colour_math=0x50;
                }
                battle.object_select=0;
                battle.oam[4]=208;battle.oam[5]=32;battle.oam[6]=1;battle.oam[7]=0x38;
                battle.cgram[193]=31<<5;
                for(unsigned y=0;y<8;++y)battle.vram[32+2*y]=255;
                moved.blend_model_under_hud=true;
                auto colours=render::decode_bgr555_palette(battle.cgram);
                const auto radar=32U*canvas+layout.destination(1,canvas).x+8;
                const auto stored=(32U*canvas*scale+layout.destination(1,canvas).x+8)*scale;
                require(compositor.draw_resident(battle,moved,colours)
                    && compositor.model_colour_math().size()==canvas*224
                    && compositor.model_colour_math()[radar]==((15U<<19)|(1U<<17)|(1U<<15)|(31U<<5))
                    && !out.write_coverage()[stored],"Radar lost resident geometry under half-add OBJ");
                battle.source_raster[32].colour_math=0;
                require(compositor.draw_resident(battle,moved,colours)
                    && compositor.model_colour_math()[radar]==(15U<<19)
                    && out.write_coverage()[stored],"Opaque radar exposed a model or retained old blend data");
            }
            {
                auto credits=indexed_scene;
                word(credits,0x1000+(row/8)*32,tiles[(row/8)*32]);
                // The native bitmap can remain 192 high during credits;
                // FRIENDS.ASM clears the top for its shape-name label.
                for(unsigned y=0;y<8;++y)credits.vram[0x8000+3*32+y*2+1]=255;
                std::vector<std::uint8_t> captured(screen.width*screen.visible_height);
                for(unsigned y=24;y<32;++y)for(unsigned x=0;x<8;++x)captured[y*screen.width+x]=2;
                auto credit_options=options;
                // The prior transfer still contains a face at local (112,64).
                // Its tile must not cover the newer pose in the model band.
                const auto stale=(112/8*24+64/8)*32;
                credits.vram[0x8000+stale+1]=255;
                credit_options.replace_bitmap=true;
                credit_options.credits=true;credit_options.reference_bitmap_pixels=captured;
                compositor.draw(credits,wide,credit_options);
                const auto coverage=compositor.indexed_frame().write_coverage();
                for(unsigned y:{54U,59U,63U})for(unsigned x:{0U,origin-1,origin,origin+255,canvas-1}) {
                    const auto k=(std::size_t(y*scale)*canvas+x)*scale;
                    require(coverage[k] && (wide[k*4+1] || wide[k*4+2]),
                        "Credits sky stopped at the old viewport above the model area");
                }
                for(unsigned y:{0U,15U,40U,63U,166U,207U,223U})
                    for(unsigned x:{0U,origin-1,origin+8,origin+128,origin+247,origin+256,canvas-1}) {
                        const auto k=(std::size_t(y*scale)*canvas+x)*scale;
                        require(coverage[k],"A credits model escaped into native text or letterbox rows");
                    }
                for(unsigned x:{0U,origin-1,origin+128,origin+256,canvas-1}) {
                    const auto k=(std::size_t(80U*scale)*canvas+x)*scale;
                    require(!coverage[k],"Credits letterboxing masked the model area");
                }
                const auto text=(std::size_t(40U*scale)*canvas+origin+16U)*scale;
                require(coverage[text] && wide[text*4]==255 && !wide[text*4+1] && !wide[text*4+2],
                    "Credits text already present in model capture disappeared behind resident geometry");
            }
            // Evaluate the exported GPU descriptor independently against the
            // existing software PPU path. Geometry fills every subpixel, so
            // source priority, artwork and windows choose the tested owners.
            std::fill(world.pixels().begin(),world.pixels().end(),std::uint8_t{3});
            for(std::size_t i=0;i<world.pixels().size();++i) {
                world_rgba[i*4]=world_rgba[i*4+1]=world_rgba[i*4+3]=255;
                world_rgba[i*4+2]=0;
            }
            {
                auto blast=scene;
                blast.source_raster_enabled=true;
                for(int y=0;y<224;++y) {
                    auto& l=blast.source_raster[y];
                    l.display=15;l.main=3;l.colour_math=3;l.fixed_colour=31<<10;
                    l.colour_window=0x10;l.window_select[2]=0x20;
                    const int half=int(std::round(std::sqrt(128*128-(y-112)*(y-112))));
                    l.window_edges={std::uint8_t(std::max(16,128-half)),std::uint8_t(std::min(239,128+half)),1,0};
                }
                const simulation::Starfox2ColourWindowCircle raw{1,0,128,112,128};
                auto shown=raw;shown.radius=136;
                auto spec=options;
                spec.source_colour_windows={&raw,1};spec.colour_windows={&shown,1};
                spec.fixed_model_math=true;spec.resident_models=true;spec.world_rgba={};
                auto colours=render::decode_bgr555_palette(blast.cgram);
                require(compositor.draw_resident(blast,spec,colours),"Circle GPU composition failed");
                const auto lit=[&](int x,int y){return (compositor.model_colour_math()[y*canvas+origin+x]&32768U)!=0;};
                require(!lit(-40,112) && lit(-5,112) && lit(261,112) && !lit(295,112)
                    && !lit(-5,40) && lit(20,40),"Circle became a stripe or clipped at a viewport edge");
                spec.resident_models=false;spec.world_rgba=world_rgba;
                compositor.draw(blast,wide,spec);
                const auto blue=[&](int x){return wide[((112*scale*canvas+origin+x)*scale)*4+2];};
                require(blue(-40)!=blue(-5) && blue(-5)==blue(261),"Software flash did not follow GPU mask");
                // The next Super FX job can be one expansion step ahead of HDMA.
                auto next=raw;next.radius+=12;
                spec.source_colour_windows={&next,1};spec.colour_windows={&next,1};
                spec.resident_models=true;spec.world_rgba={};
                require(compositor.draw_resident(blast,spec,colours) && !lit(-20,112)
                    && lit(8,112) && !lit(8,40) && !lit(270,112),
                    "Delayed HDMA circle became a horizontal band");
                // The late intro blast has one edge pinned for the entire
                // transfer. Mirror it to check both widescreen extensions.
                blast.cgram[18]=blast.cgram[17]; // No pre-existing blue in the alternating sky tiles.
                for(int cx:{158,97}) {
                    spec.source_colour_windows={&next,1};spec.colour_windows={&next,1};
                    for(int y=0;y<224;++y) {
                        const int dx=int(std::round(std::sqrt(153*153-(y-91)*(y-91))));
                        blast.source_raster[y].window_edges={std::uint8_t(std::max(16,cx-dx)),
                            std::uint8_t(std::min(239,cx+dx)),1,0};
                    }
                    next={1,1234,std::int16_t(cx==158?165:90),89,170};
                    spec.resident_models=true;spec.world_rgba={};
                    require(compositor.draw_resident(blast,spec,colours),"One-sided resident flash failed");
                    for(int y=16;y<208;++y)for(int x=-72;x<328;++x) {
                        const int d2=(x-cx)*(x-cx)+(y-91)*(y-91);
                        if(d2<150*150 || d2>156*156)
                            require(lit(x,y)==(d2<153*153),"One-sided blast lost its curved boundary");
                    }
                    spec.resident_models=false;spec.world_rgba=world_rgba;
                    compositor.draw(blast,wide,spec);
                    require(blue(cx-145)==blue(cx+145) && blue(cx-145)!=blue(cx-165)
                        && blue(cx-165)==blue(cx+165),"One-sided software flash clipped or filled a row");
                    // The queued job now reaches the screen after its owner has expired.
                    for(int y=0;y<224;++y) {
                        const int dx=int(std::round(std::sqrt(170*170-(y-89)*(y-89))));
                        blast.source_raster[y].window_edges={std::uint8_t(std::max(16,next.center_x-dx)),
                            std::uint8_t(std::min(239,next.center_x+dx)),1,0};
                    }
                    next.source_key=0;next.source_cycles=0;
                    spec.resident_models=true;spec.world_rgba={};
                    const int dir=cx>128?-1:1;
                    require(compositor.draw_resident(blast,spec,colours)
                        && lit(next.center_x+dir*165,89) && !lit(next.center_x+dir*175,89)
                        && !lit(next.center_x+dir*165,200),"Last HDMA table lost its original geometry");
                }
                // MCIRCLE writes 200..100 on every row outside the old
                // picture. A live blast can be wholly in a widescreen wing.
                for(int cx:{-38,294}) {
                    for(auto& line:blast.source_raster)line.window_edges={200,100,1,0};
                    next={1,4567,std::int16_t(cx),112,24};
                    spec.source_colour_windows={&next,1};spec.colour_windows={&next,1};
                    spec.resident_models=true;spec.world_rgba={};
                    require(compositor.draw_resident(blast,spec,colours) && lit(cx,112)
                        && lit(cx+20,112) && !lit(cx-28,112) && !lit(cx,140) && !lit(128,112),
                        "Live colour window vanished entirely beyond the original playfield");
                    spec.resident_models=false;spec.world_rgba=world_rgba;
                    compositor.draw(blast,wide,spec);
                    require(blue(cx)!=blue(cx-28),"Software lost an exterior explosion");
                    spec.resident_models=true;spec.world_rgba={};
                    next.source_cycles=0;
                    require(compositor.draw_resident(blast,spec,colours) && !lit(cx,112),
                        "Retired HDMA circle resurfaced outside the playfield");
                    next.source_cycles=4567;
                    for(auto& line:blast.source_raster)line.window_edges={1,0,1,0};
                    require(compositor.draw_resident(blast,spec,colours) && !lit(cx,112),
                        "A disabled colour transfer revived a margin flash");
                }
            }
            for(unsigned profile=0;profile<5;++profile) {
                auto flash_scene=scene;flash_scene.source_raster_enabled=true;
                const auto level=[profile](unsigned y){return y==223?0U:profile==4?13U:15U;};
                for(unsigned y=0;y<224;++y) {
                    simulation::SourceRasterLine flash;flash.display=y==223?0x80:level(y);flash.main=3;
                    flash.colour_math=std::uint8_t(3U|((profile&1U)?64U:0U)|((y&1U)?128U:0U));
                    flash.fixed_colour=std::uint16_t((profile*3U+7U)|((profile*2U+5U)<<5U)|((profile+4U)<<10U));
                    flash.colour_window=profile==3?0x20:0x10;
                    flash.window_select[2]=std::uint8_t(profile==0?0x20:profile==1?0x30:profile==2?0xa0:0x80);
                    flash.window_edges=profile==0?std::array<std::uint8_t,4>{16,239,0,0}
                        :profile==1?std::array<std::uint8_t,4>{200,100,0,0}
                        :profile==2?std::array<std::uint8_t,4>{64,159,96,191}
                        :std::array<std::uint8_t,4>{0,0,100,100};
                    flash.object_window_logic=std::uint8_t((y%4U)<<2U);
                    flash_scene.source_raster[y]=flash;
                }
                options.world_rgba=world_rgba;options.resident_models=false;
                std::fill_n(world.write_coverage_data(),world.pixels().size(),std::uint8_t{1});
                compositor.draw(flash_scene,wide,options);
                const auto software=wide;
                const auto owners=compositor.indexed_frame().layer_tags();
                options.world_rgba={};options.resident_models=true;options.fixed_model_math=true;
                std::fill_n(world.write_coverage_data(),world.pixels().size(),std::uint8_t{0});
                auto flash_palette=render::decode_bgr555_palette(flash_scene.cgram);
                require(compositor.draw_resident(flash_scene,options,flash_palette),"Fixed flash resident composition rejected");
                const auto descriptors=compositor.model_colour_math();
                require(descriptors.size()==canvas*224U,"Fixed flash descriptor extent is not the logical canvas");
                unsigned tested{};
                for(unsigned y=0;y<224;++y)for(unsigned x=0;x<canvas;++x) {
                    const auto descriptor=descriptors[y*canvas+x];
                    require((descriptor>>23U)==0 && ((descriptor>>19U)&15U)==level(y),
                        "Fixed flash descriptor reserved bits or forced-blank brightness changed");
                    for(unsigned dy=0;dy<scale;++dy)for(unsigned dx=0;dx<scale;++dx) {
                        const auto i=std::size_t(y*scale+dy)*canvas*scale+x*scale+dx;
                        if(owners[i]!=static_cast<std::uint8_t>(render::PixelLayer::world_geometry))continue;
                        ++tested;
                        for(unsigned c=0;c<3;++c) {
                            const bool math=descriptor&(1U<<15U),clip=descriptor&(1U<<18U);
                            int value=clip?0:int(world_rgba[i*4+c]>>3U);
                            if(math) {
                                const int fixed=(descriptor>>(c*5U))&31U;
                                value=(descriptor&(1U<<16U))?value-fixed:value+fixed;
                                if(descriptor&(1U<<17U))value=std::max(0,value)>>1;
                                value=std::clamp(value,0,31);
                            }
                            const unsigned expanded=!math && !clip?world_rgba[i*4+c]
                                :((unsigned(value)<<3U)|(unsigned(value)>>2U));
                            require(software[i*4+c]==expanded*((descriptor>>19U)&15U)/15U,
                                "Fixed flash descriptor differs from source five-bit colour math");
                        }
                    }
                }
                require(tested!=0,"Fixed flash descriptor test exercised no geometry");
                compositor.draw(flash_scene,wide,options);
                require(compositor.model_colour_math().empty(),"Ordinary draw retained stale model colour descriptors");
                flash_scene.source_raster[8].colour_window|=2;
                require(!compositor.draw_resident(flash_scene,options,flash_palette)
                    && compositor.model_colour_math().empty(),"Unsupported subscreen flash retained resident descriptors");
            }
            options.fixed_model_math=false;
            options.world_rgba=world_rgba;
            options.resident_models=false;options.replace_bitmap=false;
            options.extend_bitmap_horizontal=false;compositor.draw(scene,wide,options);
            const auto margin=std::size_t(row*scale)*canvas*scale*4;
            require(wide[margin]==0 && wide[margin+1]==0 && wide[margin+2]==0,
                "Scenery extension survived after widescreen was disabled");
        }

        // Independently reproduce source tile addressing for a scrolled,
        // flipped bitmap. Verify every native foreground bit, including
        // mosaic samples, late ink mismatches and unsupported tilemap pages.
        for(unsigned block:{1U,4U}) {
            simulation::SnesPpuState scene;
            scene.background_mode=1;scene.main_screen=1;
            scene.bg1_screen_base=0x1000;scene.bg1_screen_size=3;scene.bg1_character_base=0;
            scene.mosaic=std::uint8_t(((block-1U)<<4U)|1U);scene.source_scroll_enabled=true;
            simulation::Starfox2Screen screen;
            screen.width=screen.height=screen.visible_height=32;screen.x1=screen.y1=2;
            screen.palette1=0xe000;screen.blank_character=16;
            const auto tiles=simulation::starfox2_screen_tilemap(screen);
            for(unsigned entry=0;entry<4096;++entry)
                word(scene,0x1000+entry,entry<tiles.size()?tiles[entry]:16U);
            word(scene,0x1000,17); // Arbitrary artwork replacing an exact guard.
            for(unsigned tile=0;tile<18;++tile)for(unsigned y=0;y<8;++y)
                scene.vram[tile*32U+y*2U+1U]=255;
            std::vector<std::uint8_t> reference(32*32);
            for(unsigned y=0;y<32;++y)for(unsigned x=0;x<32;++x)
                reference[y*32+x]=(x+3U*y)%5U?2:3;
            for(unsigned y=0;y<224;++y) {
                scene.source_scroll[0][y]=std::int16_t(y%3U?-11:241);
                scene.source_scroll[1][y]=std::int16_t(y<112?-7:255);
            }
            render::Framebuffer world{800,224};world.begin_write_coverage();
            render::Starfox2FrameOptions options;
            options.bitmap_screen=&screen;options.bitmap_background=1;
            options.reference_bitmap_pixels=reference;options.world_frame=&world;
            options.source_origin_x=272;options.extend_bitmap_horizontal=true;
            options.replace_bitmap=true;options.resident_models=true;
            compositor.draw(scene,rgba,options);
            const auto coverage=compositor.indexed_frame().write_coverage();
            for(unsigned y=0;y<224;++y)for(unsigned x=0;x<256;++x) {
                const unsigned sx=unsigned(int(x-x%block)+scene.source_scroll[0][y])&511U;
                const unsigned sy=unsigned(int(y-y%block)+scene.source_scroll[1][y])&511U;
                const unsigned tx=sx/8U,ty=sy/8U;
                const unsigned entry=(tx/32U+ty/32U*2U)*1024U+ty%32U*32U+tx%32U;
                bool foreground=true;
                if(entry<tiles.size() && entry!=0) {
                    const unsigned tile=tiles[entry];
                    if(tile==16)foreground=false;
                    else {
                        const unsigned character=tile&1023U,column=character/4U,row=character%4U;
                        const unsigned px=7U-(sx&7U),py=7U-(sy&7U);
                        foreground=reference[(row*8U+py)*32U+column*8U+px]!=2;
                    }
                }
                require(bool(coverage[std::size_t(y)*800U+x+272U])==foreground,
                    "Tile classification changed scrolled/flipped mosaic or late-artwork foreground");
            }
        }

        assets::RomImage rom{std::vector<std::uint8_t>(0x8000)};
        simulation::Wdc65816 cpu{rom};cpu.set_video_sync_polling(true);
        constexpr std::array<std::uint8_t,9> brightness{8,15,8,7,127,0x80,81,0x80,0};
        cpu.write_bytes(0x7e4000,brightness);
        cpu.write8(0x4300,0);cpu.write8(0x4301,0);
        cpu.write16(0x4302,0x4000);cpu.write8(0x4304,0x7e);cpu.write8(0x420c,1);
        constexpr std::array<std::uint8_t,7> wait{0xa2,0,0x80,0xca,0xd0,0xfd,0x6b};
        cpu.write_bytes(0x7e8000,wait);
        simulation::Wdc65816Registers registers;cpu.call_long(0x7e8000,registers,200'000);
        const auto& captured=cpu.ppu_state();
        require(captured.source_raster_enabled && captured.source_raster[0].display==15
            && captured.source_raster[8].display==7 && captured.source_raster[16].display==0x80,
            "Timed HDMA brightness scanout was not captured");
        cpu.write8(0x2100,0x8f);cpu.refresh_source_video();
        require(cpu.ppu_state().source_raster[0].display==15,
            "A live IRQ forced blank overwrote the completed visible frame");
        std::cout<<"SF2 raster/brightness, windows, fixed/subscreen colour math and OAM priority passed\n";
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
