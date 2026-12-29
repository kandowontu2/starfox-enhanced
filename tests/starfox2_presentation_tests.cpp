#include "starfox/render/starfox2_presentation.hpp"
#include "starfox/render/starfox2_frame.hpp"
#include "starfox/render/packed_projection.hpp"
#include "starfox/render/emissive_model_draw.hpp"
#include "starfox/render/gpu_raster.hpp"
#include "starfox/render/gpu_scene.hpp"
#include "starfox/simulation/starfox2_session.hpp"
#include "starfox/simulation/starfox2_screen.hpp"
#include "starfox/timing/fixed_step.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {
void require(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
starfox::assets::RomImage line_rom(unsigned animation=0,bool cube=false) {
    // Two source points and one unconditional line, spanning the native edges.
    std::vector<std::uint8_t> bytes(0x20000);
    const auto offset=[](std::uint32_t p){return std::size_t(p>>16U)*0x8000U+(p&0x7fffU);};
    const auto put8=[&](std::uint32_t& p,std::uint8_t v){bytes[offset(p++)]=v;};
    const auto put16=[&](std::uint32_t& p,std::uint16_t v){put8(p,std::uint8_t(v));put8(p,std::uint8_t(v>>8U));};
    std::uint32_t p=0x8100;
    put16(p,0x8000);put8(p,1);put16(p,0x8100);put16(p,0);put8(p,0);
    for(int i=0;i<5;++i)put16(p,100);
    put16(p,0x8200);for(int i=0;i<4;++i)put16(p,0x8100);
    if(!animation) {
        p=0x018000;
        if(cube) {
            put8(p,4);put8(p,8);
            for(unsigned i=0;i<8;++i)for(unsigned axis=0;axis<3;++axis)
                put8(p,std::uint8_t((i&(1U<<axis))?64:-64));
            put8(p,12);
        } else for(const auto b:{4,2,156,0,0,100,0,0,12})put8(p,std::uint8_t(b));
    } else {
        p=0x018000;put8(p,28);put8(p,3);
        put16(p,0x0d);put16(p,0x1b);put16(p,0x31); // relative frame entries
        const auto frame=[&](std::uint32_t at,int extent,int y,bool words,unsigned count) {
            auto cursor=at;put8(cursor,words?8:4);put8(cursor,std::uint8_t(count));
            for(unsigned i=0;i<count;++i)for(int v:{i==0?-extent:extent,y,0})
                if(words)put16(cursor,std::uint16_t(v));else put8(cursor,std::uint8_t(v));
            put8(cursor,12);
        };
        frame(0x018010,100,0,false,2);
        frame(0x018020,60,20,animation==2,animation==3?3:2);
        frame(0x018038,80,-20,false,2);
        frame(0x018048,40,0,false,2); // a distinct, valid LOD stream
        p=0x8116;put16(p,0x8200);
        p=0x8200;put16(p,0x8048);put8(p,1);put16(p,0x8100);put16(p,0);put8(p,0);
        for(int i=0;i<5;++i)put16(p,100);
        put16(p,0x8200);for(int i=0;i<4;++i)put16(p,0x8200);
    }
    p=0x018100;
    if(cube) {
        for(unsigned i=0;i<8;++i)for(unsigned axis=0;axis<3;++axis)if(!(i&(1U<<axis))) {
            for(const auto b:{20,2,0,0,0,0,127,int(i),int(i|(1U<<axis))})put8(p,std::uint8_t(b));
        }
        put8(p,255);
    } else for(const auto b:{20,2,0,0,0,0,127,0,1,255})put8(p,std::uint8_t(b));
    p=0x038200;put16(p,0x3f11);
    return starfox::assets::RomImage{std::move(bytes)};
}
}
int main(int argc,char** argv) {
    using namespace starfox;
    using namespace std::chrono_literals;
    static_assert(!timing::missed_display_interval(16ms,60));
    static_assert(timing::missed_display_interval(17ms,60));
    static_assert(timing::missed_display_interval(9ms,120));
    static_assert(!timing::missed_display_interval(9ms,30));
    try {
        for(unsigned value=0;value<65536;++value) {
            const std::array<std::uint8_t,4> planes{std::uint8_t(value),std::uint8_t(value>>8),
                std::uint8_t(value*37U),std::uint8_t((value>>8)^value)};
            const auto row=simulation::starfox2_bitmap_row(planes[0],planes[1],planes[2],planes[3]);
            for(unsigned x=0;x<8;++x) {
                unsigned ink=0;
                for(unsigned p=0;p<4;++p)ink|=((planes[p]>>(7-x))&1U)<<p;
                require(row[x]==ink,"Packed SF2 bitmap row differs from scalar plane decoding");
            }
        }
        {
            // Screen midpoint of a face with a 3:1 depth ratio lies one
            // quarter of the way through the texture. Also clip both ends.
            assets::Shape ramp;
            ramp.vertices={{-32,-16,-64},{96,-48,64},{96,48,64},{-32,16,-64}};
            ramp.faces.push_back({-1,0,{0,0,-127},{0,1,2,3}});
            ramp.colour_words={0x4000};
            ramp.colour_materials={{0x4000,{}}};
            assets::TextureImage tex;
            tex.descriptor=0x4000;tex.u_mask=63;tex.v_mask=1;
            tex.coordinates={{{0,0},{60,0},{60,1},{0,1}}};
            for(int i=0;i<128;++i)tex.texels.push_back(1+(i%64)/5);
            ramp.textures.push_back(tex);
            render::RenderPose pose;pose.z=128;pose.vanish_y=112;
            pose.continuous_geometry=true;pose.subpixel_projection=true;
            render::RenderSettings settings;settings.focal_length=128;
            settings.clip_textured_faces=true;settings.backface_culling=false;
            settings.colour_index_base=0;
            // This face is wholly in front of the eye and outside the old
            // pose.z<=header.size span fallback. GPU mode must still select
            // corrected spans instead of affine native polygon interpolation.
            require(pose.z>ramp.header.size && render::starfox2_requires_texture_spans(ramp,pose),
                "Far SF2 textured face selected affine GPU model spans");
            for(unsigned width:{256U,96U})for(unsigned scale:{1U,2U,4U}) {
                pose.vanish_x=width/2;
                settings.render_scale=scale;
                render::Framebuffer frame(width,224,scale);
                render::SoftwareRenderer{settings}.draw(ramp,pose,frame,true);
                require(frame.get(width/2,112)==4,"Oblique SF2 face lost depth-correct UVs");
                render::Framebuffer recorded(width,224,scale);
                render::RasterCommands commands;commands.reset(width*scale,224*scale);
                recorded.record_to(&commands);
                render::SoftwareRenderer{settings}.draw(ramp,pose,recorded,true);
                recorded.record_to(nullptr);
                render::replay_raster_commands(commands,recorded,nullptr,false);
                require(frame.pixels()==recorded.pixels(),"SF2 texture spans diverged from direct rendering");
                // A ray caster paired with corrected spans must never paint
                // a second copy during device recovery.
                render::GpuSceneRecording scene;
                scene.reset(width*scale,224*scale);
                render::RasterCommands pending;
                pending.reset(width*scale,224*scale);
                render::GpuModelDraw caster{&ramp,pose,settings,false};
                caster.ray_geometry=caster.ray_materials=caster.ray_only=true;
                scene.append_model(pending,caster);
                scene.finish(pending);
                scene.replay(recorded,nullptr);
                require(recorded.get(width/2,112)==0,"Ray-only proxy leaked into software replay");
            }
            auto animated=ramp;
            animated.colour_materials[0].animation_frames={0x11,0x4000};
            pose.colour_frame=0;
            require(!render::starfox2_requires_texture_spans(animated,pose),"Solid material frame left the GPU model path");
            pose.colour_frame=1;
            require(render::starfox2_requires_texture_spans(animated,pose),"Animated texture frame selected affine GPU spans");
            pose.force_colour=true;
            require(!render::starfox2_requires_texture_spans(animated,pose),"Forced solid colour selected texture spans");
            pose.force_colour=false;pose.palette_override=5;
            require(!render::starfox2_requires_texture_spans(animated,pose),"Palette override selected unused texture spans");
            pose.palette_override.reset();pose.colour_frame=0;
            auto line=ramp;line.faces[0].vertex_indices={0,1};
            require(!render::starfox2_requires_texture_spans(line,pose),"Two-point face lost its GPU line path");
            line=ramp;line.faces[0].sprite=true;
            require(!render::starfox2_requires_texture_spans(line,pose),"Sprite face selected polygon texture spans");
            line=ramp;line.face_batches.push_back({0,line.faces});line.faces.clear();
            require(render::starfox2_requires_texture_spans(line,pose),"BSP-only textured polygon selected affine GPU spans");
        }
        {
            render::Starfox2ShotTracker shots;
            require(!shots.observe(true,{65527,65146,63241}),"Initial shot counted as a cut");
            require(shots.observe(true,{55,120,63531}),"Astropolis diagonal shot change blended");
            require(!shots.observe(true,{55,122,63539}),"Astropolis tracking motion treated as a cut");
            require(shots.observe(false,{4000,0,65535}),"Return to player camera blended");
            require(!shots.observe(false,{6000,0,1}),"Gameplay reset scripted camera history");
            require(!shots.observe(true,{6000,0,65535}),"Wrapped short movement caused a cut");
            render::Starfox2DisplayQueue fly;
            require(fly.delayed(4,false,true) && !fly.delayed(4,true,false)
                && fly.delayed(1,true,false) && !fly.delayed(1,false,true)
                && !fly.delayed(9,true,true),"Display delay leaked across scene types");
            simulation::Starfox2SceneFrame live;
            live.valid=true;
            // In Astropolis the new camera is staged at 12606. Its
            // corresponding sky is displayed with source job 12608.
            for(unsigned job=12603;job<=12609;++job) {
                live.generation=job;
                live.native_pixels={std::uint8_t(job)};
                const bool reset=fly.push(live,true,job==12606);
                const auto& shown=fly.displayed(live);
                require(shown.generation==std::max(12603U,job-2) &&
                    shown.native_pixels[0]==std::uint8_t(shown.generation),
                    "Fly-in mixed geometry and native ink from different jobs");
                require(reset==(job==12603 || job==12608),"Fly-in cut did not follow the displayed shot");
            }
            ++live.generation;
            require(fly.push(live,false,false) && &fly.displayed(live)==&live,
                "Fly-in delayed the return to player control");
            ++live.generation;
            require(!fly.push(live,false,false),"Ordinary flight reset camera history");
            fly.push(live,true,false);
            live.generation+=5;
            require(fly.push(live,true,false) && fly.displayed(live).generation==live.generation,
                "Fly-in retained stale geometry across a skipped job");
        }
        render::RenderPose before,now;
        before.x=0;now.x=20;before.y=10;now.y=30;before.z=500;now.z=520;
        before.use_rotation_matrix=now.use_rotation_matrix=true;
        before.rotation_matrix=now.rotation_matrix={32767,0,0,0,32767,0,0,0,32767};
        now.animation_frame=3;now.colour_frame=7;now.source_depth=520;
        now.vanish_x=before.vanish_x+8;
        now.explosion_progress=4;
        const auto half=render::interpolate_starfox2_pose(before,now,.5);
        const auto start=render::interpolate_starfox2_pose(before,now,0);
        require(start.explosion_phase==0 && start.explosion_progress==4 && start.x==before.x,
            "Explosion jumped to the new counter before its first fractional pose");
        const auto endpoint=render::interpolate_starfox2_pose(before,now,1);
        require(!endpoint.explosion_phase && endpoint.explosion_progress==4 && endpoint.x==now.x,
            "Explosion endpoint stopped matching source state");
        require(half.vanish_x==before.vanish_x+4 && half.explosion_phase==2,"Camera or explosion stepped");
        require(half.x==10 && half.y==20 && half.z==510,"Source pose did not interpolate fractionally");
        require(half.animation_frame==3 && half.colour_frame==7 && half.source_depth==520,
            "Interpolation changed discrete source material state");
        auto cut=now;cut.x=5000;
        require(render::interpolate_starfox2_pose(before,cut,.25).x==5000,"Camera cut interpolated");
        require(render::interpolate_starfox2_pose(before,now,std::numeric_limits<double>::quiet_NaN()).x==20,
            "Invalid alpha reached geometry");
        require(before.x==0 && now.x==20,"Presentation wrote back to source endpoints");
        {
            assets::Shape mixed;
            const auto quad=[&](int left,int right,int colour) {
                const auto first=std::uint8_t(mixed.vertices.size());
                // Match the source scan converter's authored winding at 1x.
                for(const auto p:std::array<assets::Vec3i,4>{{{left,-10,0},{left,10,0},{right,10,0},{right,-10,0}}})
                    mixed.vertices.push_back(p);
                assets::Face face;face.visibility_index=-1;face.colour_id=std::uint8_t(colour);face.normal={0,0,127};
                face.vertex_indices={first,std::uint8_t(first+1),std::uint8_t(first+2),std::uint8_t(first+3)};
                mixed.faces.push_back(face);
            };
            quad(-30,30,0);quad(-10,10,1);quad(0,30,2);
            mixed.word_coordinates.assign(mixed.vertices.size(),false);
            mixed.colour_words={0x3f21,0x3f00,0x4000};
            assets::TextureImage texture;texture.descriptor=0x4000;texture.u_mask=texture.v_mask=1;
            // Full 2x2 source extent: endpoint-only 0..1 UVs would stay below
            // texel 1 after the native fixed-point edge increments truncate.
            texture.coordinates={{{0,0},{0,2},{2,2},{2,0}}};texture.texels={0,3,4,0};mixed.textures={texture};
            render::RenderPose pose;pose.z=128;pose.vanish_x=80;pose.vanish_y=64;
            pose.use_rotation_matrix=pose.continuous_geometry=pose.subpixel_projection=true;
            pose.rotation_matrix={32767,0,0,0,32767,0,0,0,32767};
            std::unique_ptr<render::Framebuffer> scratch;
            for(unsigned scale:{1U,2U}) {
                render::RenderSettings settings;settings.focal_length=128;settings.render_scale=scale;
                const render::SoftwareRenderer renderer{settings};
                render::Framebuffer reference{160,128,scale};reference.begin_write_coverage();
                renderer.draw(mixed,pose,reference,false);
                render::Framebuffer direct{160,128,scale},recorded{160,128,scale};
                render::SurfaceBuffer direct_surfaces{160*scale,128*scale},recorded_surfaces{160*scale,128*scale};
                const auto seed=[&](auto& frame,auto& surfaces) {
                    frame.enable_layer_tags(true);frame.enable_dither_pairs(true);frame.begin_write_coverage();
                    for(unsigned y=0;y<frame.stored_height();++y)for(unsigned x=0;x<frame.stored_width();++x) {
                        const auto i=std::size_t(y)*frame.stored_width()+x;
                        frame.set_stored(x,y,reference.pixels()[i],render::PixelLayer::textured_geometry);
                        frame.set_dither_alternate(i,99);surfaces.set(x,y,{0,1,0,100},reference.pixels()[i]);
                    }
                };
                seed(direct,direct_surfaces);seed(recorded,recorded_surfaces);
                render::draw_unlit_model(renderer,mixed,pose,direct,&direct_surfaces,scratch);
                render::RasterCommands commands;commands.reset(recorded.stored_width(),recorded.stored_height());
                recorded.record_to(&commands);const auto before_record=recorded.pixels();
                render::draw_unlit_model(renderer,mixed,pose,recorded,&recorded_surfaces,scratch);
                require(recorded.pixels()==before_record && recorded.command_buffer()==&commands,
                    "Unlit command recording wrote behind the recorder");
                render::replay_raster_commands(commands,recorded,&recorded_surfaces,false);
                std::size_t writes{},black{},texels{},dither{};
                for(unsigned y=0;y<reference.stored_height();++y)for(unsigned x=0;x<reference.stored_width();++x) {
                    const auto i=std::size_t(y)*reference.stored_width()+x;
                    if(!reference.write_coverage()[i])continue;
                    ++writes;black+=reference.pixels()[i]==0;texels+=reference.pixels()[i]==3 || reference.pixels()[i]==4;
                    const auto pair=reference.dither_pairs().empty()?0:reference.dither_pairs()[i];dither+=(pair&256U)!=0;
                    require(direct.pixels()[i]==reference.pixels()[i] && recorded.pixels()[i]==reference.pixels()[i]
                        && direct.layer_stored(x,y)==render::PixelLayer::world_geometry
                        && recorded.layer_stored(x,y)==render::PixelLayer::world_geometry
                        && !direct_surfaces.get(x,y).valid && !recorded_surfaces.get(x,y).valid,
                        "Unlit mixed/black/same-ink CPU and command replay differed");
                    require(direct.dither_pairs()[i]==pair && recorded.dither_pairs()[i]==0,
                        "Unlit writes retained stale material pairs or changed direct-source provenance");
                }
                if(!(writes && black && texels && (scale==1 || dither) && commands.commands.size()<writes
                    && direct_surfaces.get(0,0).valid && recorded_surfaces.get(0,0).valid))
                    throw std::runtime_error{"Unlit coverage fixture: scale="+std::to_string(scale)
                        +" writes="+std::to_string(writes)+" black="+std::to_string(black)
                        +" texels="+std::to_string(texels)+" dither="+std::to_string(dither)
                        +" commands="+std::to_string(commands.commands.size())
                        +" receivers="+std::to_string(direct_surfaces.get(0,0).valid)
                        +","+std::to_string(recorded_surfaces.get(0,0).valid)};
                require(std::all_of(commands.commands.begin(),commands.commands.end(),[](const auto& c) {
                    return !c.textured && !c.has_surface && c.tag==unsigned(render::PixelLayer::world_geometry);
                }),"Unlit helper leaked texture sampling or receiver normals into final ink commands");
                auto next=pose;next.x+=19;
                render::draw_unlit_model(renderer,mixed,next,direct,&direct_surfaces,scratch);
                render::Framebuffer grouped{160,128,scale};
                render::SurfaceBuffer grouped_surfaces{160*scale,128*scale};
                seed(grouped,grouped_surfaces);
                render::draw_unlit_pass(grouped,&grouped_surfaces,scratch,[&](render::Framebuffer& ink) {
                    renderer.draw(mixed,pose,ink,false);
                    renderer.draw(mixed,next,ink,false);
                });
                require(grouped.pixels()==direct.pixels() && grouped.layer_tags()==direct.layer_tags()
                    && std::ranges::equal(grouped.dither_pairs(),direct.dither_pairs())
                    && std::ranges::equal(grouped.write_coverage(),direct.write_coverage())
                    && std::ranges::equal(grouped_surfaces.samples(),direct_surfaces.samples(),
                        [](const auto& a,const auto& b){return a.valid==b.valid;}),
                    "Combining overlapping unlit models changed ordered ink or surface ownership");
            }
            render::Framebuffer resized{91,73,3};
            render::draw_unlit_model(render::SoftwareRenderer{},mixed,pose,resized,nullptr,scratch,true);
            require(scratch->width()==91 && scratch->height()==73 && scratch->draw_scale()==3,
                "Unlit scratch failed to match target dimensions and scale");
        }
        {
            assets::Shape sprite;
            sprite.colour_words={0x4000};
            assets::TextureImage texture;texture.descriptor=0x4000;texture.u_mask=texture.v_mask=1;
            texture.texels={1,2,3,4};sprite.textures={texture};
            render::RenderPose pose;pose.simple_scaled_sprite=true;pose.simple_sprite_world_size=4;
            pose.x=8;pose.y=-8;pose.z=pose.source_depth=64;pose.world_geometry=true;
            render::RenderSettings settings;settings.focal_length=128;settings.colour_index_base=16;
            const render::SoftwareRenderer renderer{settings};
            render::Framebuffer frame{256,224};frame.begin_write_coverage();
            const auto draw=[&](const auto& p) {
                frame.clear();std::fill_n(frame.write_coverage_data(),frame.pixels().size(),std::uint8_t{0});
                renderer.draw(sprite,p,frame,false);
                return std::count(frame.write_coverage().begin(),frame.write_coverage().end(),std::uint8_t{1});
            };
            require(render::valid_simple_sprite_depth(pose) && draw(pose)==64
                && frame.get(124,76)==17 && frame.get(131,83)==20,
                "Positive-depth world sprite was clipped or changed source texels");
            const auto primitives=renderer.prepare_primitives(sprite,pose);
            require(primitives.primitives.size()==1 && primitives.primitives[0].vertices[0].camera==std::array<double,3>{8,-8,64}
                && primitives.primitives[0].sprite_half_extent==2 && primitives.pose.z==64 && pose.source_depth==64,
                "Near sprite projection fabricated camera coordinates or temporal depth");
            auto legacy=pose;legacy.world_geometry=false;
            require(!render::valid_simple_sprite_depth(legacy) && draw(legacy)==0
                && renderer.prepare_primitives(sprite,legacy).primitives.empty(),
                "Ordinary sprite lost its legacy near-depth limit");
            legacy.z=128;
            require(render::valid_simple_sprite_depth(legacy) && draw(legacy)==16,
                "Ordinary sprite near boundary changed");
            auto close=pose;close.x=close.y=0;close.z=1;
            require(draw(close)==232*216,"Near world sprite did not clamp before raster clipping");
            close.z=std::numeric_limits<double>::denorm_min();
            require(draw(close)==232*216,"Positive tiny depth overflowed the sprite dimension conversion");
            close.x=1000000;
            require(draw(close)==0,"Offscreen near projection overflowed integer coordinates");
            for(double depth:{0.,-1.,std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()}) {
                close.z=depth;
                require(!render::valid_simple_sprite_depth(close) && draw(close)==0,
                    "Invalid world sprite depth reached projection");
            }
            auto clipped=pose;clipped.effect_clip_left=128;clipped.effect_clip_right=130;
            require(draw(clipped)==16,"World sprite effect clip changed at positive near depth");
            clipped.effect_clip_left=std::numeric_limits<std::int32_t>::min();
            clipped.effect_clip_right=std::numeric_limits<std::int32_t>::max();
            require(draw(clipped)==64,"Sprite clip arithmetic overflowed at extreme limits");
        }
        const assets::RomImage rom{std::vector<std::uint8_t>(0x8000)};
        const auto symbols=assets::SymbolMap::parse("");
        render::Starfox2Presentation presentation{rom,symbols};
        simulation::Starfox2SceneFrame scene;
        scene.valid=true;scene.generation=1;
        scene.screen={224,192,176,2,3,2,3,0x400,0x800,672,0x1000};
        presentation.capture(scene,1,0ns);
        require(presentation.alpha(10ms)==1,"First endpoint retained old history");
        scene.generation=2;presentation.capture(scene,1,50ms);
        require(std::abs(presentation.alpha(25ms)-.5)<1.e-9,"Source draw interval ignored");
        require(presentation.alpha(200ms)==1 && presentation.alpha(-1ms)==0,"Alpha bounds failed");
        presentation.capture(scene,1,100ms);
        require(std::abs(presentation.alpha(25ms)-.5)<1.e-9,"Repeated output advanced history");
        scene.generation=3;presentation.capture(scene,2,100ms);
        require(presentation.alpha(0ns)==1,"Scene cut retained interpolation");
        scene.generation=4;presentation.capture(scene,2,145ms);
        require(presentation.alpha(25ms,true)==.5 && presentation.alpha(25ms)>.5,
            "Original-speed interval did not smooth source jitter");
        presentation.draw(400,2,.5);
        require(presentation.frame().width()==400 && presentation.frame().stored_width()==800,
            "Widescreen scale changed logical dimensions");
        require(std::none_of(presentation.frame().write_coverage().begin(),presentation.frame().write_coverage().end(),
            [](auto value){return value!=0;}),"Empty source scene made opaque black geometry");
        scene.valid=false;presentation.capture(scene,2,100ms);
        require(!presentation.has_scene(),"Invalid source scene retained geometry");
        scene.valid=true;scene.generation=4;scene.bitmap_layers_valid=true;
        const auto bitmap_size=std::size_t(scene.screen.width)*scene.screen.visible_height;
        scene.background_pixels.assign(bitmap_size,1);
        scene.overlay_pixels.assign(bitmap_size,0);scene.overlay_coverage.assign(bitmap_size,0);
        scene.native_pixels.assign(bitmap_size,1);scene.native_owners.assign(bitmap_size,0);
        scene.overlay_pixels[0]=2;scene.overlay_coverage[0]=1;
        scene.overlay_coverage[1]=1;
        scene.native_pixels[2]=3;scene.native_owners[2]=0x1234;
        presentation.capture(scene,2,150ms);presentation.draw(400,2,1,true);
        const auto& native_frame=presentation.frame();
        require(presentation.replaces_native_bitmap(),"Valid native layers did not enable model replacement");
        require(native_frame.get(88,24)==18 && native_frame.layer_stored(176,48)==render::PixelLayer::two_d,
            "Native GSU HUD ink or layer ownership changed");
        require(!native_frame.write_coverage()[48U*native_frame.stored_width()+178U],
            "Transparent native GSU HUD erase became an opaque model");
        require(native_frame.get(90,24)==19,"Uncaptured native draw was discarded");
        {
            render::Starfox2Presentation markers{rom,symbols};
            render::Starfox2HudLayout framed_hud;framed_hud.offsets[3].x=-29;
            auto shot=scene;
            const auto sample=[&](int dx,auto t) {
                shot=scene;shot.generation+=dx;
                shot.target_owner=dx<100?0x1234:0x4321;
                const auto mark=[&](int x,int y,int tag) {
                    const auto i=y*scene.screen.width+x;
                    shot.overlay_coverage[i]=tag;shot.overlay_pixels[i]=6;
                };
                mark(20+dx,20,2);mark(25+dx,30,3);
                mark(210,76,12);mark(210,116,12);mark(211,90+dx/2,13);
                mark(212,100,12);
                for(int j=0;j<=8;++j)mark(80+j,40+(dx?8-j:j),dx?36:4);
                markers.capture(shot,1,t);
            };
            sample(0,0ms);sample(12,50ms);
            markers.draw(400,2,.5,true,{},true,false,&framed_hud);
            const auto& mid=markers.frame();
            require(mid.get(88+210+43,100)==22 && mid.get(88+210+43,140)==22 &&
                mid.get(88+211+43,117)==22 && mid.get(88+210,100)==17,
                "Altitude scale or interpolated cursor remained at the source edge");
            require(mid.get(88+26,44)==22 && mid.get(88+31,54)==22 && mid.get(88+32,44)==17
                && mid.get(88+80,68)==22 && mid.get(88+88,68)==22 && mid.get(88,24)==18,
                "Target label/arrow or rotating cockpit line skipped its midpoint or moved fixed HUD");
            markers.draw(400,2,1,true);
            require(mid.get(88+32,44)==22 && mid.get(88+80,72)==22,"HUD endpoint lost native pixels");
            markers.draw(256,1,1,true);
            require(mid.get(16+210,100)==22 && mid.get(16+211,120)==22,
                "Native altitude gauge moved");
            const auto check_altitude=[&](unsigned width,const render::Starfox2HudLayout& layout,
                int x,int y,int pointer_y) {
                for(bool gpu:{false,true}) {
                    if(gpu)markers.draw(width,4,.5,true,[](auto&&...){return true;},true,false,&layout);
                    else markers.draw(width,4,.5,true,{},true,false,&layout);
                    require(mid.get(x,y)==22 && mid.get(x,y+40)==22 && mid.get(x+2,y+24)==22
                        && mid.get(x+1,pointer_y)==22 && mid.layer_stored((x+1)*4,pointer_y*4)==render::PixelLayer::two_d,
                        "Altitude ticks, waterline and moving pointer used different HUD anchors");
                    if(gpu) {
                        const auto at=std::size_t(pointer_y*4)*mid.stored_width()+(x+1)*4;
                        require(markers.late_pixels()[at] && markers.late_pixels()[at+3],
                            "Configured altitude anchor lost its GPU overlay coverage");
                    }
                }
            };
            render::Starfox2HudLayout unframed_hud;
            check_altitude(256,unframed_hud,226,100,117);
            check_altitude(288,unframed_hud,258,100,117);
            check_altitude(400,unframed_hud,370,100,117);
            check_altitude(400,framed_hud,341,100,117);
            auto custom_hud=framed_hud;custom_hud.offsets[3].x-=180;custom_hud.offsets[3].y=-12;
            check_altitude(400,custom_hud,161,88,105);
            custom_hud.offsets[3]={-500,-90};
            check_altitude(400,custom_hud,28,10,27);
            markers.draw(400,2,.5,true);
            require(mid.get(88+210,100)==22 && mid.get(88+211,117)==22,
                "Missing flight HUD layout invented an altitude inset");
            sample(110,100ms);markers.draw(400,1,.5,true);
            require(mid.get(88+130,44)==22,"Target switch interpolated across the screen");
            // One logical pixel of motion must still have intermediate
            // positions. The old center is also occupied by an unhandled
            // source draw, which must stay behind the incoming label.
            for(int step=0;step<2;++step) {
                shot=scene;
                shot.generation+=120+step;
                shot.target_owner=0x1234;
                for(int part:{2,3,4,13}) {
                    const auto row=20+part;
                    const auto at=row*scene.screen.width+64;
                    shot.native_pixels[at]=3;
                    shot.native_owners[at]=0x1234;
                    shot.overlay_coverage[at+1-step]=part;
                    shot.overlay_pixels[at+1-step]=6;
                }
                markers.capture(shot,3,150ms+step*50ms);
            }
            for(bool gpu:{false,true})for(int quarter=0;quarter<=4;++quarter) {
                if(gpu)markers.draw(400,4,quarter*.25,true,[](auto&&...){return true;},true,false,&framed_hud);
                else markers.draw(400,4,quarter*.25,true,{},true,false,&framed_hud);
                for(int part:{2,3,4,13}) {
                    const auto x=4*(88+64+(part==13?43:0))+4-quarter;
                    const auto y=4*(24+20+part);
                    require(mid.get_stored(x,y)==22 && mid.get_stored(x+3,y)==22 &&
                        mid.get_stored(x-1,y)!=22 && mid.get_stored(x+4,y)!=22 &&
                        mid.layer_stored(x,y)==render::PixelLayer::two_d,
                        "Scaled HUD motion snapped or disappeared behind native geometry");
                    if(gpu) {
                        const auto i=std::size_t(y)*mid.stored_width()+x;
                        const auto mask=markers.late_pixels();
                        require(mask.size()>i+4 && mask[i] && mask[i+3] && !mask[i+4],
                            "GPU overlay mask missed a fractional marker or extended past it");
                    }
                }
            }
            // MHUD keeps its stroke identities across large turns. Each edge
            // must move with the rest of the green cockpit indicator.
            for(int step=0;step<2;++step) {
                shot=scene;shot.generation+=140+step;
                for(int part:{4,7,11})for(int x=0;x<=8;++x) {
                    const auto i=std::size_t(50+part)*shot.screen.width+30+60*step+x;
                    shot.overlay_coverage[i]=part;shot.overlay_pixels[i]=6;
                }
                markers.capture(shot,4,250ms+step*50ms);
            }
            markers.draw(400,2,.5,true);
            for(int part:{4,7,11})require(mid.get(88+60,24+50+part)==22
                && mid.get(88+90,24+50+part)==17,"Large cockpit turn fell back one stroke at a time");
            // A source label switch has no glyph correspondence even when its
            // new bounding box happens to remain close to the previous one.
            for(int step=0;step<2;++step) {
                shot=scene;shot.generation+=150+step;
                shot.target_owner=0x1234;
                for(int x=0;x<3;++x) {
                    const auto i=std::size_t(75+(step && x==1))*shot.screen.width+40+10*step+x;
                    shot.overlay_coverage[i]=3;shot.overlay_pixels[i]=6;
                }
                markers.capture(shot,5,350ms+step*50ms);
            }
            markers.draw(400,2,.5,true);
            require(mid.get(88+50,24+75)==22 && mid.get(88+45,24+75)==17,
                "Changed target text borrowed a different glyph silhouette");
            // Only a verified enemy identity can pair the arrow and label.
            // The same target can cross the old 48-pixel limit; a changed or
            // missing target must remain discrete even at a nearby position.
            unsigned target_case=0;
            for(const auto owners:{std::array{0x1234,0x1234,80},std::array{0x1234,0x4321,8},
                    std::array{0,0,8},std::array{0,0x1234,8},std::array{0x1234,0,8}}) {
                for(int step=0;step<2;++step) {
                    shot=scene;shot.generation+=200+target_case*2+step;
                    shot.target_owner=std::uint16_t(owners[step]);
                    for(int part:{2,3})for(int x=0;x<3;++x) {
                        const auto at=std::size_t(86+part*4)*shot.screen.width+20+step*owners[2]+x;
                        shot.overlay_coverage[at]=part;shot.overlay_pixels[at]=6;
                    }
                    markers.capture(shot,10+target_case,step*50ms);
                }
                const bool paired=owners[0] && owners[0]==owners[1];
                for(bool gpu:{false,true}) {
                    if(gpu)markers.draw(400,4,.5,true,[](auto&&...){return true;});
                    else markers.draw(400,4,.5,true);
                    const int expected=20+(paired?owners[2]/2:owners[2]);
                    for(int part:{2,3})require(mid.get(88+expected,24+86+part*4)==22
                        && mid.get(88+20+(paired?owners[2]:owners[2]/2),24+86+part*4)==17,
                        "Target identity lost continuous motion or paired a changed/unknown enemy");
                }
                ++target_case;
            }
        }
        {
            // MHUD's later triangle edges overwrite shared vertices. Rotate
            // both mirrored triangles through 45 degrees: interpolation must
            // use those vertices rather than the shortened surviving boxes.
            render::Starfox2Presentation triangles{rom,symbols};
            for(int step=0;step<2;++step) {
                auto shot=scene;shot.generation+=300+step;
                const auto vertices=step?std::array{std::array{61,60},std::array{72,60},std::array{61,71}}
                    :std::array{std::array{60,60},std::array{68,52},std::array{68,68}};
                for(unsigned edge=0;edge<3;++edge)for(unsigned side=0;side<2;++side) {
                    const auto point=[&](unsigned index) {
                        const auto p=vertices[index];
                        return side?std::array{224-p[0],192-p[1]}:p;
                    };
                    const auto a=point(edge==1?1:0),b=point(edge==0?1:2);
                    const int dx=b[0]-a[0],dy=b[1]-a[1];
                    const int count=std::max(std::abs(dx),std::abs(dy));
                    const unsigned tag=(6+edge*2+side)|(dx<0?16:0)|(dy<0?32:0);
                    for(int j=0;j<=count;++j) {
                        const auto at=std::size_t(a[1]+dy*j/count)*shot.screen.width+a[0]+dx*j/count;
                        shot.overlay_coverage[at]=std::uint8_t(tag);shot.overlay_pixels[at]=6;
                    }
                }
                triangles.capture(shot,1,step*50ms);
            }
            for(bool gpu:{false,true}) {
                if(gpu)triangles.draw(400,4,.5,true,[](auto&&...){return true;});
                else triangles.draw(400,4,.5,true);
                const auto& mid=triangles.frame();
                require(mid.get_stored(88*4+253,24*4+235)==22
                    && mid.get_stored(88*4+646,24*4+531)==22
                    && mid.get_stored(88*4+257,24*4+238)!=22
                    && mid.get_stored(88*4+647,24*4+535)!=22,
                    "Shared green triangle vertices distorted the interpolated edges");
                if(gpu) {
                    const auto mask=triangles.late_pixels();
                    const auto at=std::size_t(24*4+235)*mid.stored_width()+88*4+253;
                    require(mask[at],"Corrected green triangle lost its GPU overlay coverage");
                }
            }
        }
        {
            render::Starfox2Presentation meter{rom,symbols};
            auto shot=scene;
            const auto sample=[&](int hp,int generation,auto t,bool crossing=false) {
                shot=scene;shot.generation+=generation;
                const auto mark=[&](int x,int y,int tag,int ink) {
                    const auto i=std::size_t(y)*shot.screen.width+x;
                    shot.overlay_coverage[i]=tag;shot.overlay_pixels[i]=ink;
                };
                for(int y=150;y<160;++y)for(int x=90;x<=130;++x)mark(x,y,15,9);
                // MBOXES' MDRAWSOLIDBOX has brighter top, darker bottom,
                // and one side pixel outside each middle row.
                if(hp)for(int y=0;y<6;++y)for(int x=y==0 || y==5?0:-1;x<hp+(y==0 || y==5?0:1);++x)
                    mark(94+x,152+y,14,y==0?3:y==5?1:2);
                if(crossing)mark(94,154,4,6); // Later MHUD stroke covers the first fill sample.
                meter.capture(shot,1,t);
            };
            sample(20,160,0ms);sample(8,161,50ms,true);
            for(bool gpu:{false,true}) {
                if(gpu)meter.draw(400,4,.5,true,[](auto&&...){return true;});
                else meter.draw(400,4,.5,true);
                const auto& mid=meter.frame();
                require(mid.get(88+107,24+152)==19 && mid.get(88+108,24+152)==25
                    && mid.get(88+108,24+154)==18 && mid.get(88+109,24+154)==25
                    && mid.get(88+107,24+157)==17,
                    "Boss HP edge or native shading skipped the midpoint");
                require(mid.get(88+94,24+154)==22 && mid.get(88+100,24+154)==18,
                    "A cockpit stroke erased a whole row of the depleting boss fill");
                if(gpu) {
                    const auto at=std::size_t((24+154)*4)*mid.stored_width()+(88+108)*4;
                    require(meter.late_pixels()[at],"GPU overlay mask omitted the moving boss HP edge");
                }
            }
            sample(0,162,100ms);meter.draw(400,4,.5,true);
            require(meter.frame().get(88+97,24+154)==18 && meter.frame().get(88+99,24+154)==25,
                "Boss HP snapped directly to an empty fill");
            meter.draw(400,1,1,true);
            require(meter.frame().get(88+94,24+154)==25,"Empty boss HP endpoint retained fill ink");
            sample(8,163,150ms);meter.draw(400,4,.5,true);
            require(meter.frame().get(88+97,24+154)==18 && meter.frame().get(88+99,24+154)==25,
                "Boss HP recovery from an empty fill had no midpoint");
            // Replacing the source outline changes the meter's identity.
            shot.generation++;shot.overlay_coverage[std::size_t(150)*shot.screen.width+89]=15;
            shot.overlay_pixels[std::size_t(150)*shot.screen.width+89]=9;
            for(int y=0;y<6;++y)for(int x=y==0 || y==5?0:-1;x<20+(y==0 || y==5?0:1);++x) {
                const auto i=std::size_t(152+y)*shot.screen.width+94+x;
                shot.overlay_coverage[i]=14;shot.overlay_pixels[i]=y==0?3:y==5?1:2;
            }
            meter.capture(shot,1,200ms);meter.draw(400,4,.5,true);
            require(meter.frame().get(88+111,24+154)==18,"Changed boss meter outline borrowed old HP history");
        }
        {
            render::Starfox2Presentation charge{rom,symbols};
            for(unsigned left:{198U,208U,223U}) {
                auto shot=scene;shot.screen.y1=2;shot.generation+=200+left;
                for(unsigned y=168;y<176;++y)for(unsigned x=left;x<240;++x) {
                    if(!render::starfox2_charge_pixel(x,y,left))continue;
                    const auto i=std::size_t(y-16)*shot.screen.width+x-16;
                    shot.overlay_coverage[i]=1;shot.overlay_pixels[i]=10;
                    shot.native_owners[i]=0xffff;shot.native_pixels[i]=10;
                }
                charge.capture(shot,6,std::chrono::milliseconds{left});
                charge.draw(400,2,1,true,{},true,true);
                for(unsigned y=168;y<176;++y)for(unsigned x=left;x<240;++x)
                    if(render::starfox2_charge_pixel(x,y,left))require(charge.frame().get(72+x,y)==17,
                        "Separated pilot-dependent charge bar left native HUD ink behind");
            }
        }
        // A sparse bitmap does not describe offscreen world positions. Never
        // duplicate it into side bands with unrelated projected trajectories.
        std::fill(scene.background_pixels.begin(),scene.background_pixels.end(),0);
        scene.background_pixels[10]=3;
        scene.background_pixels[220]=4;
        scene.generation++;
        presentation.capture(scene,2,200ms);
        for(bool replace:{false,true}) {
            presentation.draw(400,2,1,replace);
            const auto& stars=presentation.frame();
            for(unsigned y=0;y<stars.stored_height();++y)for(unsigned x=0;x<stars.stored_width();++x)
                if(x<176 || x>=624)require(!stars.write_coverage()[std::size_t(y)*stars.stored_width()+x],
                    "Bitmap star inks invented margin positions without source-field geometry");
            if(replace)require(stars.get(98,24)==19 && stars.get(308,24)==20,
                "Native star inks changed while removing invented margin copies");
        }
        {
            render::Starfox2Presentation points{rom,symbols};
            auto source=scene;source.generation=1;source.bitmap_layers_valid=false;
            simulation::Starfox2DustPacket dust;
            dust.source_key=99;dust.source_cycles=10;dust.generation=1;
            dust.native_owner=simulation::starfox2_world_fx_owner;dust.z=512;dust.x=-160;
            dust.vanish_x=112;dust.vanish_y=40;dust.projected_x=72;dust.projected_y=40;
            dust.projected_valid=true;dust.ink=3;dust.pixel_height=2;source.dust={dust};
            points.capture(source,1,0ns);
            source.generation++;source.dust[0].source_cycles=20;source.dust[0].x=160;source.dust[0].projected_x=152;
            points.capture(source,1,50ms);points.draw(400,2,.5,true);
            require(points.has_scene() && points.models().size()==1 && points.models()[0].raster
                && !points.models()[0].shape && points.models()[0].emissive
                && points.frame().get(200,64)==19 && points.frame().get(200,65)==19,
                "Source dust did not interpolate as ordered unlit point inks");
            require(points.frame().layer_stored(400,128)==render::PixelLayer::world_geometry
                && !points.surfaces().get(400,128).valid && source.dust[0].x==160,
                "Source dust acquired receiver normals or changed source state");
            points.draw(400,2,0,true);require(points.frame().get(160,64)==19,"Dust start lost its exact source projection");
            points.draw(400,2,1,true);require(points.frame().get(240,64)==19,"Dust endpoint lost its exact source projection");
            bool sent_spans=false;
            points.draw(400,2,.5,false,[&](auto&&...){sent_spans=true;return false;});
            require(!sent_spans && !points.frame().write_coverage()[128U*800+400],
                "PPU-only menu submitted an effect readback or overwrote native artwork");
            source.generation++;source.dust[0].generation++;source.dust[0].source_cycles=30;
            source.dust[0].x=320;source.dust[0].projected_x=192;
            points.capture(source,1,100ms);points.draw(400,1,.5,true);
            require(points.frame().get(280,64)==19 && !points.frame().write_coverage()[64U*400+260],
                "Reused dust slot retained a previous lifetime");
            source.generation++;source.dust[0].source_key=0;source.dust[0].source_cycles=40;
            source.dust[0].x=400;source.dust[0].projected_x=212;
            points.capture(source,1,150ms);points.draw(400,1,.5,true);
            require(points.frame().get(300,64)==19,"Unknown dust identity invented motion");
            source.generation++;source.dust={dust,dust};source.dust[1].projected_x=152;
            for(auto& point:source.dust)point.source_cycles=50;
            points.capture(source,1,200ms);points.draw(400,1,.5,true);
            require(points.frame().get(160,64)==19 && points.frame().get(240,64)==19,
                "Ambiguous point identities invented correspondence");
            source.generation++;source.dust.resize(1);source.dust[0].source_cycles=55;
            source.dust[0].x=320;source.dust[0].projected_x=192;
            points.capture(source,1,225ms);points.draw(400,1,.5,true);
            require(points.frame().get(280,64)==19 && points.frame().get(220,64)!=19,
                "Duplicate prior identities supplied an arbitrary animation endpoint");
            source.generation++;source.dust={dust};source.dust[0].source_cycles=60;
            points.capture(source,2,250ms);points.draw(400,1,.5,true);
            require(points.frame().get(160,64)==19,"Scene cut retained point motion history");
            source.generation++;source.dust[0].source_cycles=70;
            source.dust[0].projected_x=-32;source.dust[0].x=-576;
            points.capture(source,2,300ms);
            points.draw(400,2,1,false,[&](auto&&...){sent_spans=true;return false;});
            require(!sent_spans && points.frame().get(56,64)==19
                && points.frame().write_coverage()[128U*800+112],
                "PPU menu lost a widescreen particle outside the native bitmap");
            points.reset();require(!points.has_scene() && points.models().empty(),"Reset retained point presentation");

            source.generation++;source.bitmap_layers_valid=true;
            std::fill(source.background_pixels.begin(),source.background_pixels.end(),0);
            std::fill(source.native_pixels.begin(),source.native_pixels.end(),0);
            std::fill(source.native_owners.begin(),source.native_owners.end(),0);
            std::fill(source.overlay_coverage.begin(),source.overlay_coverage.end(),0);
            source.dust={dust};points.capture(source,3,300ms);
            source.generation++;source.dust[0].source_cycles=70;source.dust[0].x=160;source.dust[0].projected_x=152;
            for(unsigned y=40;y<42;++y) {
                source.native_pixels[y*224+152]=3;source.native_owners[y*224+152]=dust.native_owner;
            }
            simulation::Starfox2ParticlePacket clipped_line;
            clipped_line.native_owner=dust.native_owner;clipped_line.z=512;
            clipped_line.pixel_width=clipped_line.pixel_height=2;
            clipped_line.line=true;clipped_line.projected_valid=false;
            source.particles={clipped_line};
            simulation::Starfox2SpritePacket behind;
            behind.native_owner=dust.native_owner;behind.z=-10;
            source.sprites={behind};
            auto tiny=behind;tiny.z=1200;tiny.source_extent=1;tiny.projected_valid=true;
            source.sprites.push_back(tiny);
            auto distant=tiny;distant.dust=true;distant.native_owner=0xf00d;
            distant.z=2119;distant.source_extent=16;distant.projected_extent=-1;
            distant.texture_extent=32;distant.texture_mode=4;
            source.sprites.push_back(distant);
            auto empty_slot=distant;empty_slot.native_owner=0xf00e;empty_slot.projected_extent=0;
            source.sprites.push_back(empty_slot);
            auto wrapped=empty_slot;wrapped.dust=false;wrapped.native_owner=0xb68;
            wrapped.x=353;wrapped.y=9;wrapped.z=3;wrapped.source_extent=288;
            wrapped.projected_x=-6672;wrapped.projected_y=479;wrapped.projected_extent=-9557;
            source.sprites.push_back(wrapped);
            points.capture(source,3,350ms);points.draw(400,1,.5,true);
            source.particles.clear();source.sprites.clear();
            require(!points.rejected_models(),"Clipped effect rejected a shared world FX owner");
            require(points.frame().get(200,64)==19 && !points.frame().write_coverage()[64U*400+240],
                "Supported source dust was overlaid with its current native position");
            {
                auto ink=source;ink.sprites={distant};ink.native_owners[42*224+111]=distant.native_owner;
                ink.native_pixels[42*224+111]=3;
                render::Starfox2Presentation fallback{rom,symbols};
                fallback.capture(ink,3,350ms);fallback.draw(400,1,.5,true);
                require(fallback.rejected_models()==1,"Negative scale hid a visible dust fallback");
                ++ink.generation;ink.sprites={empty_slot};ink.native_owners[42*224+111]=empty_slot.native_owner;
                fallback.capture(ink,3,400ms);fallback.draw(400,1,.5,true);
                require(fallback.rejected_models()==1,"Zero scale discarded visible sprite ink");
                ++ink.generation;ink.sprites={wrapped};ink.native_owners[42*224+111]=wrapped.native_owner;
                fallback.capture(ink,3,450ms);fallback.draw(400,1,.5,true);
                require(fallback.rejected_models()==1,"Wrapped projection discarded surviving sprite ink");
                ++ink.generation;ink.native_owners[42*224+111]=0;ink.native_pixels[42*224+111]=0;
                ink.sprites.front().x=5;ink.sprites.front().y=0;
                fallback.capture(ink,3,500ms);fallback.draw(800,1,.5,true);
                require(fallback.rejected_models()==1,"Wrapped projection incorrectly skipped a wide margin");
            }
            {
                auto mixed=source;
                // MDUST and scaled sprites share one bitmap owner. An
                // unresolved sibling must not freeze a proven dust point.
                mixed.native_pixels[40U*224+160]=7;
                mixed.native_owners[40U*224+160]=dust.native_owner;
                render::Starfox2Presentation debris{rom,symbols};
                auto prior=mixed;--prior.generation;prior.dust={dust};
                debris.capture(prior,3,300ms);debris.capture(mixed,3,350ms);
                for(unsigned factor:{1U,2U}) {
                    debris.draw(400,factor,.5,true);
                    const auto& frame=debris.frame();
                    require(frame.get(200,64)==19 && frame.get(200,65)==19
                        && frame.get(248,64)==23 && !frame.write_coverage()[64U*factor*frame.stored_width()+240*factor],
                        "Unresolved sibling stopped smooth ground debris or lost its own ink");
                }
            }
            source.generation++;source.native_pixels[40U*224+152]=7;
            auto outside=dust;outside.source_key=77;outside.source_cycles=80;outside.x=-608;outside.projected_x=-40;
            source.dust.push_back(outside);source.dust[0].source_cycles=80;
            points.capture(source,3,400ms);points.draw(400,1,1,true);
            require(points.frame().get(240,64)==23 && points.frame().get(48,64)==19
                && points.frame().layer_stored(240,64)==render::PixelLayer::world_geometry,
                "Unsupported native point footprint lost its fallback or actual wide projection");
            points.draw(544,1,1,true);
            require(points.frame().get(120,64)==19 && !points.frame().write_coverage()[64U*544+193]
                && !points.frame().write_coverage()[64U*544+247],
                "Expanded point field copied bitmap positions instead of preserving one projected trajectory");
        }
        {
            const auto geometry=line_rom();render::Starfox2Presentation ordered{geometry,symbols};
            auto source=scene;source.generation=1;source.bitmap_layers_valid=false;
            simulation::Starfox2DrawPacket packet;
            packet.source_key=1;packet.shape_address=0x8100;packet.shape_bank=1;
            packet.point_pointer=0x8000;packet.face_pointer=0x8100;packet.z=100;
            packet.vanish_x=112;packet.vanish_y=96;
            packet.rotation_matrix={32767,0,0,0,32767,0,0,0,32767};source.draws={packet};
            simulation::Starfox2ParticlePacket front;
            front.source_key=10;front.source_cycles=30;front.generation=1;front.z=512;
            front.vanish_x=front.projected_x=112;front.vanish_y=front.projected_y=96;
            front.projected_valid=true;front.ink=4;front.pixel_width=front.pixel_height=2;front.model_index=1;
            {
                render::Starfox2Presentation dots{geometry,symbols};
                auto mixed=source;
                mixed.bitmap_layers_valid=true;mixed.draws.clear();
                std::fill(mixed.native_pixels.begin(),mixed.native_pixels.end(),0);
                std::fill(mixed.native_owners.begin(),mixed.native_owners.end(),0);
                std::fill(mixed.overlay_coverage.begin(),mixed.overlay_coverage.end(),0);
                std::fill(mixed.background_pixels.begin(),mixed.background_pixels.end(),0);
                auto dot=front;dot.native_owner=78;dot.group_unique=11;
                mixed.particles={dot};dots.capture(mixed,2,0ns);
                mixed.generation++;mixed.particles[0].x=64;mixed.particles[0].projected_x=128;
                mixed.particles[0].source_cycles++;
                for(unsigned y=96;y<98;++y)for(unsigned x=128;x<130;++x) {
                    mixed.native_owners[y*224+x]=78;mixed.native_pixels[y*224+x]=4;
                }
                mixed.native_owners[96*224+60]=78;mixed.native_pixels[96*224+60]=7;
                dots.capture(mixed,2,50ms);dots.draw(400,1,.5,true);
                require(dots.frame().get(208,120)==20 && dots.frame().get(148,120)==23
                    && !dots.frame().write_coverage()[120*400+216],
                    "Unmatched particle froze a confirmed sibling or left duplicate ink");
            }
            {
                auto clipped=source;
                clipped.draws[0].clip_plane={32767,0,0,0};
                render::Starfox2Presentation cut{geometry,symbols};
                cut.capture(clipped,1,0ns);cut.draw(400,1,1,true);
                const auto mask=cut.frame().write_coverage();
                require(!mask[120*400+150] && mask[120*400+250],
                    "Camera-space clipping failed to remove the buried half of a model");
                auto moving=clipped;
                moving.draws[0].source_key=0x7e1234;
                cut.capture(moving,2,50ms);
                ++moving.generation;moving.draws[0].clip_plane[3]=40;
                cut.capture(moving,2,100ms);cut.draw(400,2,.5,true);
                require(cut.models().size()==1 && cut.models()[0].clip_plane[3]==20,
                    "Moving clip boundary jumped to the next source pose");
                cut.draw(400,2,1,true);
                require(cut.models()[0].clip_plane[3]==40,"Clip endpoint changed");
                ++moving.generation;moving.draws[0].clip_plane={-32767,0,0,-40};
                cut.capture(moving,2,150ms);cut.draw(400,2,.5,true);
                require(cut.models()[0].clip_plane==moving.draws[0].clip_plane,
                    "Opposite clip planes blended across a switch");
                const auto commands=assets::SymbolMap::parse("CLIPSHAPE $00008100\n");
                render::Starfox2Presentation controller{geometry,commands};
                moving.draws[0].shadow=true;
                controller.capture(moving,1,0ns);controller.draw(400,2,1,true);
                require(controller.models().empty() && !controller.rejected_models(),
                    "Game Over plane controller submitted as shadow geometry");
                // Unlit beams retain source ink ownership after plane clipping.
                // Routing through the unlit pass must not restore buried faces.
                const auto beam_symbols=assets::SymbolMap::parse("LASER_0 $00008100\n");
                render::Starfox2Presentation beam{geometry,beam_symbols};
                beam.capture(clipped,1,0ns);beam.draw(400,1,1,true);
                const auto beam_mask=beam.frame().write_coverage();
                require(beam.models().size()==1 && beam.models()[0].emissive
                    && !beam_mask[120*400+150] && beam_mask[120*400+250]
                    && beam.frame().get(250,120)==cut.frame().get(250,120),
                    "Unlit beam ignored its clip plane or changed its source colour");
            }
            auto behind=front;behind.source_key=11;behind.source_cycles=10;behind.ink=3;behind.model_index=0;
            source.particles={front,behind};ordered.capture(source,1,0ns);
            const auto check_order=[&](std::span<const render::Starfox2PresentedModel> models,
                const auto&,auto&,auto&) {
                require(models.size()==3 && models[0].raster && models[1].shape && models[2].raster
                    && models[0].key==11 && models[2].key==10,"Source effects lost their exact model painter boundary");
                return false;
            };
            ordered.draw(400,2,1,true,check_order);
            {
                auto hidden=source;hidden.draws[0].native_culled=true;
                render::Starfox2Presentation spans{geometry,symbols};
                spans.capture(hidden,1,0ns);spans.draw(256,1,1,true);
                require(spans.models().size()==1 && spans.models()[0].raster
                    && spans.frame().get(128,120)==20,
                    "Skipped geometry split adjacent effects or changed particle order");
            }
            require(ordered.frame().get(200,120)==20 && !ordered.surfaces().get(400,240).valid,
                "Ordered particle inks failed to cover model receivers");
            source.generation++;source.particles[0].z=255;source.particles[0].projected_valid=false;
            ordered.capture(source,1,50ms);ordered.draw(400,1,.5,true);
            require(ordered.models().size()==2,"Unsupported near particle became synthetic geometry");
        }
        {
            std::vector<std::uint8_t> bytes(0x8000);bytes[0]=0x31;bytes[1]=0x42;bytes[256]=0x65;bytes[257]=0x87;
            const assets::RomImage texture{std::move(bytes)};render::Starfox2Presentation sprites{texture,symbols};
            auto source=scene;source.generation=1;source.bitmap_layers_valid=false;
            simulation::Starfox2SpritePacket sprite;
            sprite.source_key=55;sprite.source_cycles=10;sprite.generation=1;sprite.x=-160;sprite.z=512;
            sprite.vanish_x=112;sprite.vanish_y=40;sprite.source_extent=4;sprite.projected_x=72;sprite.projected_y=40;
            sprite.projected_extent=1;sprite.projected_valid=true;sprite.texture_extent=2;sprite.texture_address=0x8000;
            source.sprites={sprite};sprites.capture(source,1,0ns);
            source.generation++;source.sprites[0].source_cycles=20;source.sprites[0].x=160;
            source.sprites[0].projected_x=152;source.sprites[0].texture_mode=4;
            sprites.capture(source,1,50ms);sprites.draw(400,2,.5,true);
            require(sprites.has_scene() && sprites.models().size()==1 && sprites.models()[0].raster
                && sprites.frame().get(199,63)==19 && !sprites.surfaces().get(398,126).valid,
                "Resolved source sprite failed to interpolate with its discrete high-plane material");
            {
                const auto weapons=assets::SymbolMap::parse(
                    "PLASMA1S $009461\nPLASMA1 $009445\nPLASMA1SPS $00947d\n"
                    "PLASMA1M $009499\nPLASMA1B $0094b5\n");
                auto crosses=[&](unsigned from,unsigned to,bool recycle=false) {
                    render::Starfox2Presentation shot{texture,weapons};
                    auto sample=source;
                    auto& p=sample.sprites.front();
                    p.source_key=0x3007e04f8ULL;p.shape_address=from;
                    p.x=-160;p.projected_x=72;
                    shot.capture(sample,1,0ns);
                    ++sample.generation;p.source_cycles+=10;
                    p.shape_address=to;p.x=160;p.projected_x=152;
                    if(recycle)++p.generation;
                    shot.capture(sample,1,50ms);
                    shot.draw(400,2,.5,true);
                    return shot.frame().get(199,63)==19;
                };
                require(crosses(0x9461,0x9445) && crosses(0x9461,0x947d)
                    && crosses(0x947d,0x9499) && crosses(0x9499,0x94b5),
                    "Plasma movement stopped when the weapon path advanced its shape");
                require(!crosses(0x9445,0x9461) && !crosses(0x9461,0x9445,true)
                    && !crosses(0x9461,0x9269),
                    "Plasma motion crossed a slot reuse or unrelated sprite");
            }
            {
                // The ideal diameters are 256 and 1024. Both endpoints
                // and all intermediate poses must retain the 240 cap.
                render::Starfox2Presentation capped{texture,symbols};
                auto shot=source;auto& p=shot.sprites.front();
                p.x=0;p.projected_x=112;p.z=128;p.source_extent=256;p.projected_extent=240;
                capped.capture(shot,1,0ns);
                ++shot.generation;p.source_cycles+=10;p.z=32;
                capped.capture(shot,1,50ms);
                for(unsigned phase=0;phase<=4;++phase) {
                    capped.draw(400,1,.25*phase,true);
                    require(capped.frame().get(80,64)!=0 && capped.frame().get(79,64)==0,
                        "A capped sprite shrank during a near-camera approach");
                }
                // A near-camera sprite can have its centre outside the
                // original bitmap while covering both sides of its edge.
                for(int side:{-1,1}) {
                    render::Starfox2Presentation crossing{texture,symbols};
                    p.z=128;
                    for(int distance:{96,128}) {
                        ++shot.generation;p.source_cycles+=10;
                        p.x=std::int16_t(side*distance);
                        p.projected_x=std::int16_t(112+p.x);
                        crossing.capture(shot,1,distance==96?0ns:50ms);
                    }
                    for(unsigned phase=0;phase<=4;++phase) {
                        crossing.draw(400,2,.25*phase,true);
                        const auto center=200+side*(96+int(phase)*8);
                        require(crossing.frame().get(center-side*120,64)!=0
                                && crossing.frame().get(center-side*121,64)==0,
                            "Large textured sprite stepped instead of interpolating");
                        for(int dx=-64;dx<=64;++dx)
                            require(crossing.frame().get(center+dx,64)!=0,
                                "Large textured sprite split across the original viewport");
                    }
                }
            }
            {
                // A growing projectile crosses an even/odd extent boundary.
                // Source origin moves one pixel up and left over four poses.
                render::Starfox2Presentation growing{texture,symbols};
                auto shot=source;
                shot.sprites.front().projected_extent=4;
                growing.capture(shot,1,0ns);
                ++shot.generation;
                shot.sprites.front().projected_extent=5;
                shot.sprites.front().source_cycles+=10;
                growing.capture(shot,1,50ms);
                for(unsigned phase=0;phase<=4;++phase) {
                    growing.draw(400,4,phase*.25,true);
                    const auto& f=growing.frame();
                    const unsigned x=238*4-phase,y=62*4-phase;
                    require(f.get_stored(x,y)==19 && f.get_stored(x-1,y)!=19
                        && f.get_stored(x,y-1)!=19,
                        "Growing sprite snapped to a whole source pixel between poses");
                }
            }
            {
                auto mixed=source;
                mixed.bitmap_layers_valid=true;
                std::fill(mixed.background_pixels.begin(),mixed.background_pixels.end(),0);
                std::fill(mixed.native_pixels.begin(),mixed.native_pixels.end(),0);
                std::fill(mixed.native_owners.begin(),mixed.native_owners.end(),0);
                std::fill(mixed.overlay_coverage.begin(),mixed.overlay_coverage.end(),0);
                auto& rock=mixed.sprites.front();
                rock.native_owner=0x8001;rock.dust=true;rock.projected_extent=2;rock.source_extent=8;
                for(unsigned row=0;row<2;++row)for(unsigned column=0;column<3;++column) {
                    const auto at=(39+row)*224+151+column;
                    mixed.native_pixels[at]=3+3*row+(column==2)*(1+row);
                    mixed.native_owners[at]=rock.native_owner;
                }
                mixed.native_pixels[40*224+160]=7;mixed.native_owners[40*224+160]=rock.native_owner;
                auto prior=mixed;--prior.generation;prior.sprites[0].source_cycles=10;
                prior.sprites[0].x=-160;prior.sprites[0].projected_x=72;
                render::Starfox2Presentation rocks{texture,symbols};
                rocks.capture(prior,1,0ns);rocks.capture(mixed,1,50ms);
                for(unsigned factor:{1U,2U}) {
                    rocks.draw(400,factor,.5,true);
                    const auto& frame=rocks.frame();
                    require(frame.get(199,63)==19 && frame.get(201,64)==24 && frame.get(248,64)==23
                        && !frame.write_coverage()[63U*factor*frame.stored_width()+239*factor],
                        "A shared bitmap owner froze a fully verified asteroid sprite");
                }
                // The front rock overwrites the last column of the moving
                // one. An unrelated pixel still prevents whole-owner replay.
                {
                    auto stacked=mixed, old=prior;
                    auto front=rock;
                    front.source_key=56;front.x=168;front.projected_x=154;
                    front.source_cycles=30;stacked.sprites.push_back(front);
                    front.source_cycles=15;old.sprites.push_back(front);
                    for(unsigned row=0;row<2;++row)for(unsigned col=0;col<3;++col) {
                        const auto to=(39+row)*224+153+col;
                        stacked.native_pixels[to]=mixed.native_pixels[to-2];
                        stacked.native_owners[to]=rock.native_owner;
                    }
                    rocks.reset();rocks.capture(old,1,0ns);rocks.capture(stacked,1,50ms);
                    for(unsigned factor:{1U,2U,4U}) {
                        rocks.draw(400,factor,.5,true);
                        const auto& f=rocks.frame();
                        require(f.get(199,63)==19 && f.get(201,64)==24 && f.get(241,63)==19
                            && f.get(248,64)==23 && !f.write_coverage()[63U*factor*f.stored_width()+239*factor],
                            "A later overlapping sprite pinned the rear sprite to a source tick");
                    }
                }
                // At each edge only part of the three-column sprite can be
                // verified. Keep the unknown sibling, move the entire rock.
                for(int edge:{0,224}) {
                    auto cropped=mixed;
                    auto& sprite=cropped.sprites[0];
                    sprite.projected_x=edge;sprite.x=(edge-112)*4;
                    for(int row=0;row<2;++row)for(int col=0;col<3;++col) {
                        const auto from=(39+row)*224+151+col;
                        cropped.native_owners[from]=cropped.native_pixels[from]=0;
                        const int x=edge-1+col;
                        if(x<0 || x>=224)continue;
                        const auto to=(39+row)*224+x;
                        cropped.native_owners[to]=sprite.native_owner;
                        cropped.native_pixels[to]=mixed.native_pixels[from];
                    }
                    rocks.reset();rocks.capture(prior,1,0ns);rocks.capture(cropped,1,50ms);
                    // Reuse a single source pair across subframes and window
                    // resizes. Compare with an uncached first draw at each pose.
                    for(unsigned width:{400U,512U,256U,400U})for(double phase:{.25,.5,.75}) {
                        render::Starfox2Presentation fresh{texture,symbols};
                        fresh.capture(prior,1,0ns);fresh.capture(cropped,1,50ms);
                        const auto scale=phase==.5?2U:1U;
                        fresh.draw(width,scale,phase,true);
                        rocks.draw(width,scale,phase,true);
                        const auto a=fresh.frame().write_coverage(),b=rocks.frame().write_coverage();
                        require(fresh.frame().pixels()==rocks.frame().pixels()
                            && std::equal(a.begin(),a.end(),b.begin(),b.end()),
                            "Cached sprite endpoint drifted across a resize or interpolation phase");
                    }
                    for(unsigned factor:{1U,2U,3U}) {
                        rocks.draw(400,factor,.5,true);
                        const auto& frame=rocks.frame();
                        const int left=88+(72+edge)/2-1;
                        require(frame.get(left,63)==19 && frame.get(left+2,64)==24
                            && frame.get(248,64)==23 && !frame.write_coverage()[
                                63U*factor*frame.stored_width()+(edge?311U:88U)*factor],
                            "Viewport edge split a verified moving asteroid");
                    }
                    // A partially covered sprite cannot replace unknown source
                    // ink. Its exposed edge must still touch the same pose.
                    const unsigned inside=edge?223:0;
                    cropped.native_pixels[39*224+inside]=9;
                    rocks.reset();rocks.capture(prior,1,0ns);rocks.capture(cropped,1,50ms);
                    for(unsigned factor:{1U,3U}) {
                        rocks.draw(400,factor,.5,true);
                        const auto& frame=rocks.frame();
                        require(frame.get(88+inside,63)==25 && frame.get(edge?312:87,63)==19
                            && frame.get(edge?313:89,64)==24,
                            "A partially covered sprite lost its continuation at the old viewport");
                    }
                    cropped.native_pixels[39*224+inside]=3;
                    auto before=prior;
                    before.sprites[0].dust=sprite.dust=false;
                    rocks.reset();rocks.capture(before,1,0ns);rocks.capture(cropped,1,50ms);
                    rocks.draw(400,2,.5,true);
                    const int left=88+(72+edge)/2-1;
                    require(rocks.frame().get(left,63)==19 && rocks.frame().get(left+2,64)==24
                        && rocks.frame().get(248,64)==23,
                        "Shared-owner non-dust sprite stopped moving at the native edge");
                }
                mixed.native_pixels[40*224+153]=9;
                rocks.reset();rocks.capture(prior,1,0ns);rocks.capture(mixed,1,50ms);
                rocks.draw(400,1,.5,true);
                require(rocks.frame().get(241,64)==25 && rocks.frame().get(239,63)==19
                    && !rocks.frame().write_coverage()[63*400+199],
                    "A partially mismatched asteroid was moved or erased");
                // An independent draw-list sprite may have rounded edge ink.
                // It must not inherit the shared dust fallback above.
                rock.dust=false;rock.source_draw_record=rock.native_owner=0x2080;
                for(auto& id:mixed.native_owners)if(id==0x8001)id=rock.native_owner;
                mixed.native_owners[40*224+160]=0;
                prior.sprites[0].dust=false;
                prior.sprites[0].source_draw_record=prior.sprites[0].native_owner=rock.native_owner;
                rocks.reset();rocks.capture(prior,1,0ns);rocks.capture(mixed,1,50ms);
                rocks.draw(400,1,.5,true);
                require(rocks.frame().get(199,63)==19 && rocks.frame().get(201,64)==24 &&
                    !rocks.frame().write_coverage()[64*400+241],
                    "Independent sprite left its native endpoint behind during motion");
            }
            source.generation++;source.sprites[0].generation++;source.sprites[0].source_cycles=30;
            source.sprites[0].x=320;source.sprites[0].projected_x=192;
            sprites.capture(source,1,100ms);sprites.draw(400,1,.5,true);
            require(sprites.frame().get(279,63)==19,"Reused source sprite identity retained motion history");
            source.generation++;source.sprites[0].texture_mode=2;
            sprites.capture(source,1,150ms);sprites.draw(400,1,1,true);
            require(sprites.models().empty(),"Unsupported source sprite mode lost its native fallback");
        }
        {
            render::Starfox2Presentation circles{rom,symbols};
            auto source=scene;source.generation=1;
            source.colour_windows={{99,10,100,80,20},{0,10,50,50,10},{7,10,10,10,10},{7,10,20,20,10}};
            circles.capture(source,1,0ns);
            source.generation++;source.colour_windows={{99,20,120,100,40},{0,20,70,70,30},
                {7,20,30,30,30},{7,20,40,40,30}};
            circles.capture(source,1,50ms);circles.draw(400,1,.5,true);
            const auto windows=circles.colour_windows();
            require(circles.has_scene(),"Colour-window-only scene was hidden from presentation");
            require(windows.size()==4 && windows[0].center_x==110 && windows[0].center_y==90
                && windows[0].radius==30 && windows[0].source_cycles==20,
                "Known colour-window geometry did not interpolate independently of source state");
            require(windows[1].center_x==70 && windows[1].radius==30
                && windows[2].center_x==30 && windows[3].center_x==40,
                "Unknown or ambiguous colour-window ownership invented motion");
            require(source.colour_windows[0].center_x==120 && source.colour_windows[0].radius==40,
                "Presented colour window changed its source snapshot");
            circles.draw(400,1,1,true);
            require(circles.colour_windows()[0].radius==40,"Colour-window endpoint did not match source");
            source.generation++;source.colour_windows[0]={99,30,120,100,5};
            circles.capture(source,1,100ms);circles.draw(400,1,.5,true);
            require(circles.colour_windows()[0].radius==5,"Reused/reset explosion radius interpolated");
            source.generation++;source.colour_windows[0]={99,40,140,120,25};
            circles.capture(source,2,150ms);circles.draw(400,1,.5,true);
            require(circles.colour_windows()[0].center_x==140 && circles.colour_windows()[0].radius==25,
                "Scene cut retained colour-window motion history");
            circles.reset();
            require(circles.colour_windows().empty(),"Reset retained a presented colour window");
        }
        {
            const auto geometry=line_rom(1);
            render::Starfox2Presentation animation{geometry,symbols};
            auto source=scene;source.generation=1;source.bitmap_layers_valid=false;
            source.background_pixels.clear();
            simulation::Starfox2DrawPacket packet;
            packet.source_key=0x7e1234;packet.shape_address=0x8100;packet.shape_bank=1;
            packet.point_pointer=0x8000;packet.face_pointer=0x8100;packet.z=500;
            packet.vanish_x=112;packet.vanish_y=96;
            packet.rotation_matrix={32767,0,0,0,32767,0,0,0,32767};source.draws={packet};
            // Player shots and transformations change headers during motion.
            // Only the destination header needs decoding in this fixture.
            const auto header_step=[&](const char* names,double expected,bool shadow=false) {
                const auto beam_symbols=assets::SymbolMap::parse(names);
                render::Starfox2Presentation beam{geometry,beam_symbols};
                auto first=source;
                first.draws[0].shadow=shadow;
                first.draws[0].shape_address=0x811c;
                first.draws[0].x=-80;
                beam.capture(first,1,0ns);
                auto next=source;
                next.draws[0].shadow=shadow;
                ++next.generation;
                beam.capture(next,1,50ms);
                beam.draw(400,2,.25,true);
                require(beam.models().size()==1 && beam.models()[0].pose.x==expected,
                    "Shape handoff lost motion or interpolated an unrelated model");
            };
            header_step("BEAM_0S $00811c\nBEAM_0 $008100\n",-60);
            header_step("BEAM_1S $00811c\nBEAM_1 $008100\n",-60);
            header_step("BEAM_0SPS $00811c\nBEAM_0M $008100\n",-60);
            header_step("BEAM_1M $00811c\nBEAM_0B $008100\n",-60);
            header_step("BEAM_0 $00811c\nBEAM_0S $008100\n",0);
            header_step("BEAM_0S $00811c\nBEAM_1 $008100\n",0);
            header_step("A_WING $00811c\nA_WING_1 $008100\n",-60);
            header_step("B_WING_1 $00811c\nB_WING_0 $008100\n",-60,true);
            header_step("C_ROBO $00811c\nC_WING_0 $008100\n",-60);
            header_step("C_WING_0 $00811c\nC_ROBO $008100\n",-60);
            header_step("A_WING $00811c\nB_WING_1 $008100\n",0);
            header_step("A_WING $00811c\nA_ROBO $008100\n",0);
            animation.capture(source,1,0ns);animation.draw(400,1,1,true);
            require(animation.models().size()==1,"Animated point fixture was not decoded");
            const auto* immutable=animation.models()[0].shape;
            const auto frame0=immutable->frames[0].vertices,frame1=immutable->frames[1].vertices;
            source.generation++;source.draws[0].animation_frame=1;source.draws[0].colour_frame=7;source.draws[0].x=10;
            animation.capture(source,1,50ms);animation.draw(400,1,0,true);
            const auto* start_shape=animation.models()[0].shape;
            require(start_shape!=immutable && start_shape->vertices==frame0
                && animation.models()[0].pose.animation_frame==1 && animation.models()[0].pose.colour_frame==7,
                "Point morph start or discrete material frame changed");
            render::RenderSettings settings;settings.focal_length=render::starfox2_focal_length;
            const render::PreparedProjectionSource previous_upload{*start_shape,animation.models()[0].pose,settings};
            animation.draw(400,1,.5,true);
            const auto& midpoint=animation.models()[0];
            require(midpoint.shape!=start_shape && midpoint.shape!=immutable && midpoint.shape->vertices[0]==assets::Vec3i{-80,10,0}
                && midpoint.pose.x==5 && midpoint.shape->faces[0].normal==immutable->faces[0].normal
                && midpoint.shape->colour_words==immutable->colour_words,
                "Compatible point frames did not produce independent intermediate geometry");
            require(start_shape->vertices==frame0 && !previous_upload.matches(*midpoint.shape,midpoint.pose,settings),
                "Point morph mutated a live recording or aliased its prepared GPU source identity");
            require(immutable->frames[0].vertices==frame0 && immutable->frames[1].vertices==frame1,
                "Presentation changed decoded source animation frames");
            animation.draw(400,1,1,true);
            require(animation.models()[0].shape==immutable && immutable->frames[1].vertices==frame1,
                "Point morph endpoint did not return the exact source frame");
            source.generation++;source.draws[0].animation_frame=0;
            animation.capture(source,1,75ms);animation.draw(400,1,.5,true);
            require(animation.models()[0].shape!=immutable
                && animation.models()[0].shape->vertices[0]==assets::Vec3i{-80,10,0},
                "Reverse point animation skipped its intermediate pose");
            source.generation++;source.draws[0].point_pointer=0x8048;
            animation.capture(source,1,100ms);animation.draw(400,1,.5,true);
            require(animation.models().size()==1 && animation.models()[0].shape->frames.size()==1,
                "Changed LOD stream was morphed");
            source.generation++;source.draws[0].point_pointer=0x8000;source.draws[0].animation_frame=2;
            animation.capture(source,2,150ms);animation.draw(400,1,.5,true);
            require(animation.models()[0].shape==immutable,"Scene cut retained point-animation history");
            animation.reset();source.generation++;source.draws[0].animation_frame=0;
            animation.capture(source,3,200ms);animation.draw(400,1,.5,true);
            require(animation.models()[0].shape==immutable,"Reset retained point-animation history");
            source.generation++;source.draws[0].animation_frame=2;
            animation.capture(source,3,250ms);animation.draw(400,1,.5,true);
            require(animation.models()[0].shape==immutable,"Non-adjacent animation selection was morphed");
            source.generation++;source.draws[0].animation_frame=0;source.draws[0].x=5000;
            animation.capture(source,3,300ms);animation.draw(400,1,.5,true);
            require(animation.models()[0].shape==immutable,"Position cut morphed point animation");
            animation.reset();source.generation++;source.draws[0].source_key=0x80001234;source.draws[0].x=0;
            animation.capture(source,4,350ms);source.generation++;source.draws[0].animation_frame=1;
            animation.capture(source,4,400ms);animation.draw(400,1,.5,true);
            require(animation.models()[0].shape==immutable,"Unknown record identity invented point correspondence");
            animation.reset();source.generation++;source.draws[0]=packet;source.draws[0].animation_frame=64;
            animation.capture(source,5,450ms);source.generation++;source.draws[0].animation_frame=65;
            source.draws[0].colour_frame=127;
            animation.capture(source,5,500ms);animation.draw(400,1,.5,true);
            require(animation.models()[0].shape->vertices[0]==assets::Vec3i{-80,10,0}
                && animation.models()[0].pose.animation_frame==1 && animation.models()[0].pose.colour_frame==127,
                "Point frame did not use source six-bit selector independently of material animation");
            for(unsigned variant:{2,3}) {
                const auto incompatible=line_rom(variant);
                render::Starfox2Presentation guarded{incompatible,symbols};
                source.generation=1;source.draws[0]=packet;guarded.capture(source,1,0ns);
                source.generation++;source.draws[0].animation_frame=1;
                guarded.capture(source,1,50ms);guarded.draw(400,1,.5,true);
                require(guarded.models().size()==1 && guarded.models()[0].shape->frames.size()==3,
                    "Changed point count/word encoding invented compatible animation topology");
            }
        }
        {
            const auto geometry=line_rom();
            const auto mark_symbols=assets::SymbolMap::parse("MARK_N $00008100\n");
            render::Starfox2Presentation logo{geometry,mark_symbols};
            auto wordmark=scene;wordmark.generation=1;
            std::fill(wordmark.background_pixels.begin(),wordmark.background_pixels.end(),0);
            std::fill(wordmark.native_pixels.begin(),wordmark.native_pixels.end(),0);
            std::fill(wordmark.native_owners.begin(),wordmark.native_owners.end(),0);
            std::fill(wordmark.overlay_coverage.begin(),wordmark.overlay_coverage.end(),0);
            for(unsigned x=0;x<wordmark.screen.width;++x) {
                const auto i=96U*wordmark.screen.width+x;
                wordmark.native_pixels[i]=2;wordmark.native_owners[i]=0x1234;
            }
            simulation::Starfox2DrawPacket letter;
            letter.source_key=7;letter.shape_address=0x8100;letter.native_owner=0x1234;
            letter.shape_bank=1;letter.point_pointer=0x8000;letter.face_pointer=0x8100;letter.z=100;
            letter.vanish_x=112;letter.vanish_y=96;
            letter.rotation_matrix={32767,0,0,0,32767,0,0,0,32767};
            wordmark.draws={letter};
            {
                auto overlap=wordmark;
                auto cover=letter;cover.source_key=8;cover.native_owner=0x5678;
                overlap.draws.push_back(cover);
                for(unsigned x=0;x<224;++x)if(x!=112)
                    overlap.native_owners[96*224+x]=cover.native_owner;
                render::Starfox2Presentation layers{geometry,symbols};
                layers.capture(overlap,1,0ns);
                overlap.generation++;overlap.draws[0].x=6;
                layers.capture(overlap,1,50ms);layers.draw(400,1,.5,true);
                require(layers.models().size()==2 && layers.models()[0].pose.x==3,
                    "A later mesh froze the visible fragment of a moving object");
                require(layers.presented_pose(0)==&layers.models()[0].pose &&
                    layers.presented_pose(1)==&layers.models()[1].pose && !layers.presented_pose(2),
                    "Effect emitters lost their interpolated draw positions");
                std::reverse(overlap.draws.begin(),overlap.draws.end());
                overlap.generation++;layers.capture(overlap,1,100ms);layers.draw(400,1,.5,true);
                require(layers.models().size()==1 && layers.rejected_models()==1 && !layers.unconfirmed_shadows(),
                    "Earlier ink incorrectly validated an oversized projection");
                require(bool(layers.presented_pose(0))!=bool(layers.presented_pose(1)),
                    "Rejected draw inherited the surviving mesh emitter");
                overlap.draws.push_back(cover);
                overlap.generation++;layers.capture(overlap,1,150ms);layers.draw(400,1,.5,true);
                require(layers.rejected_models()==1,"Ambiguous repeated owner allowed an oversized projection");
            }
            {
                // The projected line extends into both margins. The centre is
                // occluded, so none of its pixels survive in the native image.
                auto hidden=wordmark;
                auto& mesh=hidden.draws.front();
                mesh.source_key=0x7e2340;mesh.source_draw_record=mesh.native_owner;
                std::fill(hidden.native_owners.begin(),hidden.native_owners.end(),0);
                std::fill(hidden.native_pixels.begin(),hidden.native_pixels.end(),0);
                render::Starfox2Presentation wide{geometry,symbols};
                wide.capture(hidden,1,0ns);
                ++hidden.generation;mesh.x=6;
                wide.capture(hidden,1,50ms);
                for(unsigned width:{400U,800U}) {
                    wide.draw(width,1,.5,true);
                    require(wide.models().size()==1 && wide.models()[0].pose.x==3,
                        "A fully occluded centre dropped the wide mesh or its motion");
                    const auto row=hidden.screen.y1*8+mesh.vanish_y;
                    const auto ink=wide.frame().write_coverage().subspan(row*width,width);
                    const auto margin=(width-224)/2;
                    require(std::count(ink.begin(),ink.begin()+margin,1)>0 &&
                        std::count(ink.end()-margin,ink.end(),1)>0,
                        "Owned geometry did not cross both sides of the source field");
                }
            }
            {
                // A returning craft keeps its ALLST identity when MDRAWLIS
                // packs another draw record or rejects the old horizontal
                // field. Follow both handoffs without native centre pixels.
                auto fleet=wordmark;
                auto& craft=fleet.draws.front();
                craft.source_key=0x7e2340;craft.source_draw_record=craft.native_owner;
                craft.x=426;craft.z=500;
                std::fill(fleet.native_owners.begin(),fleet.native_owners.end(),0);
                std::fill(fleet.native_pixels.begin(),fleet.native_pixels.end(),0);
                render::Starfox2Presentation returning{geometry,symbols};
                returning.capture(fleet,1,0ns);
                double old_x=craft.x;
                for(unsigned step=1;step<=4;++step) {
                    const bool culled=step==1 || step==2;
                    craft.native_culled=culled;
                    craft.source_draw_record=std::uint16_t(0x2400+step*0x40);
                    craft.native_owner=culled?0:craft.source_draw_record;
                    craft.x=std::int16_t(426+step*12);++fleet.generation;
                    returning.capture(fleet,1,step*50ms);
                    for(unsigned width:{398U,524U})for(unsigned scale:{1U,4U})
                        for(double alpha:{0.,.25,.75,1.}) {
                            returning.draw(width,scale,alpha,true,{},false);
                            require(returning.models().size()==1 && !returning.rejected_models()
                                && returning.models()[0].pose.x==std::lerp(old_x,double(craft.x),alpha),
                                "Returning craft lost its pose across a packed record or horizontal-cull handoff");
                            require(std::count(returning.frame().write_coverage().begin(),
                                returning.frame().write_coverage().end(),std::uint8_t{1})>0,
                                "Returning craft disappeared between native and recovered draw records");
                        }
                    old_x=craft.x;
                }
            }
            {
                // Credits models can have a completed draw record without an
                // ALLST identity. Their line/face passes still form one mesh
                // across the original bitmap edges, even when its centre was
                // completely covered in the final source raster.
                auto bytes=std::vector<std::uint8_t>(geometry.bytes().begin(),geometry.bytes().end());
                const std::array<std::uint8_t,12> points{{4,3,156,0,0,100,0,0,0,24,0,12}};
                std::copy(points.begin(),points.end(),bytes.begin()+0x8000);
                const std::array<std::uint8_t,19> faces{{20,2,255,0,0,0,127,0,1,
                    3,255,0,0,0,129,0,2,1,255}};
                std::copy(faces.begin(),faces.end(),bytes.begin()+0x8100);
                const assets::RomImage credit_geometry{std::move(bytes)};
                for(const auto name:{"TAIGUN","SOS_0","DRAGON_0","BASE1_RB"}) {
                    const auto credit_symbols=assets::SymbolMap::parse(std::string(name)+" $00008100\n");
                    render::Starfox2Presentation credits{credit_geometry,credit_symbols};
                    auto source=wordmark;
                    std::fill(source.native_pixels.begin(),source.native_pixels.end(),0);
                    std::fill(source.native_owners.begin(),source.native_owners.end(),0);
                    auto& mesh=source.draws.front();
                    mesh.source_key=0x80000000U|mesh.native_owner;
                    mesh.source_draw_record=mesh.native_owner;
                    credits.capture(source,1,0ns);
                    ++source.generation;mesh.x=6;
                    credits.capture(source,1,50ms);
                    for(unsigned width:{398U,800U})for(unsigned scale:{1U,3U,5U})
                        for(double alpha:{.25,.75,1.}) {
                            credits.draw(width,scale,alpha,true,{},false);
                            require(credits.models().size()==1 && !credits.rejected_models()
                                && credits.models()[0].shape->faces.size()==2,
                                "A completed credits record lost its line/face mesh outside the source field");
                            // A recycled packed record cannot establish motion
                            // history. Keep the entire mesh at its current pose.
                            const auto& model=credits.models()[0];
                            require(model.pose.x==mesh.x,
                                "An unproven credits identity borrowed an earlier packed-record pose");
                            render::RenderSettings reference_settings;
                            reference_settings.focal_length=render::starfox2_focal_length;
                            reference_settings.render_scale=scale;
                            reference_settings.colour_index_base=((source.screen.palette1>>10U)&7U)*16U;
                            reference_settings.clip_textured_faces=true;
                            render::Framebuffer reference{width,224,scale};reference.begin_write_coverage();
                            render::SoftwareRenderer{reference_settings}.draw_clipped(*model.shape,model.pose,
                                reference,nullptr,model.clip_plane);
                            require(reference.pixels()==credits.frame().pixels(),
                                "Credits line/face geometry split into native and host poses at a viewport join");
                            const unsigned row=(source.screen.y1*8U+unsigned(mesh.vanish_y))*scale;
                            const auto ink=credits.frame().write_coverage().subspan(
                                std::size_t(row)*width*scale,width*scale);
                            const unsigned left=((width-256U)/2U+source.screen.x1*8U)*scale;
                            const unsigned right=left+source.screen.width*scale;
                            require(std::count(ink.begin(),ink.begin()+left,1)>0
                                && std::count(ink.begin()+right,ink.end(),1)>0,
                                "A credits fallback mesh flickered or stopped at an original side edge");
                        }
                    ++source.generation;
                    mesh.native_owner=0;
                    mesh.native_culled=true;
                    mesh.x=12;
                    credits.capture(source,1,100ms);
                    credits.draw(398,2,.5,true,{},false);
                    require(credits.models().size()==1 && credits.models()[0].pose.x==mesh.x,
                        "A recovered credits mesh borrowed a recycled draw slot across the viewport edge");
                }
            }
            {
                // An alternate SH_SHADOW header uses a distinct point stream.
                std::vector<std::uint8_t> bytes(geometry.bytes().begin(),geometry.bytes().end());
                std::copy_n(bytes.begin()+0x100,28,bytes.begin()+0x150);
                bytes[0x114]=0x50;bytes[0x115]=0x81;
                bytes[0x150]=0x30;
                std::copy_n(bytes.begin()+0x8000,9,bytes.begin()+0x8030);
                const assets::RomImage shadow_rom{std::move(bytes)};
                render::Starfox2Presentation projected{shadow_rom,symbols};
                auto ground=wordmark;
                auto& draw=ground.draws.front();
                draw.shadow=true;draw.point_pointer=0x8030;draw.rotation_matrix[4]=0;
                {
                    auto sliver=ground;
                    std::fill(sliver.native_owners.begin(),sliver.native_owners.end(),0);
                    std::fill(sliver.native_pixels.begin(),sliver.native_pixels.end(),0);
                    auto& pass=sliver.draws.front();
                    pass.source_key=0x7e2340;pass.source_draw_record=0xad0;pass.native_owner=0x8ad0;
                    const auto at=40U*224+84;
                    sliver.native_owners[at]=pass.native_owner;sliver.native_pixels[at]=9;
                    sliver.draws.push_back(letter);
                    sliver.draws.back().source_draw_record=letter.native_owner;
                    render::Starfox2Presentation fragments{shadow_rom,symbols};
                    fragments.capture(sliver,1,0ns);
                    bool submitted=false;
                    fragments.draw(400,2,1.,true,[&](auto models,auto&,auto&,auto&){
                        submitted=true;
                        require(models.size()==2 && models[0].shadow && models[0].raster &&
                            models[0].raster->commands.size()==1 && models[1].shape,
                            "A rejected shadow fragment lost source painter order");
                        const auto& span=models[0].raster->commands.front();
                        require(span.left==344 && span.right==346 && span.top==128 && span.bottom==130,
                            "A shadow fragment escaped its verified footprint");
                        return true;
                    },false);
                    require(submitted && fragments.late_pixels().empty(),
                        "Shadow fragment was stamped again over the foreground");
                }
                {
                    auto hidden=ground;
                    for(unsigned x=0;x<224;++x) {
                        const auto at=96U*224+x;
                        hidden.native_owners[at]=0xffff;
                        hidden.overlay_coverage[at]=1;
                    }
                    render::Starfox2Presentation covered{shadow_rom,symbols};
                    covered.capture(hidden,1,0ns);covered.draw(400,1,1.,true);
                    require(covered.models().size()==1 && covered.models()[0].shadow,
                        "Complete overlay occlusion removed the shadow's widescreen projection");
                    ++hidden.generation;
                    hidden.overlay_coverage[96U*224+112]=0;
                    covered.capture(hidden,1,50ms);covered.draw(400,1,1.,true);
                    require(covered.models().empty(),"An unproved shadow escaped through a gap in overlay coverage");
                    require(covered.rejected_models()==1 && covered.unconfirmed_shadows()==1,
                        "Unconfirmed shadow was not tracked separately from model rejections");
                    ++hidden.generation;
                    hidden.overlay_coverage[96U*224+112]=1;
                    covered.capture(hidden,1,100ms);covered.draw(400,1,1.,true);
                    require(!covered.rejected_models() && !covered.unconfirmed_shadows(),
                        "Restored coverage retained a rejection from the previous frame");
                    const unsigned gap=96U*224+112;
                    hidden.overlay_coverage[gap]=0;
                    hidden.native_owners[gap]=0xb1c;
                    hidden.native_pixels[gap]=3;
                    simulation::Starfox2ParticlePacket point;
                    point.native_owner=0xb1c;point.model_index=1;
                    point.z=512;point.projected_valid=true;point.ink=3;
                    point.projected_x=112;point.projected_y=96;
                    hidden.particles={point};
                    const auto shadow_present=[&] {
                        ++hidden.generation;
                        covered.capture(hidden,1,hidden.generation*50ms);
                        covered.draw(400,1,1.,true);
                        return covered.presented_pose(0)!=nullptr;
                    };
                    require(shadow_present(),"Later particle failed to prove shadow occlusion");
                    hidden.particles[0].model_index=0;
                    require(!shadow_present(),"Earlier particle incorrectly proved shadow occlusion");
                    hidden.particles.push_back(point);
                    require(!shadow_present(),"Reused effect owner incorrectly proved shadow occlusion");
                    // Sweep the left end of the flattened mesh across the
                    // rightmost column (x=223). A one-pixel intersection at
                    // y=96 is transparent, while y=97 has solid shadow ink.
                    hidden.particles.clear();
                    std::fill(hidden.overlay_coverage.begin(),hidden.overlay_coverage.end(),0);
                    std::fill(hidden.native_pixels.begin(),hidden.native_pixels.end(),0);
                    std::fill(hidden.native_owners.begin(),hidden.native_owners.end(),0);
                    auto& thin=hidden.draws.front();
                    thin.source_key=0x7e2340;thin.source_draw_record=0xad0;thin.native_owner=0x8ad0;
                    bool transparent_edge=false;
                    for(int x=224;x<512 && !transparent_edge;++x) {
                        thin.vanish_x=std::int16_t(x);thin.vanish_y=96;
                        if(!shadow_present())continue;
                        thin.vanish_y=97;
                        if(shadow_present())continue;
                        thin.vanish_y=96;thin.source_key=7;
                        require(!shadow_present(),"Unidentified shadow accepted without occlusion");
                        transparent_edge=true;
                    }
                    require(transparent_edge,"Transparent shadow edge lost its interpolation pose");
                }
                projected.capture(ground,1,0ns);
                ground.generation++;draw.rotation_matrix[2]=2000;
                projected.capture(ground,1,50ms);projected.draw(400,1,.5,true);
                require(projected.models().size()==1 && projected.models()[0].shadow
                    && projected.models()[0].shape->header.address==0x8150
                    && projected.models()[0].pose.rotation_matrix[4]==0
                    && projected.models()[0].pose.rotation_matrix[2]==1000,
                    "Shadow detail stream was rejected or its flattened matrix was normalized");
                for(unsigned scale:{1U,2U,3U}) {
                    projected.draw(400,scale,.5,true);
                    const auto& frame=projected.frame();
                    const auto at=120*scale*frame.stored_width()+200*scale;
                    require(frame.get(200,120)==25 && frame.write_coverage()[at+scale-1]
                        && !frame.write_coverage()[at+scale] && frame.get(202,120)==25,
                        "Shadow dither overwrote the ground or changed frequency with render scale");
                }
                ground.generation++;draw.source_flags=0x3000;
                projected.capture(ground,1,100ms);projected.draw(400,2,1,true);
                require(projected.models().size()==1 && !projected.models()[0].pose.force_colour
                    && !projected.models()[0].raster && projected.frame().get(200,120)!=25,
                    "True-colour shadow lost the alternate mesh material");
                ground.generation++;draw.shadow=false;draw.source_flags=0;
                projected.capture(ground,1,150ms);projected.draw(400,1,.5,true);
                require(projected.models().empty(),"Shadow stream escaped into the ordinary mesh cache");
                // Late side-plane rejects retain the selected shadow stream
                // and transform but own no pixels in the centre.
                draw.shadow=true;draw.native_owner=0;draw.native_culled=true;
                draw.source_draw_record=0xad0;draw.source_key=0x407e03bd;
                draw.z=500;
                {
                    auto slide=ground;
                    render::Starfox2Presentation motion{shadow_rom,symbols};
                    motion.capture(slide,2,0ns);
                    ++slide.generation;++slide.draws.front().vanish_x;
                    motion.capture(slide,2,50ms);
                    for(unsigned factor=2;factor<=10;++factor) {
                        int first=-1,last=-1;
                        bool fractional=false;
                        for(double phase:{0.,.25,.5,.75,1.}) {
                            motion.draw(400,factor,phase,true);
                            require(motion.models().size()==1 && motion.models()[0].raster,
                                "Subpixel shadow lost its stippled raster");
                            const auto& raster=*motion.models()[0].raster;
                            const auto& spans=raster.commands;
                            require(!spans.empty(),"Subpixel shadow lost its visible edge");
                            int left=400*int(factor);
                            for(const auto& span:spans) {
                                left=std::min(left,span.left);
                                require(span.dv==int(factor) && span.textured==3,
                                    "Subpixel edge changed the logical shadow pitch");
                                for(int y=span.top;y<span.bottom;++y)for(int x=span.left;x<span.right;++x) {
                                    const unsigned u=((span.u+span.du*((x-span.left)/span.dv))>>8)&255U;
                                    const bool dark=(((x/factor)^(y/factor))&1U)==0;
                                    require(raster.texels.at(u)==(dark?9:0),
                                        "Partial shadow cell shifted the checkerboard");
                                }
                            }
                            if(first<0)first=left;
                            if(left!=first && std::abs(left-first)<int(factor))fractional=true;
                            last=left;
                        }
                        require(fractional && last-first==int(factor),
                            "Moving shadow was rounded to logical pixels before enlargement");
                    }
                }
                for(int side:{-1,1}) {
                    draw.x=side*550;
                    ++ground.generation;
                    projected.capture(ground,2,ground.generation*50ms);
                    projected.draw(400,1,1.,true);
                    require(projected.models().size()==1 && projected.models()[0].shadow
                        && projected.models()[0].shape->header.address==0x8150
                        && projected.models()[0].pose.rotation_matrix[4]==0,
                        "Recovered shadow lost its selected stream or ground transform");
                    projected.draw(256,1,1.,true);
                    require(projected.models().empty(),"Recovered shadow painted the original viewport");
                }
                draw.z=40;
                ++ground.generation;
                projected.capture(ground,3,ground.generation*50ms);
                draw.z=-20;
                ++ground.generation;
                projected.capture(ground,3,ground.generation*50ms);
                projected.draw(400,1,.5,true);
                require(projected.models().size()==1 && projected.models()[0].shadow
                    && projected.models()[0].pose.z==10,
                    "A side-plane shadow snapped or vanished as its pivot crossed the camera");
                draw.source_key=0;
                ++ground.generation;
                projected.capture(ground,3,ground.generation*50ms);
                projected.draw(400,1,.5,true);
                require(projected.models().empty(),"Anonymous behind-camera shadow bypassed projection checks");
            }
            for(const auto name:{"KADO_2","B_KADO_2","T_HAKO_0","KABE_TO2","KABE_TO3","KABE_TO4","KABE_TO5","KABE_TO6"}) {
                auto corner=wordmark;
                corner.draws[0].source_key=0x7e1234;
                std::fill(corner.native_owners.begin(),corner.native_owners.end(),0);
                corner.native_owners[96U*224+112]=letter.native_owner;
                const auto room_symbols=assets::SymbolMap::parse(std::string(name)+" $00008100\n");
                render::Starfox2Presentation room{geometry,room_symbols};
                room.capture(corner,1,0ns);
                corner.generation++;corner.draws[0].x=10;
                room.capture(corner,1,50ms);room.draw(400,1,.5,true);
                require(room.models().size()==1 && room.models()[0].pose.x==5,
                    "Partially occluded room mesh lost its intermediate pose");
                corner.generation++;corner.draws[0].z=-20;corner.draws[0].x=30;
                room.capture(corner,1,100ms);room.draw(400,1,.5,true);
                require(room.models().size()==1 && room.models()[0].pose.z==40 && room.models()[0].pose.x==20,
                    "Visible wall jumped as its centre passed the camera");
                corner.generation++;corner.draws[0].z=-60;corner.draws[0].x=50;
                room.capture(corner,1,150ms);room.draw(400,1,.5,true);
                require(room.models().size()==1 && room.models()[0].pose.z==-40 && room.models()[0].pose.x==40,
                    "Camera-straddling wall stopped moving between source frames");
                corner.generation++;corner.draws[0].z=100;corner.draws[0].source_key++;
                room.capture(corner,1,200ms);room.draw(400,1,.5,true);
                require(room.models().size()==1 && room.models()[0].pose.z==100,
                    "Changing wall owners inherited motion across the near plane");
            }
            {
                // A completed wall record can fail ALLST lookup without
                // losing its verified geometry. No centre ink survives an
                // overlapping room, but both side strips remain visible.
                const auto interior_symbols=assets::SymbolMap::parse("KABE_AKU $00008100\n");
                render::Starfox2Presentation interior{geometry,interior_symbols};
                auto hidden=wordmark;
                auto& wall=hidden.draws[0];
                wall.source_key=0x80001234U;
                wall.source_draw_record=wall.native_owner;
                std::fill(hidden.native_owners.begin(),hidden.native_owners.end(),0);
                std::fill(hidden.native_pixels.begin(),hidden.native_pixels.end(),0);
                interior.capture(hidden,1,0ns);
                for(unsigned width:{400U,800U})for(unsigned scale:{1U,3U}) {
                    interior.draw(width,scale,1.,true,{},false);
                    require(interior.models().size()==1 && !interior.rejected_models(),
                        "Completed room wall needed surviving native pixels or an ALLST identity");
                    const auto left=(width-hidden.screen.width)/2;
                    const auto row=(hidden.screen.y1*8+wall.vanish_y)*scale;
                    const auto mask=interior.frame().write_coverage();
                    require(mask[row*interior.frame().stored_width()+(left-8)*scale]
                        && mask[row*interior.frame().stored_width()+(left+hidden.screen.width+8)*scale],
                        "Occluded room wall stopped at an original viewport edge");
                }
                ++hidden.generation;wall.x=12;
                interior.capture(hidden,1,50ms);interior.draw(400,1,.5,true,{},false);
                require(interior.models().size()==1 && interior.models()[0].pose.x==12,
                    "Fallback draw-list identity invented room-wall motion history");
            }
            {
                // Added-FOV recovery can submit a far side wall before the
                // native room transition. It must not expose the outdoor
                // layer beside a still-active entrance passage and door.
                auto bytes=geometry.bytes();
                bytes[0x8004]=bytes[0x8007]=std::uint8_t(-105);
                std::copy_n(bytes.begin()+0x100,28,bytes.begin()+0x140);
                std::copy_n(bytes.begin()+0x100,28,bytes.begin()+0x180);
                const assets::RomImage entrance_rom{std::move(bytes)};
                const auto entrance_symbols=assets::SymbolMap::parse(
                    "CHIKA_K2 $00008100\nKABE_AK4 $00008140\nKABE_TO2 $00008180\n");
                auto entry=wordmark;
                std::fill(entry.native_owners.begin(),entry.native_owners.end(),0);
                std::fill(entry.native_pixels.begin(),entry.native_pixels.end(),0);
                auto passage=letter;
                passage.source_key=0x7e2340;passage.source_draw_record=passage.native_owner;
                passage.z=200;
                auto door=passage;
                door.shape_address=0x8140;door.source_key=0x7e2341;
                door.native_owner=door.source_draw_record=0x1240;door.z=1000;
                entry.draws={passage,door};
                auto wall=passage;
                wall.shape_address=0x8180;wall.source_key=0x7e2342;
                wall.native_owner=0;wall.source_draw_record=0x1280;
                wall.native_culled=true;wall.x=5000;wall.z=500;
                for(unsigned width:{400U,800U})for(unsigned scale:{1U,3U}) {
                    render::Starfox2Presentation entrance{entrance_rom,entrance_symbols};
                    entrance.capture(entry,1,0ns);entrance.draw(width,scale,1.,true,{},false);
                    const auto before=entrance.frame().pixels();
                    const auto coverage=entrance.frame().write_coverage();
                    const auto row=(entry.screen.y1*8+passage.vanish_y)*scale;
                    const auto left=(width/2-152)*scale,right=(width/2+152)*scale;
                    require(coverage[row*entrance.frame().stored_width()+left]
                        && coverage[row*entrance.frame().stored_width()+right],
                        "Entrance test did not cover the expanded side strips");
                    auto recovered=entry;
                    recovered.draws.push_back(wall);++recovered.generation;
                    entrance.capture(recovered,1,50ms);entrance.draw(width,scale,1.,true,{},false);
                    require(entrance.frame().pixels()==before,
                        "Recovering a distant room wall ended entrance coverage early");
                }
            }
            logo.capture(wordmark,1,0ns);logo.draw(400,1,.5,true);
            const auto wings=[&] {
                const auto& f=logo.frame();bool left{},right{};
                for(unsigned y=24;y<216;++y)for(unsigned x=0;x<400;++x)
                    if(f.write_coverage()[std::size_t(y)*400+x]) {left|=x<88;right|=x>=312;}
                return left && right;
            };
            require(logo.models().size()==1 && wings() && logo.frame().get(200,120)==18,
                "Settled wordmark lost wide geometry or exact centre inks");
            wordmark.generation++;wordmark.draws[0].x=10;
            logo.capture(wordmark,1,50ms);logo.draw(400,1,.25,true);
            require(logo.models().size()==1 && logo.models()[0].pose.x==2.5 && wings(),
                "Visible moving letter bypassed its first fractional pose");
            logo.draw(400,1,.75,true);
            require(logo.models()[0].pose.x==7.5 && wings(),"Final letter motion or wide edge stepped");
            for(double a:{1.,.5}) {
                logo.draw(400,1,a,true);
                require(wings() && logo.models().size()==1,"Native letter handoff clipped its full extent");
            }
            require(logo.frame().get(200,120)==17,"Moving letter restored a different source-time raster");
            wordmark.generation++;logo.capture(wordmark,1,100ms);logo.draw(400,1,.5,true);
            require(wings() && logo.frame().get(200,120)==18,"Settled centre inks removed the letter wings");
            wordmark.generation++;wordmark.draws[0].animation_frame++;
            logo.capture(wordmark,1,150ms);logo.draw(400,1,.5,true);
            require(logo.frame().get(200,120)==17,"Changing point animation was mistaken for settled geometry");
            wordmark.generation++;wordmark.draws[0].colour_frame++;
            logo.capture(wordmark,1,200ms);logo.draw(400,1,.5,true);
            require(logo.frame().get(200,120)==18,"Palette-only wordmark changes lost native inks");
            wordmark.generation++;wordmark.draws[0].animation_frame++;wordmark.draws[0].colour_frame++;
            logo.capture(wordmark,1,250ms);logo.draw(400,1,.5,true);
            require(logo.frame().get(200,120)==18 && wings(),
                "Rigid letter texture scroll lost the source ink or widescreen border");
        }
        {
            const auto geometry=line_rom();
            const auto beam_symbols=assets::SymbolMap::parse(
                "BEAM_0 $00008100\nFIREBR $00008300\nMARK_N $00008200\nBOSS_8_0 $00008400\nBEAM_1 $00018100\n");
            render::Starfox2Presentation beam{geometry,beam_symbols};
            require(beam.is_emissive_shape(0x8100) && beam.is_emissive_shape(0x8300)
                && !beam.is_emissive_shape(0x8200) && !beam.is_emissive_shape(0x8400)
                && !beam.is_emissive_shape(0x18100),"Beam query included lettering, bosses or bank-truncated symbols");
            auto source=scene;source.generation=1;source.bitmap_layers_valid=false;
            simulation::Starfox2DrawPacket packet;
            packet.source_key=1;packet.shape_address=0x8100;packet.shape_bank=1;
            packet.point_pointer=0x8000;packet.face_pointer=0x8100;packet.z=100;
            packet.vanish_x=112;packet.vanish_y=96;
            packet.rotation_matrix={32767,0,0,0,32767,0,0,0,32767};source.draws={packet};
            beam.capture(source,1,0ns);
            render::Framebuffer reference{400,224,2};reference.begin_write_coverage();
            const auto seed=[&](std::span<const render::Starfox2PresentedModel> models,
                const render::RenderSettings& settings,render::Framebuffer& target,render::SurfaceBuffer& surfaces) {
                require(models.size()==1 && models[0].emissive,"Beam lost its unlit model classification");
                render::SoftwareRenderer{settings}.draw(*models[0].shape,models[0].pose,reference,false);
                // Seed prior receivers with identical inks under the beam: a
                // colour-difference mask would fail to erase these normals.
                for(unsigned y=0;y<target.stored_height();++y)for(unsigned x=0;x<target.stored_width();++x) {
                    const auto i=std::size_t(y)*target.stored_width()+x;
                    target.set_stored(x,y,reference.pixels()[i],render::PixelLayer::three_d);
                    surfaces.set(x,y,{0,1,0,100},reference.pixels()[i]);
                }
                return false;
            };
            beam.draw(400,2,1,true,seed);
            std::size_t written{};
            for(unsigned y=0;y<reference.stored_height();++y)for(unsigned x=0;x<reference.stored_width();++x) {
                const auto i=std::size_t(y)*reference.stored_width()+x;
                if(!reference.write_coverage()[i])continue;
                ++written;
                require(beam.frame().pixels()[i]==reference.pixels()[i]
                    && beam.frame().layer_stored(x,y)==render::PixelLayer::world_geometry
                    && !beam.surfaces().get(x,y).valid,"Emissive software ink was shaded or retained an occluded receiver");
            }
            require(written && beam.surfaces().get(0,120).valid,"Beam erased unrelated receiver metadata");
            beam.draw(400,2,1,true,{},false);
            require(!beam.surfaces().width() && beam.models().size()==1,
                "Unlit fallback required optional normal/depth storage");
        }
        {
            // A three-dimensional wire cube cannot disappear merely because
            // one axis turns edge-on. Exercise every quadrant independently,
            // mixed rotations, source-camera crossings and both wide margins.
            const auto geometry=line_rom(0,true);
            render::Starfox2Presentation stress{geometry,symbols};
            simulation::Starfox2SceneFrame source;
            source.valid=true;source.screen=scene.screen;
            simulation::Starfox2DrawPacket packet;
            packet.source_key=0x7e1234;packet.shape_address=0x8100;packet.shape_bank=1;
            packet.point_pointer=0x8000;packet.face_pointer=0x8100;
            packet.vanish_x=112;packet.vanish_y=96;
            const auto matrix=[](double yaw,double pitch,double roll) {
                const double radians=std::acos(-1.)/180.;
                const double cy=std::cos(yaw*radians),sy=std::sin(yaw*radians);
                const double cp=std::cos(pitch*radians),sp=std::sin(pitch*radians);
                const double cr=std::cos(roll*radians),sr=std::sin(roll*radians);
                const std::array<double,9> rotation{cr*cy-sr*sp*sy,-sr*cp,cr*sy+sr*sp*cy,
                    sr*cy+cr*sp*sy,cr*cp,sr*sy-cr*sp*cy,-cp*sy,sp,cp*cy};
                std::array<std::int16_t,9> result{};
                for(unsigned i=0;i<9;++i)result[i]=std::int16_t(std::lround(rotation[i]*32767.));
                return result;
            };
            std::chrono::nanoseconds time{};
            unsigned visible{},hidden{},left_margin{},right_margin{},interpolated{};
            for(int side:{-1,1}) {
                auto crossing=packet;
                crossing.rotation_matrix=matrix(0,0,0);
                crossing.native_culled=true;crossing.source_draw_record=0x1234;
                crossing.x=side*130;crossing.z=4;
                source.draws={crossing};++source.generation;
                stress.capture(source,1,time+=50ms);
                source.draws.front().z=-8;++source.generation;
                stress.capture(source,1,time+=50ms);
                stress.draw(256,1,.5,true,{},false);
                require(stress.models().empty(),"Wide recovery leaked into the original field");
                stress.draw(400,1,.5,true,{},false);
                require(stress.models().size()==1 && stress.models()[0].pose.z==-2,
                    "A horizontal reject stopped moving when its pivot passed the camera");
                const auto coverage=stress.frame().write_coverage();
                bool wing=false;
                for(unsigned y=0;y<224;++y) {
                    const auto start=coverage.begin()+400*y+(side<0?0:312);
                    wing|=std::count(start,start+88,1)>0;
                }
                require(wing,"Near-clipped section of a wide model disappeared");
            }
            for(unsigned mode=0;mode<3;++mode)for(unsigned angle=0;angle<360;angle+=30) {
                packet.rotation_matrix=matrix(mode==0?angle:mode==2?angle/2.:0.,
                    mode==1?angle:mode==0?angle/3.:0.,mode==2?angle:mode==0?angle/2.:0.);
                for(int depth:{-256,1,64,512,4096})for(int side:{-1,0,1}) {
                    auto expected_rotation=packet.rotation_matrix;
                    packet.z=depth;
                    // At positive depths, the side objects sit just beyond
                    // the old viewport but inside the ultrawide field.
                    packet.x=std::int16_t(side*(depth>0?depth:256));
                    source.draws={packet};source.generation++;
                    stress.capture(source,1,time+=50ms);
                    std::vector<std::uint8_t> native;
                    for(unsigned width:{256U,400U,800U}) {
                        stress.draw(width,1,1,true,{},false);
                        require(stress.models().size()==1 && stress.models()[0].shape->vertices.size()==8,
                            "Rotating synthetic geometry lost its decoded source model");
                        const auto& frame=stress.frame();
                        const auto coverage=frame.write_coverage();
                        const auto count=std::count(coverage.begin(),coverage.end(),std::uint8_t{1});
                        if(depth==-256) {
                            require(count==0,"Fully behind-camera cube leaked projected geometry");++hidden;
                        }
                        if(side==0 && depth>=512) {
                            require(count>0,"In-frustum cube disappeared during a full rotation");++visible;
                            // These cubes fit entirely inside the source
                            // field, so widening must be a pure translation.
                            if(width==256)native=frame.pixels();
                            else for(unsigned y=0;y<224;++y)
                                require(std::equal(native.begin()+y*256,native.begin()+(y+1)*256,
                                    frame.pixels().begin()+y*width+(width-256)/2),
                                    "Widening changed contained source geometry");
                        }
                        if(width==800 && depth==512 && side) {
                            bool margin{};
                            const unsigned left=(width-256)/2+source.screen.x1*8;
                            const unsigned right=left+source.screen.width;
                            for(unsigned y=0;y<224;++y)for(unsigned x=0;x<width;++x)
                                if(coverage[std::size_t(y)*width+x] && (side<0?x<left:x>=right))margin=true;
                            require(margin,"Rotating object vanished at an ultrawide side boundary");
                            if(side<0)++left_margin;else ++right_margin;
                        }
                    }
                    if(depth>=512 && !side) {
                        source.generation++;source.draws[0].x=24;
                        expected_rotation=matrix(angle+15.,angle/3.+10.,angle/2.+5.);
                        source.draws[0].rotation_matrix=expected_rotation;
                        stress.capture(source,1,time+=50ms);
                        for(double alpha:{0.,.25,.5,.75,1.}) {
                            stress.draw(400,1,alpha,true,{},false);
                            require(stress.models().size()==1 && std::abs(stress.models()[0].pose.x-24*alpha)<1.e-9,
                                "Rotation stress lost fractional model-position correspondence");
                            const auto& rotation=stress.models()[0].pose.rotation_matrix;
                            if(alpha==0.)require(rotation==packet.rotation_matrix,
                                "Rotation interpolation changed its source start matrix");
                            if(alpha==1.)require(rotation==expected_rotation,
                                "Rotation interpolation changed its source endpoint matrix");
                            if(alpha==.5)require(rotation!=packet.rotation_matrix && rotation!=expected_rotation,
                                "Rotation interpolation snapped to a source endpoint");
                            for(unsigned row=0;row<3;++row)for(unsigned other=0;other<3;++other) {
                                double dot{};
                                for(unsigned axis=0;axis<3;++axis)
                                    dot+=double(rotation[row*3+axis])*rotation[other*3+axis]/(32767.*32767.);
                                require(std::abs(dot-(row==other?1.:0.))<.002,
                                    "Interpolated rotation lost its orthonormal camera basis");
                            }
                            ++interpolated;
                        }
                    }
                    require(source.draws[0].rotation_matrix==expected_rotation && source.draws[0].z==packet.z,
                        "Geometry stress mutated captured source endpoints");
                }
            }
            require(visible && hidden && left_margin==36 && right_margin==36 && interpolated==360,
                "Geometry rotation stress skipped a visibility or interpolation category");
        }
        const bool scaled_scan=argc==5 && std::string_view(argv[4])=="--scan-campaign-2x";
        const bool scan=scaled_scan || (argc==5 && std::string_view(argv[4])=="--scan-campaign");
        require(argc==1 || argc==3 || argc==4 || scan,
            "usage: starfox2_presentation_tests [SOURCE_ROM SYMBOLS [CAMPAIGN [--scan-campaign|--scan-campaign-2x]]]");
        if(argc>=3) {
            const auto source_rom=assets::RomImage::load(argv[1]);
            const auto source_symbols=assets::SymbolMap::load(argv[2]);
            if(scan) {
                // Inspect the midpoint of every completed bitmap job. The
                // callback accepts recorded draws without requiring a GPU.
                simulation::Starfox2Session game{source_rom,source_symbols};
                render::Starfox2Presentation poses{source_rom,source_symbols};
                std::ifstream inputs(argv[3]);
                std::chrono::nanoseconds time{};
                unsigned ticks{},buttons{},slices{},jobs{},crossings{},visible_crossings{},rejections{},unconfirmed{};
                unsigned fractional_jobs{},fragment_jobs{};
                const auto no_shadow_mesh=[&](std::uint32_t address) {
                    for(auto name:{"DA_HA_TA","DA_HA_YO","CLIPSHAPE","CLIPSHAPE2"})
                        for(auto symbol:source_symbols.find(name))if(symbol==address)return true;
                    return false;
                };
                while(inputs>>std::dec>>ticks) {
                    require(ticks && bool(inputs>>std::hex>>buttons),"Invalid campaign input run");
                    for(unsigned i=0;i<ticks;++i) {
                        ++slices;
                        time+=game.advance(buttons).duration;
                        const auto& scene=game.scene_frame();
                        if(!scene.valid || scene.generation==poses.generation())continue;
                        poses.capture(scene,game.source_word("KW_GAMEMODE"),time);
                        if(!scene.bitmap_layers_valid)continue;
                        poses.draw(400,scaled_scan?2U:1U,.5,true,[](auto&&...){return true;},false);
                        if(scaled_scan) {
                            bool fractional=false,fragments=false;
                            for(const auto& model:poses.models())if(model.shadow && model.raster) {
                                if(!model.shape) {
                                    fragments=true;
                                    for(const auto& span:model.raster->commands) {
                                        require(!span.textured && !((span.top|span.bottom|span.left|span.right)&1)
                                            && span.bottom==span.top+2 && span.even==span.odd,
                                            "Source shadow fragment changed scale or ink");
                                        const unsigned y=span.top/2-scene.screen.y1*8;
                                        for(int x=span.left/2;x<span.right/2;++x) {
                                            const unsigned px=x-72-scene.screen.x1*8;
                                            require(px<scene.screen.width && y<scene.screen.visible_height
                                                && scene.native_pixels[y*scene.screen.width+px]==(span.even&15U),
                                                "Source shadow fragment changed footprint");
                                        }
                                    }
                                    continue;
                                }
                                for(const auto& span:model.raster->commands) {
                                    require(span.dv==2 && span.textured==3 && span.top/2==(span.bottom-1)/2,
                                        "Campaign shadow crossed a checkerboard row");
                                    require(!(span.left&1) || span.right==span.left+1,
                                        "Campaign shadow lost horizontal dither alignment");
                                    fractional|=((span.left|span.right)&1)!=0;
                                }
                            }
                            fractional_jobs+=fractional;
                            fragment_jobs+=fragments;
                        }
                        ++jobs;
                        unconfirmed+=poses.unconfirmed_shadows()!=0;
                        rejections+=poses.rejected_models()>poses.unconfirmed_shadows();
                        for(std::size_t j=0;j<scene.draws.size();++j) {
                            const auto& draw=scene.draws[j];
                            if(!draw.shadow || draw.z>0
                                || !draw.source_draw_record || (draw.source_key&0xff0000)!=0x7e0000
                                || !(draw.source_key&0xffff))continue;
                            const bool visible=!draw.native_culled && draw.native_owner &&
                                std::find(scene.native_owners.begin(),scene.native_owners.end(),draw.native_owner)
                                    !=scene.native_owners.end();
                            if(!visible && (!draw.native_culled || draw.native_owner))continue;
                            // The flattened fire duplicate and plane-only
                            // controllers must never enter the model list.
                            if(no_shadow_mesh(draw.shape_address)) {
                                require(!poses.presented_pose(j),"A non-drawing shadow acquired a mesh");
                                continue;
                            }
                            if(!poses.presented_pose(j)) {
                                std::cerr<<"Missing side shadow at slice "<<slices<<" draw "<<j
                                    <<" shape "<<draw.shape_address<<'\n';
                                throw std::runtime_error("Camera pivot culled a recovered shadow");
                            }
                            if(visible)++visible_crossings;
                            else ++crossings;
                        }
                    }
                }
                require(inputs.eof() && jobs && crossings && visible_crossings,"Campaign missed shadow crossings");
                if(scaled_scan) {
                    require(fractional_jobs,"No subpixel shadow edges in 2x campaign replay");
                    std::cout<<fractional_jobs<<" jobs with subpixel shadow edges\n";
                }
                if(scaled_scan)std::cout<<fragment_jobs<<" jobs with verified shadow fragments\n";
                std::cout<<slices<<" slices, "<<jobs<<" bitmap jobs, "<<crossings
                    <<" side and "<<visible_crossings<<" visible shadows behind the eye, "
                    <<unconfirmed<<" jobs with unconfirmed shadows, "
                    <<rejections<<" jobs with other rejections\n";
            }
            if(argc>=4) {
                simulation::Starfox2Session game{source_rom,source_symbols};
                render::Starfox2Presentation entrance{source_rom,source_symbols};
                std::ifstream inputs(argv[3]);
                unsigned ticks=0,buttons=0,checked=0;
                render::Starfox2ShotTracker shots;
                render::Starfox2DisplayQueue flight;
                std::uint64_t submitted=UINT64_MAX;
                unsigned epoch=0,shot_checks=0;
                unsigned target_frames=0,identified_targets=0;
                std::chrono::nanoseconds time{};
                for(unsigned i=0;i<=9228;++i) {
                    if(!ticks)require(bool(inputs>>std::dec>>ticks>>std::hex>>buttons) && ticks,
                        "Campaign ended before the first door");
                    --ticks;
                    time+=game.advance(buttons).duration;
                    const auto& scene=game.scene_frame();
                    if(!scene.valid || scene.generation!=submitted) {
                        submitted=scene.valid?scene.generation:UINT64_MAX;
                        if(scene.valid && game.source_word("KW_GAMEMODE")==1 &&
                            std::any_of(scene.overlay_coverage.begin(),scene.overlay_coverage.end(),
                                [](unsigned tag){return (tag&15U)==3;})) {
                            ++target_frames;
                            if(scene.target_owner)++identified_targets;
                        }
                        const bool scripted=scene.valid && (game.source_word("DEMOMODE")&255)!=0;
                        const bool cut=scene.valid && shots.observe(scripted,
                            {game.source_word("VIEWPOSX"),game.source_word("VIEWPOSY"),game.source_word("VIEWPOSZ")});
                        const bool reset=flight.push(scene,flight.delayed(game.source_word("KW_GAMEMODE"),scripted,false),cut);
                        if(reset)++epoch;
                        const auto& shown=flight.displayed(scene);
                        if(reset || !shown.valid || shown.generation!=entrance.generation())
                            entrance.capture(shown,epoch,time);
                        if(reset && shown.valid)
                            require(entrance.alpha(0ns)==1.,"Displayed shot blended across a camera cut");
                        if(i==8956) {
                            require(!cut,"Camera reset before the scripted move");
                            ++shot_checks;
                        }
                        if(i==8963 || i==9101 || i==9197) {
                            require(cut,"Missed a scripted camera jump");
                            ++shot_checks;
                        }
                    }
                    if(i==1314) {
                        entrance.draw(398,1,.5,true);
                        require(!entrance.rejected_models(),"Intro clip command treated as failed geometry");
                    }
                    if(i<9198)continue;
                    for(auto width:{398U,524U})for(double alpha:{.25,.75,1.}) {
                        entrance.draw(width,1,alpha,true);
                        auto coverage=entrance.frame().write_coverage();
                        for(unsigned y:{60U,112U,160U})for(unsigned x:{4U,width-5})
                            require(coverage[y*width+x],"Entrance revealed the outdoor layer beside the door");
                        ++checked;
                    }
                }
                require(shot_checks==4,"Campaign skipped a camera checkpoint");
                std::cout<<"Identified targets on "<<identified_targets<<"/"<<target_frames<<" tagged jobs\n";
                require(target_frames>0 && identified_targets==target_frames,
                    "Campaign target text lost its published object identity");
                std::cout<<checked<<" entrance views covered both margins, "<<shot_checks<<" camera checks passed\n";
            }
            simulation::Starfox2Session source{source_rom,source_symbols};
            render::Starfox2Presentation live{source_rom,source_symbols};
            std::chrono::nanoseconds elapsed{};
            bool generated_motion{},extra_geometry{};
            unsigned captures{};
            unsigned positive_projection{},negative_projection{},dust_projections{},particle_projections{};
            const auto check_projection=[&](const auto& point) {
                // Near dust can normalize coordinates before its multiply.
                // Far points use these exact signed inputs and ROM reciprocal.
                if(!point.projected_valid || point.line || point.z<=256)return false;
                const auto reciprocal=simulation::wrap16(point.projection_reciprocal);
                const auto coordinate=[&](std::int16_t value,std::int16_t vanish,std::int16_t actual) {
                    // Divide the complete product with floor rounding as an
                    // independent oracle for GSU FMULT's signed high word.
                    // Narrowing the product first collapses it to -1 or zero.
                    const auto product=std::int64_t(value)*reciprocal;
                    const auto offset=product>=0?product/65536:-((-product+65535)/65536);
                    require(actual==simulation::wrap16(offset+vanish),
                        "Source effect projection truncated the signed full-width product");
                    positive_projection+=offset>4;negative_projection+=offset<-4;
                };
                coordinate(point.x,point.vanish_x,point.projected_x);
                coordinate(point.y,point.vanish_y,point.projected_y);
                return true;
            };
            const auto check_projections=[&](const simulation::Starfox2SceneFrame& frame) {
                // The passive plot observer can replace a clipped dust
                // endpoint with its first surviving native pixel.
                for(const auto& point:frame.dust)
                    if(point.projected_x>1 && point.projected_y>1
                        && point.projected_x<int(frame.screen.width)-2
                        && point.projected_y<int(frame.screen.visible_height)-2)
                        dust_projections+=check_projection(point);
                for(const auto& point:frame.particles)particle_projections+=check_projection(point);
            };
            for(unsigned slice=0;slice<4000 && !(generated_motion && extra_geometry);++slice) {
                elapsed+=source.advance(0).duration;
                const auto& completed=source.scene_frame();
                if(!completed.valid || completed.generation==live.generation())continue;
                check_projections(completed);
                live.capture(completed,1,elapsed);++captures;
                if(completed.draws.empty())continue;
                const auto before_vram=source.ppu_state().vram;
                const auto source_frame=source.source_word("GAMEFRAME");
                live.draw(400,2,.25,true);
                const auto quarter=live.frame().pixels();
                const auto tags=live.frame().layer_tags();
                const auto mask=live.frame().write_coverage();
                const std::vector<std::uint8_t> coverage(mask.begin(),mask.end());
                live.draw(400,2,.25,true,{},false);
                require(live.surfaces().width()==0 && live.surfaces().height()==0 &&
                    quarter==live.frame().pixels() && tags==live.frame().layer_tags() &&
                    std::ranges::equal(coverage,live.frame().write_coverage()),
                    "Skipping unused SF2 surface data changed the visible model");
                live.draw(400,2,.75,true);
                require(live.surfaces().width()==800,"Surface data did not resume");
                generated_motion|=quarter!=live.frame().pixels();
                const auto& output=live.frame();
                const auto left=(72U+completed.screen.x1*8U)*2U;
                const auto right=left+completed.screen.width*2U;
                for(unsigned y=0;y<output.stored_height() && !extra_geometry;++y)
                    for(unsigned x=0;x<output.stored_width();++x)
                        if((x<left || x>=right) && output.write_coverage()[std::size_t(y)*output.stored_width()+x]) {
                            extra_geometry=true;break;
                        }
                require(source.ppu_state().vram==before_vram && source.source_word("GAMEFRAME")==source_frame,
                    "Generated presentation changed the source");
            }
            require(generated_motion,"Actual source geometry never produced an intermediate pose");
            require(extra_geometry,"Expanded clip never rendered actual geometry outside the native viewport");
            // Follow the first intro burst. The native plotter is independent
            // of the host's projected coordinates. Ignore occluded particles,
            // but require surviving ink well away from the vanishing point.
            bool left_hit=false,right_hit=false,particle_motion=false;
            const auto& fire=source_symbols.find("FIERYFONT_C");
            require(fire.size()==1,"Missing intro fire material");
            bool left_only=false,full_wipe=false;
            for(unsigned slice=0;slice<1200 && !(left_hit && right_hit && particle_motion);++slice) {
                elapsed+=source.advance(0).duration;
                const auto& frame=source.scene_frame();
                if(!frame.valid || !frame.bitmap_layers_valid || frame.generation==live.generation())continue;
                check_projections(frame);
                live.capture(frame,1,elapsed);
                if(!full_wipe) {
                    std::vector<std::uint16_t> owners;
                    for(const auto& d:frame.draws)
                        if(d.native_owner && d.colour_pointer==std::uint16_t(fire.front())
                            && d.clip_plane!=render::SoftwareRenderer::ClipPlane{})
                            owners.push_back(d.native_owner);
                    if(!owners.empty()) {
                        live.draw(400,1,.5,true);
                        unsigned count=0,right=0;
                        for(std::size_t i=0;i<frame.native_pixels.size();++i) {
                            if(!frame.native_pixels[i] || std::find(owners.begin(),owners.end(),
                                frame.native_owners[i])==owners.end())continue;
                            const unsigned x=i%frame.screen.width,y=i/frame.screen.width;
                            require(live.frame().get(72+frame.screen.x1*8+x,frame.screen.y1*8+y)
                                ==((frame.screen.palette1>>10U)&7U)*16U+frame.native_pixels[i],
                                "Rotating logo lost the clipped fire texture");
                            ++count;right=std::max(right,x);
                        }
                        if(count>100 && right<frame.screen.width/2)left_only=true;
                        if(left_only && right>frame.screen.width*9/10)full_wipe=true;
                    }
                }
                if(frame.particles.empty())continue;
                live.draw(400,1,.5,true);
                const auto midpoint=live.frame().pixels();
                live.draw(400,1,1.,true);
                const auto base=((frame.screen.palette1>>10U)&7U)*16U;
                for(const auto& dot:frame.particles) {
                    if(!dot.projected_valid || dot.line || !dot.native_owner || !dot.ink)continue;
                    const int x=dot.projected_x,y=dot.projected_y;
                    if(x<0 || x>=frame.screen.width || y<0 || y>=frame.screen.visible_height)continue;
                    const auto at=std::size_t(y)*frame.screen.width+x;
                    if(frame.native_owners[at]!=dot.native_owner || frame.native_pixels[at]!=dot.ink)continue;
                    const auto px=72+frame.screen.x1*8+x,py=frame.screen.y1*8+y;
                    require(live.frame().get(px,py)==base+dot.ink,"Native particle endpoint lost its ink");
                    particle_motion|=midpoint[py*400+px]!=base+dot.ink;
                    left_hit|=x<dot.vanish_x-4;
                    right_hit|=x>dot.vanish_x+4;
                }
            }
            require(left_hit && right_hit,"Intro particle projection disagrees with native plots on either side");
            require(dust_projections && particle_projections && positive_projection && negative_projection,
                "Signed effect-projection regression missed dust, particles or an offset direction");
            require(full_wipe,"Logo fire did not wipe from left to right");
            require(particle_motion,"Intro particles stayed fixed at their native endpoints");
            std::cout<<"Actual SF2: "<<captures<<" captures produced intermediate motion and extra field of view\n";
        }
        std::cout<<"SF2 source-pose interpolation, cadence, cuts and wide coverage passed\n";
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
