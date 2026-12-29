#pragma once
#include "starfox/render/starfox2_presentation.hpp"
#include "starfox/render/shadow_mask.hpp"

namespace starfox::render {
struct Starfox2RaySceneStats {
    std::size_t models{},native_shadows{},triangles{};
};

// Reuses the renderer's animated, exploded, transformed caster geometry.
// Native flattened shadow draws are artwork, never ray occluders. Reflection
// material capture uses the same bounded flat-material path as Original/EX.
[[nodiscard]] Starfox2RaySceneStats build_starfox2_ray_scene(
    std::span<const Starfox2PresentedModel>,const RenderSettings&,
    shadows::Scene&,bool reflection_materials=false);

// All packets in a camera must agree on projection. Split-screen and glasses
// views need independent callers; a mixed camera is rejected explicitly.
[[nodiscard]] std::optional<shadows::Camera> starfox2_ray_camera(
    std::span<const Starfox2PresentedModel>,const Framebuffer&,
    const RenderSettings&,unsigned quality=2,unsigned softness=2) noexcept;

// Partial source capture does not provide native terrain/depth receivers.
// Keep CPU ray results on geometry actually presented by this capture, and
// exclude source HUD/portraits/text that won the final compositor priority.
void constrain_starfox2_ray_mask(const Framebuffer& geometry,
    const Framebuffer& composed,std::vector<std::uint8_t>& mask,
    const SurfaceBuffer* surfaces=nullptr);
} // namespace starfox::render
