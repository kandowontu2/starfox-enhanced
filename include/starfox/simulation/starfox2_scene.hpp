#pragma once

#include "starfox/simulation/math.hpp"
#include "starfox/simulation/starfox2_screen.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace starfox::simulation {

// Presentation snapshots taken from the running GSU. These values never feed
// back into source RAM, object scheduling, rasterization or audio timing.
struct Starfox2DrawPacket {
    std::uint32_t source_key{};
    std::uint32_t shape_address{}; // Bank-zero source shape header, not face data.
    std::uint16_t source_draw_record{};
    std::uint16_t native_owner{};
    std::uint16_t source_flags{};
    std::uint8_t draw_flags{}, view_index{};
    bool shadow{};
    // Source horizontal quick-cull omitted this normal model. Present only
    // in the added field of view; it never owns cartridge bitmap pixels.
    bool native_culled{};
    std::int16_t x{}, y{}, z{};
    // M_MAT11..M_MAT33 in source order, after object/view composition.
    MatrixQ15 rotation_matrix{};
    std::int16_t vanish_x{}, vanish_y{};
    std::int16_t clip_left{}, clip_right{}, clip_top{}, clip_bottom{};
    std::uint16_t animation_frame{}, colour_frame{}, colour_pointer{};
    std::uint16_t shape_bank{}, point_pointer{}, face_pointer{};
    std::uint16_t depth_table{}, depth_colours{}, depth_offset{}, explosion_count{};
    std::int16_t texture_scroll_x{}, texture_scroll_y{};
    // MPLANCLP.MC camera-space Q15 normal and signed plane distance.
    std::array<std::int16_t,4> clip_plane{};
};

// MCALC_CIRCLE inputs before its native 16..240 horizontal clipping. These
// describe a PPU colour window, not a bitmap/model or a reconstructed image.
struct Starfox2ColourWindowCircle {
    // Zero means the source owner is unknown; keep that snapshot discrete.
    std::uint32_t source_key{};
    std::uint64_t source_cycles{};
    std::int16_t center_x{}, center_y{}, radius{};
};

struct Starfox2SpritePacket {
    std::uint64_t source_key{}, source_cycles{};
    std::uint32_t generation{};
    std::uint16_t native_owner{}, source_draw_record{}, shape_address{};
    std::int16_t x{}, y{}, z{}, vanish_x{}, vanish_y{}, source_extent{};
    std::int16_t source_sprite_scale{};
    std::uint16_t source_shift{}, source_spra{}, colour_pointer{}, colour_frame{}, source_index{};
    std::uint32_t texture_address{};
    std::uint8_t view_index{}, texture_mode{};
    bool dust{};
    // Exact source projection before clipping; texture rows have stride 256.
    std::int16_t projected_x{}, projected_y{}, projected_extent{};
    std::uint16_t texture_extent{};
    bool projected_valid{};
    std::uint32_t source_order{};
    // Number of model packets submitted before this source effect.
    std::uint32_t model_index{};
};

// View-space points captured before original clipping. Unknown lifecycle
// identities use source_key==0 and remain discrete, but are renderable.
struct Starfox2WorldPointPacket {
    std::uint64_t source_key{}, source_cycles{};
    std::uint32_t generation{};
    std::uint16_t native_owner{};
    std::uint8_t view_index{}, ink{}, flags{}, pixel_width{1}, pixel_height{1};
    std::int16_t x{}, y{}, z{}, previous_x{}, previous_y{}, previous_z{};
    std::int16_t source_x{}, source_y{}, source_z{}, vanish_x{}, vanish_y{};
    std::int16_t projected_x{}, projected_y{}, projected_end_x{}, projected_end_y{};
    std::uint16_t projection_reciprocal{};
    bool projected_valid{}, line{};
    std::uint32_t source_order{};
    std::uint32_t model_index{};
};
struct Starfox2DustPacket : Starfox2WorldPointPacket {
    std::uint16_t list_base{}, slot{}, colour_frame{};
    std::uint8_t sprite{};
};
struct Starfox2ParticlePacket : Starfox2WorldPointPacket {
    std::uint16_t group_unique{}, slot{};
    std::uint8_t life{};
};
inline constexpr std::uint16_t starfox2_world_fx_owner = 0xfffdU;

struct Starfox2SceneFrame {
    // Changes after complete source draw jobs or source screen invalidation.
    std::uint64_t generation{};
    std::uint64_t source_cycles{};
    bool valid{};
    Starfox2Screen screen{};
    std::vector<Starfox2DrawPacket> draws;
    // Exact low-nibble GSU inks in source bitmap coordinates, before SNES
    // palette selection. Buffers have screen.width * screen.visible_height
    // entries. Owners: zero is background, 0xffff is the final HUD pass, and
    // 0xf000..0xf1ff identify individual dust slots (0xfffd for legacy
    // shared captures). Other values match a model or
    // sprite/particle packet's native_owner.
    bool bitmap_layers_valid{};
    // Verified enemy object behind the arrow/label; zero is unknown. This
    // identity belongs to the completed GSU job, not a later WRAM update.
    std::uint16_t target_owner{};
    std::vector<std::uint8_t> background_pixels;
    std::vector<std::uint8_t> overlay_pixels;
    // Nonzero is covered. Low nibble 1 = static artwork, 2/3 = enemy
    // arrow/label, 4..11 = paired cockpit strokes in MHUD draw order,
    // 12 = altitude scale and waterline, 13 = altitude pointer,
    // 14 = shaded boss HP fill, 15 = its fixed outline/background.
    // Bits 4/5 record negative X/Y traversal for the stroke endpoints.
    std::vector<std::uint8_t> overlay_coverage;
    std::vector<std::uint8_t> native_pixels;
    std::vector<std::uint16_t> native_owners;
    std::vector<Starfox2ColourWindowCircle> colour_windows;
    std::vector<Starfox2SpritePacket> sprites;
    std::vector<Starfox2DustPacket> dust;
    std::vector<Starfox2ParticlePacket> particles;
};

} // namespace starfox::simulation
