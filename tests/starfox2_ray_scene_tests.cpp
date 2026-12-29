#include "starfox/render/starfox2_effects.hpp"
#include "starfox/render/gpu_raster.hpp"
#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
void require(bool value,const char* message) {if(!value)throw std::runtime_error(message);}
starfox::assets::Shape triangle(int radius) {
    starfox::assets::Shape shape;
    shape.vertices={{-radius,-radius,0},{radius,-radius,0},{0,radius,0}};
    shape.faces.push_back({-1,0,{0,0,-127},{0,1,2}});
    shape.colour_words={0x3f11};
    return shape;
}
}
int main() {
    using namespace starfox::render;
    try {
        require(gpu_pixel_layer(1U<<29U)==std::uint8_t(PixelLayer::world_geometry)
            && gpu_pixel_layer((1U<<29U)|(1U<<31U))==std::uint8_t(PixelLayer::world_geometry),
            "Emissive GPU readback became a lit model, including dithered beams");
        require(gpu_pixel_layer(1U<<31U)==std::uint8_t(PixelLayer::three_d),
            "Ordinary dithered model layer changed");
        const auto receiver=triangle(40),blocker=triangle(8);
        {
            auto textured=triangle(20);
            textured.vertices[2].z=-120;
            textured.colour_words={0x4000};
            textured.colour_materials={{0x4000,{}}};
            starfox::assets::TextureImage tex;
            tex.descriptor=0x4000;tex.u_mask=tex.v_mask=1;
            tex.coordinates={{{0,0},{1,0},{1,1},{0,1}}};
            tex.texels={1,2,3,4};
            textured.textures.push_back(tex);
            RenderPose pose;pose.z=100;pose.continuous_geometry=true;pose.subpixel_projection=true;
            Framebuffer image(256,224);
            RenderSettings clip;clip.focal_length=128;
            const auto visible=[&] {
                SoftwareRenderer{clip}.draw(textured,pose,image,true);
                return std::any_of(image.pixels().begin(),image.pixels().end(),[](auto v){return v!=0;});
            };
            require(!visible(),"SF1 texture clipping changed");
            clip.clip_textured_faces=true;
            require(visible(),"SF2 camera crossing dropped the whole textured face");
        }
        RenderPose receiver_pose;receiver_pose.z=200;receiver_pose.vanish_x=128;receiver_pose.vanish_y=112;
        auto blocker_pose=receiver_pose;blocker_pose.x=20;blocker_pose.z=180;
        std::array<Starfox2PresentedModel,3> models{{
            {&receiver,receiver_pose,false,1},{&blocker,blocker_pose,false,2},{&receiver,receiver_pose,true,3}}};
        RenderSettings settings;settings.colour_index_base=32;
        shadows::Scene scene;
        const auto stats=build_starfox2_ray_scene(models,settings,scene,true);
        require(stats.models==2 && stats.native_shadows==1 && stats.triangles==2,
            "Actual models and flattened native shadows were not distinguished");
        require(std::all_of(scene.triangles().begin(),scene.triangles().end(),[](const auto& t) {
            return t.reflection_valid && t.reflection_even==33 && t.reflection_odd==33;
        }),"Ray reflections lost the actual model palette bank");
        const auto hit=scene.nearest({}, {0,0,1},1,1000);
        require(hit && std::abs(*hit-200)<1e-9,"Ray receiver is not the transformed source face");
        require(scene.occluded({0,0,200},{.7071067811865475,0,-.7071067811865475}),
            "Actual off-axis model did not occlude the light ray");
        Framebuffer geometry{256,224};geometry.enable_layer_tags(true);geometry.begin_write_coverage();
        const auto camera=starfox2_ray_camera(models,geometry,settings,1,0);
        require(camera && camera->center_x==128 && camera->center_y==112 && camera->focal_length==256,
            "Ray camera drifted from the raster projection");
        std::vector<std::uint8_t> mask;
        shadows::render_mask(scene,*camera,{1,0,-1},{},mask);
        const auto center=112*256+128;
        require(mask[center]==160,"Real model-to-model shadow ray did not reach the mask");
        models[1].emissive=true;
        (void)build_starfox2_ray_scene(models,settings,scene,true);
        shadows::render_mask(scene,*camera,{1,0,-1},{},mask);
        require(mask[center]==0 && scene.triangle_count()==1,"Light beam became a solid shadow caster");
        models[1].emissive=false;
        (void)build_starfox2_ray_scene(models,settings,scene,true);
        shadows::render_mask(scene,*camera,{1,0,-1},{},mask);
        std::vector<shadows::Scene::GpuNode> gpu_nodes;
        std::vector<shadows::Scene::GpuTriangle> gpu_triangles;
        require(scene.pack_gpu(gpu_nodes,gpu_triangles) && gpu_triangles.size()==2,
            "Shared portable/hardware ray geometry export failed");

        geometry.clear();std::fill_n(geometry.write_coverage_data(),geometry.pixels().size(),std::uint8_t{0});
        geometry.mark_written(center);
        Framebuffer composed{256,224};composed.enable_layer_tags(true);composed.clear();
        constrain_starfox2_ray_mask(geometry,composed,mask);
        require(mask[center]==160 && std::count_if(mask.begin(),mask.end(),[](auto n){return n!=0;})==1,
            "Ray results escaped explicit geometry coverage");
        composed.layer_tags()[center]=std::uint8_t(PixelLayer::two_d);
        constrain_starfox2_ray_mask(geometry,composed,mask);
        require(mask[center]==0,"Ray result darkened native HUD artwork");
        composed.layer_tags()[center]=std::uint8_t(PixelLayer::three_d);
        mask.assign(geometry.pixels().size(),160);
        SurfaceBuffer surfaces{256,224};
        constrain_starfox2_ray_mask(geometry,composed,mask,&surfaces);
        require(mask[center]==0,"Native baseline without host depth became a ray receiver");
        surfaces.set(128,112,{0,0,-1,200},0);mask[center]=160;
        constrain_starfox2_ray_mask(geometry,composed,mask,&surfaces);
        require(mask[center]==160,"Opaque black model surface lost ray ownership");
        composed.layer_tags()[center]=std::uint8_t(PixelLayer::world_geometry);
        constrain_starfox2_ray_mask(geometry,composed,mask,&surfaces);
        require(mask[center]==0,"Emissive world ink inherited an occluded model receiver");
        composed.layer_tags()[center]=std::uint8_t(PixelLayer::three_d);mask[center]=160;
        composed.pixels()[center]=1;
        constrain_starfox2_ray_mask(geometry,composed,mask,&surfaces);
        require(mask[center]==0,"Native overlay retained stale host surface ownership");

        models[1].pose.x=200;
        (void)build_starfox2_ray_scene(models,settings,scene,false);
        shadows::render_mask(scene,*camera,{1,0,-1},{},mask);
        require(mask[center]==0 && scene.triangle_count()==2,"Moving source object left a stale ray occluder");
        models[1].pose.vanish_x+=1;
        require(!starfox2_ray_camera(models,geometry,settings),"Mixed source camera projections were accepted");
        models[1].pose.vanish_x=std::numeric_limits<double>::quiet_NaN();
        require(!starfox2_ray_camera(models,geometry,settings),"Nonfinite source camera was accepted");
        const auto empty=build_starfox2_ray_scene({},settings,scene,true);
        require(!empty.triangles && !scene.nearest({}, {0,0,1},1,1000),"Empty source scene invented receiver geometry");
        Framebuffer scaled{320,224,2};
        const auto scaled_camera=starfox2_ray_camera(std::span{models}.first(1),scaled,settings);
        require(scaled_camera && scaled_camera->width==640 && scaled_camera->height==448
            && scaled_camera->focal_length==512 && scaled_camera->center_x==256,
            "Render Upscale changed the ray geometry's field of view");
        std::cout<<"SF2 shared source ray geometry, real occlusion, reflection materials, coverage/HUD ownership and camera validation passed\n";
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
