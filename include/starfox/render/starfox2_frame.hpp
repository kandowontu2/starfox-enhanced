#pragma once
#include "starfox/render/framebuffer.hpp"
#include "starfox/render/palette.hpp"
#include "starfox/simulation/snes_ppu.hpp"
#include "starfox/simulation/starfox2_screen.hpp"
#include "starfox/simulation/starfox2_scene.hpp"
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace starfox::render {
// SF2 keeps both native background planes. Compose them with the existing
// tile/sprite drawers in cartridge priority order instead of replacing BG1
// with the Original experience's host geometry pass.
void draw_starfox2_frame(const simulation::SnesPpuState&, Framebuffer&) noexcept;

// A single model palette can represent all visible scanlines at this
// brightness. A spatially varying model colour needs full PPU composition.
// Use the same half-open row range as the final GPU layer clip. Text
// fades outside it still receive full per-line colour in the compositor.
std::optional<std::uint8_t> starfox2_model_brightness(const simulation::SnesPpuState&,
    unsigned top=0,unsigned bottom=224) noexcept;
// Conservative resident profile: per-row brightness, fixed-colour BG1/BG2 math,
// and no main-screen clipping. Subscreen-dependent effects keep CPU fallback.
bool starfox2_fixed_model_math_supported(const simulation::SnesPpuState&) noexcept;

// Deltas are relative to the display's automatic anchors, in native pixels.
struct Starfox2HudLayout {
    struct Offset { int x{},y{}; };
    struct Rect { int x,y,w,h; };
    static constexpr std::array<Rect,5> source{{
        {62,16,40,10},{200,14,40,42},{16,182,32,26},{206,157,34,51},{112,14,83,26}
    }};
    std::array<Offset,source.size()> offsets{};
    Rect destination(unsigned index,int width) const noexcept {
        auto r=source[index];
        const int extra=width-256;
        const int anchor=index==4?extra/2:!extra?0:index==0?16-r.x:
            index==2?0:extra;
        // Peppy/Slippy's charge frame starts eight pixels left of the
        // BLASTER label anchor. Keep that full footprint inside the canvas.
        const int left=index==3?8:0;
        r.x=std::clamp(r.x+anchor+offsets[index].x,left,width-r.w);
        r.y=std::clamp(r.y+offsets[index].y,14,208-r.h);
        return r;
    }
};

inline bool starfox2_charge_pixel(unsigned x,unsigned y,unsigned left=208) {
    if(y<168 || y>=176)return false;
    const unsigned inset=y==168 || y==175?2:y==169 || y==174?1:0;
    return x>=left+inset && x<240-inset;
}
// PLAYERS.INC gives the three pilot-dependent charge capacities. The source
// rounded frame retains their common right edge and identifies its left edge.
std::optional<unsigned> starfox2_charge_left(const simulation::Starfox2SceneFrame&);
bool starfox2_move_charge(const simulation::Starfox2SceneFrame&,const simulation::SnesPpuState&,
    const Starfox2HudLayout&,unsigned width);
struct Starfox2FrameOptions {
    // Supply only while this descriptor belongs to the displayed 3D scene.
    // Matching its column-major tilemap preserves the distinction between
    // GSU pixels and native HUD/portrait/text artwork without colour guesses.
    const simulation::Starfox2Screen* bitmap_screen{};
    // 0 selects the plane by its exact source tilemap; 1/2 force BG1/BG2.
    // Source screen mode swaps these planes for ordinary gameplay too.
    unsigned bitmap_background{};
    // Completed GSU snapshot, low-nibble inks in bitmap coordinates. A later
    // source job can write dialogue/portraits or erase pixels before display.
    // Preserve every displayed mismatch as native artwork, including zero.
    std::span<const std::uint8_t> reference_bitmap_pixels;
    // Optional host geometry, in the full presentation canvas. Coverage must
    // be explicit: palette index zero can be an opaque black polygon.
    const Framebuffer* world_frame{};
    // Resident GPU models may omit RGBA for a native-resolution underlay
    // with uniform ink, coverage and overlay ownership per logical pixel.
    // A wholly uncovered world frame may also omit RGBA: none can be sampled.
    std::span<const std::uint8_t> world_rgba;
    std::int32_t source_origin_x{}, source_origin_y{};
    // A partial capture must retain native geometry where the host did not
    // write. A complete scene capture can remove the old native bitmap too.
    bool replace_bitmap{};
    // Continue the other native BG plane and host geometry across the added
    // width and verified blank horizontal guards. OBJ, BG3, bitmap tiles and
    // arbitrary artwork replacing a guard remain in their native positions.
    bool extend_bitmap_horizontal{};
    // For a resident model batch, return the cartridge pixels above geometry
    // in indexed_frame().write_coverage(), including late GSU artwork.
    bool resident_models{};
    // Request per-native-pixel fixed-colour descriptors for resident geometry.
    // Unsupported effects reject draw_resident instead of losing source math.
    bool fixed_model_math{};
    std::span<const std::uint8_t> late_model_pixels;
    const Starfox2HudLayout* hud{};
    // Source circle inputs; permit only geometry-matched colour-window
    // continuation into added scenery. Native artwork keeps its PPU masks.
    std::span<const simulation::Starfox2ColourWindowCircle> colour_windows;
    // Raw source geometry validates HDMA; the span above may be interpolated.
    std::span<const simulation::Starfox2ColourWindowCircle> source_colour_windows;
    // Candidate FRIENDS.ASM origin. The displayed bitmap determines visibility.
    unsigned radio_y{};
    // Zero generation opts out for snapshots and non-world screens.
    std::uint64_t scroll_generation{},scroll_epoch{};
    double scroll_alpha{1.};
    const simulation::Starfox2SceneFrame* charge_source{};
    bool game_over{};
    // FRIENDS.ASM credits combine host models with native GSU text in one
    // bitmap. Preserve its cleared/text regions around local rows 48..149.
    bool credits{};
    // The resident compositor accepts native-pixel colour descriptors
    // (no temporal reconstruction or multisampled model colour).
    bool blend_model_under_hud{};
    // Source tick and display sample on the same simulation clock (seconds).
    // Negative tick keeps explicit pose-alpha sampling for offline callers.
    double scroll_tick{-1.},scroll_sample{};
};

// Caches the existing tile/sprite passes and resolves the source's native
// main/sub screens, colour windows, fixed colour and scanline brightness.
class Starfox2Compositor {
public:
    Starfox2Compositor();
    ~Starfox2Compositor();
    Starfox2Compositor(const Starfox2Compositor&)=delete;
    Starfox2Compositor& operator=(const Starfox2Compositor&)=delete;
    void draw(const simulation::SnesPpuState&,std::vector<std::uint8_t>& rgba);
    void draw(const simulation::SnesPpuState&,std::vector<std::uint8_t>& rgba,
        const Starfox2FrameOptions&);
    [[nodiscard]] const Framebuffer& indexed_frame() const noexcept;
    // Preserve the PPU's final colours when submitting its layers alongside
    // GPU geometry. Returns false if they need more than one indexed palette.
    bool prepare_gpu_palette(std::span<const std::uint8_t> rgba,Palette256& palette);
    // Submit indexed artwork with GPU models. Materialize only one temporary
    // colour per native pixel; indexed_frame() retains every scaled sample.
    bool draw_resident(const simulation::SnesPpuState&, const Starfox2FrameOptions&, Palette256&);
    // Row-major logical canvas, valid until the next draw. Empty unless a
    // successful draw_resident requested fixed_model_math. Bits 0..14: fixed
    // BGR555; 15: math; 16: subtract; 17: half; 18: clip; 19..22: brightness.
    [[nodiscard]] std::span<const std::uint32_t> model_colour_math() const noexcept;
private:
    void compose(const simulation::SnesPpuState&,std::vector<std::uint8_t>&,
        const Starfox2FrameOptions&,bool compact);
    bool remap_palette(std::span<const std::uint8_t>,Palette256&,bool compact);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
