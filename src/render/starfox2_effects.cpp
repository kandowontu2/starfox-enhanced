#include "starfox/render/starfox2_effects.hpp"
#include <cmath>
#include <stdexcept>

namespace starfox::render {
Starfox2RaySceneStats build_starfox2_ray_scene(std::span<const Starfox2PresentedModel> models,
    const RenderSettings& settings,shadows::Scene& scene,bool reflection_materials) {
    scene.clear();scene.capture_reflection_materials(reflection_materials);
    const SoftwareRenderer renderer{settings};
    Starfox2RaySceneStats stats;
    for(const auto& model:models) {
        if(model.shadow) {++stats.native_shadows;continue;}
        // SF2 draws solid meshes for light shafts, fire and shots. These
        // do not occlude the scene or supply reflection geometry.
        if(!model.shape || model.emissive) continue;
        renderer.collect_clipped_casters(*model.shape,model.pose,scene,model.clip_plane);
        ++stats.models;
    }
    scene.build();stats.triangles=scene.triangle_count();
    return stats;
}
std::optional<shadows::Camera> starfox2_ray_camera(std::span<const Starfox2PresentedModel> models,
    const Framebuffer& frame,const RenderSettings& settings,unsigned quality,unsigned softness) noexcept {
    if(!frame.stored_width() || !frame.stored_height() || !std::isfinite(settings.focal_length)
        || settings.focal_length<=0) return {};
    const Starfox2PresentedModel* first{};
    for(const auto& model:models) {
        if(model.shadow || model.emissive || !model.shape) continue;
        if(!std::isfinite(model.pose.vanish_x) || !std::isfinite(model.pose.vanish_y)) return {};
        if(first && (model.pose.vanish_x!=first->pose.vanish_x || model.pose.vanish_y!=first->pose.vanish_y)) return {};
        first=&model;
    }
    if(!first) return {};
    const double scale=frame.draw_scale();
    return shadows::Camera{frame.stored_width(),frame.stored_height(),
        settings.focal_length*scale,first->pose.vanish_x*scale,first->pose.vanish_y*scale,
        0,std::clamp(quality,1U,3U),std::min(softness,3U)};
}
void constrain_starfox2_ray_mask(const Framebuffer& geometry,const Framebuffer& composed,
    std::vector<std::uint8_t>& mask,const SurfaceBuffer* surfaces) {
    if(!geometry.tracks_write_coverage() || geometry.write_coverage().size()!=geometry.pixels().size()
        || !composed.layer_tags_enabled() || geometry.stored_width()!=composed.stored_width()
        || geometry.stored_height()!=composed.stored_height() || mask.size()!=composed.pixels().size()
        || (surfaces && (surfaces->width()!=composed.stored_width() || surfaces->height()!=composed.stored_height())))
        throw std::invalid_argument{"SF2 ray mask requires matching geometry coverage and composed layer tags"};
    for(std::size_t i=0;i<mask.size();++i) {
        const bool actual_surface=!surfaces || (surfaces->samples()[i].valid
            && surfaces->samples()[i].palette_index==composed.pixels()[i]);
        const auto layer=static_cast<PixelLayer>(composed.layer_tags()[i]);
        const bool receiver=layer==PixelLayer::three_d || layer==PixelLayer::textured_geometry
            || layer==PixelLayer::terrain_geometry;
        if(!geometry.write_coverage()[i] || !receiver
            || !actual_surface) mask[i]=0;
    }
}
} // namespace starfox::render
