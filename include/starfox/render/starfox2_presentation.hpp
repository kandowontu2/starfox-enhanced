#pragma once
#include "starfox/assets/shape_decoder.hpp"
#include "starfox/render/software_renderer.hpp"
#include "starfox/simulation/starfox2_scene.hpp"
#include <array>
#include <chrono>
#include <functional>
#include <memory>

namespace starfox::render {
struct Starfox2HudLayout;
// SF2's reciprocal projection uses FMULT without the Original game's ROL.
inline constexpr double starfox2_focal_length=128.0;
// Scripted shots can change DEMOMODE several jobs before copying the new
// position to VIEWPOS. Observe the camera at completed model jobs instead.
class Starfox2ShotTracker {
    std::array<std::uint16_t,3> previous_{};
    bool active_{},initialized_{};
public:
    bool observe(bool scripted,std::array<std::uint16_t,3> position) noexcept {
        std::int64_t squared=0;
        for(unsigned axis=0;axis<3;++axis) {
            const auto delta=std::int16_t(position[axis]-previous_[axis]);
            squared+=std::int64_t(delta)*delta;
        }
        // Use distance across all axes for diagonal cuts such as SUISEI.
        const bool cut=initialized_ && (active_ || scripted) && squared>=512*512;
        previous_=position;
        active_=scripted;
        initialized_=true;
        return cut;
    }
};
// TRANS.ASM builds the next draw list while transferring an older bitmap.
// In scripted fly-ins and credits the sky and palette follow the displayed job. Keep
// the cut with its geometry, including when several jobs run in one present.
class Starfox2DisplayQueue {
    struct Job {simulation::Starfox2SceneFrame scene;bool cut{};};
    std::array<Job,3> jobs_{};
    unsigned head_{},count_{};
public:
    void reset() noexcept {head_=count_=0;}
    const simulation::Starfox2SceneFrame& displayed(const simulation::Starfox2SceneFrame& live) const {
        return count_?jobs_[head_].scene:live;
    }
    static constexpr bool delayed(unsigned mode,bool scripted,bool credits) {
        return (mode==1 && scripted) || (mode==4 && credits);
    }
    bool push(const simulation::Starfox2SceneFrame& live,bool delay,bool cut) {
        if(!delay || !live.valid) {
            const bool returning=count_!=0;
            reset();
            return returning || cut;
        }
        if(count_ && live.generation!=jobs_[(head_+count_-1)%3].scene.generation+1)reset();
        if(count_==3) {
            head_=(head_+1)%3;
            --count_;
        }
        auto& slot=jobs_[(head_+count_)%3];
        slot.scene=live;
        slot.cut=count_ && cut;
        ++count_;
        return count_==1 || (count_==3 && jobs_[head_].cut);
    }
};
[[nodiscard]] RenderPose starfox2_source_pose(const simulation::Starfox2DrawPacket&);
// The native GPU polygon span shader interpolates UVs affinely. Route SF2
// textured polygon meshes through the depth-correct span recorder at every
// distance, keeping those spans in the resident scene's painter order.
[[nodiscard]] bool starfox2_requires_texture_spans(const assets::Shape&,const RenderPose&) noexcept;
struct Starfox2PresentedModel {
    const assets::Shape* shape{};
    RenderPose pose;
    bool shadow{};
    std::uint64_t key{};
    bool emissive{};
    // Source point/sprite inks share the model painter list. These batches
    // have no shape or receiver normals and retain their exact draw boundary.
    const RasterCommands* raster{};
    SoftwareRenderer::ClipPlane clip_plane{};
};
// Generated poses belong to presentation only and never return to source RAM.
// Position, rotation, camera origin and bounded increasing explosion progress
// interpolate. Adjacent topology-compatible point frames of known source
// objects also morph in presentation-owned shapes. Proven source point/sprite
// lifetimes also interpolate their projection; colour/material state is discrete.
// Unknown owners and unsupported source passes keep their native snapshots.
[[nodiscard]] RenderPose interpolate_starfox2_pose(const RenderPose& previous,
    const RenderPose& current,double alpha) noexcept;

class Starfox2Presentation {
public:
    Starfox2Presentation(const assets::RomImage&,const assets::SymbolMap&);
    ~Starfox2Presentation();
    Starfox2Presentation(const Starfox2Presentation&)=delete;
    Starfox2Presentation& operator=(const Starfox2Presentation&)=delete;
    void reset() noexcept;
    void capture(const simulation::Starfox2SceneFrame&,std::uint64_t scene_epoch,
        std::chrono::nanoseconds source_time);
    [[nodiscard]] double alpha(std::chrono::nanoseconds since_capture,bool original_speed=false) const noexcept;
    // Partial captures draw only the added field of view. Their native bitmap
    // remains authoritative until terrain and non-object GSU passes are captured.
    using ModelBatch = std::function<bool(std::span<const Starfox2PresentedModel>,
        const RenderSettings&,Framebuffer&,SurfaceBuffer&)>;
    // Disable only when no presentation effect consumes normals/depth. Pixel
    // coverage, palette indices and layer ownership are independent metadata.
    // Supply the displayed flight HUD layout to keep altitude artwork aligned
    // with its right-hand instruments. Without it, retain source coordinates.
    void draw(std::uint32_t width,std::uint32_t scale,double alpha,
        bool native_viewport=false,const ModelBatch& submit={},bool surface_metadata=true,
        bool separate_charge=false,const Starfox2HudLayout* hud=nullptr);
    [[nodiscard]] const Framebuffer& frame() const noexcept;
    [[nodiscard]] const SurfaceBuffer& surfaces() const noexcept;
    // Source draw index, before rejected packets and interleaved effect spans.
    [[nodiscard]] const RenderPose* presented_pose(std::size_t draw_index) const noexcept;
    [[nodiscard]] std::span<const std::uint8_t> late_pixels() const noexcept;
    // Model/shape pointers belong to this presentation and are valid until
    // the next draw/reset/destruction; source assets are never mutated.
    [[nodiscard]] std::span<const Starfox2PresentedModel> models() const noexcept;
    // Presentation-only geometry; unknown source owners remain discrete.
    [[nodiscard]] std::span<const simulation::Starfox2ColourWindowCircle> colour_windows() const noexcept;
    [[nodiscard]] std::size_t supported_models() const noexcept;
    [[nodiscard]] std::size_t rejected_models() const noexcept;
    // Subset of rejections with a decoded shadow but no surviving source ink.
    [[nodiscard]] std::size_t unconfirmed_shadows() const noexcept;
    [[nodiscard]] bool has_scene() const noexcept;
    [[nodiscard]] bool replaces_native_bitmap() const noexcept;
    // Beam/weapon source shapes only; logo lettering and legacy unlit bosses
    // do not become light emitters merely because their models are unlit.
    [[nodiscard]] bool is_emissive_shape(std::uint32_t shape) const noexcept;
    [[nodiscard]] std::uint64_t generation() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace starfox::render
