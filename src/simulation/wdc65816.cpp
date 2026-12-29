#include "starfox/simulation/wdc65816.hpp"
#include "starfox/compat/bit_cast.hpp"
#include "starfox/simulation/irq_palette.hpp"
#include "starfox/simulation/starfox2_screen.hpp"
#include "starfox/simulation/superfx.hpp"
#include "starfox/platform/nintendo_3ds/frame_profile.hpp"

#include "starfox/assets/decrunch.hpp"
#include "starfox/assets/bps.hpp"
#include "starfox/state/archive.hpp"
#include "starfox/state/container.hpp"

#include "owned_65816_step.hpp"
#include "translated_65816.hpp"
#include "owned_bus_transfer.hpp"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace starfox::simulation {
template<class Archive, class T> requires std::same_as<std::remove_const_t<T>, ApuPortWrite>
void serialize(Archive& archive, T& write) { archive(write.port,write.value,write.clock_offset); }
template<class Archive, class T> requires std::same_as<std::remove_const_t<T>, MsuRegisterWrite>
void serialize(Archive& archive, T& write) { archive(write.address,write.value,write.clock_offset); }
template<class Archive,class T> requires std::same_as<std::remove_const_t<T>,SourceRasterLine>
void serialize(Archive& archive,T& line) {
    archive(line.display,line.main,line.sub,line.main_window,line.sub_window,
        line.window_select,line.window_edges,line.background_window_logic,line.object_window_logic,
        line.colour_window,line.colour_math,line.fixed_colour);
}
namespace {

constexpr std::uint32_t kAddressSpaceSize = 1U << 24U;
constexpr std::uint32_t kPageBits = 12U;
constexpr std::uint32_t kPageSize = 1U << kPageBits;
constexpr std::uint32_t kPageCount = kAddressSpaceSize / kPageSize;
constexpr std::uint32_t kBootstrap = 0x7e0100U;
constexpr std::uint32_t kReturnSentinel = 0x7e01f0U;
constexpr std::uint32_t kSuperFxRamBase = 0x700000U;
constexpr std::uint32_t kSuperFxRamSize = 0x10000U;
constexpr std::uint32_t kCartridgeRamBase = 0x710000U;
constexpr std::uint16_t kRetailDecrunchBuffer = 0x7800U;
constexpr std::uint16_t kRetailVram1Address = 0x190fU;
constexpr std::uint16_t kRetailVram1Length = 0x1911U;
constexpr std::uint16_t kRetailVram2Address = 0x1913U;
constexpr std::uint16_t kRetailVram2Length = 0x1915U;
constexpr std::uint16_t kRetailVram3Address = 0x1917U;
constexpr std::uint16_t kRetailVram3Length = 0x191aU;
constexpr std::uint32_t kRetailGamePalette = 0x7e81efU;

std::uint32_t find_rom_symbol(
    const assets::SymbolMap* symbols, const char* name) noexcept {
    if (symbols == nullptr) return 0U;
    for (const auto address : symbols->find(name)) {
        if ((address & 0xffffU) >= 0x8000U
            && ((address >> 16U) & 0xffU) < 0x70U) {
            return address;
        }
    }
    return 0U;
}

std::uint32_t find_symbol(
    const assets::SymbolMap* symbols, const char* name) noexcept {
    if (symbols == nullptr) return 0U;
    const auto addresses = symbols->find(name);
    return addresses.empty() ? 0U : addresses.front();
}

std::uint32_t find_symbol_or(
    const assets::SymbolMap* symbols,
    const char* name,
    std::uint32_t fallback) noexcept {
    const auto found = find_symbol(symbols, name);
    return found == 0U ? fallback : found;
}

std::uint32_t find_rom_symbol_or_alias(const assets::SymbolMap* symbols,
    const char* primary, const char* alias) noexcept {
    const auto found = find_rom_symbol(symbols, primary);
    return found != 0U ? found : find_rom_symbol(symbols, alias);
}

std::uint32_t find_rom_symbol_or_aliases(const assets::SymbolMap* symbols,
    const char* primary, const char* first_alias,
    const char* second_alias) noexcept {
    const auto found = find_rom_symbol_or_alias(symbols, primary, first_alias);
    return found != 0U ? found : find_rom_symbol(symbols, second_alias);
}

} // namespace

struct Wdc65816::Impl {
    ExecutionPolicy policy;
    Starfox2CommandObserver command_observer{};
    bool execution_diagnostics{};
    Wdc65816ExecutionCoverage coverage;
    const assets::RomImage* rom{};
    const assets::SymbolMap* state_symbols{};
    struct HeapCodeTemplate {
        unsigned source{},size{},heap{},offset_address{},delta_address{};
    } heap_code;
    struct HeapCodeBinding {
        unsigned source{},runtime{},size{},offset{},delta{};
    };
    SystemBus bus{};
    std::vector<Page> pages{static_cast<std::size_t>(kPageCount)};
    std::uint32_t rom_bank_count{};
    std::map<std::uint8_t, std::vector<std::uint8_t>> compatible_rom_banks;
    std::vector<std::uint8_t> wram = std::vector<std::uint8_t>(0x20000U);
    std::array<std::uint8_t, 8> controller{};
    std::array<std::uint8_t, 4> apu_ports{0xaaU, 0xbbU, 0U, 0U};
    bool apu_output_connected{};
    bool video_sync_polling{};
    std::uint8_t video_irq_control{};
    std::uint16_t video_irq_h{}, video_irq_v{};
    std::uint64_t next_video_irq{UINT64_MAX};
    bool video_irq_pending{};
    std::uint8_t source_hdma_mask{};
    struct SourceHdmaChannel {
        std::uint16_t table{}, indirect{};
        std::uint8_t bank{}, indirect_bank{}, mode{}, target{};
        unsigned lines{};
        bool active{}, repeat{}, transfer{};
    };
    std::array<SourceHdmaChannel,8> source_hdma{};
    std::unique_ptr<SnesPpuState> source_visible_ppu;
    std::uint64_t source_next_scanline{};
    bool source_frame_started{}, source_visible_ready{};
    std::uint16_t source_fixed_colour{};
    std::uint64_t source_slice_cycles{};
    std::uint64_t next_vblank_flag_cycle{225U*228U};
    std::array<unsigned,2> serial_joy_index{};
    bool serial_joy_strobe{};
    Wdc65816ApuBus external_apu{};
    std::unique_ptr<SuperFx> source_gsu;
    enum SceneHook : std::size_t {
        scene_begin, scene_display, scene_record, scene_model, scene_object,
        scene_show, scene_execute, scene_end, scene_reject, scene_setup,
        scene_clear, scene_overlay, scene_circle, scene_dust, scene_dust_end,
        scene_dust_recycle, scene_particles, scene_make_particles, scene_sprite,
        scene_sprite_raster, scene_init_dust, scene_arrow, scene_string,
        scene_altline, scene_hud, scene_hud_line, scene_update_particles, scene_boss_hp,
        scene_boss_fill, scene_hook_count
    };
    std::array<std::uint32_t, scene_hook_count> scene_hooks{};
    std::uint32_t scene_poll_continuation{};
    Starfox2SceneFrame scene_frame, scene_work;
    std::optional<Starfox2DrawPacket> scene_pending;
    std::optional<TrigTables> scene_trig;
    bool scene_collecting{}, scene_standalone{};
    std::uint16_t published_target_owner{};
    std::uint16_t scene_record_pointer{}, scene_shape_header{};
    std::uint16_t scene_native_owner{}, scene_bitmap_base{};
    std::uint8_t overlay_tag{1},hud_stroke{};
    std::vector<Starfox2ColourWindowCircle> scene_circles;
    std::vector<Starfox2ColourWindowCircle> prior_circles;
    std::uint64_t scene_circle_frame{UINT64_MAX};
    std::array<std::uint32_t, 256> scene_dust_generations{};
    struct ParticleIdentity {
        std::uint32_t generation{};
        std::uint16_t unique{};
        std::uint8_t life{};
    };
    std::array<ParticleIdentity, 300> scene_particle_identities{};
    std::optional<std::size_t> scene_active_dust, scene_active_sprite;
    std::uint32_t scene_effect_order{};
    bool apu_upload_active{};
    std::uint8_t apu_upload_clear_sequence{};
    std::array<std::uint8_t, 0x300> superfx_registers{};
    std::vector<std::uint8_t> superfx_ram =
        std::vector<std::uint8_t>(kSuperFxRamSize);
    std::array<std::uint8_t, Wdc65816::cartridge_ram_size> cartridge_ram{};
    std::array<std::uint8_t, 0x40> ppu_registers{};
    std::array<std::uint8_t, 0x80> dma_registers{};
    SnesPpuState ppu{};
    std::uint16_t vram_address{};
    std::uint16_t vram_read_buffer{};
    std::uint16_t source_latched_horizontal{}, source_latched_vertical{};
    std::uint8_t cgram_address{};
    bool cgram_high_byte{};
    std::uint8_t background_scroll_low{};
    bool background_scroll_high_byte{};
    std::uint16_t oam_address{};
    bool oam_high_byte{};
    std::uint32_t mdecrunch{};
    std::uint32_t mdecclear{};
    std::uint32_t m_enddata{};
    std::uint32_t m_enddatabnk{};
    std::uint32_t m_decaddr{};
    std::uint32_t m_decend{};
    std::uint32_t m_decoffset{};
    std::uint16_t decrunch_buffer{};
    std::uint16_t screen_decrunch_buffer{};
    std::uint16_t vram1_address{};
    std::uint16_t vram1_length{};
    std::uint16_t vram2_address{};
    std::uint16_t vram2_length{};
    std::uint16_t vram3_address{};
    std::uint16_t vram3_length{};
    std::uint32_t game_palette{};
    std::uint32_t ex_color_trip{};
    std::array<IrqPaletteCycle,3> ex_palette_cycles{};
    TitlePaletteCycle ex_title_cycle{};
    std::array<std::uint32_t, 6> ending_scroll_saved{};
    std::array<std::uint32_t, 6> ending_scroll_requested{};
    std::uint32_t ending_text_pointer{}, ending_text_vram{}, ending_text_buffer{};
    std::uint32_t ending_text_translation{}, ending_background_flags{};
    std::uint32_t mcallarctan16{};
    std::uint32_t arctantab{};
    std::uint32_t m_cnt{};
    std::uint32_t minitdust{};
    std::uint32_t m_dustpnts{};
    std::uint32_t m_rand{};
    std::uint32_t mcrotwmatzxy16{};
    std::uint32_t mwmatrotp16{};
    std::uint32_t sintab16{};
    std::uint32_t m_rotx{};
    std::uint32_t m_roty{};
    std::uint32_t m_rotz{};
    std::uint32_t m_wmat11{};
    std::uint32_t mclrmapscreen{};
    std::uint32_t msetupscreen{};
    std::uint32_t mclrpepperscreen{};
    std::uint32_t mclrbitmaps2{};
    std::uint32_t mclrbitmaps3{};
    std::uint32_t m_clrbitmaps{};
    std::uint32_t mdrawsprite32{};
    std::uint32_t musprite{};
    std::uint32_t mdrawsphere{};
    std::uint32_t mcalc_circle{};
    std::uint32_t mcopyface{};
    std::uint32_t mcopyface2{};
    std::array<std::uint32_t,2> dialogue_count{},dialogue_animation{};
    std::array<std::optional<bool>,2> dialogue_speaking{};
    std::uint32_t mgprintstr{};
    std::uint32_t mkrisdivu3115{};
    std::uint32_t mcalcperc{};
    std::uint32_t mprtperc{};
    std::uint32_t mprt2zeros{};
    std::uint32_t mshowpercgraph{};
    std::uint32_t mallrotzsort{};
    std::uint32_t mbumwipe{};
    std::uint32_t mprtdecstop{};
    std::uint32_t mprintstr{};
    std::uint32_t mprintclippedstr{};
    std::uint32_t mfprintstr{};
    std::uint32_t msprintstr{};
    std::uint32_t mshowteammate{};
    std::uint32_t mshowteammate2{};
    std::uint32_t mshowobj3{};
    std::uint32_t mdo_3d_display{};
    std::uint32_t mshowgrid{};
    std::uint32_t textureaddrtab{};
    std::uint32_t bitmap1{};
    std::uint32_t msprite{};
    std::uint32_t mspr_pal{};
    std::uint32_t m_xc{};
    std::uint32_t m_yc{};
    std::uint32_t m_radius{};
    std::uint32_t m_sprsize{};
    std::uint32_t m_sprxscale{};
    std::uint32_t m_bigx{};
    std::uint32_t m_bigy{};
    std::uint32_t m_bigz{};
    std::uint32_t m_shapeptr{};
    std::uint32_t m_vanishx{};
    std::uint32_t m_vanishy{};
    std::uint32_t m_framenum{};
    std::uint32_t m_colframe{};
    std::uint32_t m_colourptr{};
    std::uint32_t m_lxpos{};
    std::uint32_t m_lypos{};
    std::uint32_t m_lzpos{};
    std::uint32_t m_scale{};
    std::uint32_t dmatemp{};
    std::uint32_t planetdma{};
    std::uint32_t transbmp1{};
    std::uint32_t vmap1{};
    std::uint32_t vmap2{};
    std::uint32_t noirqbit3{};
    std::uint32_t spriteblk{};
    bool vertical_counter_high_byte{};
    bool horizontal_counter_high_byte{};
    std::uint32_t wram_port_address{};
    std::uint8_t multiply_a{};
    std::uint16_t divide_dividend{};
    std::uint16_t divide_quotient{};
    std::uint16_t multiply_result{};
    std::uint32_t mrotplanet{};
    std::uint32_t mnograd{};
    std::uint32_t mtunnelgrad{};
    std::uint32_t mwibbletunnel{};
    std::uint32_t mwater{};
    std::uint32_t mbhole{};
    std::uint32_t mnoise{};
    std::uint32_t mosc{};
    std::uint32_t mlaced{};
    std::uint32_t mzigzag{};
    std::uint32_t bg_scrollbuffer{};
    std::uint32_t tunnel_flag{};
    std::uint32_t background3_scroll_flag{};
    std::uint32_t background3_scroll{};
    std::uint32_t background_horizontal_mode{};
    std::uint8_t background_rotate_mode{};
    std::uint32_t current_background{};
    std::array<std::uint16_t,2> ex_orbital_backgrounds{};
    std::uint32_t tunnel_previous_z{};
    std::uint32_t tunnel_scroll_override{};
    std::uint32_t tunnel_hdma_enable{};
    std::uint32_t tunnel_tables{};
    std::array<std::uint32_t, 8> mode_reset_bytes{};
    std::array<std::uint32_t, 4> mode_reset_words{};
    std::uint32_t m_x1{};
    std::uint32_t m_viewposx{};
    std::uint32_t m_y1{};
    std::uint32_t m_z1{};
    std::uint32_t m_xp2{};
    std::uint32_t m_txtdata{};
    std::uint32_t m_textrightclip{};
    std::uint32_t m_textcolour{};
    std::uint32_t m_totalchars{};
    std::uint32_t m_lastchar{};
    std::uint32_t mwinbase{};
    std::uint32_t m_winwbglog{};
    std::uint32_t m_wintabptr{};
    std::uint32_t m_winbuf{};
    std::uint32_t m_winbuf2{};
    std::uint32_t m_scrollxoff{};
    std::uint32_t m_sineoffset{};
    std::uint32_t testk{};
    std::uint32_t testk2{};
    std::uint32_t testk3{};
    std::uint32_t testk4{};
    std::uint32_t watersinetab{};
    std::uint32_t watersinetabend{};
    std::uint32_t wsctab{};
    std::uint32_t bholetab{};
    std::uint32_t bholetabend{};
    std::uint32_t noisetab{};
    std::uint32_t noisetabend{};
    std::uint32_t lacedtab{};
    std::uint32_t lacedtabend{};
    std::uint32_t zigzagtab{};
    std::uint32_t zigzagtabend{};
    std::uint32_t fontdata{};
    std::uint32_t font0wid{};
    std::uint32_t font0fon{};
    std::uint32_t font0trn{};
    std::uint32_t projection_zero_loop{};
    std::uint32_t projection_return{};
    std::uint16_t projection_x{};
    std::uint16_t projection_result{};
    std::uint16_t projection_vanish_x{};
    std::vector<ApuPortWrite> apu_writes;
    std::vector<MsuRegisterWrite> msu_writes;
    std::array<std::uint8_t, 8> msu_registers{};
    std::uint64_t apu_upload_generation{};
    std::vector<std::uint32_t> unknown_superfx_launches;
    NativeModelDrawState native_model_draw;
    std::uint32_t apu_clock_offset{};
    bool task_active{};
    std::uint32_t task_entry{};
    std::uint32_t task_return_sentinel{};
    WDC65C816 cpu{&bus};

    template<class Archive> void transfer_state(Archive& archive) {
        // Symbol addresses, compatible ROM banks, bus pages and callbacks are
        // reconstructed by Impl's constructor, never loaded from disk.
        archive.fixed(std::span{wram});
        archive.fixed(std::span{superfx_ram});
        archive(cartridge_ram,controller,apu_ports,apu_output_connected,
            apu_upload_active,apu_upload_clear_sequence,superfx_registers,
            ppu_registers,dma_registers,vram_address,cgram_address,cgram_high_byte,
            background_scroll_low,background_scroll_high_byte,oam_address,oam_high_byte,
            vertical_counter_high_byte,horizontal_counter_high_byte,wram_port_address,
            multiply_a,divide_dividend,divide_quotient,multiply_result,
            apu_writes,msu_writes,msu_registers,apu_upload_generation,
            unknown_superfx_launches,apu_clock_offset,task_active,task_entry,
            task_return_sentinel,bus.open_bus);
        archive(ppu.vram,ppu.cgram,ppu.oam,ppu.background_mode,ppu.bg3_high_priority,
            ppu.bg1_tile_size_16,ppu.bg2_tile_size_16,ppu.bg3_tile_size_16,ppu.bg4_tile_size_16,
            ppu.mosaic,ppu.object_select,ppu.bg1_character_base,ppu.bg1_screen_base,
            ppu.bg1_screen_size,ppu.bg1_scroll_x,ppu.bg1_scroll_y,
            ppu.bg2_character_base,ppu.bg2_screen_base,ppu.bg2_screen_size,
            ppu.bg2_scroll_x,ppu.bg2_scroll_y,ppu.bg3_screen_base,ppu.bg3_screen_size,
            ppu.bg3_character_base,ppu.bg3_scroll_x,ppu.bg3_scroll_y,ppu.main_screen,
            ppu.bg2_vertical_offsets_enabled,ppu.bg2_horizontal_offsets,
            ppu.bg2_horizontal_offsets_enabled,ppu.bg2_scanline_scroll_y,
            ppu.bg2_scanline_scroll_enabled,ppu.tunnel_scene);
        archive(native_model_draw.active,native_model_draw.shape,native_model_draw.x,
            native_model_draw.y,native_model_draw.z,native_model_draw.rotation_x,
            native_model_draw.rotation_y,native_model_draw.rotation_z,
            native_model_draw.vanish_x,native_model_draw.vanish_y,
            native_model_draw.animation_frame,native_model_draw.colour_frame,native_model_draw.colour_table);
        archive(cpu.mode_native_6502,cpu.mode_emulation,cpu.mode_long_a,cpu.mode_long_xy);
        if constexpr (std::same_as<Archive,state::Reader>) {
            if (cpu.mode_native_6502 || (cpu.mode_emulation &&
                (policy==ExecutionPolicy::NativeOnly || cpu.mode_long_a || cpu.mode_long_xy)))
                throw std::runtime_error{"invalid saved CPU mode"};
            cpu.OnUpdateMode(); // Rebuild process-local instruction dispatch.
        }
        auto& core=cpu.cpu_state;
        auto interrupts=core.pending_interrupts.load(std::memory_order_relaxed);
        archive(core.regs.a.u16,core.regs.x.u16,core.regs.y.u16,core.regs.d.u16,core.regs.sp.u16,
            core.cycle,core.cycle_stop,core.event_cycle,core.code_segment_base,
            core.data_segment_base,core.ip,core.zero,core.negative,core.interrupts,
            interrupts,core.carry,core.other_flags,cpu.num_emulated_instructions);
        if constexpr (std::same_as<Archive,state::Reader>) {
            if ((core.code_segment_base & 0xff00ffffU)!=0U
                || (core.data_segment_base & 0xff00ffffU)!=0U
                || wram_port_address>=0x20000U || task_entry>=kAddressSpaceSize
                || task_return_sentinel>=kAddressSpaceSize)
                throw std::runtime_error{"invalid saved CPU address"};
            for (const auto& write:apu_writes) if(write.port>3U)
                throw std::runtime_error{"invalid saved APU port"};
            for (const auto& write:msu_writes) if(write.address<0x2000U || write.address>0x2007U)
                throw std::runtime_error{"invalid saved MSU register"};
            core.pending_interrupts.store(interrupts,std::memory_order_relaxed);
        }
        // Append-only extension: older CPU snapshots retain counter-based
        // presentation until the next native face submission.
        if constexpr (std::same_as<Archive,state::Reader>) {
            if (!archive.empty()) archive(dialogue_speaking);
        } else archive(dialogue_speaking);
        if constexpr (std::same_as<Archive,state::Reader>) {
            if(!archive.empty()) archive(ppu.source_scroll_enabled,ppu.source_scroll);
        } else archive(ppu.source_scroll_enabled,ppu.source_scroll);
        if constexpr (std::same_as<Archive,state::Reader>) {
            if(!archive.empty()) archive(ppu.source_raster_enabled,ppu.source_raster);
        } else archive(ppu.source_raster_enabled,ppu.source_raster);
        if constexpr (std::same_as<Archive,state::Reader>) {
            if(!archive.empty()) archive(vram_read_buffer);
        } else archive(vram_read_buffer);
        if constexpr (std::same_as<Archive,state::Reader>) {
            if(!archive.empty()) archive(source_latched_horizontal,source_latched_vertical);
        } else archive(source_latched_horizontal,source_latched_vertical);
    }

    bool service_zero_projection(std::uint32_t pc) {
        if (projection_zero_loop == 0U || projection_return == 0U
            || pc != projection_zero_loop) {
            return false;
        }
        const auto direct = cpu.cpu_state.regs.d.u16;
        const auto address = [direct](std::uint16_t value) {
            return static_cast<std::uint16_t>(direct + value);
        };
        if (read_wram16(address(projection_x)) != 0U) return false;

        // PROJLOG's normalization loop assumes its numerator remained
        // non-zero after the preceding sign/shift pass. A true zero can occur
        // while an ending text object crosses the exact view axis; hardware
        // intends that projection to land at VANISHX, but the macro's
        // compare/shift loop has no zero escape. Resolve that mathematical
        // edge directly and continue at the macro's common return label.
        const auto vanish = read_wram16(address(projection_vanish_x));
        const auto result = address(projection_result);
        wram[result] = static_cast<std::uint8_t>(vanish);
        wram[static_cast<std::uint16_t>(result + 1U)] =
            static_cast<std::uint8_t>(vanish >> 8U);
        cpu.SetRegister("pb", projection_return >> 16U);
        cpu.SetRegister("pc", projection_return & 0xffffU);
        return true;
    }

    static bool is_io_device_address(void* context, cpuaddr_t address) {
        const auto low = address & 0xffffU;
        const auto& self = *static_cast<const Impl*>(context);
        if (self.video_sync_polling && (low == 0x4200U
            || (low >= 0x4207U && low <= 0x420aU)
            || low == 0x4210U || low == 0x4211U || low == 0x4212U
            || low == 0x4016U || low == 0x4017U)) return true;
        return (low >= 0x4218U && low <= 0x421fU)
            || (low >= 0x2000U && low <= 0x2007U)
            || (low & 0xfffcU) == 0x2140U
            || (low >= 0x2100U && low < 0x2140U)
            || (low >= 0x4202U && low <= 0x4206U)
            || (low >= 0x4214U && low <= 0x4217U)
            || low == 0x420bU || low == 0x420cU
            || (low >= 0x2180U && low <= 0x2183U)
            || (low >= 0x4300U && low < 0x4380U)
            || (low >= 0x3000U && low < 0x3300U);
    }

    static void read_io(void* context, cpuaddr_t address, std::uint8_t* data, std::uint32_t) {
        auto& self = *static_cast<Impl*>(context);
        const auto low = address & 0xffffU;
        if ((low == 0x4016U || low == 0x4017U) && self.video_sync_polling) {
            const auto port=low-0x4016U;
            auto& index=self.serial_joy_index[port];
            const auto buttons=unsigned(self.controller[port*2])|(unsigned(self.controller[port*2+1])<<8);
            *data=index<16 ? static_cast<std::uint8_t>((buttons>>(15-index))&1U) : 1U;
            if(!self.serial_joy_strobe && index<16) ++index;
        } else if (low == 0x4210U && self.video_sync_polling) {
            const auto pending=self.cpu.cpu_state.cycle>=self.next_vblank_flag_cycle;
            if(pending) {
                do {self.next_vblank_flag_cycle+=228U*262U;}
                while(self.next_vblank_flag_cycle<=self.cpu.cpu_state.cycle);
            }
            *data=static_cast<std::uint8_t>(2U|(pending?128U:0U));
        } else if (low == 0x4212U && self.video_sync_polling) {
            // The owned CPU counts bus cycles. Use an NTSC-length logical
            // raster so both edges of a source VBlank wait are bounded.
            // Joypad auto-read is complete whenever the host resumes a task.
            const auto cycle = self.cpu.cpu_state.cycle;
            *data = static_cast<std::uint8_t>(((cycle / 228U) % 262U >= 225U ? 0x80U : 0U)
                | (cycle % 228U >= 180U ? 0x40U : 0U));
        } else if (low == 0x4211U && self.video_sync_polling) {
            *data = self.video_irq_pending ? 0x80U : 0U;
            self.video_irq_pending = false;
        } else if (low >= 0x2000U && low <= 0x2007U) {
            if (low == 0x2000U) {
                // Audio/data are immediately available. Revision 2 is enough
                // for the cartridge's presence check and leaves the missing,
                // busy, playing and repeat status bits clear.
                *data = 0x02U;
            } else if (low >= 0x2002U) {
                constexpr std::array<std::uint8_t, 6> identifier{
                    'S', '-', 'M', 'S', 'U', '1'};
                *data = identifier[low - 0x2002U];
            } else {
                *data = 0U;
            }
        } else if (low >= 0x4218U && low <= 0x421fU) {
            *data = self.controller[low - 0x4218U];
        } else if ((low & 0xfffcU) == 0x2140U) {
            // Model the SPC boot-ROM acknowledgement protocol: it initially
            // exposes $BBAA and then echoes CPU port writes after each byte.
            if (self.external_apu.synchronize)
                self.external_apu.synchronize(self.external_apu.context, self.cpu.cpu_state.cycle);
            *data = self.external_apu.read
                ? self.external_apu.read(self.external_apu.context, static_cast<std::uint8_t>(address & 3U))
                : self.apu_ports[address & 3U];
        } else if (low == 0x2137U) {
            // Reading SLHV latches the PPU counters and resets OPVCT's
            // low/high read phase. Bounded original routines use WAITDMA_L
            // only as a hardware synchronization barrier, so expose the
            // scanline they requested in DMATEMP.
            self.vertical_counter_high_byte = false;
            self.horizontal_counter_high_byte = false;
            if(self.video_sync_polling) {
                const auto cycle=self.cpu.cpu_state.cycle;
                self.source_latched_horizontal=static_cast<std::uint16_t>((cycle%228U)*3U/2U);
                self.source_latched_vertical=static_cast<std::uint16_t>((cycle/228U)%262U);
            }
        } else if (low == 0x213cU) {
            *data = self.video_sync_polling
                ? static_cast<std::uint8_t>(self.source_latched_horizontal>>(self.horizontal_counter_high_byte?8U:0U))
                : self.horizontal_counter_high_byte ? 0U : 95U;
            self.horizontal_counter_high_byte = !self.horizontal_counter_high_byte;
        } else if (low == 0x213dU) {
            *data = self.video_sync_polling
                ? static_cast<std::uint8_t>(self.source_latched_vertical>>(self.vertical_counter_high_byte?8U:0U))
                : self.vertical_counter_high_byte
                ? 0U
                : self.wram[static_cast<std::uint16_t>(self.dmatemp)];
            self.vertical_counter_high_byte = !self.vertical_counter_high_byte;
        } else if ((low == 0x2139U || low == 0x213aU) && self.video_sync_polling) {
            const bool high=low==0x213aU;
            *data=static_cast<std::uint8_t>(self.vram_read_buffer>>(high?8U:0U));
            if(high==bool(self.ppu_registers[0x15U]&0x80U)) {
                const auto at=(static_cast<std::uint32_t>(self.vram_word_address())*2U)&0xffffU;
                self.vram_read_buffer=static_cast<std::uint16_t>(self.ppu.vram[at]
                    | (unsigned(self.ppu.vram[at+1U])<<8U));
                self.increment_vram_address();
            }
        } else if (low == 0x2180U) {
            *data = self.wram[self.wram_port_address & 0x1ffffU];
            self.wram_port_address = (self.wram_port_address + 1U) & 0x1ffffU;
        } else if (low >= 0x2181U && low <= 0x2183U) {
            *data = static_cast<std::uint8_t>(
                self.wram_port_address >> ((low - 0x2181U) * 8U));
        } else if (low >= 0x2100U && low < 0x2140U) {
            *data = self.ppu_registers[low - 0x2100U];
        } else if (low >= 0x4300U && low < 0x4380U) {
            *data = self.dma_registers[low - 0x4300U];
        } else if (low == 0x4214U || low == 0x4215U) {
            *data = static_cast<std::uint8_t>(
                self.divide_quotient >> ((low - 0x4214U) * 8U));
        } else if (low == 0x4216U || low == 0x4217U) {
            *data = static_cast<std::uint8_t>(
                self.multiply_result >> ((low - 0x4216U) * 8U));
        } else if (low >= 0x3000U && low < 0x3300U) {
            // The geometry processor is currently represented as an
            // immediately completing coprocessor. In particular SFR's GO
            // flag ($3030 bit 5) is clear when the 65C816 polls it.
            *data = self.source_gsu ? self.source_gsu->read_io(static_cast<std::uint16_t>(low))
                : self.superfx_registers[low - 0x3000U];
        }
    }

    static void write_io(
        void* context, cpuaddr_t address, const std::uint8_t* data, std::uint32_t) {
        auto& self = *static_cast<Impl*>(context);
        const auto low = address & 0xffffU;
        if (self.video_sync_polling && low == 0x4016U) {
            self.serial_joy_strobe=(*data&1U)!=0;
            self.serial_joy_index.fill(0);
        } else if (self.video_sync_polling && low == 0x4200U) {
            self.video_irq_control = *data;
            self.schedule_video_irq();
        } else if (self.video_sync_polling && low >= 0x4207U && low <= 0x420aU) {
            auto& target = low < 0x4209U ? self.video_irq_h : self.video_irq_v;
            if (low & 1U) target = static_cast<std::uint16_t>((target & 0x100U) | *data);
            else target = static_cast<std::uint16_t>((target & 0xffU) | ((*data & 1U) << 8U));
            self.schedule_video_irq();
        } else if (low >= 0x2000U && low <= 0x2007U) {
            self.msu_registers[low - 0x2000U] = *data;
            if (low >= 0x2004U) {
                self.msu_writes.push_back({
                    static_cast<std::uint16_t>(low), *data,
                    self.apu_clock_offset});
            }
        } else if (low >= 0x4218U && low <= 0x421fU) {
            self.controller[low - 0x4218U] = *data;
        } else if ((low & 0xfffcU) == 0x2140U) {
            const auto port = static_cast<std::uint8_t>(address & 3U);
            if (self.external_apu.write) {
                if (self.external_apu.synchronize)
                    self.external_apu.synchronize(self.external_apu.context, self.cpu.cpu_state.cycle);
                self.external_apu.write(self.external_apu.context, port, *data);
                self.apu_writes.push_back({port, *data, self.apu_clock_offset});
                return;
            }
            if (port == 0U && *data == 0xffU && !self.apu_upload_active) {
                // sbootapu sends $ff while the driver is idle to restart the
                // SPC boot ROM before replacing the level's sound bank. The
                // other CPU ports still contain live engine/effect values at
                // that point; the driver, not the 65C816, clears them.
                self.apu_ports = {0xaaU, 0xbbU, 0U, 0U};
                self.apu_upload_active = true;
                self.apu_upload_clear_sequence = 0U;
                ++self.apu_upload_generation;
            } else if (self.apu_upload_active || !self.apu_output_connected) {
                // During an IPL transfer, each CPU write is synchronously
                // echoed by the boot ROM. Before an external SPC core is
                // attached, retain that mirror for standalone CPU tests.
                // Once attached, normal driver reads must come from the
                // SPC700's output latch rather than the CPU's own input.
                self.apu_ports[port] = *data;
            }
            if (self.apu_upload_active) {
                if (port == 1U && *data == 0U) {
                    self.apu_upload_clear_sequence = 1U;
                } else if (self.apu_upload_clear_sequence == 1U
                           && port == 2U && *data == 0U) {
                    self.apu_upload_clear_sequence = 2U;
                } else if (self.apu_upload_clear_sequence == 2U
                           && port == 3U && *data == 0U) {
                    // SBOOTAPU clears ports 1, 2, and 3 in exactly this order
                    // after starting the downloaded driver.
                    self.apu_upload_active = false;
                    self.apu_upload_clear_sequence = 0U;
                } else if (port != 1U) {
                    self.apu_upload_clear_sequence = 0U;
                }
            }
            self.apu_writes.push_back({
                port, *data, self.apu_clock_offset});
        } else if (low >= 0x2100U && low < 0x2140U) {
            self.write_ppu(static_cast<std::uint16_t>(low), *data);
        } else if (low == 0x2180U) {
            self.wram[self.wram_port_address & 0x1ffffU] = *data;
            self.wram_port_address = (self.wram_port_address + 1U) & 0x1ffffU;
        } else if (low == 0x2181U) {
            self.wram_port_address = (self.wram_port_address & 0x1ff00U) | *data;
        } else if (low == 0x2182U) {
            self.wram_port_address = (self.wram_port_address & 0x100ffU)
                | (static_cast<std::uint32_t>(*data) << 8U);
        } else if (low == 0x2183U) {
            self.wram_port_address = (self.wram_port_address & 0x0ffffU)
                | (static_cast<std::uint32_t>(*data & 1U) << 16U);
        } else if (low >= 0x4300U && low < 0x4380U) {
            self.dma_registers[low - 0x4300U] = *data;
        } else if (low == 0x420bU) {
            self.run_dma(*data);
        } else if (low == 0x420cU && self.video_sync_polling) {
            self.source_hdma_mask = *data;
        } else if (low == 0x4202U) {
            self.multiply_a = *data;
        } else if (low == 0x4203U) {
            self.multiply_result = static_cast<std::uint16_t>(
                static_cast<std::uint16_t>(self.multiply_a) * *data);
        } else if (low == 0x4204U) {
            self.divide_dividend = static_cast<std::uint16_t>(
                (self.divide_dividend & 0xff00U) | *data);
        } else if (low == 0x4205U) {
            self.divide_dividend = static_cast<std::uint16_t>(
                (self.divide_dividend & 0x00ffU)
                | (static_cast<std::uint16_t>(*data) << 8U));
        } else if (low == 0x4206U) {
            if (*data == 0U) {
                self.divide_quotient = 0xffffU;
                self.multiply_result = self.divide_dividend;
            } else {
                self.divide_quotient = static_cast<std::uint16_t>(
                    self.divide_dividend / *data);
                self.multiply_result = static_cast<std::uint16_t>(
                    self.divide_dividend % *data);
            }
        } else if (low >= 0x3000U && low < 0x3300U) {
            self.superfx_registers[low - 0x3000U] = *data;
            if (self.source_gsu) self.source_gsu->write_io(static_cast<std::uint16_t>(low),*data);
            if (low == 0x301fU) self.launch_superfx();
        }
    }

    static void irq_taken(void*, std::uint32_t) {}

    explicit Impl(const assets::RomImage& rom_image, const assets::SymbolMap* symbols, ExecutionPolicy execution_policy)
        : policy(execution_policy), rom(&rom_image),
          state_symbols(symbols),
          mdecrunch(find_rom_symbol(symbols, "MDECRUNCH")),
          mdecclear(find_rom_symbol(symbols, "MDECCLEAR")),
          m_enddata(find_symbol(symbols, "M_ENDDATA")),
          m_enddatabnk(find_symbol(symbols, "M_ENDDATABNK")),
          m_decaddr(find_symbol(symbols, "M_DECADDR")),
          m_decend(find_symbol(symbols, "M_DECEND")),
          m_decoffset(find_symbol(symbols, "M_DECOFFSET")),
          decrunch_buffer(static_cast<std::uint16_t>(find_symbol_or(
              symbols, "DEC_BASE", kRetailDecrunchBuffer))),
          screen_decrunch_buffer(static_cast<std::uint16_t>(
              decrunch_buffer + 6144U)),
          vram1_address(static_cast<std::uint16_t>(find_symbol_or(
              symbols, "VRAM1ADDR", kRetailVram1Address))),
          vram1_length(static_cast<std::uint16_t>(find_symbol_or(
              symbols, "VRAM1LEN", kRetailVram1Length))),
          vram2_address(static_cast<std::uint16_t>(find_symbol_or(
              symbols, "VRAM2ADDR", kRetailVram2Address))),
          vram2_length(static_cast<std::uint16_t>(find_symbol_or(
              symbols, "VRAM2LEN", kRetailVram2Length))),
          vram3_address(static_cast<std::uint16_t>(find_symbol_or(
              symbols, "VRAM3ADDR", kRetailVram3Address))),
          vram3_length(static_cast<std::uint16_t>(find_symbol_or(
              symbols, "VRAM3LEN", kRetailVram3Length))),
          game_palette(find_symbol_or(
              symbols, "GAMEPALBUFF", kRetailGamePalette)),
          ex_color_trip(find_symbol(symbols,"COLORTRIP")),
          ex_palette_cycles(ex_irq_palette_cycles([&](const std::string& name){return find_symbol(symbols,name.c_str());})),
          ex_title_cycle(ex_title_palette_cycle([&](const std::string& name){return find_symbol(symbols,name.c_str());})),
          ending_scroll_saved{
              find_symbol(symbols, "BG1HOFSBAK"), find_symbol(symbols, "BG1VOFSBAK"),
              find_symbol(symbols, "BG2HOFSBAK"), find_symbol(symbols, "BG2VOFSBAK"),
              find_symbol(symbols, "BG3HOFSBAK"), find_symbol(symbols, "BG3VOFSBAK")},
          ending_scroll_requested{
              find_symbol(symbols, "BG1HOFSREQ"), find_symbol(symbols, "BG1VOFSREQ"),
              find_symbol(symbols, "BG2HOFSREQ"), find_symbol(symbols, "BG2VOFSREQ"),
              find_symbol(symbols, "BG3HOFSREQ"), find_symbol(symbols, "BG3VOFSREQ")},
          ending_text_pointer(find_symbol(symbols, "SEQ_TPTR")),
          ending_text_vram(find_symbol(symbols, "SEQ_VM")),
          ending_text_buffer(find_symbol(symbols, "SEQ_BUFFER")),
          ending_text_translation(find_symbol(symbols, "ETESTTRANS")),
          ending_background_flags(find_symbol(symbols, "BGFLAGS")),
          mcallarctan16(find_rom_symbol(symbols, "MCALLARCTAN16")),
          arctantab(find_rom_symbol(symbols, "ARCTANTAB")),
          m_cnt(find_symbol(symbols, "M_CNT")),
          minitdust(find_rom_symbol(symbols, "MINITDUST")),
          m_dustpnts(find_symbol(symbols, "M_DUSTPNTS")),
          m_rand(find_symbol(symbols, "M_RAND")),
          mcrotwmatzxy16(find_rom_symbol(symbols, "MCROTWMATZXY16")),
          mwmatrotp16(find_rom_symbol(symbols, "MWMATROTP16")),
          sintab16(find_rom_symbol(symbols, "SINTAB16")),
          m_rotx(find_symbol(symbols, "M_ROTX")),
          m_roty(find_symbol(symbols, "M_ROTY")),
          m_rotz(find_symbol(symbols, "M_ROTZ")),
          m_wmat11(find_symbol(symbols, "M_WMAT11")),
          mclrmapscreen(find_rom_symbol(symbols, "MCLRMAPSCREEN")),
          msetupscreen(find_rom_symbol(symbols, "MSETUPSCREEN")),
          mclrpepperscreen(find_rom_symbol(symbols, "MCLRPEPPERSCREEN")),
          mclrbitmaps2(find_rom_symbol(symbols, "MCLRBITMAPS2")),
          mclrbitmaps3(find_rom_symbol(symbols, "MCLRBITMAPS3")),
          m_clrbitmaps(find_symbol(symbols, "M_CLRBITMAPS")),
          mdrawsprite32(find_rom_symbol(symbols, "MDRAWSPRITE32")),
          musprite(find_rom_symbol(symbols, "MUSPRITE")),
          mdrawsphere(find_rom_symbol(symbols, "MDRAWSPHERE")),
          mcalc_circle(find_rom_symbol(symbols, "MCALC_CIRCLE")),
          mcopyface(find_rom_symbol(symbols, "MCOPYFACE")),
          mcopyface2(find_rom_symbol(symbols, "MCOPYFACE2")),
          dialogue_count{find_symbol(symbols,"MSG_COUNT1"),find_symbol(symbols,"MSG_COUNT12")},
          dialogue_animation{find_symbol(symbols,"MSG_COUNT2"),find_symbol(symbols,"MSG_COUNT22")},
          mgprintstr(find_rom_symbol(symbols, "MGPRINTSTR")),
          mkrisdivu3115(find_rom_symbol(symbols, "MKRISDIVU3115")),
          mcalcperc(find_rom_symbol(symbols, "MCALCPERC")),
          mprtperc(find_rom_symbol(symbols, "MPRTPERC")),
          mprt2zeros(find_rom_symbol(symbols, "MPRT2ZEROS")),
          mshowpercgraph(find_rom_symbol(symbols, "MSHOWPERCGRAPH")),
          mallrotzsort(find_rom_symbol(symbols, "MALLROTZSORT")),
          mbumwipe(find_rom_symbol(symbols, "MBUMWIPE")),
          mprtdecstop(find_rom_symbol(symbols, "MPRTDECSTOP")),
          mprintstr(find_rom_symbol(symbols, "MPRINTSTR")),
          mprintclippedstr(find_rom_symbol(symbols, "MPRINTCLIPPEDSTR")),
          mfprintstr(find_rom_symbol(symbols, "MFPRINTSTR")),
          msprintstr(find_rom_symbol(symbols, "MSPRINTSTR")),
          mshowteammate(find_rom_symbol(symbols, "MSHOWTEAMMATE")),
          mshowteammate2(find_rom_symbol(symbols, "MSHOWTEAMMATE2")),
          mshowobj3(find_rom_symbol(symbols, "MSHOWOBJ3")),
          mdo_3d_display(find_rom_symbol(symbols, "MDO_3D_DISPLAY")),
          mshowgrid(find_rom_symbol(symbols, "MSHOWGRID")),
          textureaddrtab(find_rom_symbol(symbols, "TEXTUREADDRTAB")),
          bitmap1(find_symbol(symbols, "BITMAP1")),
          msprite(find_symbol(symbols, "MSPRITE")),
          mspr_pal(find_symbol(symbols, "MSPR_PAL")),
          m_xc(find_symbol(symbols, "M_XC")),
          m_yc(find_symbol(symbols, "M_YC")),
          m_radius(find_symbol(symbols, "M_RADIUS")),
          m_sprsize(find_symbol(symbols, "M_SPRSIZE")),
          m_sprxscale(find_symbol(symbols, "M_SPRXSCALE")),
          m_bigx(find_symbol(symbols, "M_BIGX")),
          m_bigy(find_symbol(symbols, "M_BIGY")),
          m_bigz(find_symbol(symbols, "M_BIGZ")),
          m_shapeptr(find_symbol(symbols, "M_SHAPEPTR")),
          m_vanishx(find_symbol(symbols, "M_VANISHX")),
          m_vanishy(find_symbol(symbols, "M_VANISHY")),
          m_framenum(find_symbol(symbols, "M_FRAMENUM")),
          m_colframe(find_symbol(symbols, "M_COLFRAME")),
          m_colourptr(find_symbol(symbols, "M_COLOURPTR")),
          m_lxpos(find_symbol(symbols, "M_LXPOS")),
          m_lypos(find_symbol(symbols, "M_LYPOS")),
          m_lzpos(find_symbol(symbols, "M_LZPOS")),
          m_scale(find_symbol(symbols, "M_SCALE")),
          dmatemp(find_symbol(symbols, "DMATEMP")),
          planetdma(find_symbol(symbols, "PLANETDMA")),
          transbmp1(find_symbol(symbols, "TRANSBMP1")),
          vmap1(find_symbol(symbols, "VMAP1")),
          vmap2(find_symbol(symbols, "VMAP2")),
          noirqbit3(find_symbol(symbols, "NOIRQBIT3")),
          spriteblk(find_symbol(symbols, "SPRITEBLK")),
          mrotplanet(find_rom_symbol(symbols, "MROTPLANET")),
          mnograd(find_rom_symbol(symbols, "MNOGRAD")),
          mtunnelgrad(find_rom_symbol(symbols, "MTUNNELGRAD")),
          mwibbletunnel(find_rom_symbol(symbols, "MWIBBLETUNNEL")),
          mwater(find_rom_symbol(symbols, "MWATER")),
          mbhole(find_rom_symbol(symbols, "MBHOLE")),
          mnoise(find_rom_symbol(symbols, "MNOISE")),
          mosc(find_rom_symbol(symbols, "MOSC")),
          mlaced(find_rom_symbol(symbols, "MLACED")),
          mzigzag(find_rom_symbol(symbols, "MZIGZAG")),
          bg_scrollbuffer(find_symbol(symbols, "BG_SCROLLBUFFER")),
          m_x1(find_symbol(symbols, "M_X1")),
          m_viewposx(find_symbol(symbols, "M_VIEWPOSX")),
          m_y1(find_symbol(symbols, "M_Y1")),
          m_z1(find_symbol(symbols, "M_Z1")),
          m_xp2(find_symbol(symbols, "M_XP2")),
          m_txtdata(find_symbol(symbols, "M_TXTDATA")),
          m_textrightclip(find_symbol_or(
              symbols, "M_TEXTRIGHTCLIP", find_symbol(symbols, "M_SPRX"))),
          m_textcolour(find_symbol(symbols, "M_TEXTCOLOUR")),
          m_totalchars(find_symbol(symbols, "M_TOTALCHARS")),
          m_lastchar(find_symbol(symbols, "M_LASTCHAR")),
          mwinbase(find_rom_symbol(symbols, "MWINBASE")),
          m_winwbglog(find_symbol(symbols, "M_WINWBGLOG")),
          m_wintabptr(find_symbol(symbols, "M_WINTABPTR")),
          m_winbuf(find_symbol(symbols, "M_WINBUF")),
          m_winbuf2(find_symbol(symbols, "M_WINBUF2")),
          m_scrollxoff(find_symbol(symbols, "M_SCROLLXOFF")),
          m_sineoffset(find_symbol(symbols, "M_SINEOFFSET")),
          testk(find_symbol(symbols, "TESTK")),
          testk2(find_symbol(symbols, "TESTK2")),
          testk3(find_symbol(symbols, "TESTK3")),
          testk4(find_symbol(symbols, "TESTK4")),
          watersinetab(find_rom_symbol(symbols, "WATERSINETAB")),
          watersinetabend(find_rom_symbol(symbols, "WATERSINETABEND")),
          wsctab(find_rom_symbol(symbols, "WSCTAB")),
          bholetab(find_rom_symbol(symbols, "BHOLETAB")),
          bholetabend(find_rom_symbol(symbols, "BHOLETABEND")),
          noisetab(find_rom_symbol(symbols, "NOISETAB")),
          noisetabend(find_rom_symbol(symbols, "NOISETABEND")),
          lacedtab(find_rom_symbol(symbols, "LACEDTAB")),
          lacedtabend(find_rom_symbol(symbols, "LACEDTABEND")),
          zigzagtab(find_rom_symbol(symbols, "ZIGZAGTAB")),
          zigzagtabend(find_rom_symbol(symbols, "ZIGZAGTABEND")),
          fontdata(find_rom_symbol(symbols, "FONTDATA")),
          font0wid(find_rom_symbol(symbols, "FONT0WID")),
          font0fon(find_rom_symbol(symbols, "FONT0FON")),
          font0trn(find_rom_symbol(symbols, "FONT0TRN")),
          projection_zero_loop(find_rom_symbol_or_aliases(
              symbols, "_BQAEPROJLX81", "_AOLLPROJLX81",
              "_AORBPROJLX81")),
          projection_return(find_rom_symbol_or_aliases(
              symbols, "_BQAEPROJLX0", "_AOLLPROJLX0",
              "_AORBPROJLX0")),
          projection_x(static_cast<std::uint16_t>(find_symbol(symbols, "PX"))),
          projection_result(static_cast<std::uint16_t>(find_symbol(symbols, "PR"))),
          projection_vanish_x(static_cast<std::uint16_t>(
              find_symbol(symbols, "VANISHX"))) {
        tunnel_flag = find_symbol(symbols, "INATUNNEL");
        background3_scroll_flag = find_symbol(symbols, "BG3SCROLLFLAG");
        background3_scroll = find_symbol(symbols, "BG3SCROLL");
        background_horizontal_mode = find_symbol(symbols, "HPOSJMP");
        configure_heap_code();
        background_rotate_mode = static_cast<std::uint8_t>(find_symbol(symbols, "ROTATE_HOF"));
        current_background = find_symbol(symbols, "CURRENTBG");
        const auto background_lists = find_symbol(symbols, "BGLISTS");
        const std::array orbital_names{"BG_5_1I", "BG_5_1E"};
        for (unsigned i=0;i<orbital_names.size();++i) {
            const auto address=find_symbol(symbols,orbital_names[i]);
            if(address && background_lists && (address&0xff0000U)==(background_lists&0xff0000U))
                ex_orbital_backgrounds[i]=static_cast<std::uint16_t>(address-background_lists);
        }
        tunnel_previous_z = find_symbol(symbols, "OLDVIEWPOSZ");
        tunnel_scroll_override = find_symbol(symbols, "BG2VOFSOVERRIDE");
        tunnel_hdma_enable = find_symbol(symbols, "HDMAEN_GC");
        tunnel_tables = find_symbol(symbols, "CHEQUERED_TABLES");
        const std::array byte_names{"GAMEMODE", "BG3SCROLLFLAG", "FLASHTUNNELON",
            "FLASHBG", "DOSPACESC", "NOXROT", "FADEPAL", "TUNNELSCROLL"};
        const std::array word_names{"LASTPALFADE", "DEFAULTID", "BG2XSCROLL", "BHOLESCALEVAL"};
        for (unsigned i = 0; i < byte_names.size(); ++i)
            mode_reset_bytes[i] = find_symbol(symbols, byte_names[i]);
        for (unsigned i = 0; i < word_names.size(); ++i)
            mode_reset_words[i] = find_symbol(symbols, word_names[i]);
        for (auto& page : pages) {
            page.ptr = nullptr;
            page.flags = 0;
            page.io_mask = 0;
            page.io_eq = 1;
            page.cycles_per_access = 1;
        }
        bus.Init(kPageBits, 24, pages.data());
        bus.open_bus_is_data = true;
        bus.io_devices = {
            &is_io_device_address,
            &read_io,
            &write_io,
            &irq_taken,
            this,
        };

        bus.Map(0x7e0000U, wram.data(), static_cast<std::uint32_t>(wram.size()));
        for (std::uint32_t bank = 0; bank < 0x40U; ++bank) {
            bus.Map(bank << 16U, wram.data(), 0x2000U);
            bus.Map((bank | 0x80U) << 16U, wram.data(), 0x2000U);
            auto& low_io_page = pages[((bank << 16U) | 0x4000U) >> kPageBits];
            low_io_page.io_mask = 0xf000U;
            low_io_page.io_eq = 0x4000U;
            auto& high_io_page = pages[(((bank | 0x80U) << 16U) | 0x4000U) >> kPageBits];
            high_io_page.io_mask = 0xf000U;
            high_io_page.io_eq = 0x4000U;
            auto& low_apu_page = pages[((bank << 16U) | 0x2000U) >> kPageBits];
            low_apu_page.io_mask = 0xfe00U;
            low_apu_page.io_eq = 0x2000U;
            auto& high_apu_page = pages[(((bank | 0x80U) << 16U) | 0x2000U) >> kPageBits];
            high_apu_page.io_mask = 0xfe00U;
            high_apu_page.io_eq = 0x2000U;
            auto& low_superfx_page = pages[((bank << 16U) | 0x3000U) >> kPageBits];
            low_superfx_page.io_mask = 0xfc00U;
            low_superfx_page.io_eq = 0x3000U;
            auto& high_superfx_page = pages[(((bank | 0x80U) << 16U) | 0x3000U) >> kPageBits];
            high_superfx_page.io_mask = 0xfc00U;
            high_superfx_page.io_eq = 0x3000U;
        }

        auto* rom_bytes = const_cast<std::uint8_t*>(rom_image.bytes().data());
        const auto banks = static_cast<std::uint32_t>(rom_image.size() / 0x8000U);
        rom_bank_count = std::min<std::uint32_t>(banks, 0x7eU);
        for (std::uint32_t bank = 0; bank < banks && bank < 0x7eU; ++bank) {
            auto* bank_data = rom_bytes + bank * 0x8000U;
            bus.Map((bank << 16U) | 0x8000U, bank_data, 0x8000U, true);
            bus.Map(((bank | 0x80U) << 16U) | 0x8000U, bank_data, 0x8000U, true);
        }

        // EX GSTRATS2.ASM's SETSHIP/SETSHIP2 use AL_SBYTE3 as a temporary
        // table index. PLAYERCLEAREARTH calls SETCURRPSHAPE via PLAYERMOVE
        // every tick, so that temporary overwrites its live clear countdown
        // and CHKSTAGEDONE can never succeed. The index is already in A:
        // omit only the redundant store/reload, retaining PHX, REP, AND and
        // the exact source ship-table lookup. Validate the instruction bytes
        // and remap a private bank, never mutate the supplied ROM/asset pack.
        if (find_symbol(symbols, "NOCROSSHAIRPLS") != 0U) {
            for (const auto* name : {"SETSHIP", "SETSHIP2"}) {
                const auto entry = find_rom_symbol(symbols, name);
                if (entry == 0U) continue;
                constexpr std::array<std::uint8_t, 11> scratch_lookup{
                    0x95, 0x24, 0xda, 0xc2, 0x20, 0xb5, 0x24,
                    0x29, 0xff, 0x00, 0xaa};
                std::uint32_t match{};
                for (auto pc = entry; pc + scratch_lookup.size() <= entry + 64U; ++pc) {
                    bool equal = true;
                    for (std::size_t i = 0; i < scratch_lookup.size(); ++i)
                        equal &= rom_image.read8(pc + static_cast<std::uint32_t>(i)) == scratch_lookup[i];
                    if (equal) { match = pc; break; }
                }
                if (match == 0U) continue; // a revised source may already preserve the timer
                const auto bank = static_cast<std::uint8_t>(entry >> 16U);
                auto& copy = compatible_rom_banks[bank];
                if (copy.empty()) {
                    const auto begin = rom_image.bytes().begin() + bank * 0x8000U;
                    copy.assign(begin, begin + 0x8000U);
                }
                for (const auto offset : {0U, 1U, 5U, 6U})
                    copy[(match & 0x7fffU) + offset] = 0xeaU; // NOP
            }
            for (auto& [bank, copy] : compatible_rom_banks) {
                bus.Map((std::uint32_t{bank} << 16U) | 0x8000U, copy.data(), 0x8000U, true);
                bus.Map((std::uint32_t{bank | 0x80U} << 16U) | 0x8000U, copy.data(), 0x8000U, true);
            }
        }

        // Star Fox's GSU work RAM is CPU-visible in bank $70. This must be
        // mapped after LoROM so $70:8000-$ffff is RAM rather than cartridge.
        bus.Map(kSuperFxRamBase, superfx_ram.data(), kSuperFxRamSize);

        // Star Fox EX declares a full 64 KiB of battery-backed cartridge RAM
        // in bank $71 and stores its options at $71:f000. Map it after LoROM
        // for the same reason as GSU RAM: the cartridge RAM owns both halves
        // of this bank, including addresses that would otherwise mirror ROM.
        bus.Map(kCartridgeRamBase, cartridge_ram.data(),
            static_cast<std::uint32_t>(cartridge_ram.size()));

        // Enter native mode through the architectural XCE instruction so the
        // third-party core's private emulation flag changes normally.
        write8(kBootstrap + 0U, 0x18U); // CLC
        write8(kBootstrap + 1U, 0xfbU); // XCE
        cpu.PowerOn();
        // The adapter uses SingleStep without an external event queue. The
        // upstream core otherwise leaves this unused scheduling field unset.
        cpu.cpu_state.event_cycle = 0U;
        cpu.SetRegister("pc", kBootstrap);
        detail::bootstrap_native_65816(cpu);
        coverage.bootstrap_instructions=2;
        write8(kReturnSentinel, 0xeaU); // NOP; execution stops before this byte.
    }

    std::uint8_t read8(std::uint32_t address) const {
        return const_cast<SystemBus&>(bus).ReadByte(address);
    }

    void write8(std::uint32_t address, std::uint8_t value) {
        bus.WriteByte(address, value);
    }

    std::uint64_t classified_instructions() const {
        return coverage.translated_dispatch_instructions+coverage.native_instructions
            +coverage.generic_instructions+coverage.debug_instructions+coverage.bootstrap_instructions;
    }
    struct CoverageScope {
        Impl& host;bool enabled;std::uint64_t instructions{},classified{};
        explicit CoverageScope(Impl& owner):host(owner),enabled(owner.execution_diagnostics) {
            if(enabled) {instructions=host.cpu.num_emulated_instructions;classified=host.classified_instructions();}
        }
        ~CoverageScope() {
            if(enabled)host.coverage.native_instructions+=
                (host.cpu.num_emulated_instructions-instructions)-(host.classified_instructions()-classified);
        }
    };
    void validate_execution_policy(unsigned pc) const {
        if(policy!=ExecutionPolicy::NativeOnly)return;
        const unsigned mode=(cpu.mode_long_a?1U:0U)+(cpu.mode_long_xy?2U:0U);
        if(!cpu.breakpoints.empty() || cpu.mode_native_6502 || cpu.mode_emulation || cpu.cpu_state.mode!=mode) {
            std::ostringstream message;
            message<<"native-only 65C816 unsupported mode or debugger entry pc=$"<<std::hex<<pc;
            throw std::runtime_error{message.str()};
        }
    }
    void owned_step(unsigned pc) {
        if(policy==ExecutionPolicy::NativeOnly) {
            validate_execution_policy(pc);
            if(detail::service_owned_65816_interrupt(cpu)) {
                if(execution_diagnostics)++coverage.interrupt_entries;
                return;
            }
            std::ostringstream message;
            message<<"native-only 65C816 missing instruction variant"
                <<" pc=$"<<std::hex<<pc<<" width=$"<<(unsigned(cpu.GetStatusRegister())&0x30U);
            throw std::runtime_error{message.str()};
        }
        if(!execution_diagnostics) {detail::step_owned_65816(cpu);return;}
        const auto before=cpu.num_emulated_instructions;
        const bool debug=!cpu.breakpoints.empty();
        detail::step_owned_65816(cpu);
        const auto count=cpu.num_emulated_instructions-before;
        if(!count)++coverage.interrupt_entries;
        else if(debug)coverage.debug_instructions+=count;
        else {
            coverage.generic_instructions+=count;
            if(coverage.first_generic_pc==UINT32_MAX)coverage.first_generic_pc=pc;
        }
    }

    void configure_heap_code() {
        const auto unique=[&](const char* name) -> unsigned {
            if(!state_symbols)return 0;
            const auto& values=state_symbols->find(name);
            return values.size()==1?values.front():0;
        };
        HeapCodeTemplate candidate{unique("HEAP_RUNMARIOSTART_L"),unique("HEAP_PROGLEN"),
            unique("HEAP"),unique("MMX_RAMPROGADDR"),unique("MMX_RAMPROGPTR")};
        if(!candidate.source || !candidate.size || !candidate.heap || candidate.heap>0xffffU ||
            (candidate.source&65535U)<0x8000U || (candidate.source>>16)>=0x70U ||
            candidate.size>0x10000U-(candidate.source&65535U) ||
            (candidate.offset_address>>16)!=0x7eU || (candidate.delta_address>>16)!=0x7eU ||
            (candidate.offset_address&65535U)==0xffffU || (candidate.delta_address&65535U)==0xffffU ||
            candidate.delta_address!=candidate.offset_address+2U)return;
        try {(void)rom->lorom_offset(candidate.source+candidate.size-1U);}
        catch(const std::exception&) {return;}
        heap_code=candidate;
    }
    HeapCodeBinding heap_code_binding(unsigned actual) const {
        // MISMAP.ASM mm_heapcopy copies HEAP_PROGLEN bytes into bank $7e,
        // then records runtime-low minus template-low in MMX_RAMPROGPTR.
        if(!source_gsu || !video_sync_polling || !heap_code.size || (actual>>16)!=0x7eU)return {};
        const unsigned offset=read_wram16(static_cast<std::uint16_t>(heap_code.offset_address));
        const unsigned begin=heap_code.heap+offset;
        if(begin>=0x10000U || heap_code.size>0x10000U-begin)return {};
        const unsigned delta=read_wram16(static_cast<std::uint16_t>(heap_code.delta_address));
        if(delta!=static_cast<std::uint16_t>(begin-(heap_code.source&65535U)))return {};
        const unsigned runtime=0x7e0000U+begin;
        if(actual<runtime || actual-runtime>=heap_code.size)return {};
        return {heap_code.source,runtime,heap_code.size,offset,delta};
    }
    bool heap_code_binding_live(const HeapCodeBinding& binding) const {
        return source_gsu && video_sync_polling &&
            read_wram16(static_cast<std::uint16_t>(heap_code.offset_address))==binding.offset &&
            read_wram16(static_cast<std::uint16_t>(heap_code.delta_address))==binding.delta;
    }

    // The generated calls select concrete C++ instruction implementations
    // at compile time. Keep all bus accesses, live operands and inter-instruction
    // scheduler exits, including writes which change the pending IRQ deadline.
    struct Translation {
        Impl& host;
        unsigned pc;
        std::size_t already,limit;
        unsigned sentinel;
        std::span<const std::uint32_t> stops;
        std::uint64_t start;
        std::array<std::uint32_t,32>& recent;
        bool transfer;
        HeapCodeBinding binding;
        std::size_t n{};

        bool ready(unsigned next) {
            if(binding.size) {
                if(next<binding.source || next-binding.source>=binding.size ||
                    !host.heap_code_binding_live(binding))return false;
                next=binding.runtime+(next-binding.source);
            }
            if(!n)return !binding.size || host.cpu.program_address()==next; // Caller serviced this boundary.
            if(already+n>=limit || host.cpu.program_address()!=next || next==sentinel ||
               next==host.projection_zero_loop)return false;
            if(transfer && (host.wram[0] || (host.planetdma &&
                host.wram[static_cast<std::uint16_t>(host.planetdma)])))return false;
            if(host.video_sync_polling && host.service_video_irq())return false;
            if(host.source_slice_cycles && host.cpu.cpu_state.cycle-start>=host.source_slice_cycles)return false;
            return std::find(stops.begin(),stops.end(),next)==stops.end();
        }

        template<std::uint8_t Op,unsigned Width,unsigned... Alternatives>
        bool step(unsigned at) {
            const auto actual=host.cpu.program_address();
            auto* mismatches=host.execution_diagnostics?&host.coverage.translated_opcode_mismatches:nullptr;
            if(!ready(at) || !detail::translated_step<Op,Width,Alternatives...>(host.cpu,
                mismatches,mismatches?&host.coverage.first_mismatch_pc:nullptr,host.policy))return false;
            if(mismatches)++host.coverage.translated_dispatch_instructions;
            // DISPLAY.ASM publishes m_e_string2 last and clears the target
            // pointer before MENEMYCURSOR can consume the display job.
            // Capture identity at the store, while coordinates and both
            // strings can still be checked against the same live object.
            if constexpr(Op==0x8f) {
                if(actual==0x07a800 && host.scene_hooks[scene_overlay])
                    host.published_target_owner=host.scene_target_identity();
            }
            // WORLD.ASM newobjex reads mapbase,X. PATHKERN.ASM fetches
            // through [path_pcptr] when a video boundary splits its fast path.
            if constexpr(Op==0xbd) {
                if(actual==0x038fd6 && host.command_observer.map)
                    host.command_observer.map(host.command_observer.context,
                        host.cpu.cpu_state.data_segment_base | ((host.cpu.cpu_state.regs.x.u16+0x8000U)&65535U));
            }
            if constexpr(Op==0xa7) {
                if(actual==0x7f7e8b && host.command_observer.path && host.wram[0xf1]==0x44)
                    host.command_observer.path(host.command_observer.context,host.read_wram16(0xef));
            }
            recent[(already+n)%recent.size()]=actual;
            ++n;
            return true;
        }
    };

#include "translated_blocks.inl"

    std::size_t translated_block(unsigned pc, std::size_t already, std::size_t limit,
        unsigned sentinel, std::span<const std::uint32_t> stops, std::uint64_t start,
        std::array<std::uint32_t,32>& recent,bool transfer=false) {
        const auto binding=heap_code_binding(pc);
        if(binding.size) {
            Translation relocated{*this,binding.source+(pc-binding.runtime),already,limit,
                sentinel,stops,start,recent,transfer,binding};
            run_translated(relocated);
            if(relocated.n)return relocated.n;
        }
        // An absent template case/width has not fetched anything; retain
        // ordinary actual-PC bindings as a conservative secondary lookup.
        Translation run{*this,pc,already,limit,sentinel,stops,start,recent,transfer,{}};
        run_translated(run);
        return run.n;
    }

#include "classic_collision_native.inl"
#include "classic_strat_native.inl"
#include "sf2_native_steps.inl"

    // TRANS.ASM calcbg2voffsets .lp/.lp2. The game-specific code that
    // selects a roll table is separate. Both loops write 32 scroll values.
    std::size_t scroll_offsets(unsigned pc,std::size_t budget) {
        const bool reverse=pc==0x02d7e7 || pc==0x229897;
        const bool ex=pc>=0x220000;
        const unsigned scroll=ex?0x1c30:0x19ca,dest=ex?0x1bf0:0x194a;
        auto& r=cpu.cpu_state.regs;
        const auto status=cpu.GetStatusRegister();
        if(budget<320 || video_sync_polling || (status&0x38) || r.d.u16 || r.y.u16 ||
            cpu.cpu_state.data_segment_base || !cpu.breakpoints.empty() ||
            cpu.cpu_state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        if(r.x.u16<(reverse?0x803e:0x8000) || r.x.u16>(reverse?0xfffe:0xffc0))return 0;
        const std::array<unsigned,18> signature{0xb5,0,0x18,0x6d,scroll&255,scroll>>8,
            0x99,dest&255,dest>>8,reverse?0xcaU:0xc8U,reverse?0xcaU:0xc8U,
            reverse?0xc8U:0xe8U,reverse?0xc8U:0xe8U,0xc0,64,0,0xd0,0xee};
        for(unsigned i=0;i<signature.size();++i)if(read8(pc+i)!=signature[i])return 0;
        const unsigned base=read_wram16(scroll);
        unsigned value=0,sum=0;
        for(unsigned i=0;i<64;i+=2) {
            value=read8(r.x.u16)|(unsigned(read8(r.x.u16+1))<<8);
            sum=value+base;
            wram[dest+i]=std::uint8_t(sum);
            wram[dest+i+1]=std::uint8_t(sum>>8);
            r.x.u16+=reverse?-2:2;
        }
        r.y.u16=64;
        r.a.u16=std::uint16_t(sum);
        const auto overflow=(~(value^base)&(value^sum)&0x8000)>>9;
        cpu.SetStatusRegister((status&4)|overflow|3);
        cpu.cpu_state.ip+=18;
        cpu.cpu_state.cycle+=32*33-1;
        cpu.num_emulated_instructions+=320;
        return 320;
    }

    // MAIN.ASM initscreen_l. EX keeps a 16-bit accumulator but counts
    // down with 8-bit Y and writes two overlapping words per iteration.
    // Preserve the second high-byte port write and the write to $211a.
    std::size_t initialize_video_memory(unsigned pc,std::size_t budget) {
        const bool pair=pc==0x02f774;
        auto& r=cpu.cpu_state.regs;
        const auto status=cpu.GetStatusRegister();
        if(video_sync_polling || cpu.cpu_state.data_segment_base ||
            (status&0x30)!=(pair?0x10:0) || !cpu.breakpoints.empty() ||
            cpu.cpu_state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const unsigned count=pair?(r.y.u16?r.y.u16:256U):r.x.u16;
        const unsigned steps=count*(pair?4:3);
        if(!count || steps>budget || read8(pc)!=0x8d || read8(pc+1)!=0x18 || read8(pc+2)!=0x21)return 0;
        if(pair) {
            if(read8(pc+3)!=0x8d || read8(pc+4)!=0x19 || read8(pc+5)!=0x21 ||
               read8(pc+6)!=0x88 || read8(pc+7)!=0xd0 || read8(pc+8)!=0xf7)return 0;
        } else if(read8(pc+3)!=0xca || read8(pc+4)!=0xd0 || read8(pc+5)!=0xfa)return 0;
        const auto low=std::uint8_t(r.a.u16),high=std::uint8_t(r.a.u16>>8);
        for(unsigned n=0;n<count;++n) {
            write_ppu(0x2118,low);
            write_ppu(0x2119,high);
            if(pair) {
                write_ppu(0x2119,low);
                write_ppu(0x211a,high);
            }
        }
        if(pair)r.y.u16=0;
        else r.x.u16=0;
        cpu.SetStatusRegister((status&0x7d)|2);
        cpu.cpu_state.ip+=pair?9:6;
        cpu.cpu_state.cycle+=(pair?15:10)*count-1;
        cpu.num_emulated_instructions+=steps;
        return steps;
    }

    // STRATROU.ASM init_objvars_l, .clral and .clral2. The first four
    // bytes link the object list and must survive. EX extends the record.
    std::size_t clear_object_fields(unsigned pc,std::size_t budget) {
        const bool ex=pc==0x0ff611 || pc==0x0ff61c;
        const bool extra=pc==0x1fd3bd || pc==0x0ff61c;
        const auto status=cpu.GetStatusRegister();
        auto& r=cpu.cpu_state.regs;
        const unsigned size=ex?57:56,count=size-(extra?0:4);
        const unsigned field=extra?(ex?0x1cc7:0x1cc8):4;
        if(video_sync_polling || (status&0x30)!=0x20 || r.d.u16 || r.y.u16!=count ||
            r.x.u16+size>0x2000 || (r.a.u16&255) || budget<4*count || !cpu.breakpoints.empty() ||
            cpu.cpu_state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        if(extra) {
            if(read8(pc)!=0x9f || read8(pc+1)!=(field&255) || read8(pc+2)!=0x1c || read8(pc+3)!=0x7e)return 0;
        } else if(read8(pc)!=0x95 || read8(pc+1)!=4)return 0;
        const auto tail=pc+(extra?4:2);
        if(read8(tail)!=0xe8 || read8(tail+1)!=0x88 || read8(tail+2)!=0xd0 ||
            read8(tail+3)!=(extra?0xf8:0xfa))return 0;
        std::fill_n(wram.begin()+field+r.x.u16,count,0);
        r.x.u16+=count;
        r.y.u16=0;
        cpu.SetStatusRegister((status&0x7d)|2);
        cpu.cpu_state.ip+=extra?8:6;
        cpu.cpu_state.cycle+=12*count-1;
        cpu.num_emulated_instructions+=4*count;
        return 4*count;
    }

    // SOUND.ASM boot_loop through boot_wait2. Use the actual APU bus
    // for each byte: synchronization must occur at the original bus cycle.
    static bool upload_entry(unsigned pc) noexcept {
        return pc==0x248d45 || pc==0x0df6cc || pc==0x03e3f5 || pc==0x248c72 || pc==0x0df5f9;
    }

    std::size_t transfer_audio_bytes(unsigned pc,std::size_t budget,std::uint64_t boundary) {
        auto& state=cpu.cpu_state;
        auto& r=state.regs;
        const bool sf2=pc==0x03e3f5;
        const bool banked=pc==0x248c72 || pc==0x0df5f9;
        const unsigned ptr=sf2?0xf2:(pc>>16)==0x24?0xf0:0xfb;
        const unsigned poll=banked?16:5;
        const auto status=cpu.GetStatusRegister();
        if((status&0x30)!=0x20 || state.data_segment_base || r.d.u16 ||
            (sf2 && (r.sp.u16<0x100 || r.sp.u16>=0x2000)) ||
            !cpu.breakpoints.empty() || state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const auto matches=[&](unsigned addr,auto bytes) {
            for(auto byte:bytes)if(read8(addr++)!=byte)return false;
            return true;
        };
        if(sf2) {
            if(!matches(pc,std::array{0xeb,0x20,0x5b,0xe4,0xeb}) ||
                !matches(0x03e45b,std::array{0xb7,0xf2,0xc8,0xd0,0x05,0xe6,0xf4,0xa0,0,0x80,0x60}))return 0;
        } else if(banked) {
            if(!matches(pc,std::array<unsigned,16>{0xeb,0xb7,ptr,0xc8,0xd0,9,0xe6,ptr+2,
                0x64,ptr+1,0x64,ptr,0xa0,0,0x80,0xeb}))return 0;
        } else if(!matches(pc,std::array<unsigned,5>{0xeb,0xb7,ptr,0xc8,0xeb}))return 0;
        if(!matches(pc+poll,std::array{0xcd,0x40,0x21,0xd0,0xfb,0x1a,0xc2,0x20,
                0x8d,0x40,0x21,0xe2,0x20,0xca,0xd0,banked?0xe0:0xeb}))return 0;

        unsigned base=read_wram16(ptr)|(unsigned(wram[ptr+2])<<16);
        std::size_t done=0;
        bool waiting=false;
        while(r.x.u16) {
            const bool wrap=(sf2 || banked) && r.y.u16==0xffff;
            const unsigned steps=sf2?(wrap?17:15):banked?(wrap?17:13):12;
            const unsigned period=sf2?(wrap?54:47):banked?(wrap?48:35):32;
            if(budget-done<steps || state.cycle+period>boundary)break;
            const unsigned src=(base+r.y.u16)&0xffffff;
            // Restrict batching to ordinary ROM reads, never hardware ports.
            if((src&0xffff)<0x8000 || ((src>>16)&127)>=rom_bank_count)break;
            const auto sequence=std::uint8_t(r.a.u16);
            if(sf2) {
                // Preserve the return address left on the stack by JSR/RTS.
                wram[r.sp.u16]=0xe3;
                wram[r.sp.u16-1]=0xf8;
            }
            const auto data=read8(src);
            ++r.y.u16;
            r.a.u16=(unsigned(data)<<8)|sequence;
            if(wrap) {
                // SF2 get_data retains the address offset. SF1/EX sboot_loop
                // clear both low bytes before reading the next LoROM bank.
                ++wram[ptr+2];
                if(banked)wram[ptr]=wram[ptr+1]=0;
                base=read_wram16(ptr)|(unsigned(wram[ptr+2])<<16);
                r.y.u16=0x8000;
            }
            state.cycle+=period-19; // Compare port read, 19 cycles before next loop.
            std::uint8_t echo;
            cpu.ReadU8(0x2140,echo);
            if(echo!=sequence) {
                // Taken BNE returns to the poll without advancing the source again.
                state.cycle+=3;
                state.ip+=poll;
                cpu.SetStatusRegister((status&0x7c)|((sequence-echo)&0x80)|(sequence>=echo));
                waiting=true;
                done+=steps-6;
                break;
            }
            state.cycle+=2+2+2+3; // BNE, INC, REP, STA fetch
            r.a.u16=(unsigned(data)<<8)|std::uint8_t(sequence+1);
            cpu.WriteDBR(0x2140,r.a.u16);
            --r.x.u16;
            state.cycle+=2+2+(r.x.u16?3:2);
            done+=steps;
            if(!r.x.u16)state.ip+=poll+16;
            if(!r.x.u16 || state.pending_interrupts.load(std::memory_order_relaxed))break;
        }
        if(done && !waiting)
            cpu.SetStatusRegister((status&0x7c)|1|(r.x.u16?0:2)|((r.x.u16&0x8000)>>8));
        cpu.num_emulated_instructions+=done;
        return done;
    }

    // SF2 PATH/PATHKERN.ASM PM.strat2. Separate the WRAM-only
    // parts of command dispatch at the GSU bus ownership transitions.
    std::size_t prepare_path_command(unsigned pc,std::uint64_t start,std::size_t budget,
        std::span<const std::uint32_t> stops) {
        auto& state=cpu.cpu_state;
        const auto status=cpu.GetStatusRegister();
        if((status&0x10) || state.regs.d.u16 || !cpu.breakpoints.empty() ||
            state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const bool fetch=pc==0x7f7e75;
        const bool command=pc==0x7f7e87,dispatch=pc==0x7f7eac;
        if(cpu.mode_emulation)return 0;
        unsigned cycles=fetch?27:command?30:dispatch?14:23;
        unsigned steps=fetch?9:dispatch?4:8;
        const auto end=fetch?0x7f7e87U:command?0x7f7e9cU:dispatch?0x7f7eb1U:0x7f7eacU;
        const auto boundary=std::min<std::uint64_t>({next_video_irq,
            source_next_scanline*228U,start+source_slice_cycles});
        if(steps>budget || state.cycle+cycles>boundary ||
            std::any_of(stops.begin(),stops.end(),[&](auto at){return at>pc && at<end;}))
            return 0;
        const auto code=wram.begin()+(pc-0x7e0000);
        if(command) {
            // PATHKERN.ASM pm.strat2: preserve both SCMR writes and escape.
            constexpr std::array<std::uint8_t,21> signature{0x8f,0x3a,0x30,0,0xa7,0xef,0xf0,0x22,
                0x8d,0xef,0x18,0xa5,0x58,0x09,0x10,0x85,0x58,0x8f,0x3a,0x30,0};
            if(!(status&0x20) || state.data_segment_base!=0x7e0000 ||
                (wram[0xf1]!=0x44 && wram[0xf1]!=0x7e) ||
                !std::equal(signature.begin(),signature.end(),code))return 0;
            write8(0x303a,std::uint8_t(state.regs.a.u16));
            const auto opcode=read8((unsigned(wram[0xf1])<<16)|read_wram16(0xef));
            if(command_observer.path && wram[0xf1]==0x44)
                command_observer.path(command_observer.context,read_wram16(0xef));
            if(opcode) {
                wram[0x18ef]=opcode;
                wram[0x58]|=0x10;
                write8(0x303a,wram[0x58]);
                state.ip+=signature.size();
            } else {
                state.ip=0x7eb1;
                cycles=14;
                steps=3;
            }
            const auto value=opcode?wram[0x58]:0;
            state.regs.a.u16=(state.regs.a.u16&0xff00)|value;
            cpu.SetStatusRegister((status&0x7d)|(value&0x80)|(value?0:2));
        } else if(dispatch) {
            constexpr std::array<std::uint8_t,5> signature{0x48,0xe2,0x20,0xbb,0x60};
            const unsigned sp=state.regs.sp.u16;
            if((status&0x20) || sp<2 || sp>=0x2000 ||
                !std::equal(signature.begin(),signature.end(),code))return 0;
            const unsigned target=state.regs.a.u16;
            wram[sp]=std::uint8_t(target>>8);
            wram[sp-1]=std::uint8_t(target);
            const auto x=state.regs.x.u16=state.regs.y.u16;
            cpu.SetStatusRegister((status&0x7d)|0x20|((x&0x8000)>>8)|(x?0:2));
            state.ip=std::uint16_t(target+1);
        } else if(fetch) {
            constexpr std::array<std::uint8_t,18> signature{0xc2,0x20,0xb5,0x2b,0x85,0xef,
                0xe2,0x20,0xa9,0x44,0x85,0xf1,0xa5,0x58,0x29,0xef,0x85,0x58};
            if(state.regs.x.u16>0x1fd3 || !std::equal(signature.begin(),signature.end(),code))return 0;
            const auto ptr=read_wram16(state.regs.x.u16+0x2b);
            wram[0xef]=std::uint8_t(ptr);
            wram[0xf0]=std::uint8_t(ptr>>8);
            wram[0xf1]=0x44;
            wram[0x58]&=0xef;
            state.regs.a.u16=(ptr&0xff00)|wram[0x58];
            cpu.SetStatusRegister((status&0x7d)|0x20|(wram[0x58]&0x80)|(wram[0x58]?0:2));
            state.ip+=signature.size();
        } else {
            constexpr std::array<std::uint8_t,16> signature{0x9b,0xad,0xef,0x18,0xc2,0x20,
                0x29,0xff,0,0x0a,0x0a,0xaa,0xbf,0xe8,0x7e,0x7f};
            if(!(status&0x20) || state.data_segment_base!=0x7e0000 ||
                !std::equal(signature.begin(),signature.end(),code))return 0;
            state.regs.y.u16=state.regs.x.u16;
            state.regs.x.u16=4*wram[0x18ef];
            const unsigned entry=0x17ee8+state.regs.x.u16;
            const auto target=wram[entry]|(unsigned(wram[entry+1])<<8);
            state.regs.a.u16=std::uint16_t(target);
            cpu.SetStatusRegister((status&0x5c)|((target&0x8000)>>8)|(target?0:2));
            state.ip+=signature.size();
        }
        state.cycle+=cycles;
        cpu.num_emulated_instructions+=steps;
        return steps;
    }

    // SF2 RASTER.ASM no_raster.loop writes the same H scroll to 192
    // scanlines. Never run past HDMA, an IRQ, or a host slice boundary.
    std::size_t fill_horizontal_scroll(std::uint64_t slice_start,std::size_t budget) {
        constexpr unsigned pc=0x7f744b;
        auto& state=cpu.cpu_state;
        const unsigned x=state.regs.x.u16,y=state.regs.y.u16;
        const auto status=cpu.GetStatusRegister();
        if(!x || x>192 || (status&0x30) || !cpu.breakpoints.empty() ||
            state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const unsigned bank=state.data_segment_base;
        if(bank!=0x7e0000 && bank!=0x7f0000)return 0;
        if(y+x*2>65536 || (bank==0x7f0000 && y<0x7454 && y+x*2>0x744b))return 0;
        constexpr std::array<std::uint8_t,8> code{0x99,0,0,0xc8,0xc8,0xca,0xd0,0xf8};
        if(!std::equal(code.begin(),code.end(),wram.begin()+(pc-0x7e0000)))return 0;
        const auto boundary=std::min<std::uint64_t>({next_video_irq,
            source_next_scanline*228U,slice_start+source_slice_cycles});
        const auto now=state.cycle;
        if(now>=boundary)return 0;
        const unsigned n=static_cast<unsigned>(std::min<std::uint64_t>({x,budget/5,(boundary-now)/15}));
        if(!n)return 0;
        auto* out=wram.data()+(bank-0x7e0000)+y;
        const auto scroll=state.regs.a.u16;
        for(unsigned row=0;row<n;++row) {
            out[2*row]=std::uint8_t(scroll);
            out[2*row+1]=std::uint8_t(scroll>>8);
        }
        state.regs.y.u16=std::uint16_t(y+2*n);
        state.regs.x.u16=std::uint16_t(x-n);
        cpu.SetStatusRegister((status&0x7d)|(n==x?2:0));
        if(n==x)state.ip+=8;
        state.cycle+=15*n-(n==x);
        cpu.num_emulated_instructions+=5*n;
        return 5*n;
    }

    // NMI.ASM COPY_TO_0101_L .codeloop4. X counts down through zero.
    std::size_t install_xroutines(std::uint32_t pc,std::size_t budget) {
        const unsigned count=unsigned(cpu.x())+1;
        const auto status=cpu.GetStatusRegister();
        // EX uses overlapping 16-bit stores, including one trailing byte.
        const bool wide=!(status&0x20);
        const unsigned bytes=count+unsigned(wide);
        if(bytes>0x8000 || count*4>budget || (status&0x10) ||
            video_sync_polling || !cpu.breakpoints.empty() ||
            cpu.cpu_state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        if(read8(pc)!=0xbf || read8(pc+4)!=0x9f || read8(pc+8)!=0xca ||
           read8(pc+9)!=0x10 || read8(pc+10)!=0xf5)return 0;
        const auto operand=[&](unsigned n) {
            return unsigned(read8(pc+n))|(unsigned(read8(pc+n+1))<<8)|(unsigned(read8(pc+n+2))<<16);
        };
        const auto src=operand(1),dest=operand(5);
        // SF/ASM/NMI.ASM switches back to a8i16 after MVN. SFES/NMI.ASM
        // stays in ai16. Reject a mismatched entry instead of assuming parity.
        if(wide!=(pc==0x108016) || count!=(wide?25950U:22978U) ||
            (src&0x7fffff)!=0x028000 || rom_bank_count<=2 ||
            dest!=(pc==0x1fdea1?0x7e321fU:0x7e3500U))return 0;
        auto* out=wram.data()+(dest&65535);
        for(unsigned i=bytes;i;--i)out[i-1]=read8(src+i-1);
        cpu.cpu_state.regs.a.u16=(wide?unsigned(out[1])<<8:(cpu.cpu_state.regs.a.u16&0xff00))|out[0];
        cpu.cpu_state.regs.x.u16=0xffff;
        cpu.SetStatusRegister((status&0x7d)|0x80);
        cpu.cpu_state.ip+=11;
        cpu.cpu_state.cycle+=(wide?17:15)*count-1; // LDA long,X / STA long,X / DEX / BPL
        cpu.num_emulated_instructions+=count*4;
        return count*4;
    }

    // Repeated MVN/MVP in ROM (including the Original and EX NMI uploader).
    // The core repeats the same PC once per byte and fetches the instruction
    // once more at A=$ffff. Leave that final fetch to the normal exit path.
    std::size_t copy_rom_to_work_ram(std::uint32_t pc,std::size_t budget) {
        if((pc&0xffff)<0x8000 || (pc&0xffff)>0xfffd || ((pc>>16)&127)>=rom_bank_count
            || video_sync_polling || !cpu.breakpoints.empty() ||
            cpu.cpu_state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const auto opcode=read8(pc);
        if(opcode!=0x54 && opcode!=0x44)return 0;
        const auto db=read8(pc+1),sb=read8(pc+2);
        if((sb&127)>=rom_bank_count || !((db&127)<0x40 || db==0x7e || db==0x7f))return 0;
        auto& regs=cpu.cpu_state.regs;
        const unsigned count=regs.a.u16+1U;
        if(count>budget || count==65536)return 0;
        const bool forward=opcode==0x54;
        unsigned x=regs.x.u16,y=regs.y.u16;
        if(!forward) {
            if(x<count-1 || y<count-1)return 0;
            x-=count-1;
            y-=count-1;
        }
        if(x<0x8000 || x+count>65536 || y+count>(db>=0x7e && db<=0x7f?65536U:8192U))return 0;
        // Read through the mapped ROM so EX compatibility patches are visible.
        auto* dest=wram.data()+(db==0x7f?65536:0)+y;
        for(unsigned i=0;i<count;++i)dest[i]=read8((unsigned(sb)<<16)+x+i);
        regs.x.u16=static_cast<std::uint16_t>(forward?x+count:x-1);
        regs.y.u16=static_cast<std::uint16_t>(forward?y+count:y-1);
        regs.a.u16=0xffff;
        cpu.cpu_state.data_segment_base=unsigned(db)<<16;
        cpu.cpu_state.cycle+=5*count; // Three fetches, one read, one write.
        cpu.num_emulated_instructions+=count;
        return count;
    }

    // SPRITES.ASM RESET_SPRITES. This runs every intro frame in both games.
    // Preserve the debug branch for invalid positions and unknown revisions.
    std::size_t reset_unused_sprites(std::uint32_t pc,std::size_t budget) {
        const bool ex=pc==0x0dc620U;
        const unsigned position=ex?0x18c0U:0x1636U;
        const unsigned buffer=ex?0x154fU:0x12ecU;
        const unsigned used=read_wram16(position);
        const auto status=cpu.GetStatusRegister();
        if(used>328 || (status&0x18U) || cpu.cpu_state.data_segment_base ||
           video_sync_polling || !cpu.breakpoints.empty() ||
           cpu.cpu_state.pending_interrupts.load(std::memory_order_relaxed))return 0;
        const unsigned words=(328-used)/2+1;
        const unsigned steps=7+6*words;
        if(steps>budget)return 0;
        // Match both address operands and instruction sequence before writing.
        const auto word=[&](unsigned offset){return unsigned(read8(pc+offset))|
            (unsigned(read8(pc+offset+1))<<8);};
        if(word(0)!=0x20c2 || read8(pc+2)!=0xa9 || word(3)!=328 ||
           word(5)!=0xed38 || word(7)!=position || word(9)!=0x0d30 ||
           read8(pc+11)!=0xae || word(12)!=position || read8(pc+14)!=0x9e ||
           word(15)!=buffer || word(17)!=0xe8e8 || word(19)!=0x3a3a ||
           word(21)!=0xf710 || read8(pc+23)!=0x60)return 0;
        std::fill_n(wram.begin()+buffer+used,words*2,0);
        cpu.cpu_state.regs.x.u16=static_cast<std::uint16_t>(used+words*2);
        cpu.cpu_state.regs.a.u16=static_cast<std::uint16_t>(328-used-words*2);
        cpu.SetStatusRegister(static_cast<std::uint8_t>((status&4U)|0x81U));
        // Prologue 19 cycles, 16 per word except the last untaken branch.
        // Pop performs the two return-address bus reads itself.
        cpu.cpu_state.cycle+=19+words*16; // Final untaken branch offsets RTS fetch.
        std::uint16_t ret;
        cpu.Pop(ret);
        cpu.cpu_state.ip=ret+1;
        cpu.InternalOp(3);
        cpu.num_emulated_instructions+=steps;
        return steps;
    }

    std::uint16_t read_wram16(std::uint16_t address) const noexcept {
        return static_cast<std::uint16_t>(wram[address])
            | (static_cast<std::uint16_t>(wram[address + 1U]) << 8U);
    }

    void write_word(std::uint32_t address, std::uint16_t value) {
        write8(address, static_cast<std::uint8_t>(value));
        write8(address + 1U, static_cast<std::uint8_t>(value >> 8U));
    }

    void tick_background_video_phase() {
        // IRQ.ASM/SETBG2VOFS publishes the requested words when the source
        // overrides tunnel scrolling (notably Game Over and credits). Merely
        // disabling the per-scanline table leaves the previous scene's scroll.
        // These request variables are shared with the ending scroll helper.
        if(wram[0]<=14U && tunnel_scroll_override
            && read8(tunnel_scroll_override)!=0U
            && ending_scroll_requested[2] && ending_scroll_requested[3]) {
            const auto x=ending_scroll_requested[2],y=ending_scroll_requested[3];
            write_ppu(0x2110U,read8(y));
            write_ppu(0x2110U,read8(y+1U));
            write_ppu(0x210fU,read8(x));
            write_ppu(0x210fU,read8(x+1U));
        }
        // FOXIRQ3 copies the value captured by TRANSFER_L, not a camera
        // position that subsequent strategies may already have changed.
        if(wram[0]<=14U && background3_scroll_flag && background3_scroll
            && read8(background3_scroll_flag)!=0U) {
            write_ppu(0x2111U,read8(background3_scroll));
            write_ppu(0x2111U,read8(background3_scroll+1U));
        }
        refresh_background_metadata([this](std::uint32_t address) { return read8(address); });
    }

    template<class Read>
    void refresh_background_metadata(Read read8) {
        const auto background=current_background
            ? unsigned(read8(current_background))|(unsigned(read8(current_background+1))<<8) : 0U;
        const bool orbital_background=background!=0
            && std::find(ex_orbital_backgrounds.begin(),ex_orbital_backgrounds.end(),background)!=ex_orbital_backgrounds.end();
        // INATUNNEL also marks Macbeth's underground terrain. Its ROTATE_HOF
        // landscape remains expandable; tunnel/nograd cross-sections do not.
        // Water uses mode 2 and likewise must not inherit solid tunnel margins.
        ppu.tunnel_scene = tunnel_flag != 0U && read8(tunnel_flag) == 1U
            && !(background_horizontal_mode != 0U
                && read8(background_horizontal_mode) == background_rotate_mode)
            && (ppu.background_mode == 1U || ppu.background_mode == 2U);
        ppu.bg2_scanline_scroll_enabled = tunnel_flag != 0U
            // EX's carrier/boss uses INATUNNEL for scene behaviour even while
            // showing a continuous orbital atlas, not checkerboard tunnel
            // pages. Alternating 24/280 offsets tear that horizon into strips.
            && !orbital_background
            && (ppu.background_mode == 1U || ppu.background_mode == 2U)
            && tunnel_tables != 0U && tunnel_previous_z != 0U
            && tunnel_hdma_enable != 0U && read8(tunnel_flag) != 0U
            && (read8(tunnel_hdma_enable) & 0x10U) != 0U
            && (tunnel_scroll_override == 0U
                || read8(tunnel_scroll_override) == 0U)
            && wram[0] <= 14U;
        if (!ppu.bg2_scanline_scroll_enabled) return;
        // IRQ.ASM/SETBG2VOFS selects a source run-length table with the
        // transferred camera Z, not the next strategy's player position.
        const auto phase = (read_wram16(
            static_cast<std::uint16_t>(tunnel_previous_z)) >> 2U) & 62U;
        const auto pointer = read8(tunnel_tables + phase)
            | (static_cast<std::uint16_t>(read8(tunnel_tables + phase + 1U)) << 8U);
        auto cursor = (tunnel_tables & 0xff0000U) | pointer;
        auto& rows = ppu.bg2_scanline_scroll_y;
        rows.fill(0);
        // XHDMA_BG2VOFS begins with ten unscrolled rasters. Each subsequent
        // table byte gives a run length and selects CSCR1=24/CSCR2=280.
        auto line = std::size_t{10U};
        auto scroll = std::int16_t{};
        while (line < rows.size()) {
            const auto record = read8(cursor++);
            const auto count = static_cast<std::size_t>(record & 0x7fU);
            if (count == 0U) break;
            scroll = (record & 0x80U) != 0U ? 280 : 24;
            const auto end = std::min(rows.size(), line + count);
            std::fill(rows.begin() + line, rows.begin() + end, scroll);
            line = end;
        }
        // A terminating HDMA entry stops transfers; it does not reset VOFS.
        std::fill(rows.begin() + line, rows.end(), scroll);
    }

    void tick_ending_video_phase() {
        // IRQ.ASM: every ENDSEQBIT0/1/2/3 raster runs SEQSCROLL. Do not run
        // this from service_transfer(), which may be polled many times within
        // one native task. Nor call a bounded native routine here: that would
        // overwrite the suspended ENDTRANS registers/stack.
        const auto flag = wram[0];
        if (flag != 26U && flag != 28U && flag != 30U && flag != 32U) return;
        constexpr std::array<std::uint16_t, 6> speeds{2U, 1U, 2U, 1U, 4U, 2U};
        for (std::size_t i = 0; i < speeds.size(); ++i) {
            if (ending_scroll_saved[i] == 0U || ending_scroll_requested[i] == 0U)
                continue;
            const auto saved = static_cast<std::uint16_t>(ending_scroll_saved[i]);
            const auto requested = static_cast<std::uint16_t>(ending_scroll_requested[i]);
            const auto current = read_wram16(saved);
            const auto target = read_wram16(requested);
            const auto reg = static_cast<std::uint16_t>(0x210dU + i);
            // The source publishes BAK before RAMCHASE updates it.
            write_ppu(reg, static_cast<std::uint8_t>(current));
            write_ppu(reg, static_cast<std::uint8_t>(current >> 8U));
            const auto difference = static_cast<std::int16_t>(current - target);
            if (difference != 0) {
                write_word(saved, static_cast<std::uint16_t>(difference < 0
                    ? current + speeds[i] : current - speeds[i]));
            }
        }
    }

    void ending_text_step() {
        // IRQ.ASM: SEQTEXT emits one tile per completed ENDSEQBIT3 upload,
        // following any position commands before consuming the glyph.
        if (ending_background_flags == 0U || ending_text_pointer == 0U
            || ending_text_vram == 0U || ending_text_buffer == 0U
            || ending_text_translation == 0U
            || (read8(ending_background_flags) & 0x10U) == 0U) return;
        auto cursor = read_wram16(static_cast<std::uint16_t>(ending_text_pointer));
        auto destination = read_wram16(static_cast<std::uint16_t>(ending_text_vram));
        for (std::size_t positions = 0; positions < 256U; ++positions) {
            const auto character = read8(ending_text_buffer + cursor++);
            if (character == 0U) {
                write8(ending_background_flags,
                    static_cast<std::uint8_t>(read8(ending_background_flags) & ~0x10U));
                return;
            }
            if (character == 1U) {
                const auto low = read8(ending_text_buffer + cursor++);
                const auto high = read8(ending_text_buffer + cursor++);
                destination = static_cast<std::uint16_t>(
                    0x7000U + low + (static_cast<std::uint16_t>(high) << 8U));
                continue;
            }
            const auto glyph = read8(ending_text_translation - 32U + character);
            const auto tile = static_cast<std::uint16_t>((glyph | 0x2000U) + 256U);
            write_ppu(0x2116U, static_cast<std::uint8_t>(destination));
            write_ppu(0x2117U, static_cast<std::uint8_t>(destination >> 8U));
            write_ppu(0x2118U, static_cast<std::uint8_t>(tile));
            write_ppu(0x2119U, static_cast<std::uint8_t>(tile >> 8U));
            write_word(ending_text_vram, static_cast<std::uint16_t>(destination + 1U));
            write_word(ending_text_pointer, cursor);
            return;
        }
    }

    std::uint16_t read_superfx16(std::uint32_t address) const noexcept {
        const auto offset = static_cast<std::uint16_t>(address);
        return static_cast<std::uint16_t>(superfx_ram[offset])
            | (static_cast<std::uint16_t>(superfx_ram[
                   static_cast<std::uint16_t>(offset + 1U)]) << 8U);
    }

    std::uint16_t scene_word(const char* name) const noexcept {
        const auto address = find_symbol(state_symbols, name);
        return address ? read_superfx16(address) : 0U;
    }

    Starfox2Screen scene_screen() const noexcept {
        const auto mode = scene_word("M_SCREENMODE");
        return {scene_word("M_SCREENWIDTH"), scene_word("M_SCREENHEIGHT"),
            scene_word("M_SCREENVHEIGHT"), scene_word("M_SCREEN3DXPOS_1"),
            scene_word("M_SCREEN3DYPOS_1"), scene_word("M_SCREEN3DXPOS_2"),
            scene_word("M_SCREEN3DYPOS_2"), scene_word("M_SCREEN3DPALETTE_1"),
            scene_word("M_SCREEN3DPALETTE_2"), scene_word("M_BLANKCHAR"),
            scene_word("M_BLANKPALETTE"),
            (mode & find_symbol(state_symbols, "SM_TWOSCREEN")) != 0,
            (mode & find_symbol(state_symbols, "SM_3DGLASSES")) != 0,
            (mode & find_symbol(state_symbols, "SM_NOBORDER")) != 0};
    }

    void retire_circles() {
        for (const auto& c : scene_circles) {
            if (c.radius <= 0) continue;
            if (prior_circles.size() == 16) prior_circles.erase(prior_circles.begin());
            prior_circles.push_back(c);
        }
        scene_circles.clear();
    }

    void publish_circles(Starfox2SceneFrame& target) {
        target.colour_windows = scene_circles;
        // Capture pending HDMA tables at simulation rate even if no host
        // frames were drawn. Historical candidates must match a visible arc
        // and cannot participate in owner interpolation or full-screen fills.
        for (auto it = prior_circles.rbegin(); it != prior_circles.rend(); ++it) {
            if (cpu.cpu_state.cycle - it->source_cycles > 9U * 262U * 228U) break;
            target.colour_windows.push_back({0, 0, it->center_x, it->center_y, it->radius});
        }
    }

    void begin_scene(bool standalone, bool cleared = false) {
        if (scene_circle_frame != UINT64_MAX
            && cpu.cpu_state.cycle / (262U * 228U) > scene_circle_frame + 4U)
            retire_circles();
        scene_work.draws.clear();
        scene_work.sprites.clear();
        scene_work.dust.clear();
        scene_work.particles.clear();
        publish_circles(scene_work);
        scene_active_dust.reset();
        scene_active_sprite.reset();
        scene_effect_order = 0U;
        scene_work.screen = scene_screen();
        const auto& screen = scene_work.screen;
        scene_work.bitmap_layers_valid = !standalone && screen.width && screen.width <= 256U
            && screen.height && screen.height <= 256U && screen.visible_height
            && screen.visible_height <= screen.height && !screen.two_screens
            && !screen.glasses && !(screen.width & 7U) && !(screen.height & 7U);
        const auto area = scene_work.bitmap_layers_valid
            ? static_cast<std::size_t>(screen.width) * screen.visible_height : 0U;
        scene_work.background_pixels.assign(area, 0U);
        scene_work.overlay_pixels.assign(area, 0U);
        scene_work.overlay_coverage.assign(area, 0U);
        scene_work.native_pixels.assign(area, 0U);
        scene_work.native_owners.assign(area, 0U);
        scene_work.target_owner = 0;
        scene_native_owner = 0;
        scene_bitmap_base = scene_word("M_DRAWMAP");
        if (!cleared && area) {
            for (unsigned y = 0; y < screen.visible_height; ++y) {
                for (unsigned x = 0; x < screen.width; x+=8U) {
                    const auto tile = (x / 8U) * (screen.height / 8U) + y / 8U;
                    const auto address = scene_bitmap_base + tile * 32U + (y & 7U) * 2U;
                    const auto read_plane=[&](unsigned offset) {
                        return superfx_ram[static_cast<std::uint16_t>(address+offset)];
                    };
                    const auto row=starfox2_bitmap_row(read_plane(0),read_plane(1),read_plane(16),read_plane(17));
                    std::memcpy(scene_work.background_pixels.data()+y*screen.width+x,row.data(),row.size());
                }
            }
            scene_work.native_pixels = scene_work.background_pixels;
        }
        scene_pending.reset();
        scene_record_pointer = 0;
        scene_shape_header = 0;
        scene_collecting = true;
        scene_standalone = standalone;
    }

    void observe_scene_plot(const SuperFxPlotState& plot) {
        if (!scene_collecting || !scene_work.bitmap_layers_valid
            || plot.bits_per_pixel != 4U || plot.screen_base != scene_bitmap_base
            || plot.screen_height != scene_work.screen.height
            || plot.x >= scene_work.screen.width || plot.y >= scene_work.screen.visible_height)
            return;
        const auto index = static_cast<std::size_t>(plot.y) * scene_work.screen.width + plot.x;
        const auto ink = static_cast<std::uint8_t>(plot.colour & 15U);
        if (scene_active_dust && *scene_active_dust < scene_work.dust.size()) {
            auto& point = scene_work.dust[*scene_active_dust];
            if (point.pixel_width && scene_native_owner == point.native_owner) {
                // MGdots can choose a different shade and height at the
                // near-depth boundary. Record the actual source dot, retaining
                // its camera-space position for fractional presentation.
                const bool second = plot.y && scene_work.native_owners[index - scene_work.screen.width] == point.native_owner;
                if (!second) {
                    point.projected_x = plot.x;
                    point.projected_y = plot.y;
                    point.projected_valid = true;
                }
                point.ink = ink;
                point.pixel_height = second ? 2U : 1U;
            }
        }
        scene_work.native_pixels[index] = ink;
        scene_work.native_owners[index] = scene_native_owner;
        if (scene_native_owner == 0U) scene_work.background_pixels[index] = ink;
        if (scene_native_owner == 0xffffU) {
            scene_work.overlay_pixels[index] = ink;
            scene_work.overlay_coverage[index] = overlay_tag;
        }
    }

    std::uint16_t scene_target_identity() const noexcept {
        const auto player_pointer = find_symbol(state_symbols, "PLAYPT1");
        const auto heap_offset = find_symbol(state_symbols, "AL_SWORD2");
        const auto target_offset = find_symbol(state_symbols, "EXAL_ENEMYALTMETER_OBJPTR");
        const auto x_offset = find_symbol(state_symbols, "EXAL_ENEMYALTMETER_X");
        const auto y_offset = find_symbol(state_symbols, "EXAL_ENEMYALTMETER_Y");
        const auto text_offset = find_symbol(state_symbols, "EXAL_STRING");
        const auto text2_offset = find_symbol(state_symbols, "EXAL_STRING2");
        const auto head = find_symbol(state_symbols, "ALLST");
        if (!player_pointer || !heap_offset || !target_offset || !x_offset || !y_offset
            || !text_offset || !text2_offset || !head) return 0;
        const auto word = [&](std::uint32_t address) { return read_wram16(static_cast<std::uint16_t>(address)); };
        const auto player = word(player_pointer);
        if (!player) return 0;
        const auto heap = word(player + heap_offset);
        // DISPLAY.ASM publishes these coordinates and strings together.
        // Reject live WRAM which has advanced beyond this completed GSU job.
        if (word(heap + x_offset) != scene_word("M_E_ALTMETER_X")
            || word(heap + y_offset) != scene_word("M_E_ALTMETER_Y")
            || word(heap + text_offset) != scene_word("M_E_STRING")
            || word(heap + text2_offset) != scene_word("M_E_STRING2")) return 0;
        const auto target = word(heap + target_offset);
        auto object = word(head);
        for (unsigned guard = 0; object && guard < 1024U; ++guard) {
            if (object == target) return target;
            object = word(object);
        }
        return 0;
    }

    // SHOWVIEW packs visible aliens into draw records, so a record's address
    // can change when another alien leaves the view. Match its unchanged
    // world-space source fields to the owning alien before using a fallback.
    std::uint32_t scene_object_key(std::uint16_t record) const noexcept {
        const auto head = find_symbol(state_symbols, "ALLST");
        const auto ram_word = [&](std::uint32_t address) {
            const auto offset = address & 0x1ffffU;
            return static_cast<std::uint16_t>(wram[offset])
                | static_cast<std::uint16_t>(wram[(offset + 1U) & 0x1ffffU] << 8U);
        };
        auto object = head ? ram_word(head) : 0U;
        const auto shape_offset = find_symbol(state_symbols, "AL_SHAPE");
        const auto world_x = find_symbol(state_symbols, "AL_WORLDX");
        const auto world_y = find_symbol(state_symbols, "AL_WORLDY");
        const auto world_z = find_symbol(state_symbols, "AL_WORLDZ");
        for (unsigned guard = 0; object && guard < 1024U; ++guard) {
            if (ram_word(object + shape_offset) == read_superfx16(record + 8U)
                && ram_word(object + world_x) == read_superfx16(record + 0x20U)
                && ram_word(object + world_y) == read_superfx16(record + 0x22U)
                && ram_word(object + world_z) == read_superfx16(record + 0x24U))
                return 0x7e0000U | object;
            object = ram_word(object);
        }
        return 0x80000000U | record;
    }

    std::uint8_t scene_view_index() const noexcept {
        const auto address = find_symbol(state_symbols, "V_WHICHVIEW");
        return address ? wram[address & 0x1ffffU] : 0U;
    }

    // GSU FMULT returns the signed product's high word. Retain the ROM
    // reciprocal table's quantization rather than using a floating divide.
    bool project_scene_point(std::int16_t x, std::int16_t y, std::int16_t z,
        bool normalize_near, std::int16_t& screen_x, std::int16_t& screen_y,
        std::uint16_t& reciprocal, std::int16_t* extent = nullptr) const noexcept {
        const auto table = find_symbol(state_symbols, "ZTAB");
        const auto maximum = find_symbol(state_symbols, "MAXZTAB");
        if (!table || maximum < 258U || z <= 0 || (!normalize_near && z < 256)) return false;
        if (z > static_cast<int>(maximum)) z = static_cast<std::int16_t>(maximum - 1U);
        for (unsigned shift = 0; normalize_near && z <= 256 && shift < 9U; ++shift) {
            x = wrap16(int(x) * 2); y = wrap16(int(y) * 2); z = wrap16(int(z) * 2);
            if (extent) *extent = wrap16(int(*extent) * 2);
        }
        reciprocal = rom->read16((table & 0xff0000U)
            | static_cast<std::uint16_t>(table + (static_cast<std::uint16_t>(z) & ~1U)));
        const auto multiply = [&](std::int16_t value) {
            // GSU FMULT keeps the signed high word of the full product.
            // The 65816 shift helper narrows its input to 16 bits, which
            // would collapse every projected offset to either -1 or 0.
            const auto product = std::int32_t(value) * signed16(reciprocal);
            return product >> 16;
        };
        screen_x = wrap16(multiply(x) + signed16(scene_word("M_VANISHX")));
        screen_y = wrap16(multiply(y) + signed16(scene_word("M_VANISHY")));
        if (extent) *extent = wrap16(multiply(*extent));
        return true;
    }

    std::optional<std::size_t> scene_dust_identity_slot(std::uint16_t list,
        std::uint16_t pointer) const noexcept {
        const auto first = static_cast<std::uint16_t>(find_symbol(state_symbols, "M_DUSTPNTS1"));
        const auto second = static_cast<std::uint16_t>(find_symbol(state_symbols, "M_DUSTPNTS2"));
        const unsigned delta = static_cast<std::uint16_t>(pointer - list);
        if ((list != first && list != second) || delta % 14U || delta / 14U >= 128U) return {};
        return (list == second ? 128U : 0U) + delta / 14U;
    }

    void capture_scene_dust(const SuperFxInstructionState& instruction) {
        scene_active_dust.reset();
        if (!scene_collecting || scene_work.dust.size() >= 512U) return;
        const auto pointer = instruction.registers[7]; // rrotptr before position loads.
        const auto list = scene_word("M_DUSTPTR");
        const auto delta = static_cast<std::uint16_t>(pointer - list);
        if (delta % 14U || delta / 14U >= 128U) return;
        Starfox2DustPacket point;
        point.list_base = list;
        point.slot = delta / 14U;
        if (const auto identity = scene_dust_identity_slot(list, pointer)) {
            auto& generation = scene_dust_generations[*identity];
            if (!generation) generation = 1U;
            point.generation = generation;
            point.source_key = 0x100000000ULL | (std::uint64_t(list) << 16U) | point.slot;
        }
        point.source_cycles = cpu.cpu_state.cycle;
        // A failed endpoint check must never pin an entire asteroid field
        // to source cadence. Reserve one owner for each captured dust slot.
        point.native_owner = static_cast<std::uint16_t>(0xf000U + scene_work.dust.size());
        point.view_index = scene_view_index();
        if (point.source_key) point.source_key |= std::uint64_t(point.view_index) << 56U;
        point.flags = superfx_ram[pointer];
        point.sprite = superfx_ram[static_cast<std::uint16_t>(pointer + 1U)];
        point.source_x = signed16(read_superfx16(pointer + 2U));
        point.source_y = signed16(read_superfx16(pointer + 4U));
        point.source_z = signed16(read_superfx16(pointer + 6U));
        point.z = signed16(read_superfx16(pointer + 8U));
        point.x = signed16(read_superfx16(pointer + 10U));
        point.y = signed16(read_superfx16(pointer + 12U));
        point.previous_x = point.x; point.previous_y = point.y; point.previous_z = point.z;
        point.vanish_x = signed16(scene_word("M_VANISHX"));
        point.vanish_y = signed16(scene_word("M_VANISHY"));
        point.colour_frame = static_cast<std::uint16_t>(scene_word("M_COLFRAME") + 1U);
        point.model_index = static_cast<std::uint32_t>(scene_work.draws.size());
        point.source_order = scene_effect_order++;
        point.pixel_height = point.z < 1024 ? 2U : 1U;
        point.projected_valid = project_scene_point(point.x, point.y, point.z, true,
            point.projected_x, point.projected_y, point.projection_reciprocal);
        const bool sprite_slot = (point.flags & find_symbol(state_symbols, "DF_SPRITES"))
            && (!(point.flags & find_symbol(state_symbols, "DF_MIXED")) || !(scene_word("M_CNT") & 3U));
        if (sprite_slot) {
            point.projected_valid = false;
            point.pixel_width = point.pixel_height = 0U;
        }
        point.projected_end_x = point.projected_x;
        point.projected_end_y = wrap16(int(point.projected_y) + point.pixel_height - 1U);
        const auto coloured = find_symbol(state_symbols, "DF_COLOURED");
        const auto colours = find_symbol(state_symbols,
            point.flags & coloured ? "STAR_COLS" : "SNOW_COLS");
        const auto depth = (static_cast<std::uint16_t>(point.z) >> 8U) & 255U;
        const auto shade = depth < 16U ? depth : 0U;
        const auto colour_group = point.flags & coloured ? (scene_word("M_CNT") & 3U) * 16U : 0U;
        point.ink = colours ? rom->read8(colours + colour_group + shade) & 15U : 0U;
        scene_active_dust = scene_work.dust.size();
        scene_work.dust.push_back(point);
        scene_native_owner = point.native_owner;
    }

    void observe_scene_particle_allocation(const SuperFxInstructionState& instruction) {
        const auto base = find_symbol(state_symbols, "M_PARTICLES");
        if (!base) return;
        unsigned remaining = instruction.registers[3];
        // MMAKE_PARTICLES fills the first free slots, in source list order.
        for (std::size_t slot = 0; remaining && slot < scene_particle_identities.size(); ++slot) {
            if (superfx_ram[static_cast<std::uint16_t>(base + slot * 14U)]) continue;
            auto& identity = scene_particle_identities[slot];
            ++identity.generation;
            identity.unique = instruction.registers[2];
            identity.life = static_cast<std::uint8_t>(instruction.registers[1]);
            --remaining;
        }
    }

    void capture_scene_particles(const SuperFxInstructionState& instruction) {
        if (!scene_collecting || (scene_word("M_SHADOWPASS") & 255U)) return;
        const auto base = find_symbol(state_symbols, "M_PARTICLES");
        const auto unique = instruction.registers[2];
        if (!base || !unique) return;
        for (std::size_t slot = 0; slot < scene_particle_identities.size(); ++slot) {
            const auto pointer = static_cast<std::uint16_t>(base + slot * 14U);
            const auto life = superfx_ram[pointer];
            if (!life || read_superfx16(pointer + 12U) != unique) continue;
            auto& identity = scene_particle_identities[slot];
            if (!identity.generation || identity.unique != unique || life > identity.life)
                ++identity.generation;
            identity.unique = unique; identity.life = life;
            Starfox2ParticlePacket point;
            point.source_key = 0x200000000ULL | (std::uint64_t(unique) << 16U) | slot;
            point.generation = identity.generation;
            point.source_cycles = cpu.cpu_state.cycle;
            point.group_unique = unique; point.slot = static_cast<std::uint16_t>(slot); point.life = life;
            point.native_owner = scene_native_owner;
            point.view_index = scene_view_index();
            point.source_key |= std::uint64_t(point.view_index) << 56U;
            point.flags = superfx_ram[static_cast<std::uint16_t>(pointer + 1U)];
            point.ink = superfx_ram[static_cast<std::uint16_t>(pointer + 2U)] & 15U;
            point.source_x = signed16(read_superfx16(pointer + 6U));
            point.source_y = signed16(read_superfx16(pointer + 8U));
            point.source_z = signed16(read_superfx16(pointer + 10U));
            point.previous_x = wrap16(int(point.source_x) + signed16(scene_word("M_BIGX")));
            point.previous_y = wrap16(int(point.source_y) + signed16(scene_word("M_BIGY")));
            point.previous_z = wrap16(int(point.source_z) + signed16(scene_word("M_BIGZ")));
            point.x = wrap16(int(point.previous_x) + static_cast<std::int8_t>(
                superfx_ram[static_cast<std::uint16_t>(pointer + 3U)]));
            point.y = wrap16(int(point.previous_y) + static_cast<std::int8_t>(
                superfx_ram[static_cast<std::uint16_t>(pointer + 4U)]));
            point.z = wrap16(int(point.previous_z) + static_cast<std::int8_t>(
                superfx_ram[static_cast<std::uint16_t>(pointer + 5U)]));
            point.vanish_x = signed16(scene_word("M_VANISHX"));
            point.vanish_y = signed16(scene_word("M_VANISHY"));
            point.pixel_width = point.pixel_height = 2U;
            point.line = (point.flags & find_symbol(state_symbols, "PARTF_LINE")) != 0;
            point.model_index = static_cast<std::uint32_t>(scene_work.draws.size());
            point.source_order = scene_effect_order++;
            point.projected_valid = project_scene_point(point.x, point.y, point.z, false,
                point.projected_x, point.projected_y, point.projection_reciprocal);
            std::uint16_t previous_reciprocal{};
            if (point.line) project_scene_point(point.previous_x, point.previous_y, point.previous_z,
                false, point.projected_end_x, point.projected_end_y, previous_reciprocal);
            else {
                point.projected_end_x = wrap16(int(point.projected_x) + 1);
                point.projected_end_y = wrap16(int(point.projected_y) + 1);
            }
            // This source revision's .line rejects a nonnegative previous Z
            // before partprojpnt, whose near plane rejects the negative case.
            // Keep the real line record, without inventing a visible segment.
            if (point.line) point.projected_valid = false;
            if (scene_work.particles.size() < 2048U) scene_work.particles.push_back(point);
        }
    }

    void resolve_scene_sprite_material(Starfox2SpritePacket& sprite) const noexcept {
        const auto material_bank = find_symbol(state_symbols, "ID_0_C") & 0xff0000U;
        // GSU ROMBR also maps the lower 32 KiB alias of a LoROM bank.
        const auto byte = [&](std::uint16_t address) { return rom->read8(material_bank | address | 0x8000U); };
        const auto word = [&](std::uint16_t address) { return rom->read16(material_bank | address | 0x8000U); };
        auto pointer = static_cast<std::uint16_t>(sprite.colour_pointer + sprite.source_index * 2U);
        for (unsigned guard = 0; guard < 16U; ++guard) {
            const auto material = word(pointer);
            if (material & 0x8000U) {
                if (material & 0x4000U) return; // Smooth shading is not a sprite texture.
                const auto animation = material & 0x3fffU;
                const auto mask = static_cast<std::uint8_t>(byte(animation) - 1U);
                pointer = static_cast<std::uint16_t>(animation + 2U + (sprite.colour_frame & mask) * 2U);
                continue;
            }
            if (!(material & 0x4000U)) return;
            const auto addresses = find_symbol(state_symbols, "TEXTUREADDRTAB");
            const auto sizes = find_symbol(state_symbols, "TEXTUREXYTAB");
            if (!addresses || !sizes) return;
            const auto address = static_cast<std::uint16_t>(addresses + (material & 255U) * 3U);
            sprite.texture_address = (std::uint32_t(byte(static_cast<std::uint16_t>(address + 2U))) << 16U)
                | word(address);
            const auto shape = word(static_cast<std::uint16_t>(sizes + ((material >> 8U) & 63U) * 2U));
            sprite.texture_extent = static_cast<std::uint16_t>((word(shape) & 255U) + 1U);
            sprite.texture_mode = material & 128U ? 4U : 0U;
            return;
        }
    }

    void capture_scene_sprite() {
        scene_active_sprite.reset();
        if (!scene_collecting || scene_work.sprites.size() >= 1024U) return;
        Starfox2SpritePacket sprite;
        sprite.source_cycles = cpu.cpu_state.cycle;
        sprite.native_owner = scene_native_owner;
        sprite.source_draw_record = scene_record_pointer;
        sprite.shape_address = scene_shape_header;
        sprite.view_index = scene_view_index();
        sprite.x = signed16(scene_word("M_BIGX"));
        sprite.y = signed16(scene_word("M_BIGY"));
        sprite.z = signed16(scene_word("M_BIGZ"));
        sprite.vanish_x = signed16(scene_word("M_VANISHX"));
        sprite.vanish_y = signed16(scene_word("M_VANISHY"));
        sprite.source_sprite_scale = signed16(scene_word("M_SPRXSCALE"));
        sprite.source_shift = scene_word("M_SHIFT");
        sprite.source_spra = scene_word("M_SPRA");
        sprite.colour_pointer = scene_word("M_COLOURPTR");
        sprite.colour_frame = scene_word("M_COLFRAME");
        sprite.source_index = scene_word("M_SPR0");
        auto size = sprite.source_sprite_scale;
        for (unsigned shift = 0; shift < std::min<unsigned>(sprite.source_shift, 16U); ++shift)
            size = wrap16(int(size) * 2);
        sprite.source_extent = wrap16(int(size) + int(sprite.source_spra) * 2);
        if (!sprite.source_extent) sprite.source_extent = 1;
        sprite.model_index = static_cast<std::uint32_t>(scene_work.draws.size());
        sprite.source_order = scene_effect_order++;
        if (scene_active_dust && *scene_active_dust < scene_work.dust.size()) {
            auto& dust = scene_work.dust[*scene_active_dust];
            sprite.dust = true;
            sprite.source_key = dust.source_key;
            sprite.generation = dust.generation;
            // This slot is rendered by MSSPRITE, never as an additional dot.
            dust.pixel_width = dust.pixel_height = 0U;
            dust.projected_valid = false;
        } else if (scene_record_pointer) {
            const auto key = scene_object_key(scene_record_pointer);
            // Draw-record-only fallbacks have no lifecycle proof.
            if (!(key & 0x80000000U)) sprite.source_key = 0x300000000ULL | key
                | (std::uint64_t(sprite.view_index) << 56U);
        }
        sprite.projected_extent = sprite.source_extent;
        std::uint16_t reciprocal{};
        sprite.projected_valid = project_scene_point(sprite.x, sprite.y, sprite.z, true,
            sprite.projected_x, sprite.projected_y, reciprocal, &sprite.projected_extent);
        sprite.projected_extent = std::min<std::int16_t>(sprite.projected_extent, 240);
        resolve_scene_sprite_material(sprite);
        scene_active_sprite = scene_work.sprites.size();
        scene_work.sprites.push_back(sprite);
    }

    void capture_clip_plane(Starfox2DrawPacket& draw,unsigned index) {
        if(!index || index>8)return;
        const auto base=find_symbol(state_symbols,"M_CL_PLS");
        if(!base)return;
        for(unsigned i=0;i<4;++i)
            draw.clip_plane[i]=signed16(read_superfx16(base+8U*(index-1)+2U*i));
    }
    void capture_scene_draw() {
        if (!scene_collecting || scene_shape_header < 0x8000U) return;
        Starfox2DrawPacket draw;
        draw.source_draw_record = scene_record_pointer;
        draw.native_owner = scene_native_owner;
        capture_clip_plane(draw,scene_word("M_CLIPPLANES")&255U);
        draw.shape_address = scene_shape_header;
        draw.source_key = scene_record_pointer
            ? scene_object_key(scene_record_pointer) : (0x1000000U | scene_shape_header);
        draw.source_flags = scene_word("M_OBJFLAGS");
        draw.shadow = (scene_word("M_SHADOWPASS") & 0xffU) != 0U;
        draw.draw_flags = scene_record_pointer
            ? superfx_ram[static_cast<std::uint16_t>(scene_record_pointer + 7U)] : 0U;
        const auto which_view = find_symbol(state_symbols, "V_WHICHVIEW");
        draw.view_index = which_view ? wram[which_view & 0x1ffffU] : 0U;
        draw.source_key ^= static_cast<std::uint32_t>(draw.view_index) << 24U;
        if (draw.shadow) draw.source_key ^= 0x40000000U;
        draw.x = signed16(scene_word("M_BIGX"));
        draw.y = signed16(scene_word("M_BIGY"));
        draw.z = signed16(scene_word("M_BIGZ"));
        const auto matrix = find_symbol(state_symbols, "M_MAT11");
        for (std::size_t i = 0; i < draw.rotation_matrix.size(); ++i)
            draw.rotation_matrix[i] = signed16(read_superfx16(
                matrix + static_cast<std::uint32_t>(i * 2U)));
        draw.vanish_x = signed16(scene_word("M_VANISHX"));
        draw.vanish_y = signed16(scene_word("M_VANISHY"));
        draw.clip_left = signed16(scene_word("M_XLEFT"));
        draw.clip_right = signed16(scene_word("M_XRIGHT"));
        draw.clip_top = signed16(scene_word("M_YTOP"));
        draw.clip_bottom = signed16(scene_word("M_YBOT"));
        draw.animation_frame = scene_word("M_FRAMENUM");
        draw.colour_frame = scene_word("M_COLFRAME");
        draw.colour_pointer = scene_word("M_COLOURPTR");
        draw.shape_bank = scene_word("M_SHAPEBANK");
        draw.point_pointer = scene_word("M_PNTPTR");
        draw.face_pointer = scene_word("M_FACEPTR");
        draw.depth_table = scene_word("M_DEPTHTABLE");
        draw.depth_colours = scene_word("M_DEPTHSTAB");
        draw.depth_offset = scene_word("M_DEPTHOFFSET");
        draw.explosion_count = scene_word("M_EXPCNT");
        draw.texture_scroll_x = signed16(scene_word("M_SPRXSCROLL"));
        draw.texture_scroll_y = signed16(scene_word("M_SPRYSCROLL"));
        scene_pending = draw;
    }

    void capture_horizontally_culled_scene_draw() {
        if (!scene_collecting || !scene_record_pointer || !scene_trig
            || (scene_word("M_SHADOWPASS") & 255U) || scene_work.draws.size() >= 1024U)
            return;
        const auto record = scene_record_pointer;
        const auto byte = [&](unsigned offset) { return superfx_ram[std::uint16_t(record + offset)]; };
        const auto flags = byte(7);
        // Particle groups, scaled sprites, text and shadow-only shapes have
        // different interpreters. Their source visibility remains untouched.
        if (flags & (4U | 16U | 32U | 64U)) return;
        const auto header = read_superfx16(record + 8U);
        if (header < 0x8000U) return;
        const auto header_word = [&](unsigned offset) { return rom->read16(std::uint16_t(header + offset)); };
        const auto radius = signed16(header_word(0x10));
        const auto x = signed16(read_superfx16(record + 0x12U));
        const auto y = signed16(read_superfx16(record + 0x10U));
        const auto z = signed16(read_superfx16(record + 0x14U));
        // MDRAWLIS rejects before material/LOD/matrix setup. Recover only its
        // horizontal rejects, keeping the source's vertical/near rejection.
        // MDRAWLIS uses an arithmetic shift before its near test. A wall
        // can have its pivot behind the eye and still span the wide frustum.
        const int half_z = int(z) >> 1;
        if (radius < 0 || radius >= 8192 || half_z + radius < 0) return;
        const int bound = int(radius) * 2 + half_z;
        if (std::abs(int(x)) < bound || std::abs(int(y)) >= bound) return;

        Starfox2DrawPacket draw;
        draw.source_draw_record = record;
        draw.shape_address = header;
        draw.source_key = scene_object_key(record);
        draw.draw_flags = flags;
        draw.source_flags = 0x8000U; // MSHOWOBJECT's litesrc
        draw.native_culled = true;
        capture_clip_plane(draw,byte(0x1e));
        const auto which_view = find_symbol(state_symbols, "V_WHICHVIEW");
        draw.view_index = which_view ? wram[which_view & 0x1ffffU] : 0U;
        draw.source_key ^= std::uint32_t(draw.view_index) << 24U;
        draw.x = x; draw.y = y; draw.z = z;
        draw.vanish_x = signed16(scene_word("M_VANISHX"));
        draw.vanish_y = signed16(scene_word("M_VANISHY"));
        draw.clip_left = signed16(scene_word("M_XLEFT"));
        draw.clip_right = signed16(scene_word("M_XRIGHT"));
        draw.clip_top = signed16(scene_word("M_YTOP"));
        draw.clip_bottom = signed16(scene_word("M_YBOT"));
        draw.animation_frame = byte(0x19); draw.colour_frame = byte(0x1a);
        draw.explosion_count = byte(0x18); draw.depth_offset = byte(0x1b);
        draw.texture_scroll_x = signed16(std::uint16_t(byte(0x1c)) << 8U);
        draw.texture_scroll_y = signed16(std::uint16_t(byte(0x1d)) << 8U);
        draw.depth_table = scene_word("M_DEPTHTABLE");
        draw.depth_colours = scene_word("M_DEPTHSTAB");
        draw.colour_pointer = read_superfx16(record + 0x16U);
        if (!draw.colour_pointer) {
            draw.colour_pointer = header_word(0x12);
            if (draw.colour_pointer == std::uint16_t(find_symbol(state_symbols, "ID_0_C"))
                && scene_word("M_DEFAULTID")) draw.colour_pointer = scene_word("M_DEFAULTID");
        }
        if (flags & 1U) draw.colour_pointer = std::uint16_t(find_symbol(state_symbols,
            flags & 2U ? "RED_C" : "ID_1_C"));
        else if (flags & 2U) draw.colour_pointer = std::uint16_t(find_symbol(state_symbols, "WHITE_C"));
        auto active = header;
        if (z >= 2000) active = header_word(z >= 3000 ? 0x1a : 0x18);
        if (active < 0x8000U) return;
        draw.point_pointer = rom->read16(active);
        draw.shape_bank = rom->read8(active + 2U);
        draw.face_pointer = rom->read16(active + 3U);
        if (!draw.point_pointer || !draw.face_pointer) return;

        MatrixQ15 world;
        const auto matrix = find_symbol(state_symbols, "M_WMAT11");
        if (!matrix) return;
        for (unsigned i = 0; i < world.size(); ++i)
            world[i] = signed16(read_superfx16(matrix + i * 2U));
        if (!(byte(4) | byte(5) | byte(6))) draw.rotation_matrix = world;
        else if (!byte(4) && byte(5) == 128U && !byte(6)) {
            draw.rotation_matrix = world;
            for (unsigned i : {0U, 1U, 2U, 6U, 7U, 8U})
                draw.rotation_matrix[i] = wrap16(-int(world[i]));
        } else {
            const auto local = transpose_q15(rotation_matrix_q15(*scene_trig,
                wrap16(-int(byte(4)) * 256), wrap16(-int(byte(5)) * 256), wrap16(-int(byte(6)) * 256)));
            draw.rotation_matrix = multiply_matrix_q15(local, world);
        }
        // These are observations of already transformed source records. No
        // GSU registers, source RAM, culling flags or simulation clocks change.
        scene_work.draws.push_back(draw);
    }

    void observe_scene_instruction(const SuperFxInstructionState& instruction) {
        const auto address = instruction.address;
        if (address == scene_hooks[scene_dust]) {
            capture_scene_dust(instruction);
        } else if (address == scene_hooks[scene_dust_end]) {
            scene_active_dust.reset();
            scene_active_sprite.reset();
        } else if (address == scene_hooks[scene_dust_recycle]) {
            if (const auto slot = scene_dust_identity_slot(scene_word("M_DUSTPTR"), instruction.registers[9]))
                ++scene_dust_generations[*slot];
        } else if (address == scene_hooks[scene_init_dust]) {
            for (auto& generation : scene_dust_generations) ++generation;
        } else if (address == scene_hooks[scene_make_particles]) {
            observe_scene_particle_allocation(instruction);
        } else if (address == scene_hooks[scene_particles]) {
            capture_scene_particles(instruction);
        } else if (address == scene_hooks[scene_sprite]) {
            capture_scene_sprite();
        } else if (address == scene_hooks[scene_sprite_raster]) {
            if (scene_collecting && scene_active_sprite && *scene_active_sprite < scene_work.sprites.size()) {
                auto& sprite = scene_work.sprites[*scene_active_sprite];
                sprite.projected_x = signed16(scene_word("M_SPRX"));
                sprite.projected_y = signed16(scene_word("M_SPRY"));
                sprite.projected_extent = signed16(scene_word("M_SPRXSCALE"));
                sprite.texture_address = (std::uint32_t(scene_word("M_SPRBANK") & 255U) << 16U)
                    | scene_word("M_SPRDATA");
                sprite.texture_extent = scene_word("M_SPRSIZE");
                sprite.texture_mode = scene_word("M_TCMODECOL") >> 8U;
            }
        } else if (address == scene_hooks[scene_circle]) {
            // MCIRCLE.MC consumes full PPU coordinates. TRANS/WINDOWS have
            // already added any bitmap border; the native routine subsequently
            // clamps its horizontal edge bytes to 16..240.
            Starfox2ColourWindowCircle circle;
            circle.source_cycles = cpu.cpu_state.cycle;
            circle.center_x = signed16(scene_word("M_BIGX"));
            circle.center_y = signed16(scene_word("M_BIGY"));
            circle.radius = signed16(scene_word("M_ROTX"));
            const auto ram_word = [&](std::uint32_t address) {
                const auto offset = address & 0x1ffffU;
                return static_cast<std::uint16_t>(wram[offset])
                    | static_cast<std::uint16_t>(wram[(offset + 1U) & 0x1ffffU] << 8U);
            };
            const auto player = cpu.cpu_state.regs.y.u16;
            const auto cx = find_symbol(state_symbols, "KX_CIRCLECX");
            const auto cy = find_symbol(state_symbols, "KX_CIRCLECY");
            const auto radius = find_symbol(state_symbols, "KX_CIRCLETR");
            if (cx && cy && radius && ram_word(cx + player) == std::uint16_t(circle.center_x)
                && ram_word(cy + player) == std::uint16_t(circle.center_y)
                && ram_word(radius + player) == std::uint16_t(circle.radius))
                circle.source_key = 0x20000000U | player;
            else {
                const auto animation = find_symbol(state_symbols, "CIRCLEANIM");
                const auto source_radius = find_symbol(state_symbols, "CIRCLERAD");
                const auto xs = find_symbol(state_symbols, "XS");
                const auto ys = find_symbol(state_symbols, "YS");
                const auto owner = ram_word(find_symbol(state_symbols, "CIRCLEOBJ"));
                const bool center_matches = owner
                    ? xs && ys && ram_word(xs) == std::uint16_t(circle.center_x)
                        && ram_word(ys) == std::uint16_t(circle.center_y)
                    : circle.center_x == 128 && circle.center_y == 112;
                if (animation && source_radius && ram_word(animation) && center_matches
                    && ram_word(source_radius) == std::uint16_t(circle.radius))
                    circle.source_key = 0x10000000U | owner;
            }
            const auto frame = cpu.cpu_state.cycle / (262U * 228U);
            if (frame != scene_circle_frame) {
                retire_circles();
                scene_circle_frame = frame;
            }
            auto previous = circle.source_key ? std::find_if(scene_circles.begin(), scene_circles.end(),
                [&](const auto& candidate) { return candidate.source_key == circle.source_key; }) : scene_circles.end();
            if (previous != scene_circles.end()) *previous = circle;
            else if (scene_circles.size() < 16U) scene_circles.push_back(circle);
            if (scene_collecting) publish_circles(scene_work);
            else if (scene_frame.valid) {
                publish_circles(scene_frame);
            }
        } else if (address == scene_hooks[scene_begin]) {
            begin_scene(false, true);
        } else if (address == scene_hooks[scene_display]) {
            if (!scene_collecting || scene_standalone) begin_scene(false);
            scene_native_owner = 0U;
            scene_active_dust.reset();
            scene_active_sprite.reset();
        } else if (address == scene_hooks[scene_model]) {
            begin_scene(true);
            scene_native_owner = 0xfffeU;
            scene_shape_header = scene_word("M_SHAPEPTR");
        } else if (address == scene_hooks[scene_record] && scene_collecting) {
            scene_record_pointer = instruction.registers[1];
            scene_shape_header = read_superfx16(scene_record_pointer + 8U);
            scene_native_owner = scene_record_pointer
                | ((scene_word("M_SHADOWPASS") & 0xffU) ? 0x8000U : 0U);
            scene_pending.reset();
            scene_active_sprite.reset();
            capture_horizontally_culled_scene_draw();
        } else if (address == scene_hooks[scene_object] && !scene_collecting) {
            begin_scene(true);
            scene_native_owner = 0xfffeU;
            scene_shape_header = scene_word("M_SHAPEPTR");
        } else if (address == scene_hooks[scene_show]) {
            scene_pending.reset();
        } else if (address == scene_hooks[scene_execute]) {
            capture_scene_draw();
        } else if (address == scene_hooks[scene_end]) {
            if (scene_pending && scene_work.draws.size() < 1024U) {
                scene_work.draws.push_back(*scene_pending);
                scene_pending.reset();
            }
        } else if (address == scene_hooks[scene_reject]) {
            // MOBJ.MC mtestoutcodes runs after MDRAWLIS's radius test.
            // High bits are the OR of complemented z/r/l/b/t outcodes.
            // Preserve the exact material, LOD and transform for shapes
            // rejected only by a horizontal plane of the cartridge window.
            if (scene_pending && scene_work.draws.size() < 1024U) {
                const auto outside = (scene_word("M_OR_OF_OUTCODES") >> 8U) ^ 31U;
                // The Z outcode already tests the transformed vertices.
                // Testing the pivot again would discard near-plane crossings.
                // At this late reject the GSU has already selected the
                // alternate shadow stream and flattened its transform. Keep
                // that exact pass when only the original side plane hid it.
                if ((outside & 12U) && !(outside & 19U)
                    && !(scene_pending->draw_flags & (4U | 16U | 32U | 64U))) {
                    scene_pending->native_culled = true;
                    scene_pending->native_owner = 0;
                    scene_work.draws.push_back(*scene_pending);
                }
            }
            scene_pending.reset();
        } else if (address == scene_hooks[scene_overlay]) {
            scene_native_owner = 0xffffU;
            overlay_tag = 1;
            scene_work.target_owner = published_target_owner;
            published_target_owner = 0;
        } else if (address == scene_hooks[scene_arrow] && scene_native_owner == 0xffffU) {
            // MALTLINE reuses the enemy cursor routine for the moving pointer.
            overlay_tag = overlay_tag == 12 ? 13 : 2;
        } else if (address == scene_hooks[scene_string] && overlay_tag == 2) {
            overlay_tag = 3;
        } else if (address == scene_hooks[scene_string] && (overlay_tag == 14 || overlay_tag == 15)) {
            // MBOXES draws the boss name after its shaded HP fill.
            overlay_tag = 1;
        } else if (address == scene_hooks[scene_altline]) {
            overlay_tag = 12;
            hud_stroke = 0;
        } else if (address == scene_hooks[scene_boss_hp]) {
            overlay_tag = 15;
            hud_stroke = 0;
        } else if (address == scene_hooks[scene_boss_fill] && overlay_tag == 15) {
            // MDRAWBOX uses MDRAWSOLIDBOX3. The single MDRAWSOLIDBOX
            // call in MDRAWBOSSHP is its variable-width, shaded HP fill.
            overlay_tag = 14;
        } else if (address == scene_hooks[scene_update_particles]) {
            overlay_tag = 1;
            hud_stroke = 0;
        } else if (address == scene_hooks[scene_hud]) {
            hud_stroke = 4;
        } else if (address == scene_hooks[scene_hud_line] && hud_stroke >= 4 && hud_stroke < 12) {
            // MHUD.MC draws four mirrored pairs. Keep the original direction
            // so both endpoints can rotate through vertical and horizontal.
            const auto& r = instruction.registers;
            overlay_tag = hud_stroke++ | (signed16(r[3]) < signed16(r[1]) ? 16 : 0)
                | (signed16(r[9]) < signed16(r[2]) ? 32 : 0);
        } else if (address == scene_hooks[scene_setup] || address == scene_hooks[scene_clear]) {
            scene_collecting = false;
            scene_pending.reset();
            scene_frame.valid = false;
            scene_frame.bitmap_layers_valid = false;
            scene_frame.target_owner = 0;
            scene_frame.draws.clear();
            scene_frame.colour_windows.clear();
            scene_frame.sprites.clear();
            scene_frame.dust.clear();
            scene_frame.particles.clear();
            scene_circles.clear();
            prior_circles.clear();
            scene_frame.screen = scene_screen();
            ++scene_frame.generation;
        }
        // MDRAWLOOP can stop to service a source poll. Its stop lies after
        // MDRAWLOOP_CON; only the earlier display epilogue completes a scene.
        if (instruction.opcode == 0U && scene_collecting
            && (scene_standalone || (address >= scene_hooks[scene_display]
                && address < scene_poll_continuation))) {
            scene_work.generation = scene_frame.generation + 1U;
            scene_work.source_cycles = cpu.cpu_state.cycle;
            scene_work.valid = true;
            std::swap(scene_work, scene_frame);
            scene_collecting = false;
            scene_pending.reset();
        }
    }

    void connect_scene_observer() {
        constexpr std::array<const char*, scene_hook_count> names{
            "MBEGIN_3D_DISPLAY", "MDO_3D_DISPLAY", "MDRAWLOOP_IN", "MSHOWOBJ3",
            "MSHOWOBJECT", "MSHOWO", "MEXEC_SHAPE", "MSHOWOBJEND",
            "MSHOWOBJEXIT_NOTDRAWN", "MSETUPSCREEN", "MCLRPEPPERSCREEN", "MENEMYCURSOR",
            "MCALC_CIRCLE", "MPROJDUSTLOOP", "MPROJDUSTOFF", "",
            "MSHOW_PARTICLES", "MMAKE_PARTICLES", "MSSPRITE", "MUSPRITE_ENTRY_NOPUSH", "MINITDUST",
            "MDRAWECUR1BIT", "MPRINTSTRINGN", "MALTLINE", "MDRAWHUD", "MDODRAWLINE", "MUPDATE_PARTICLES",
            "MDRAWBOSSHP", "MDRAWSOLIDBOX"};
        for (std::size_t i = 0; i < names.size(); ++i)
            scene_hooks[i] = find_rom_symbol(state_symbols, names[i]);
        scene_poll_continuation = find_rom_symbol(state_symbols, "MDRAWLOOP_CON");
        // Original SF1 also runs this core's adapter; capture only SF2 jobs.
        if (!scene_hooks[scene_begin] || !scene_hooks[scene_execute]
            || !scene_poll_continuation) return;
        // MG DOTS' first long conditional at MROTDUSTLOOP branches to .ovall,
        // the only recycling entry. Decode instruction lengths so operands
        // cannot be mistaken for an IWT PC. Observe it without source writes.
        const auto dust_loop = find_rom_symbol(state_symbols, "MROTDUSTLOOP");
        const auto dust_projection = find_rom_symbol(state_symbols, "MPROJDUST");
        for (auto address = dust_loop; dust_loop && address < dust_loop + 96U;) {
            const auto opcode = rom->read8(address);
            if (opcode == 0xffU) {
                const auto target = (address & 0xff0000U) | rom->read16(address + 1U);
                if (target > address && target < dust_projection) scene_hooks[scene_dust_recycle] = target;
                break;
            }
            address += opcode >= 0xf0U ? 3U : ((opcode >= 0xa0U && opcode <= 0xafU)
                || (opcode >= 0x05U && opcode <= 0x0fU)) ? 2U : 1U;
        }
        if (find_rom_symbol(state_symbols, "SINTAB") && find_rom_symbol(state_symbols, "COSTAB")
            && find_rom_symbol(state_symbols, "SINTAB16"))
            scene_trig = TrigTables::load(*rom, *state_symbols);
        // Test-only A/B switch; use the same recorder and pixels in both modes.
        const auto* conservative_plot = std::getenv("STARFOX_TEST_CONSERVATIVE_SOURCE_PLOT");
        const bool passive_plot = !(conservative_plot && conservative_plot[0] == '1'
            && conservative_plot[1] == '\0');
        source_gsu->set_instruction_observer({this, scene_hooks,
            [](void* context, const SuperFxInstructionState& instruction) {
                static_cast<Impl*>(context)->observe_scene_instruction(instruction);
            },
            [](void* context, const SuperFxPlotState& plot) {
                static_cast<Impl*>(context)->observe_scene_plot(plot);
            }, passive_plot}); // observe_scene_plot only records scene pixel ownership.
    }

    void write_superfx16(std::uint32_t address, std::uint16_t value) noexcept {
        const auto offset = static_cast<std::uint16_t>(address);
        superfx_ram[offset] = static_cast<std::uint8_t>(value);
        superfx_ram[static_cast<std::uint16_t>(offset + 1U)] =
            static_cast<std::uint8_t>(value >> 8U);
    }

    void write_cgram_byte(std::uint16_t byte_address, std::uint8_t value) noexcept {
        byte_address &= 0x1ffU;
        auto& word = ppu.cgram[byte_address >> 1U];
        if ((byte_address & 1U) == 0U) {
            word = static_cast<std::uint16_t>((word & 0xff00U) | value);
        } else {
            word = static_cast<std::uint16_t>((word & 0x00ffU)
                | (static_cast<std::uint16_t>(value) << 8U));
        }
    }

    [[nodiscard]] std::uint16_t vram_word_address() const noexcept {
        if (!video_sync_polling) return vram_address;
        // VMAIN remaps the address presented to VRAM, not the incrementing
        // address register. SF2 also uses a 32-word stride to fill tile columns.
        switch ((ppu_registers[0x15U] >> 2U) & 3U) {
        case 1U:
            return static_cast<std::uint16_t>((vram_address & 0xff00U)
                | ((vram_address & 0x00e0U) >> 5U)
                | ((vram_address & 0x001fU) << 3U));
        case 2U:
            return static_cast<std::uint16_t>((vram_address & 0xfe00U)
                | ((vram_address & 0x01c0U) >> 6U)
                | ((vram_address & 0x003fU) << 3U));
        case 3U:
            return static_cast<std::uint16_t>((vram_address & 0xfc00U)
                | ((vram_address & 0x0380U) >> 7U)
                | ((vram_address & 0x007fU) << 3U));
        default:
            return vram_address;
        }
    }

    void increment_vram_address() noexcept {
        constexpr std::array<std::uint16_t, 4> steps{1U, 32U, 128U, 128U};
        const auto step = video_sync_polling ? steps[ppu_registers[0x15U] & 3U] : 1U;
        vram_address = static_cast<std::uint16_t>(vram_address + step);
    }

    void write_ppu(std::uint16_t address, std::uint8_t value) noexcept {
        ppu_registers[address - 0x2100U] = value;
        switch (address) {
        case 0x2101U:
            ppu.object_select = value;
            break;
        case 0x2102U:
            oam_address = static_cast<std::uint16_t>((oam_address & 0x0100U) | value);
            oam_high_byte = false;
            break;
        case 0x2103U:
            oam_address = static_cast<std::uint16_t>((oam_address & 0x00ffU)
                | (static_cast<std::uint16_t>(value & 1U) << 8U));
            oam_high_byte = false;
            break;
        case 0x2104U: {
            const auto byte_address = static_cast<std::size_t>(oam_address) * 2U;
            ppu.oam[(byte_address + (oam_high_byte ? 1U : 0U)) % ppu.oam.size()] = value;
            if (oam_high_byte) {
                oam_address = static_cast<std::uint16_t>((oam_address + 1U) & 0x01ffU);
            }
            oam_high_byte = !oam_high_byte;
            break;
        }
        case 0x2105U:
            ppu.background_mode = static_cast<std::uint8_t>(value & 7U);
            ppu.bg3_high_priority = (value & 0x08U) != 0U;
            ppu.bg1_tile_size_16 = (value & 0x10U) != 0U;
            ppu.bg2_tile_size_16 = (value & 0x20U) != 0U;
            ppu.bg3_tile_size_16 = (value & 0x40U) != 0U;
            ppu.bg4_tile_size_16 = (value & 0x80U) != 0U;
            break;
        case 0x2106U:
            ppu.mosaic = value;
            break;
        case 0x2107U:
            ppu.bg1_screen_base = static_cast<std::uint16_t>(value & 0xfcU) << 8U;
            ppu.bg1_screen_size = static_cast<std::uint8_t>(value & 3U);
            break;
        case 0x2108U:
            ppu.bg2_screen_base = static_cast<std::uint16_t>(value & 0xfcU) << 8U;
            ppu.bg2_screen_size = static_cast<std::uint8_t>(value & 3U);
            break;
        case 0x2109U:
            ppu.bg3_screen_base = static_cast<std::uint16_t>(value & 0xfcU) << 8U;
            ppu.bg3_screen_size = static_cast<std::uint8_t>(value & 3U);
            break;
        case 0x210bU:
            ppu.bg1_character_base = static_cast<std::uint16_t>(value & 0x0fU) << 12U;
            ppu.bg2_character_base = static_cast<std::uint16_t>(value >> 4U) << 12U;
            break;
        case 0x210cU:
            ppu.bg3_character_base = static_cast<std::uint16_t>(value & 0x0fU) << 12U;
            break;
        case 0x210dU:
        case 0x210eU:
        case 0x210fU:
        case 0x2110U:
        case 0x2111U:
        case 0x2112U:
            if(video_sync_polling) {
                auto& scroll=address==0x210dU ? ppu.bg1_scroll_x
                    : address==0x210eU ? ppu.bg1_scroll_y
                    : address==0x210fU ? ppu.bg2_scroll_x
                    : address==0x2110U ? ppu.bg2_scroll_y
                    : address==0x2111U ? ppu.bg3_scroll_x : ppu.bg3_scroll_y;
                const unsigned low=(address&1U)
                    ? (background_scroll_low&0xf8U)|((static_cast<std::uint16_t>(scroll)>>8)&7U)
                    : background_scroll_low;
                scroll=static_cast<std::int16_t>((unsigned(value)<<8)|low);
                background_scroll_low=value;
                break;
            }
            if (!background_scroll_high_byte) {
                background_scroll_low = value;
            } else {
                const auto scroll = static_cast<std::int16_t>(
                    static_cast<std::uint16_t>(background_scroll_low)
                    | (static_cast<std::uint16_t>(value) << 8U));
                if (address == 0x210dU) ppu.bg1_scroll_x = scroll;
                else if (address == 0x210eU) ppu.bg1_scroll_y = scroll;
                else if (address == 0x210fU) ppu.bg2_scroll_x = scroll;
                else if (address == 0x2110U) ppu.bg2_scroll_y = scroll;
                else if (address == 0x2111U) ppu.bg3_scroll_x = scroll;
                else ppu.bg3_scroll_y = scroll;
            }
            background_scroll_high_byte = !background_scroll_high_byte;
            break;
        case 0x2132U:
            if(video_sync_polling) {
                if(value&0x20U) source_fixed_colour=static_cast<std::uint16_t>((source_fixed_colour&~31U)|(value&31U));
                if(value&0x40U) source_fixed_colour=static_cast<std::uint16_t>((source_fixed_colour&~(31U<<5))|((value&31U)<<5));
                if(value&0x80U) source_fixed_colour=static_cast<std::uint16_t>((source_fixed_colour&~(31U<<10))|((value&31U)<<10));
            }
            break;
        case 0x2116U:
            vram_address = static_cast<std::uint16_t>((vram_address & 0xff00U) | value);
            break;
        case 0x2117U:
            vram_address = static_cast<std::uint16_t>((vram_address & 0x00ffU)
                | (static_cast<std::uint16_t>(value) << 8U));
            break;
        case 0x2118U:
            ppu.vram[(static_cast<std::uint32_t>(vram_word_address()) * 2U) & 0xffffU] = value;
            if ((ppu_registers[0x15U] & 0x80U) == 0U) increment_vram_address();
            break;
        case 0x2119U:
            ppu.vram[(static_cast<std::uint32_t>(vram_word_address()) * 2U + 1U) & 0xffffU]
                = value;
            if ((ppu_registers[0x15U] & 0x80U) != 0U) increment_vram_address();
            break;
        case 0x2121U:
            cgram_address = value;
            cgram_high_byte = false;
            break;
        case 0x2122U: {
            const auto byte_address = static_cast<std::uint16_t>(cgram_address) * 2U
                + (cgram_high_byte ? 1U : 0U);
            write_cgram_byte(byte_address, value);
            if (cgram_high_byte) ++cgram_address;
            cgram_high_byte = !cgram_high_byte;
            break;
        }
        case 0x212cU:
            ppu.main_screen = value;
            break;
        default:
            break;
        }
    }

    void write_bbus(std::uint16_t address, std::uint8_t value) noexcept {
        if (address >= 0x2100U && address < 0x2140U) {
            write_ppu(address, value);
        } else if (address == 0x2180U) {
            wram[wram_port_address & 0x1ffffU] = value;
            wram_port_address = (wram_port_address + 1U) & 0x1ffffU;
        }
    }

    void run_dma(std::uint8_t enabled_channels) {
        static constexpr std::array<std::array<std::uint8_t, 4>, 8> patterns{{
            {{0, 0, 0, 0}}, {{0, 1, 0, 1}}, {{0, 0, 0, 0}}, {{0, 0, 1, 1}},
            {{0, 1, 2, 3}}, {{0, 1, 0, 1}}, {{0, 0, 0, 0}}, {{0, 0, 1, 1}},
        }};
        static constexpr std::array<std::uint8_t, 8> pattern_lengths{
            1, 2, 2, 4, 4, 4, 2, 4};
        for (std::uint32_t channel = 0; channel < 8U; ++channel) {
            if ((enabled_channels & (1U << channel)) == 0U) continue;
            const auto base = channel * 16U;
            const auto parameters = dma_registers[base];
            auto source = static_cast<std::uint32_t>(dma_registers[base + 2U])
                | (static_cast<std::uint32_t>(dma_registers[base + 3U]) << 8U)
                | (static_cast<std::uint32_t>(dma_registers[base + 4U]) << 16U);
            auto length = static_cast<std::uint32_t>(dma_registers[base + 5U])
                | (static_cast<std::uint32_t>(dma_registers[base + 6U]) << 8U);
            if (length == 0U) length = 0x10000U;
            const auto mode = static_cast<std::uint8_t>(parameters & 7U);
            const auto ppu_base = static_cast<std::uint16_t>(
                0x2100U + dma_registers[base + 1U]);
            const auto decrement = (parameters & 0x10U) != 0U;
            const auto fixed = (parameters & 0x08U) != 0U;
            for (std::uint32_t index = 0; index < length; ++index) {
                const auto ppu_address = static_cast<std::uint16_t>(ppu_base
                    + patterns[mode][index % pattern_lengths[mode]]);
                if ((parameters & 0x80U) == 0U) {
                    write_bbus(ppu_address, bus.ReadByte(source));
                }
                if (!fixed) source = decrement ? source - 1U : source + 1U;
            }
            dma_registers[base + 2U] = static_cast<std::uint8_t>(source);
            dma_registers[base + 3U] = static_cast<std::uint8_t>(source >> 8U);
            dma_registers[base + 5U] = 0U;
            dma_registers[base + 6U] = 0U;
        }
    }

    static std::int16_t signed16(std::uint16_t value) noexcept {
        return starfox::bit_cast<std::int16_t>(value);
    }

    static std::int16_t arithmetic_shift_right(
        std::int16_t value, unsigned shift) noexcept {
        const auto wide = static_cast<std::int32_t>(value);
        if (wide >= 0) return static_cast<std::int16_t>(wide >> shift);
        const auto magnitude = -wide;
        return static_cast<std::int16_t>(
            -((magnitude + (1L << shift) - 1L) >> shift));
    }

    void write_horizontal_offset(std::size_t line, std::uint16_t value) noexcept {
        const auto address = static_cast<std::uint16_t>(
            bg_scrollbuffer + static_cast<std::uint32_t>(line * 3U));
        superfx_ram[address] = 1U;
        superfx_ram[static_cast<std::uint16_t>(address + 1U)] =
            static_cast<std::uint8_t>(value);
        superfx_ram[static_cast<std::uint16_t>(address + 2U)] =
            static_cast<std::uint8_t>(value >> 8U);
    }

    void write_oscillation_offset(
        std::size_t line, std::uint16_t value) noexcept {
        const auto address = static_cast<std::uint16_t>(
            bg_scrollbuffer + static_cast<std::uint32_t>(line * 3U));
        // MOSC uses FROM r6 for the first store rather than the usual
        // constant-one register. Preserve that source quirk exactly.
        superfx_ram[address] = static_cast<std::uint8_t>(value);
        superfx_ram[static_cast<std::uint16_t>(address + 1U)] =
            static_cast<std::uint8_t>(value);
        superfx_ram[static_cast<std::uint16_t>(address + 2U)] =
            static_cast<std::uint8_t>(value >> 8U);
    }

    void generate_constant_horizontal_offsets() noexcept {
        auto value = arithmetic_shift_right(
            signed16(read_superfx16(m_viewposx)), 3U);
        value = signed16(static_cast<std::uint16_t>(
            static_cast<std::int32_t>(value) + 128
            + signed16(read_superfx16(m_scrollxoff))));
        for (std::size_t line = 0; line < 224U; ++line) {
            write_horizontal_offset(line, static_cast<std::uint16_t>(value));
        }
    }

    void generate_rotating_horizontal_offsets() noexcept {
        const auto roll = read_superfx16(m_viewposx);
        const auto gradient = arithmetic_shift_right(
            signed16(static_cast<std::uint16_t>(~roll)), 7U);
        const auto integer_step = arithmetic_shift_right(gradient, 8U);
        const auto fractional_step = static_cast<std::uint16_t>(gradient) & 0xffU;
        auto fraction = std::uint16_t{};
        auto displacement = std::uint16_t{};
        const auto base = static_cast<std::uint16_t>(
            static_cast<std::int32_t>(arithmetic_shift_right(
                signed16(read_superfx16(m_y1)), 3U))
            + signed16(read_superfx16(m_scrollxoff)));

        for (std::size_t line = 0; line < 112U; ++line) {
            const auto fraction_sum = static_cast<std::uint32_t>(fraction)
                + (static_cast<std::uint32_t>(fractional_step) << 8U);
            fraction = static_cast<std::uint16_t>(fraction_sum);
            displacement = static_cast<std::uint16_t>(
                static_cast<std::int32_t>(displacement) + integer_step
                + (fraction_sum > 0xffffU ? 1 : 0));

            // MHOFS.MC deliberately uses NOT/ADD for the lower half. That
            // yields base-displacement-1, including its one-pixel centre
            // asymmetry, while the upper half is base+displacement.
            write_horizontal_offset(112U + line, static_cast<std::uint16_t>(
                base + static_cast<std::uint16_t>(~displacement)));
            write_horizontal_offset(111U - line, static_cast<std::uint16_t>(
                base + displacement));
        }
    }

    static std::uint16_t tunnel_gradient(std::uint16_t position) noexcept {
        const auto quarter = arithmetic_shift_right(
            arithmetic_shift_right(signed16(position), 1U), 1U);
        return static_cast<std::uint16_t>(
            static_cast<std::uint32_t>(position) * 4U
            + static_cast<std::int32_t>(quarter));
    }

    template <typename AdjustLower>
    void generate_symmetric_gradient_offsets(
        std::uint16_t gradient, std::uint16_t base, AdjustLower&& adjust_lower) {
        const auto integer_step = arithmetic_shift_right(signed16(gradient), 8U);
        const auto fractional_step = gradient & 0xffU;
        auto fraction = std::uint16_t{};
        auto displacement = std::uint16_t{};
        for (std::size_t index = 0; index < 112U; ++index) {
            const auto fraction_sum = static_cast<std::uint32_t>(fraction)
                + (static_cast<std::uint32_t>(fractional_step) << 8U);
            fraction = static_cast<std::uint16_t>(fraction_sum);
            displacement = static_cast<std::uint16_t>(
                static_cast<std::int32_t>(displacement) + integer_step
                + (fraction_sum > 0xffffU ? 1 : 0));
            const auto value = static_cast<std::uint16_t>(base + displacement);
            write_horizontal_offset(111U - index, value);
            write_horizontal_offset(112U + index,
                adjust_lower(index, value));
        }
    }

    void generate_tunnel_horizontal_offsets() {
        generate_symmetric_gradient_offsets(
            tunnel_gradient(read_superfx16(m_viewposx)), 128U,
            [](std::size_t, std::uint16_t value) { return value; });
    }

    void generate_water_horizontal_offsets() {
        auto sine_offset = static_cast<std::int16_t>(
            read_superfx16(m_sineoffset) - 1U);
        const auto sine_length = static_cast<std::uint16_t>(
            watersinetabend - watersinetab);
        if (sine_offset < 0) {
            sine_offset = static_cast<std::int16_t>(sine_offset + sine_length);
        }
        write_superfx16(m_sineoffset, static_cast<std::uint16_t>(sine_offset));

        auto sine_address = watersinetab + static_cast<std::uint16_t>(sine_offset);
        auto sine = static_cast<std::int8_t>(rom->read8(sine_address));
        auto until_next_sine = std::int16_t{};
        generate_symmetric_gradient_offsets(
            tunnel_gradient(read_superfx16(m_viewposx)), 128U,
            [&](std::size_t index, std::uint16_t value) {
                --until_next_sine;
                if (until_next_sine < 0) {
                    ++sine_address;
                    sine = static_cast<std::int8_t>(rom->read8(sine_address));
                    until_next_sine = static_cast<std::int16_t>(index >> 3U);
                }
                auto adjusted_sine = static_cast<std::int16_t>(sine);
                const auto lines_remaining = static_cast<std::uint32_t>(112U - index);
                const auto scale = rom->read8(wsctab + lines_remaining);
                for (std::uint8_t shift = 0; shift < scale; ++shift) {
                    adjusted_sine = arithmetic_shift_right(adjusted_sine, 1U);
                }
                return static_cast<std::uint16_t>(
                    value + static_cast<std::uint16_t>(adjusted_sine));
            });
    }

    void generate_flat_water_horizontal_offsets() {
        auto sine_offset = static_cast<std::int16_t>(
            read_superfx16(m_sineoffset) - 1U);
        const auto sine_length = static_cast<std::uint16_t>(
            watersinetabend - watersinetab);
        if (sine_offset < 0) {
            sine_offset = static_cast<std::int16_t>(sine_offset + sine_length);
        }
        write_superfx16(m_sineoffset, static_cast<std::uint16_t>(sine_offset));

        auto sine_address = watersinetab + static_cast<std::uint16_t>(sine_offset);
        auto sine = static_cast<std::int8_t>(rom->read8(sine_address));
        auto until_next_sine = std::int16_t{};
        generate_symmetric_gradient_offsets(
            0U, 128U,
            [&](std::size_t index, std::uint16_t value) {
                --until_next_sine;
                if (until_next_sine < 0) {
                    ++sine_address;
                    sine = static_cast<std::int8_t>(rom->read8(sine_address));
                    until_next_sine = static_cast<std::int16_t>(index >> 3U);
                }
                // MWATER deliberately leaves its WSCTAB/divide loop
                // commented out, so the lower half uses the full sine.
                return static_cast<std::uint16_t>(
                    value + static_cast<std::int16_t>(sine));
            });
    }

    void generate_animated_table_horizontal_offsets(
        std::uint32_t table, std::uint32_t table_end) {
        auto countdown = static_cast<std::uint16_t>(read_superfx16(testk3) - 1U);
        write_superfx16(testk3, countdown);
        if (countdown == 0U) {
            write_superfx16(testk4, static_cast<std::uint16_t>(
                -static_cast<std::int32_t>(signed16(read_superfx16(testk4)))));
            write_superfx16(testk3, 0x00a0U * 2U);
        }
        const auto phase_step = read_superfx16(testk4);
        const auto gradient_source = static_cast<std::uint16_t>(
            read_superfx16(testk2) + phase_step);
        write_superfx16(testk2, gradient_source);

        const auto table_length = static_cast<std::uint16_t>(table_end - table);
        auto table_phase = static_cast<std::uint16_t>(read_superfx16(testk) + 3U);
        if (table_phase >= table_length) {
            table_phase = static_cast<std::uint16_t>(table_phase - table_length);
        }
        write_superfx16(testk, table_phase);
        auto table_address = table + table_phase;
        const auto scroll = read_superfx16(m_scrollxoff);
        generate_symmetric_gradient_offsets(
            tunnel_gradient(gradient_source), 512U,
            [&](std::size_t, std::uint16_t value) {
                const auto wobble = static_cast<std::int8_t>(rom->read8(table_address++));
                return static_cast<std::uint16_t>(
                    value + scroll + static_cast<std::int16_t>(wobble));
            });

        // Both halves use the table-adjusted value in MBHOLE; mirror the
        // generated lower records back over the upper half.
        for (std::size_t index = 0; index < 112U; ++index) {
            const auto lower = static_cast<std::uint16_t>(bg_scrollbuffer
                + static_cast<std::uint32_t>((112U + index) * 3U));
            const auto value = static_cast<std::uint16_t>(superfx_ram[
                static_cast<std::uint16_t>(lower + 1U)])
                | (static_cast<std::uint16_t>(superfx_ram[
                       static_cast<std::uint16_t>(lower + 2U)]) << 8U);
            write_horizontal_offset(111U - index, value);
        }
    }

    void generate_oscillation_horizontal_offsets() {
        auto table_phase = static_cast<std::int16_t>(
            read_superfx16(m_sineoffset) - 1U);
        const auto table_length = static_cast<std::uint16_t>(
            bholetabend - bholetab);
        if (table_phase < 0) {
            table_phase = static_cast<std::int16_t>(table_phase + table_length);
        }
        write_superfx16(m_sineoffset, static_cast<std::uint16_t>(table_phase));

        auto table_address = bholetab + static_cast<std::uint16_t>(table_phase);
        for (std::size_t index = 0; index < 127U; ++index) {
            const auto wobble = static_cast<std::int8_t>(
                rom->read8(table_address++));
            const auto value = static_cast<std::uint16_t>(
                128 + static_cast<std::int16_t>(wobble));
            write_oscillation_offset(127U + index, value);
            write_oscillation_offset(126U - index, value);
        }
    }

    void calculate_arctangent16() {
        const auto absolute_word = [](std::int16_t value) {
            const auto word = static_cast<std::uint16_t>(value);
            return value < 0 ? static_cast<std::uint16_t>(0U - word) : word;
        };
        const auto x = signed16(read_superfx16(m_x1));
        const auto y = signed16(read_superfx16(m_y1));
        const auto x_magnitude = absolute_word(x);
        const auto y_magnitude = absolute_word(y);
        std::uint16_t angle{};
        if (y_magnitude == 0U) {
            angle = 0x4000U;
        } else if (x_magnitude == y_magnitude) {
            angle = 0x2000U;
        } else {
            const auto y_dominant = y_magnitude > x_magnitude;
            const auto minor = std::min(x_magnitude, y_magnitude);
            const auto major = std::max(x_magnitude, y_magnitude);
            const auto ratio = static_cast<std::uint16_t>(
                (static_cast<std::uint32_t>(minor) << 14U) / major);
            const auto table_offset = static_cast<std::uint16_t>(
                (ratio >> 5U) & 0xfffeU);
            angle = rom->read16(arctantab + table_offset);
            if (!y_dominant) {
                angle = static_cast<std::uint16_t>(0x4000U - angle);
            }
        }
        if ((x < 0) != (y < 0)) {
            angle = static_cast<std::uint16_t>(0U - angle);
        }
        if (y < 0) angle = static_cast<std::uint16_t>(angle + 0x8000U);
        write_superfx16(m_cnt, angle);
    }

    static std::uint16_t next_dust_random(
        std::uint16_t& random, bool& carry) noexcept {
        const auto swapped = static_cast<std::uint16_t>(
            (random << 8U) | (random >> 8U));
        const auto rotated = static_cast<std::uint16_t>(
            (carry ? 0x8000U : 0U) | (swapped >> 1U));
        carry = (swapped & 1U) != 0U;
        const auto first = static_cast<std::uint32_t>(rotated) + random;
        carry = first > 0xffffU;
        const auto second = static_cast<std::uint32_t>(
            static_cast<std::uint16_t>(first)) + random + (carry ? 1U : 0U);
        carry = second > 0xffffU;
        random = static_cast<std::uint16_t>(second + 1U);
        return random;
    }

    void initialize_dust() noexcept {
        constexpr std::size_t maximum_dust = 120U;
        auto random = std::uint16_t{0x19f8U};
        auto carry = false;
        write_superfx16(m_rand, random);
        auto pointer = static_cast<std::uint16_t>(m_dustpnts);
        for (std::size_t point = 0; point < maximum_dust; ++point) {
            for (std::size_t axis = 0; axis < 3U; ++axis) {
                write_superfx16(pointer, next_dust_random(random, carry));
                pointer = static_cast<std::uint16_t>(pointer + 2U);
            }
        }
    }

    std::int16_t sine_q15(std::uint16_t angle) const {
        const auto index = static_cast<std::uint8_t>(angle >> 8U);
        const auto fraction = static_cast<std::uint8_t>(angle);
        const auto current = rom->read_i16(sintab16
            + static_cast<std::uint32_t>(index) * 2U);
        const auto next = rom->read_i16(sintab16
            + static_cast<std::uint32_t>(static_cast<std::uint8_t>(index + 1U)) * 2U);
        const auto difference = static_cast<std::int32_t>(next) - current;
        return static_cast<std::int16_t>(static_cast<std::uint16_t>(
            static_cast<std::int32_t>(current)
            + arithmetic_shift_right32(difference * fraction, 8U)));
    }

    static std::int32_t arithmetic_shift_right32(
        std::int32_t value, unsigned shift) noexcept {
        if (value >= 0) return value >> shift;
        return static_cast<std::int32_t>(-((
            -static_cast<std::int64_t>(value) + (std::int64_t{1} << shift) - 1)
            >> shift));
    }

    static std::int16_t multiply_q15_exact(
        std::int16_t left, std::int16_t right) noexcept {
        return static_cast<std::int16_t>(static_cast<std::uint16_t>(
            arithmetic_shift_right32(static_cast<std::int32_t>(left) * right, 15U)));
    }

    static std::int16_t add_word(std::int16_t left, std::int16_t right) noexcept {
        return static_cast<std::int16_t>(static_cast<std::uint16_t>(
            static_cast<std::uint32_t>(static_cast<std::uint16_t>(left))
            + static_cast<std::uint16_t>(right)));
    }

    static std::int16_t subtract_word(
        std::int16_t left, std::int16_t right) noexcept {
        return static_cast<std::int16_t>(static_cast<std::uint16_t>(
            static_cast<std::uint32_t>(static_cast<std::uint16_t>(left))
            - static_cast<std::uint16_t>(right)));
    }

    void calculate_world_matrix() {
        const auto x = read_superfx16(m_rotx);
        const auto y = read_superfx16(m_roty);
        const auto z = read_superfx16(m_rotz);
        const auto sx = sine_q15(x);
        const auto cx = sine_q15(static_cast<std::uint16_t>(x + 0x4000U));
        const auto sy = sine_q15(y);
        const auto cy = sine_q15(static_cast<std::uint16_t>(y + 0x4000U));
        const auto sz = sine_q15(z);
        const auto cz = sine_q15(static_cast<std::uint16_t>(z + 0x4000U));
        const auto t1 = multiply_q15_exact(cz, sy);
        const auto t2 = multiply_q15_exact(cz, cy);
        const auto t3 = multiply_q15_exact(sz, sy);
        const auto t4 = multiply_q15_exact(sz, cy);
        const std::array<std::int16_t, 9> matrix{
            add_word(multiply_q15_exact(t3, sx), t2),
            subtract_word(multiply_q15_exact(t1, sx), t4),
            multiply_q15_exact(cx, sy),
            multiply_q15_exact(cx, sz),
            multiply_q15_exact(cx, cz),
            static_cast<std::int16_t>(static_cast<std::uint16_t>(0U
                - static_cast<std::uint16_t>(sx))),
            subtract_word(multiply_q15_exact(t4, sx), t1),
            add_word(multiply_q15_exact(t2, sx), t3),
            multiply_q15_exact(cx, cy),
        };
        for (std::size_t index = 0; index < matrix.size(); ++index) {
            write_superfx16(m_wmat11 + static_cast<std::uint32_t>(index * 2U),
                static_cast<std::uint16_t>(matrix[index]));
        }
    }

    void rotate_world_point() {
        const std::array<std::int16_t, 3> point{
            signed16(read_superfx16(m_x1)),
            signed16(read_superfx16(m_y1)),
            signed16(read_superfx16(m_z1)),
        };
        std::array<std::int16_t, 9> matrix{};
        for (std::size_t index = 0; index < matrix.size(); ++index) {
            matrix[index] = signed16(read_superfx16(
                m_wmat11 + static_cast<std::uint32_t>(index * 2U)));
        }
        for (std::size_t column = 0; column < 3U; ++column) {
            auto value = multiply_q15_exact(point[0], matrix[column]);
            value = add_word(value,
                multiply_q15_exact(point[1], matrix[3U + column]));
            value = add_word(value,
                multiply_q15_exact(point[2], matrix[6U + column]));
            write_superfx16(m_bigx + static_cast<std::uint32_t>(column * 2U),
                static_cast<std::uint16_t>(value));
        }
    }

    std::uint32_t texture_pointer(std::uint16_t sprite) const {
        const auto entry = textureaddrtab + static_cast<std::uint32_t>(sprite) * 3U;
        return static_cast<std::uint32_t>(rom->read8(entry))
            | (static_cast<std::uint32_t>(rom->read8(entry + 1U)) << 8U)
            | (static_cast<std::uint32_t>(rom->read8(entry + 2U)) << 16U);
    }

    std::uint8_t texture_byte(
        std::uint16_t sprite, std::uint32_t source, std::uint32_t offset) const {
        try {
            return rom->read8(source + offset);
        } catch (const std::out_of_range& error) {
            std::ostringstream message;
            message << error.what() << " (texture sprite=$" << std::hex
                    << sprite << ", source=$" << source << ", offset=$"
                    << offset << ')';
            throw std::out_of_range{message.str()};
        }
    }

    void write_planet_pixel(std::int32_t x, std::int32_t y, std::uint8_t colour) noexcept {
        if (x < 0 || y < 0 || x >= 128 || y >= 128 || colour == 0U) return;
        // SETCHARMAPPLAN_L lays the 16x16 8-bpp bitmap out column-major:
        // moving one tile right adds 16, while moving down adds one. Using a
        // conventional row-major index only became obvious during the zoom,
        // where it transposed each tile into a block of apparent static.
        const auto tile = static_cast<std::uint32_t>(x >> 3) * 16U
            + static_cast<std::uint32_t>(y >> 3);
        const auto row = static_cast<std::uint32_t>(y & 7);
        const auto mask = static_cast<std::uint8_t>(0x80U >> (x & 7));
        const auto base = static_cast<std::uint16_t>(bitmap1
            + tile * 64U + row * 2U);
        for (std::uint32_t plane = 0; plane < 8U; ++plane) {
            const auto address = static_cast<std::uint16_t>(base
                + (plane >> 1U) * 16U + (plane & 1U));
            auto& output = superfx_ram[address];
            if ((colour & (1U << plane)) != 0U) output |= mask;
            else output &= static_cast<std::uint8_t>(~mask);
        }
    }

    void write_game_bitmap_pixel(
        std::int32_t x, std::int32_t y, std::uint8_t colour) noexcept {
        if (x < 0 || y < 0 || x >= 224 || y >= 192 || colour == 0U) return;
        // SETCHARMAPGAME_L orders the 28x24 tile bitmap by column. Each
        // 8x8 tile is the SNES' ordinary 32-byte 4-bpp planar layout.
        const auto tile = static_cast<std::uint32_t>(x >> 3) * 24U
            + static_cast<std::uint32_t>(y >> 3);
        const auto row = static_cast<std::uint32_t>(y & 7);
        const auto mask = static_cast<std::uint8_t>(0x80U >> (x & 7));
        const auto base = static_cast<std::uint16_t>(bitmap1
            + tile * 32U + row * 2U);
        for (std::uint32_t plane = 0; plane < 4U; ++plane) {
            const auto address = static_cast<std::uint16_t>(base
                + (plane >> 1U) * 16U + (plane & 1U));
            auto& output = superfx_ram[address];
            if ((colour & (1U << plane)) != 0U) output |= mask;
            else output &= static_cast<std::uint8_t>(~mask);
        }
    }

    std::uint8_t game_font_width(std::uint8_t ascii) const {
        if (ascii == 32U) return 5U;
        if (ascii < 32U || font0trn == 0U || font0wid == 0U) return 0U;
        const auto translated = rom->read8(
            font0trn + static_cast<std::uint32_t>(ascii - 32U));
        return rom->read8(font0wid + translated);
    }

    void draw_game_font_character(
        std::uint8_t ascii,
        std::int32_t x,
        std::int32_t y,
        std::uint8_t colour) {
        const auto width = game_font_width(ascii);
        if (ascii <= 32U || width == 0U || font0fon == 0U) return;
        const auto translated = rom->read8(
            font0trn + static_cast<std::uint32_t>(ascii - 32U));
        const auto glyph = font0fon
            + static_cast<std::uint32_t>(translated) * 24U;
        for (std::int32_t row = 0; row < 12; ++row) {
            const auto bits = rom->read16(
                glyph + static_cast<std::uint32_t>(row * 2));
            for (std::int32_t column = 0; column < width; ++column) {
                if ((bits & (0x8000U >> column)) != 0U) {
                    write_game_bitmap_pixel(x + column, y + row, colour);
                }
            }
        }
    }

    void draw_game_text(
        std::uint8_t forced_colour = 0U,
        std::optional<std::int32_t> forced_line_width = std::nullopt,
        std::optional<std::size_t> maximum_characters = std::nullopt,
        bool always_force_colour = false) {
        if (m_txtdata == 0U || fontdata == 0U) return;
        auto text = (fontdata & 0xff0000U)
            | read_superfx16(m_txtdata);
        if ((text & 0xffffU) < 0x8000U) return;
        auto colour = rom->read8(text++);
        if (always_force_colour || forced_colour != 0U) {
            colour = forced_colour;
        }
        colour &= 0x0fU;

        std::vector<std::uint8_t> characters;
        characters.reserve(256U);
        for (std::size_t index = 0; index < 256U; ++index) {
            const auto character = rom->read8(text + index);
            if (character == 0U) break;
            characters.push_back(character);
        }
        if (maximum_characters.has_value()) {
            const auto limit = std::min(*maximum_characters, characters.size());
            if (m_lastchar != 0U) {
                auto next = std::uint8_t{};
                if (limit < characters.size() && characters[limit] >= 32U) {
                    next = rom->read8(font0trn
                        + static_cast<std::uint32_t>(characters[limit] - 32U));
                }
                write_superfx16(m_lastchar, next);
            }
            characters.resize(limit);
        }

        const auto start_x = static_cast<std::int32_t>(
            signed16(read_superfx16(m_x1)));
        auto y = static_cast<std::int32_t>(signed16(read_superfx16(m_y1)));
        auto line_width_limit = forced_line_width.value_or(
            m_textrightclip == 0U
                ? 224
                : static_cast<std::int32_t>(read_superfx16(m_textrightclip)));
        line_width_limit = std::max<std::int32_t>(0, line_width_limit);

        std::size_t line_start{};
        while (line_start < characters.size() && y < 192) {
            auto line_end = characters.size();
            auto next_line = characters.size();
            auto last_space = characters.size();
            std::int32_t width{};
            for (auto index = line_start; index < characters.size(); ++index) {
                const auto character_width = static_cast<std::int32_t>(
                    game_font_width(characters[index]));
                if (characters[index] == 32U) last_space = index;
                if (width + character_width > line_width_limit) {
                    if (last_space != characters.size()
                        && last_space >= line_start) {
                        line_end = last_space;
                        next_line = last_space + 1U;
                    } else {
                        line_end = index;
                        next_line = index;
                    }
                    break;
                }
                width += character_width;
            }

            auto x = start_x;
            for (auto index = line_start; index < line_end; ++index) {
                draw_game_font_character(characters[index], x, y, colour);
                x += game_font_width(characters[index]);
            }
            if (next_line == characters.size()) break;
            if (next_line <= line_start) ++next_line;
            line_start = next_line;
            y += 13;
        }
    }

    void draw_game_decimal_digit(std::uint8_t digit) {
        auto x = static_cast<std::int32_t>(signed16(read_superfx16(m_x1)));
        const auto y = static_cast<std::int32_t>(
            signed16(read_superfx16(m_y1)));
        // MPRTNUM bypasses ASCII translation: FONT0FON starts with the ten
        // numeric glyphs. The text translation table's digit entries are not
        // those glyphs (notably zero becomes a solid block).
        const auto glyph = font0fon + (digit % 10U) * 24U;
        for (unsigned row = 0; row < 12U; ++row) {
            const auto bits = rom->read16(glyph + row * 2U);
            for (unsigned column = 0; column < 15U; ++column) {
                if (bits & (0x8000U >> column))
                    write_game_bitmap_pixel(x + column, y + row + 1, 14U);
            }
        }
        write_superfx16(m_x1, static_cast<std::uint16_t>(x + 8));
    }

    void draw_game_decimal() {
        if (m_x1 == 0U || m_y1 == 0U || m_z1 == 0U) return;
        auto value = read_superfx16(m_z1);
        const auto original = value;
        const auto hundreds = static_cast<std::uint8_t>(value / 100U);
        value %= 100U;
        const auto tens = static_cast<std::uint8_t>(value / 10U);
        const auto ones = static_cast<std::uint8_t>(value % 10U);
        if (hundreds != 0U) draw_game_decimal_digit(hundreds);
        if (hundreds != 0U || tens != 0U) draw_game_decimal_digit(tens);
        draw_game_decimal_digit(ones);
        // MPRTDEC stores the post-hundreds/tens remainder in M_Z1 and advances
        // M_X1 by eight pixels for every emitted digit.
        write_superfx16(m_z1, static_cast<std::uint16_t>(original % 10U));
    }

    void draw_game_progressive_text() {
        if (m_x1 == 0U || m_textrightclip == 0U || m_textcolour == 0U
            || m_totalchars == 0U) return;
        const auto x = static_cast<std::int32_t>(
            signed16(read_superfx16(m_x1)));
        const auto line_width = std::max<std::int32_t>(0,
            static_cast<std::int32_t>(read_superfx16(m_textrightclip)) - x);
        write_superfx16(m_textrightclip,
            static_cast<std::uint16_t>(line_width));
        if (m_lastchar != 0U) write_superfx16(m_lastchar, 0U);
        const auto count = read_superfx16(m_totalchars);
        draw_game_text(
            static_cast<std::uint8_t>(read_superfx16(m_textcolour)),
            line_width,
            count == 0xffffU
                ? std::optional<std::size_t>{}
                : std::optional<std::size_t>{count},
            true);
    }

    void divide_game_value() noexcept {
        if (m_x1 == 0U || m_y1 == 0U) return;
        const auto dividend = read_superfx16(m_x1);
        const auto divisor = read_superfx16(m_y1);
        write_superfx16(m_x1,
            divisor == 0U ? 0xffffU
                          : static_cast<std::uint16_t>(dividend / divisor));
    }

    void calculate_game_percentage() noexcept {
        if (m_x1 == 0U || m_y1 == 0U) return;
        const auto dividend = static_cast<std::uint32_t>(
            read_superfx16(m_x1)) * 100U;
        const auto divisor = read_superfx16(m_y1);
        write_superfx16(m_x1,
            divisor == 0U ? 0xffffU
                          : static_cast<std::uint16_t>(dividend / divisor));
    }

    void draw_game_percentage() {
        if (m_x1 == 0U || m_z1 == 0U) return;
        const auto value = read_superfx16(m_z1);
        auto x = signed16(read_superfx16(m_x1));
        if (value >= 100U) x = static_cast<std::int16_t>(x - 8);
        else if (value <= 9U) x = static_cast<std::int16_t>(x + 8);
        write_superfx16(m_x1, static_cast<std::uint16_t>(x));
        draw_game_decimal();
    }

    void draw_percentage_graph() noexcept {
        if (m_x1 == 0U || m_y1 == 0U || m_xp2 == 0U) return;
        const auto x = static_cast<std::int32_t>(
            signed16(read_superfx16(m_x1)));
        const auto y = static_cast<std::int32_t>(
            signed16(read_superfx16(m_y1)));
        draw_game_box(x, y, 104, 12, 14U, false);
        draw_game_box(x + 2, y + 2,
            static_cast<std::int32_t>(read_superfx16(m_xp2)), 8, 7U, true);
    }

    void draw_window_wipe() {
        if (mwinbase == 0U || m_wintabptr == 0U || m_winwbglog == 0U
            || m_winbuf == 0U || m_winbuf2 == 0U) return;
        const auto offset = read_superfx16(m_wintabptr);
        if (offset == 1U || offset < 0x8000U) return;
        auto cursor = (mwinbase & 0xff0000U) | offset;
        write_superfx16(m_winwbglog, rom->read8(cursor++));

        const auto draw_line = [this](std::int32_t x0, std::int32_t y0,
                                      std::int32_t x1, std::int32_t y1,
                                      std::uint32_t buffer) {
            const auto dx = std::abs(x1 - x0);
            const auto sx = x0 < x1 ? 1 : -1;
            const auto dy = -std::abs(y1 - y0);
            const auto sy = y0 < y1 ? 1 : -1;
            auto error = dx + dy;
            for (;;) {
                if (y0 >= 0 && y0 < 224) {
                    write_superfx16(buffer
                            + static_cast<std::uint32_t>(y0 * 2),
                        static_cast<std::uint16_t>(x0));
                }
                if (x0 == x1 && y0 == y1) break;
                const auto doubled = error * 2;
                if (doubled >= dy) {
                    error += dy;
                    x0 += sx;
                }
                if (doubled <= dx) {
                    error += dx;
                    y0 += sy;
                }
            }
        };

        for (std::size_t record = 0; record < 1024U; ++record) {
            const auto raw_x1 = rom->read8(cursor++);
            if (raw_x1 == 0xffU) break;
            const auto y1 = rom->read8(cursor++);
            const auto raw_x2 = rom->read8(cursor++);
            const auto y2 = rom->read8(cursor++);
            const auto second_buffer = rom->read8(cursor++) != 0U;
            draw_line(static_cast<std::int32_t>(raw_x1) + 16, y1,
                static_cast<std::int32_t>(raw_x2) + 16, y2,
                second_buffer ? m_winbuf2 : m_winbuf);
            if (record == 1023U) {
                throw std::runtime_error{"unterminated Super FX wipe frame"};
            }
        }

        write_superfx16(m_wintabptr,
            rom->read16(cursor) == 0xffffU
                ? 1U : static_cast<std::uint16_t>(cursor));
        for (std::size_t line = 0; line < 224U; ++line) {
            const auto displacement = static_cast<std::uint32_t>(line * 2U);
            // MBUMWIPE.MC mwinswplst leaves WH1 (M_WINBUF) as the
            // greater edge and WH0 (M_WINBUF2) as the lesser edge.
            // Equal edges denote an empty row, WH1 = WH0 - 1.
            auto wh1 = read_superfx16(m_winbuf + displacement);
            auto wh0 = read_superfx16(m_winbuf2 + displacement);
            if (wh1 == wh0) {
                wh1 = static_cast<std::uint16_t>(wh1 - 1U);
            } else if (wh1 < wh0) {
                std::swap(wh1, wh0);
            }
            write_superfx16(m_winbuf + displacement, wh1);
            write_superfx16(m_winbuf2 + displacement, wh0);
        }
    }

    void draw_game_box(
        std::int32_t x,
        std::int32_t y,
        std::int32_t width,
        std::int32_t height,
        std::uint8_t colour,
        bool solid) noexcept {
        if (width <= 0 || height <= 0) return;
        for (std::int32_t row = 0; row < height; ++row) {
            for (std::int32_t column = 0; column < width; ++column) {
                if (solid || row == 0 || row == height - 1
                    || column == 0 || column == width - 1) {
                    write_game_bitmap_pixel(x + column, y + row, colour);
                }
            }
        }
    }

    void draw_teammate_meter(bool draw_when_dead) noexcept {
        const auto health = static_cast<std::uint8_t>(
            read_superfx16(m_z1));
        if (health == 0U && !draw_when_dead) return;
        const auto x = static_cast<std::int32_t>(signed16(read_superfx16(m_x1)));
        const auto y = static_cast<std::int32_t>(signed16(read_superfx16(m_y1)));
        draw_game_box(x, y, 44, 12, 14U, false);
        if (health != 0U) {
            draw_game_box(x + 2, y + 2, health, 8, 2U, true);
        }
    }

    void clear_planet_bitmap() noexcept {
        const auto begin = superfx_ram.begin() + static_cast<std::uint16_t>(bitmap1);
        std::fill_n(begin, 16U * 16U * 64U, std::uint8_t{});
    }

    void clear_pepper_bitmap() noexcept {
        const auto begin = superfx_ram.begin()
            + static_cast<std::uint16_t>(bitmap1);
        std::fill_n(begin, 16U * 24U * 32U, std::uint8_t{});
    }

    void draw_planet_sprite32() {
        const auto sprite = read_superfx16(msprite);
        // PLANETS marks spherical entries with bit 7, then clears that bit
        // immediately before launching MDRAWTSPHERE. RetroCPU currently
        // misses the 8-bit BMI on this path, so the marker can arrive at the
        // translated flat-sprite entry instead. Recover the source branch
        // here instead of indexing TEXTUREADDRTAB with the bogus $80 bit.
        const auto planet_texture = static_cast<std::uint8_t>(sprite & 0x7fU);
        if ((sprite & 0x80U) != 0U
            || (planet_texture >= 0x34U && planet_texture <= 0x38U)) {
            write_superfx16(msprite,
                static_cast<std::uint16_t>(planet_texture));
            draw_planet_sphere();
            return;
        }
        const auto source = texture_pointer(sprite);
        const auto left = static_cast<std::int32_t>(signed16(read_superfx16(m_xc))) - 16;
        const auto top = static_cast<std::int32_t>(signed16(read_superfx16(m_yc))) - 16;
        const auto palette = static_cast<std::uint8_t>(read_superfx16(mspr_pal) & 15U);
        // MDRAWSPRITE32's CMODE uses sprite bit 5 to select the packed
        // nibble. SPACE4 and STARWARS3 share bytes with unrelated high-bank
        // artwork; always reading high turned Sector Y into Black Hole.
        for (std::int32_t y = 0; y < 32; ++y) {
            for (std::int32_t x = 0; x < 32; ++x) {
                const auto texel = static_cast<std::uint8_t>(
                    texture_byte(sprite, source,
                        static_cast<std::uint32_t>(y) * 256U
                            + static_cast<std::uint32_t>(x))
                        >> ((sprite & 0x20U) != 0U ? 4U : 0U)) & 0x0fU;
                if (texel != 0U) {
                    write_planet_pixel(left + x, top + y,
                        static_cast<std::uint8_t>((palette << 4U) | texel));
                }
            }
        }
    }

    void draw_planet_scaled_sprite() {
        const auto sprite = read_superfx16(msprite);
        const auto planet_texture = static_cast<std::uint8_t>(sprite & 0x7fU);
        if ((sprite & 0x80U) != 0U
            || (planet_texture >= 0x34U && planet_texture <= 0x38U)) {
            write_superfx16(msprite,
                static_cast<std::uint16_t>(planet_texture));
            draw_planet_sphere();
            return;
        }
        const auto source = texture_pointer(sprite);
        const auto centre_x = static_cast<std::int32_t>(
            signed16(read_superfx16(m_xc)));
        const auto centre_y = static_cast<std::int32_t>(
            signed16(read_superfx16(m_yc)));
        const auto source_size = std::max<std::int32_t>(1,
            signed16(read_superfx16(m_sprsize)));
        const auto output_size = std::max<std::int32_t>(1,
            signed16(read_superfx16(m_sprxscale)));
        const auto left = centre_x - output_size / 2;
        const auto top = centre_y - output_size / 2;
        const auto palette = static_cast<std::uint8_t>(
            read_superfx16(mspr_pal) & 15U);
        for (std::int32_t y = 0; y < output_size; ++y) {
            const auto source_y = std::clamp<std::int32_t>(
                y * source_size / output_size, 0, 31);
            for (std::int32_t x = 0; x < output_size; ++x) {
                const auto source_x = std::clamp<std::int32_t>(
                    x * source_size / output_size, 0, 31);
                const auto texel = static_cast<std::uint8_t>(
                    texture_byte(sprite, source,
                        static_cast<std::uint32_t>(source_y) * 256U
                            + static_cast<std::uint32_t>(source_x))
                        >> ((sprite & 0x20U) != 0U ? 4U : 0U)) & 0x0fU;
                if (texel != 0U) {
                    write_planet_pixel(left + x, top + y,
                        static_cast<std::uint8_t>((palette << 4U) | texel));
                }
            }
        }
    }

    void draw_planet_sphere() {
        constexpr double tau = 6.283185307179586476925286766559;
        // PLANETS stores the sphere marker in bit 7 and may retain unrelated
        // high-byte scratch bits in M_SPRITE while entering MDRAWSPHERE. The
        // original GSU consumes only the 7-bit texture index. Indexing the
        // host pointer table with the full word (for Venom this was $0838)
        // wandered into unrelated ROM bytes and eventually tried to sample
        // $70:0c6d as LoROM.
        const auto sprite = static_cast<std::uint16_t>(
            read_superfx16(msprite) & 0x007fU);
        const auto source = texture_pointer(sprite);
        const auto centre_x = static_cast<std::int32_t>(signed16(read_superfx16(m_xc)));
        const auto centre_y = static_cast<std::int32_t>(signed16(read_superfx16(m_yc)));
        const auto radius = std::max<std::int32_t>(1, signed16(read_superfx16(m_radius)));
        const auto angle = [tau](std::uint16_t value) {
            return static_cast<double>(value) * tau / 65536.0;
        };
        const auto ax = angle(read_superfx16(m_rotx));
        const auto ay = angle(read_superfx16(m_roty));
        const auto az = angle(read_superfx16(m_rotz));
        const auto sx = std::sin(ax);
        const auto cx = std::cos(ax);
        const auto sy = std::sin(ay);
        const auto cy = std::cos(ay);
        const auto sz = std::sin(az);
        const auto cz = std::cos(az);

        auto light_x = static_cast<double>(signed16(read_superfx16(m_lxpos))
            - signed16(read_superfx16(m_bigx)));
        auto light_y = static_cast<double>(signed16(read_superfx16(m_lypos))
            - signed16(read_superfx16(m_bigy)));
        auto light_z = static_cast<double>(signed16(read_superfx16(m_lzpos))
            - signed16(read_superfx16(m_bigz)));
        const auto light_length = std::sqrt(
            light_x * light_x + light_y * light_y + light_z * light_z);
        if (light_length > 0.0) {
            light_x /= light_length;
            light_y /= light_length;
            light_z /= light_length;
        } else {
            light_z = 1.0;
        }
        const auto intensity_scale = std::clamp(
            static_cast<double>(read_superfx16(m_scale)) / 32768.0, 0.0, 1.0);

        for (std::int32_t dy = -radius; dy <= radius; ++dy) {
            // MPLANET seeds its small $a63d feedback generator from the
            // scanline position, then adds the low-byte noise (shifted by
            // three) before selecting one of the 16-colour light ramps.
            // Keep the same bounded threshold dither here: using a smooth
            // host-side Lambert ramp makes the map planets much too bright
            // and gives them the appearance of using the wrong palette.
            auto shade_random = static_cast<std::uint16_t>(
                (static_cast<std::uint16_t>((centre_y + dy) * 40) << 8U)
                + static_cast<std::uint16_t>(centre_x - radius));
            for (std::int32_t dx = -radius; dx <= radius; ++dx) {
                const auto squared = dx * dx + dy * dy;
                if (squared > radius * radius) continue;
                const auto nx = static_cast<double>(dx) / radius;
                const auto ny = -static_cast<double>(dy) / radius;
                const auto nz = std::sqrt(std::max(0.0, 1.0 - nx * nx - ny * ny));

                // Recreate MCROTMATZXY16's Z-X-Y matrix and map the visible
                // sphere normal back into texture space through rows two
                // and one. This keeps the fixed axial tilt while ROty
                // advances the texture during SPINPLANETS.
                const auto m11 = sz * sy * sx + cz * cy;
                const auto m12 = cz * sy * sx - sz * cy;
                const auto m13 = cx * sy;
                const auto m21 = cx * sz;
                const auto m22 = cx * cz;
                const auto m23 = -sx;
                // MGENUVLIST advances the first coordinate through the
                // scaled matrix's second row (M21/M22/M23), then derives the
                // second from its first row. Using columns here rotates and
                // transposes every planet texture even though the silhouette
                // remains plausible.
                const auto tx = m21 * nx + m22 * ny + m23 * nz;
                const auto ty = m11 * nx + m12 * ny + m13 * nz;
                // MPLANET's UV lists use the rotated Cartesian surface
                // vector directly around the $4000 fixed-point centre.
                // MERGE packs the high bytes, shifts them twice and masks
                // with $1f3f. Consequently the projected coordinate is
                // centred at texel 16, advances by 32 texels per unit and
                // wraps in the 64x32 source cell. Clamping it edge-to-edge
                // changes the source phase and turns Titania's diagonal
                // bands into a concentric ring.
                // MERGE places R7's high byte above R8's high byte before
                // the shift. The first UV list (matrix row two) therefore
                // selects the 32 texture rows, while row one selects the 64
                // columns. Reversing those axes makes latitude bands rotate
                // into concentric circles.
                const auto u = static_cast<std::int32_t>(std::floor(
                    16.0 + ty * 32.0)) & 63;
                const auto v = static_cast<std::int32_t>(std::floor(
                    16.0 + tx * 32.0)) & 31;
                const auto texel = static_cast<std::uint8_t>(texture_byte(
                    sprite, source, static_cast<std::uint32_t>(v) * 256U
                        + static_cast<std::uint32_t>(u)) >> 4U);

                const auto random_carry = (shade_random & 0x8000U) != 0U;
                shade_random = static_cast<std::uint16_t>(shade_random << 1U);
                if (random_carry) shade_random ^= 0xa63dU;

                const auto diffuse = (nx * light_x + ny * light_y + nz * light_z)
                    * intensity_scale;
                const auto light_fixed = static_cast<std::int16_t>(
                    static_cast<std::int32_t>(std::lround(diffuse * 32768.0))
                    + static_cast<std::int32_t>(shade_random & 0x00ffU) * 8);
                const auto light_high = static_cast<std::int32_t>(
                    static_cast<std::int8_t>(
                        static_cast<std::uint16_t>(light_fixed) >> 8U));
                const auto light_magnitude = static_cast<std::uint8_t>(
                    std::min<std::int32_t>(127, std::abs(light_high)));
                auto shade_offset = static_cast<std::uint8_t>(
                    ((light_magnitude & 0x78U) ^ 0x78U) << 1U);
                // The source explicitly keeps palette 15 out of sphere
                // pixels because that bank is reserved by the map screen.
                if (shade_offset == 0xf0U) shade_offset = 0xe0U;
                write_planet_pixel(centre_x + dx, centre_y + dy,
                    static_cast<std::uint8_t>(shade_offset | texel));
            }
        }
    }

    void schedule_video_irq() {
        const auto mode = video_irq_control & 0x30U;
        if (!mode || ((mode & 0x20U) && video_irq_v >= 262U)) {
            next_video_irq = UINT64_MAX;
            video_irq_pending = false;
            return;
        }
        const auto period = (mode & 0x20U) ? 228U*262U : 228U;
        const auto offset = ((mode & 0x20U) ? video_irq_v*228U : 0U)
            + ((mode & 0x10U) ? std::min<unsigned>(227U,video_irq_h*228U/341U) : 0U);
        const auto now = cpu.cpu_state.cycle;
        next_video_irq = now - now%period + offset;
        if (next_video_irq <= now) next_video_irq += period;
    }

    bool service_video_irq() {
        if (!video_sync_polling) return false;
        service_source_video();
        if (cpu.cpu_state.cycle >= next_video_irq && next_video_irq != UINT64_MAX) {
            video_irq_pending = true;
            const auto period = (video_irq_control & 0x20U) ? 228U*262U : 228U;
            do { next_video_irq += period; } while (next_video_irq <= cpu.cpu_state.cycle);
        }
        if ((!video_irq_pending && !(source_gsu && source_gsu->irq_pending()))
            || (cpu.GetStatusRegister() & 0x04U)) return false;
        WDC65C816::Interrupt(&cpu,0U);
        if(execution_diagnostics)++coverage.interrupt_entries;
        return true;
    }

    bool source_linear_rom_bank(std::uint8_t bank) const noexcept {
        const auto normalized=bank&0x7fU;
        return source_gsu && normalized>=0x40U && normalized<0x60U
            && (normalized-0x40U)*0x10000U<rom->size();
    }

    void initialize_source_hdma() {
        for (unsigned index=0; index<source_hdma.size(); ++index) {
            const auto* registers=dma_registers.data()+index*16;
            source_hdma[index]={static_cast<std::uint16_t>(registers[2]|(registers[3]<<8)),0,
                registers[4],registers[7],registers[0],registers[1],0,
                (source_hdma_mask&(1U<<index))!=0,false,false};
        }
    }
    void transfer_source_hdma() {
        static constexpr std::array<std::array<unsigned,4>,8> offsets{{
            {{0,0,0,0}},{{0,1,0,0}},{{0,0,0,0}},{{0,0,1,1}},
            {{0,1,2,3}},{{0,1,0,1}},{{0,0,0,0}},{{0,0,1,1}}}};
        static constexpr std::array<unsigned,8> lengths{1,2,2,4,4,4,2,4};
        for (unsigned index=0;index<source_hdma.size();++index) {
                auto& channel=source_hdma[index];
                if (!channel.active || !(source_hdma_mask&(1U<<index))) continue;
                const auto table_byte=[&] {
                    const auto value=read8((unsigned(channel.bank)<<16)|channel.table);
                    ++channel.table;
                    return value;
                };
                if (!channel.lines) {
                    const auto descriptor=table_byte();
                    if (!descriptor) {channel.active=false;continue;}
                    channel.lines=descriptor&127U;
                    if (!channel.lines) channel.lines=128;
                    channel.repeat=(descriptor&128U)!=0;
                    channel.transfer=true;
                    if (channel.mode&64U) {
                        const auto low=table_byte();
                        channel.indirect=static_cast<std::uint16_t>(low|(unsigned(table_byte())<<8));
                    }
                }
                if (channel.transfer) {
                    for (unsigned byte=0; byte<lengths[channel.mode&7U]; ++byte) {
                        const auto value=(channel.mode&64U)
                            ? read8((unsigned(channel.indirect_bank)<<16)|channel.indirect++)
                            : table_byte();
                        const auto target=(channel.target+offsets[channel.mode&7U][byte])&255U;
                        if(target<0x40U) write_ppu(static_cast<std::uint16_t>(0x2100U+target),value);
                    }
                }
                --channel.lines;
                channel.transfer=channel.repeat;
        }
    }

    void capture_source_line(unsigned line) {
        auto& raster=ppu.source_raster[line];
        raster.display=ppu_registers[0];
        raster.main=ppu_registers[0x2c];raster.sub=ppu_registers[0x2d];
        raster.main_window=ppu_registers[0x2e];raster.sub_window=ppu_registers[0x2f];
        std::copy_n(ppu_registers.begin()+0x23,3,raster.window_select.begin());
        std::copy_n(ppu_registers.begin()+0x26,4,raster.window_edges.begin());
        raster.background_window_logic=ppu_registers[0x2a];
        raster.object_window_logic=ppu_registers[0x2b];
        raster.colour_window=ppu_registers[0x30];raster.colour_math=ppu_registers[0x31];
        raster.fixed_colour=source_fixed_colour;
        const std::array<std::int16_t,6> scroll{ppu.bg1_scroll_x,ppu.bg1_scroll_y,
            ppu.bg2_scroll_x,ppu.bg2_scroll_y,ppu.bg3_scroll_x,ppu.bg3_scroll_y};
        for(unsigned index=0;index<scroll.size();++index) ppu.source_scroll[index][line]=scroll[index];
    }

    void service_source_video() {
        if(!video_sync_polling || !source_visible_ppu) return;
        while(cpu.cpu_state.cycle>=source_next_scanline*228U) {
            const auto line=unsigned(source_next_scanline++%262U);
            if(line==0) {
                source_frame_started=true;
                if (scene_circle_frame != UINT64_MAX
                    && cpu.cpu_state.cycle / (262U * 228U) > scene_circle_frame + 4U) {
                    retire_circles();
                    publish_circles(scene_frame);
                    publish_circles(scene_work);
                    if (scene_frame.colour_windows.empty()) {
                        prior_circles.clear();
                        scene_circle_frame = UINT64_MAX;
                    }
                }
                initialize_source_hdma();transfer_source_hdma();
            } else if(source_frame_started && line<=224) {
                capture_source_line(line-1);
                if(line<224) transfer_source_hdma();
            } else if(source_frame_started && line==225) {
                // Copy once after visible scanout and before VBlank IRQ DMA.
                // The host can now present while the source prepares another
                // frame, without exposing its forced-blank transfer interval.
                *source_visible_ppu=ppu;
                source_visible_ppu->source_scroll_enabled=true;
                source_visible_ppu->source_raster_enabled=true;
                source_visible_ready=true;
            }
        }
    }

    void refresh_source_video() {service_source_video();}

    void launch_superfx() {
        if (source_gsu) { (void)source_gsu->run(); return; }
        const auto address = (static_cast<std::uint32_t>(
                                  superfx_registers[0x34U]) << 16U)
            | static_cast<std::uint16_t>(superfx_registers[0x1eU]
                | (static_cast<std::uint16_t>(superfx_registers[0x1fU]) << 8U));
        if (msetupscreen != 0U && address == msetupscreen) {
            const auto value = [&](const char* name) {
                return read_superfx16(find_symbol(state_symbols,name));
            };
            const auto mode = value("M_SCREENMODE");
            Starfox2Screen screen{value("M_SCREENWIDTH"),value("M_SCREENHEIGHT"),
                value("M_SCREENVHEIGHT"),value("M_SCREEN3DXPOS_1"),value("M_SCREEN3DYPOS_1"),
                value("M_SCREEN3DXPOS_2"),value("M_SCREEN3DYPOS_2"),
                value("M_SCREEN3DPALETTE_1"),value("M_SCREEN3DPALETTE_2"),
                value("M_BLANKCHAR"),value("M_BLANKPALETTE"),
                (mode & find_symbol(state_symbols,"SM_TWOSCREEN")) != 0,
                (mode & find_symbol(state_symbols,"SM_3DGLASSES")) != 0,
                (mode & find_symbol(state_symbols,"SM_NOBORDER")) != 0};
            const auto tiles = starfox2_screen_tilemap(screen);
            for (std::size_t i = 0; i < tiles.size(); ++i)
                write_superfx16(decrunch_buffer + i*2,tiles[i]);
            return;
        }
        if (mrotplanet != 0U && address == mrotplanet) {
            generate_rotating_horizontal_offsets();
            return;
        }
        if (mnograd != 0U && address == mnograd) {
            generate_constant_horizontal_offsets();
            return;
        }
        if (mtunnelgrad != 0U && address == mtunnelgrad) {
            generate_tunnel_horizontal_offsets();
            return;
        }
        if (mwibbletunnel != 0U && address == mwibbletunnel) {
            generate_water_horizontal_offsets();
            return;
        }
        if (mwater != 0U && address == mwater) {
            generate_flat_water_horizontal_offsets();
            return;
        }
        if (mbhole != 0U && address == mbhole) {
            generate_animated_table_horizontal_offsets(bholetab, bholetabend);
            return;
        }
        if (mnoise != 0U && address == mnoise) {
            generate_animated_table_horizontal_offsets(noisetab, noisetabend);
            return;
        }
        if (mosc != 0U && address == mosc) {
            generate_oscillation_horizontal_offsets();
            return;
        }
        if (mlaced != 0U && address == mlaced) {
            generate_animated_table_horizontal_offsets(lacedtab, lacedtabend);
            return;
        }
        if (mzigzag != 0U && address == mzigzag) {
            generate_animated_table_horizontal_offsets(zigzagtab, zigzagtabend);
            return;
        }
        if (mcallarctan16 != 0U && address == mcallarctan16) {
            calculate_arctangent16();
            return;
        }
        if (minitdust != 0U && address == minitdust) {
            initialize_dust();
            return;
        }
        if (mcrotwmatzxy16 != 0U && address == mcrotwmatzxy16) {
            calculate_world_matrix();
            return;
        }
        if (mwmatrotp16 != 0U && address == mwmatrotp16) {
            rotate_world_point();
            return;
        }
        if (mclrmapscreen != 0U && address == mclrmapscreen) {
            clear_planet_bitmap();
            return;
        }
        if (mclrpepperscreen != 0U && address == mclrpepperscreen) {
            clear_pepper_bitmap();
            return;
        }
        if (mdecclear != 0U && address == mdecclear) {
            // MDECCLEAR zeros the decompression/work region from $0200 up to
            // the first bitmap at $8000. Its R12 word loop is exclusive of
            // that upper boundary.
            std::fill(superfx_ram.begin() + 0x0200U,
                superfx_ram.begin() + 0x8000U, 0U);
            return;
        }
        if ((mclrbitmaps2 != 0U && address == mclrbitmaps2)
            || (mclrbitmaps3 != 0U && address == mclrbitmaps3)) {
            if (m_clrbitmaps != 0U
                && (read_superfx16(m_clrbitmaps) & 0x00ffU) != 0U) {
                const auto begin = static_cast<std::size_t>(bitmap1)
                    + (address == mclrbitmaps3 ? 10'752U : 0U);
                const auto end = std::min(
                    begin + 10'752U, superfx_ram.size());
                std::fill(superfx_ram.begin() + begin,
                    superfx_ram.begin() + end, 0U);
            }
            return;
        }
        if (mdrawsprite32 != 0U && address == mdrawsprite32) {
            draw_planet_sprite32();
            return;
        }
        if (musprite != 0U && address == musprite) {
            draw_planet_scaled_sprite();
            return;
        }
        if (mdrawsphere != 0U && address == mdrawsphere) {
            draw_planet_sphere();
            return;
        }
        if (mprintstr != 0U && address == mprintstr) {
            if (m_textrightclip != 0U) write_superfx16(m_textrightclip, 224U);
            draw_game_text(0U, 224);
            return;
        }
        if (mgprintstr != 0U && address == mgprintstr) {
            draw_game_progressive_text();
            return;
        }
        if (mkrisdivu3115 != 0U && address == mkrisdivu3115) {
            divide_game_value();
            return;
        }
        if (mcalcperc != 0U && address == mcalcperc) {
            calculate_game_percentage();
            return;
        }
        if (mprtperc != 0U && address == mprtperc) {
            draw_game_percentage();
            return;
        }
        if (mprt2zeros != 0U && address == mprt2zeros) {
            draw_game_decimal_digit(0U);
            draw_game_decimal_digit(0U);
            return;
        }
        if (mshowpercgraph != 0U && address == mshowpercgraph) {
            draw_percentage_graph();
            return;
        }
        if (mbumwipe != 0U && address == mbumwipe) {
            draw_window_wipe();
            return;
        }
        if (mprtdecstop != 0U && address == mprtdecstop) {
            draw_game_decimal();
            return;
        }
        if (mprintclippedstr != 0U && address == mprintclippedstr) {
            draw_game_text();
            return;
        }
        if (mfprintstr != 0U && address == mfprintstr) {
            const auto width = std::max<std::int32_t>(0,
                174 - signed16(read_superfx16(m_x1)));
            if (m_textrightclip != 0U) {
                write_superfx16(m_textrightclip,
                    static_cast<std::uint16_t>(width));
            }
            draw_game_text(0U, width);
            return;
        }
        if (msprintstr != 0U && address == msprintstr) {
            const auto width = std::max<std::int32_t>(0,
                175 - signed16(read_superfx16(m_x1)));
            if (m_textrightclip != 0U) {
                write_superfx16(m_textrightclip,
                    static_cast<std::uint16_t>(width));
            }
            draw_game_text(9U, width);
            return;
        }
        if (mshowteammate != 0U && address == mshowteammate) {
            draw_teammate_meter(false);
            return;
        }
        if (mshowteammate2 != 0U && address == mshowteammate2) {
            draw_teammate_meter(true);
            return;
        }
        if ((mcopyface != 0U && address == mcopyface)
            || (mcopyface2 != 0U && address == mcopyface2)) {
            const unsigned channel=address==mcopyface2 ? 1U : 0U;
            if(dialogue_count[channel] && dialogue_animation[channel]) {
                // DISPLAYFACE precedes INC on opening and DEC on the last
                // speaking update. Post-call counters are one frame ahead
                // of the bitmap that actually reached the display.
                // The source counters live in low WRAM. Reading the host
                // array avoids disturbing the emulated CPU's bus latch.
                dialogue_speaking[channel]=wram[dialogue_count[channel]&0xffffU]!=0U
                    && wram[dialogue_animation[channel]&0xffffU]>=5U;
            }
            return;
        }
        // These routines update only the source bitmap/window. Their visible
        // output is composed by the PC renderer from the state that the
        // surrounding 65C816 routines maintain, so completion is immediate
        // just as it is for the other translated Super FX entry points.
        if ((mcalc_circle != 0U && address == mcalc_circle)
            // SHOWVIEW_L's draw-list transform/sort is represented by the
            // host's fixed-point view/cull pass and draw_order_ construction.
            || (mallrotzsort != 0U && address == mallrotzsort)
            // TRANSFER_L launches these after the source strategies and
            // bitmap text have run. Geometry and the dust/grid field are
            // composed by the host from that exact post-strategy state.
            || (mdo_3d_display != 0U && address == mdo_3d_display)
            || (mshowgrid != 0U && address == mshowgrid)) {
            return;
        }
        if (mshowobj3 != 0U && address == mshowobj3) {
            // MSHOWOBJ3 is CONTINUE.ASM's model-viewer draw. Capture the
            // exact launch registers before the 65C816 advances its rotation;
            // the PC compositor consumes this otherwise-objectless model.
            native_model_draw = {};
            if (m_shapeptr != 0U) {
                native_model_draw.shape = read_superfx16(m_shapeptr);
                native_model_draw.active = native_model_draw.shape != 0U;
            }
            if (m_bigx != 0U) {
                native_model_draw.x = signed16(read_superfx16(m_bigx));
            }
            if (m_bigy != 0U) {
                native_model_draw.y = signed16(read_superfx16(m_bigy));
            }
            if (m_bigz != 0U) {
                native_model_draw.z = signed16(read_superfx16(m_bigz));
            }
            if (m_rotx != 0U) {
                native_model_draw.rotation_x = read_superfx16(m_rotx);
            }
            if (m_roty != 0U) {
                native_model_draw.rotation_y = read_superfx16(m_roty);
            }
            if (m_rotz != 0U) {
                native_model_draw.rotation_z = read_superfx16(m_rotz);
            }
            if (m_vanishx != 0U) {
                native_model_draw.vanish_x = signed16(
                    read_superfx16(m_vanishx));
            }
            if (m_vanishy != 0U) {
                native_model_draw.vanish_y = signed16(
                    read_superfx16(m_vanishy));
            }
            if (m_framenum != 0U) {
                native_model_draw.animation_frame = read_superfx16(m_framenum);
            }
            if (m_colframe != 0U) {
                native_model_draw.colour_frame = read_superfx16(m_colframe);
            }
            // MSHOWOBJ3 itself copies sh_col_ptr from the requested shape
            // header into M_COLOURPTR. Because this bridge replaces that GSU
            // entry point, the word currently in M_COLOURPTR belongs to the
            // preceding model and must not override the requested header.
            native_model_draw.colour_table = 0U;
            return;
        }
        if (mdecrunch == 0U || address != mdecrunch) {
            if (std::find(unknown_superfx_launches.begin(),
                    unknown_superfx_launches.end(), address)
                == unknown_superfx_launches.end()) {
                unknown_superfx_launches.push_back(address);
            }
            return;
        }

        const auto end_address =
            (static_cast<std::uint32_t>(read_superfx16(m_enddatabnk) & 0xffU) << 16U)
            | read_superfx16(m_enddata);
        // A handful of EX front-end transitions can launch the GSU on the
        // update where M_ENDDATABNK has been installed but M_ENDDATA is still
        // zero.  On hardware that transient lower-half LoROM read is open bus;
        // it is not a process-fatal condition.  Preserve the previous work
        // buffer for that frame and let the following, complete launch replace
        // it.  Malformed archive state is handled the same way so a bad visual
        // asset cannot close the whole game.
        if ((end_address & 0xffffU) < 0x8000U) return;
        assets::DecrunchResult decoded;
        try {
            decoded = assets::decrunch_reverse(*rom, end_address);
        } catch (const std::exception&) {
            return;
        }
        const auto destination = read_superfx16(m_decaddr);
        if (destination + decoded.bytes.size() > superfx_ram.size()) {
            return;
        }
        const auto word_offset = read_superfx16(m_decoffset);
        if (word_offset != 0U) {
            for (std::size_t index = 0; index + 1U < decoded.bytes.size(); index += 2U) {
                const auto word = static_cast<std::uint16_t>(decoded.bytes[index])
                    | (static_cast<std::uint16_t>(decoded.bytes[index + 1U]) << 8U);
                const auto adjusted = static_cast<std::uint16_t>(word + word_offset);
                decoded.bytes[index] = static_cast<std::uint8_t>(adjusted);
                decoded.bytes[index + 1U] = static_cast<std::uint8_t>(adjusted >> 8U);
            }
        }
        std::copy(decoded.bytes.begin(), decoded.bytes.end(),
            superfx_ram.begin() + destination);
        write_superfx16(m_decend,
            static_cast<std::uint16_t>(destination + decoded.bytes.size()));
        write_superfx16(m_enddata,
            static_cast<std::uint16_t>(decoded.compressed_begin));
    }

    void copy_superfx_to_vram(
        std::uint16_t source, std::uint16_t destination, std::uint16_t length) noexcept {
        auto output = static_cast<std::uint32_t>(destination) * 2U;
        for (std::uint32_t index = 0; index < length; ++index) {
            ppu.vram[(output + index) & 0xffffU] =
                superfx_ram[static_cast<std::uint16_t>(source + index)];
        }
    }

    void copy_bus_to_cgram(
        std::uint32_t source, std::uint16_t destination, std::uint16_t length) {
        for (std::uint16_t index = 0; index < length; ++index) {
            write_cgram_byte(static_cast<std::uint16_t>(destination + index),
                bus.ReadByte(source + index));
        }
    }

    void service_transfer() {
        const auto flag = wram[0];
        switch (flag) {
        case 2U: {
            // TRANSFER_L requests the ordinary three-IRQ FOX bitmap path with
            // TRANS_FLAG=2, then waits for TRANSBMP1 to progress through both
            // halves. A bounded native task has no asynchronous NMI between
            // instructions, so complete those same DMA stages atomically and
            // publish the final value expected by .twait/.twait2.
            if (bitmap1 != 0U && vmap1 != 0U) {
                copy_superfx_to_vram(static_cast<std::uint16_t>(bitmap1),
                    read_wram16(static_cast<std::uint16_t>(vmap1)), 21'504U);
            }
            if (spriteblk != 0U) {
                for (std::size_t index = 0; index < 300U; ++index) {
                    ppu.oam[index] = wram[static_cast<std::uint16_t>(
                        spriteblk + static_cast<std::uint32_t>(index))];
                }
            }
            if (vmap1 != 0U && vmap2 != 0U) {
                const auto first = read_wram16(static_cast<std::uint16_t>(vmap1));
                const auto second = read_wram16(static_cast<std::uint16_t>(vmap2));
                const auto bg12nba = static_cast<std::uint8_t>(
                    ((first >> 12U) & 0x0fU)
                    | (((ppu.bg2_character_base >> 12U) & 0x0fU) << 4U));
                write_ppu(0x210bU, bg12nba);
                const auto write_word = [this](std::uint32_t address,
                                                 std::uint16_t value) {
                    const auto offset = static_cast<std::uint16_t>(address);
                    wram[offset] = static_cast<std::uint8_t>(value);
                    wram[static_cast<std::uint16_t>(offset + 1U)] =
                        static_cast<std::uint8_t>(value >> 8U);
                };
                write_word(vmap1, second);
                write_word(vmap2, first);
            }
            if (transbmp1 != 0U) {
                wram[static_cast<std::uint16_t>(transbmp1)] = 2U;
            }
            wram[0] = 0U;
            break;
        }
        case 10U:
            // FOXYTRANS's first IRQ copies the upper half of the Super FX
            // bitmap and publishes TRANSBMP1=1 before advancing to TM_FOX2.
            if (bitmap1 != 0U && vmap1 != 0U) {
                copy_superfx_to_vram(static_cast<std::uint16_t>(bitmap1),
                    read_wram16(static_cast<std::uint16_t>(vmap1)), 10'752U);
            }
            if (transbmp1 != 0U) {
                wram[static_cast<std::uint16_t>(transbmp1)] = 1U;
            }
            wram[0] = 12U;
            break;
        case 12U:
            // The second IRQ completes the 224x192 4bpp bitmap. VRAM
            // destinations are word-addressed, hence the 5,376-word offset.
            if (bitmap1 != 0U && vmap1 != 0U) {
                copy_superfx_to_vram(static_cast<std::uint16_t>(
                        bitmap1 + 10'752U),
                    static_cast<std::uint16_t>(
                        read_wram16(static_cast<std::uint16_t>(vmap1))
                        + 5'376U),
                    10'752U);
            }
            if (transbmp1 != 0U) {
                wram[static_cast<std::uint16_t>(transbmp1)] = 2U;
            }
            wram[0] = 14U;
            break;
        case 14U: {
            // Restore EX FOXIRQ3's ordered animated palette overlays.
            apply_ex_irq_palette_cycles(ex_palette_cycles,
                ex_color_trip && wram[static_cast<std::uint16_t>(ex_color_trip)],
                [&](auto a){return wram[static_cast<std::uint16_t>(a)];},
                [&](auto a,auto v){wram[static_cast<std::uint16_t>(a)]=v;},
                [&](auto table,auto destination){copy_bus_to_cgram(table,destination*2U,32U);});
            apply_ex_title_palette_cycle(ex_title_cycle,
                ex_color_trip && wram[static_cast<std::uint16_t>(ex_color_trip)],
                [&](auto a){return wram[static_cast<std::uint16_t>(a)];},
                [&](auto a,auto v){wram[static_cast<std::uint16_t>(a)]=v;},
                [&](auto table,auto destination){copy_bus_to_cgram(table,destination*2U,32U);});
            // FOXIRQ3 submits OAM and swaps the two bitmap screens before
            // releasing FOXYTRANS. Input edges are already written directly
            // by GameSimulation at the same source-frame boundary.
            if (spriteblk != 0U) {
                for (std::size_t index = 0; index < 300U; ++index) {
                    ppu.oam[index] = wram[static_cast<std::uint16_t>(
                        spriteblk + static_cast<std::uint32_t>(index))];
                }
            }
            if (vmap1 != 0U && vmap2 != 0U) {
                const auto first = read_wram16(static_cast<std::uint16_t>(vmap1));
                const auto second = read_wram16(static_cast<std::uint16_t>(vmap2));
                // FOXIRQ3 selects the bitmap that has just been uploaded
                // before exchanging VMAP1 and VMAP2.  Omitting BG12NBA here
                // leaves BG1 looking at the preceding title/control tile
                // bank even though the EX menu's pixels reached VRAM.
                const auto bg12nba = static_cast<std::uint8_t>(
                    ((first >> 12U) & 0x0fU)
                    | (((ppu.bg2_character_base >> 12U) & 0x0fU) << 4U));
                write_ppu(0x210bU, bg12nba);
                const auto write_word = [this](std::uint32_t address,
                                                std::uint16_t value) {
                    const auto offset = static_cast<std::uint16_t>(address);
                    wram[offset] = static_cast<std::uint8_t>(value);
                    wram[static_cast<std::uint16_t>(offset + 1U)] =
                        static_cast<std::uint8_t>(value >> 8U);
                };
                write_word(vmap1, second);
                write_word(vmap2, first);
            }
            wram[0] = 0U;
            break;
        }
        case 16U: {
            const auto palette_source = static_cast<std::uint32_t>(
                    read_wram16(vram3_address))
                | (static_cast<std::uint32_t>(wram[
                       static_cast<std::uint16_t>(vram3_address + 2U)])
                    << 16U);
            copy_bus_to_cgram(
                palette_source, 0U, read_wram16(vram3_length));
            copy_superfx_to_vram(decrunch_buffer,
                read_wram16(vram1_address), read_wram16(vram1_length));
            wram[0] = 18U;
            break;
        }
        case 18U:
            copy_superfx_to_vram(screen_decrunch_buffer,
                read_wram16(vram2_address), read_wram16(vram2_length));
            copy_bus_to_cgram(game_palette, 7U * 16U * 2U, 32U);
            wram[0] = 0U;
            break;
        case 20U:
            copy_superfx_to_vram(decrunch_buffer,
                read_wram16(vram1_address), read_wram16(vram1_length));
            wram[0] = 0U;
            break;
        case 22U:
            copy_superfx_to_vram(decrunch_buffer,
                read_wram16(vram1_address), read_wram16(vram1_length));
            copy_superfx_to_vram(screen_decrunch_buffer,
                read_wram16(vram2_address), read_wram16(vram2_length));
            wram[0] = 0U;
            break;
        case 26U:
            // ENDSEQ's first IRQ is the same upper-bitmap DMA as FOXIRQ1,
            // but it advances through the dedicated 26/28/30/32 handshake.
            // Clearing an unfamiliar 26 here left ENDTRANS waiting forever
            // for TRANSBMP1 and eventually trapped END_GAME_SEQ in its
            // $1fe334 TRANS_FLAG polling loop.
            if (bitmap1 != 0U && vmap1 != 0U) {
                copy_superfx_to_vram(static_cast<std::uint16_t>(bitmap1),
                    read_wram16(static_cast<std::uint16_t>(vmap1)), 10'752U);
            }
            if (transbmp1 != 0U) {
                wram[static_cast<std::uint16_t>(transbmp1)] = 1U;
            }
            wram[0] = 28U;
            break;
        case 28U:
            // ENDSEQBIT2 publishes the second half before the main task calls
            // CLRONEHALF_L. Keep its transfer state distinct from FOXIRQ2 so
            // ENDSEQBIT3 can perform the presentation-page swap.
            if (bitmap1 != 0U && vmap1 != 0U) {
                copy_superfx_to_vram(static_cast<std::uint16_t>(
                        bitmap1 + 10'752U),
                    static_cast<std::uint16_t>(
                        read_wram16(static_cast<std::uint16_t>(vmap1))
                        + 5'376U),
                    10'752U);
            }
            if (transbmp1 != 0U) {
                wram[static_cast<std::uint16_t>(transbmp1)] = 2U;
            }
            wram[0] = 30U;
            break;
        case 30U: {
            // ENDSEQBIT3 selects the completed bitmap and exchanges the two
            // display pages, then returns to the idle ENDSEQBIT0 state. The
            // source IRQ holds at 30 while NOIRQBIT3 is clear; a bounded host
            // call has already completed the frame's display work when it
            // reaches this service point, so the swap is now safe.
            if (noirqbit3 != 0U
                && wram[static_cast<std::uint16_t>(noirqbit3)] == 0U) {
                break;
            }
            if (vmap1 != 0U && vmap2 != 0U) {
                const auto first = read_wram16(static_cast<std::uint16_t>(vmap1));
                const auto second = read_wram16(static_cast<std::uint16_t>(vmap2));
                const auto bg12nba = static_cast<std::uint8_t>(
                    ((first >> 12U) & 0x0fU)
                    | (((ppu.bg2_character_base >> 12U) & 0x0fU) << 4U));
                write_ppu(0x210bU, bg12nba);
                const auto write_word = [this](std::uint32_t address,
                                                std::uint16_t value) {
                    const auto offset = static_cast<std::uint16_t>(address);
                    wram[offset] = static_cast<std::uint8_t>(value);
                    wram[static_cast<std::uint16_t>(offset + 1U)] =
                        static_cast<std::uint8_t>(value >> 8U);
                };
                write_word(vmap1, second);
                write_word(vmap2, first);
            }
            ending_text_step();
            wram[0] = 32U;
            break;
        }
        case 32U:
            // ENDSEQBIT0 is an idle/presentation IRQ. ENDTRANS explicitly
            // waits for this value before beginning the next bitmap upload,
            // so it must remain observable rather than being cleared.
            break;
        case 36U:
        case 38U:
        case 40U:
            // IRQSETMODE1/2 reset the outgoing scene's scroll/effect state.
            // Acknowledging only BGMODE let boss/black-hole scratch leak into
            // the next stage and left a tunnel's HDMA channel enabled.
            for (const auto address : mode_reset_bytes)
                if (address != 0U) write8(address, 0U);
            for (const auto address : mode_reset_words)
                if (address != 0U) write_word(address, 0U);
            if (tunnel_hdma_enable != 0U) write8(tunnel_hdma_enable, 0x0aU);
            if (m_scrollxoff != 0U) write_superfx16(m_scrollxoff, 128U);
            ppu.bg2_scanline_scroll_enabled = false;
            ppu.bg2_scroll_y = 0;
            if (flag != 36U) {
                ppu.bg3_scroll_x = 224;
                ppu.bg3_scroll_y = 0;
            }
            // IRQSETMODE2SP writes $22 to BGMODE: Mode 2 with 16x16 BG2
            // characters. Several EX tunnel/special-stage transitions use
            // this third setup request. Treating it as an unknown transfer
            // left the previous mode active and decoded its tilemap as 8x8.
            write_ppu(0x2105U, flag == 36U ? 0x01U
                : flag == 40U ? 0x22U : 0x02U);
            ppu.main_screen = 0x13U;
            ppu.bg2_character_base = 0x5000U;
            ppu.bg2_screen_base = 0x7000U;
            ppu.bg2_screen_size = 3U;
            ppu.bg3_screen_base = 0x2c00U;
            ppu.bg3_screen_size = 3U;
            wram[0] = 0U;
            break;
        default:
            // Other transfer modes are presentation paths that are not
            // entered by bounded gameplay/background calls yet.
            wram[0] = 0U;
            break;
        }
    }

    void service_planet_transfer() noexcept {
        if (planetdma == 0U || vmap2 == 0U || bitmap1 == 0U) return;
        const auto request = wram[static_cast<std::uint16_t>(planetdma)];
        if (request == 0U) return;
        copy_superfx_to_vram(static_cast<std::uint16_t>(bitmap1),
            read_wram16(static_cast<std::uint16_t>(vmap2)), 16U * 16U * 64U);
        wram[static_cast<std::uint16_t>(planetdma)] = 0U;
    }
};

Wdc65816::Wdc65816(
    const assets::RomImage& rom, const assets::SymbolMap* symbols)
    : Wdc65816(rom,symbols,ExecutionPolicy::AllowInterpreter) {}
Wdc65816::Wdc65816(const assets::RomImage& rom,const assets::SymbolMap* symbols,ExecutionPolicy policy)
    : impl_(std::make_unique<Impl>(rom,symbols,policy)) {}
ExecutionPolicy Wdc65816::execution_policy() const noexcept {return impl_->policy;}

Wdc65816::~Wdc65816() = default;
Wdc65816::Wdc65816(Wdc65816&&) noexcept = default;
Wdc65816& Wdc65816::operator=(Wdc65816&&) noexcept = default;
void Wdc65816::set_sf2_command_observer(Starfox2CommandObserver observer) noexcept {
    impl_->command_observer=observer;
}
void Wdc65816::set_execution_diagnostics(bool enabled) noexcept {
    impl_->execution_diagnostics=enabled;
    if(impl_->source_gsu)impl_->source_gsu->set_execution_diagnostics(enabled);
}
void Wdc65816::reset_execution_coverage() noexcept {
    impl_->coverage={};
    if(impl_->source_gsu)impl_->source_gsu->reset_execution_coverage();
}
Wdc65816ExecutionCoverage Wdc65816::execution_coverage() const noexcept {return impl_->coverage;}
SuperFxExecutionCoverage Wdc65816::superfx_execution_coverage() const noexcept {
    return impl_->source_gsu?impl_->source_gsu->execution_coverage():SuperFxExecutionCoverage{};
}

std::uint64_t Wdc65816::source_cpu_cycles() const noexcept {
    return impl_->cpu.cpu_state.cycle;
}

void Wdc65816::refresh_source_video() {
    impl_->refresh_source_video();
}

void Wdc65816::set_source_slice_cycles(std::uint64_t cycles) noexcept {
    impl_->source_slice_cycles=cycles;
}

std::vector<std::uint8_t> Wdc65816::save_state() const {
    if (impl_->source_gsu)
        throw std::runtime_error{"SF2 save states are not supported yet; battery saves remain available"};
    state::Writer archive;
    impl_->transfer_state(archive);
    return state::pack(0x43505501U,assets::crc32(impl_->rom->bytes()),archive.bytes());
}

void Wdc65816::load_state(std::span<const std::uint8_t> bytes) {
    if (impl_->source_gsu)
        throw std::runtime_error{"SF2 save states are not supported yet; battery saves remain available"};
    const auto payload=state::unpack(bytes,0x43505501U,assets::crc32(impl_->rom->bytes()));
    auto restored=std::make_unique<Impl>(*impl_->rom,impl_->state_symbols,impl_->policy);
    state::Reader archive{payload};
    restored->transfer_state(archive);
    archive.finish();
    impl_.swap(restored);
}

std::uint8_t Wdc65816::read8(std::uint32_t address) const {
    return impl_->read8(address);
}

std::uint16_t Wdc65816::read16(std::uint32_t address) const {
    return static_cast<std::uint16_t>(read8(address))
        | (static_cast<std::uint16_t>(read8(address + 1U)) << 8U);
}

void Wdc65816::read_bytes(std::uint32_t address, std::span<std::uint8_t> output) const {
    detail::read_bus_bytes(impl_->bus, address, output);
}

void Wdc65816::write_bytes(std::uint32_t address, std::span<const std::uint8_t> input) {
    detail::write_bus_bytes(impl_->bus, address, input);
}

std::optional<std::uint8_t> Wdc65816::peek_ram8(std::uint32_t address) const noexcept {
    if(address>=0x7e0000U && address<0x800000U) return impl_->wram[address-0x7e0000U];
    const auto bank=address>>16U,offset=address&0xffffU;
    if((bank<0x40U || (bank>=0x80U && bank<0xc0U)) && offset<0x2000U)
        return impl_->wram[offset];
    if(address>=kSuperFxRamBase && address<kSuperFxRamBase+kSuperFxRamSize)
        return impl_->superfx_ram[address-kSuperFxRamBase];
    if(address>=kCartridgeRamBase && address-kCartridgeRamBase<impl_->cartridge_ram.size())
        return impl_->cartridge_ram[address-kCartridgeRamBase];
    return std::nullopt;
}

std::optional<std::uint16_t> Wdc65816::peek_ram16(std::uint32_t address) const noexcept {
    if(address>=0xffffffU) return std::nullopt;
    const auto low=peek_ram8(address),high=peek_ram8(address+1U);
    if(!low || !high) return std::nullopt;
    return static_cast<uint16_t>(*low | (static_cast<uint16_t>(*high)<<8U));
}

void Wdc65816::write8(std::uint32_t address, std::uint8_t value) {
    impl_->write8(address, value);
}

void Wdc65816::write16(std::uint32_t address, std::uint16_t value) {
    write8(address, static_cast<std::uint8_t>(value));
    write8(address + 1U, static_cast<std::uint8_t>(value >> 8U));
}

bool Wdc65816::load_cartridge_ram(
    std::span<const std::uint8_t> bytes) noexcept {
    if (bytes.size() != impl_->cartridge_ram.size()) return false;
    std::copy(bytes.begin(), bytes.end(), impl_->cartridge_ram.begin());
    return true;
}

std::span<const std::uint8_t> Wdc65816::cartridge_ram() const noexcept {
    return impl_->cartridge_ram;
}

std::vector<ApuPortWrite> Wdc65816::take_apu_port_writes() {
    auto result = std::move(impl_->apu_writes);
    impl_->apu_writes.clear();
    return result;
}

std::vector<MsuRegisterWrite> Wdc65816::take_msu_register_writes() {
    auto result = std::move(impl_->msu_writes);
    impl_->msu_writes.clear();
    return result;
}

void Wdc65816::set_apu_clock_offset(std::uint32_t clocks) noexcept {
    impl_->apu_clock_offset = clocks;
}

void Wdc65816::set_video_sync_polling(bool enabled) {
    if(enabled && !impl_->source_visible_ppu) impl_->source_visible_ppu=std::make_unique<SnesPpuState>();
    if(enabled!=impl_->video_sync_polling) {
        impl_->source_next_scanline=impl_->cpu.cpu_state.cycle/228U+1U;
        impl_->source_frame_started=false;impl_->source_visible_ready=false;
    }
    impl_->video_sync_polling = enabled;
}

void Wdc65816::connect_apu_bus(Wdc65816ApuBus bus) noexcept {
    impl_->external_apu = bus;
}

void Wdc65816::set_superfx_execution(bool enabled) {
    if (enabled) {
        if (!impl_->source_gsu) {
            impl_->source_gsu = std::make_unique<SuperFx>(impl_->rom->bytes(),impl_->superfx_ram,impl_->policy);
            impl_->source_gsu->set_execution_diagnostics(impl_->execution_diagnostics);
            impl_->connect_scene_observer();
        }
    } else impl_->source_gsu.reset();
    // Super FX cartridges also expose the ROM linearly to the 65C816 in
    // $40-$5f/$c0-$df. SF2's path interpreter reads PATHBANK=$44, so supplying
    // only LoROM mirrors makes valid path bytecode read as open bus.
    for (unsigned bank=0x40;bank<0x60;++bank) {
        for (const auto mirror:{bank,bank|0x80U}) {
            for(unsigned offset=0;offset<0x10000U;offset+=kPageSize) {
                auto& page=impl_->pages[((mirror<<16U)+offset)>>kPageBits];
                page.ptr=nullptr;page.flags=0;
            }
            if(enabled) {
                const auto offset=(bank-0x40U)*0x10000U;
                if(offset<impl_->rom->size()) impl_->bus.Map(mirror<<16U,
                    const_cast<std::uint8_t*>(impl_->rom->bytes().data())+offset,
                    static_cast<std::uint32_t>(std::min<std::size_t>(0x10000U,impl_->rom->size()-offset)),true);
            } else if(bank<impl_->rom_bank_count) {
                impl_->bus.Map((mirror<<16U)|0x8000U,
                    const_cast<std::uint8_t*>(impl_->rom->bytes().data())+bank*0x8000U,0x8000U,true);
            }
        }
    }
}

const Starfox2SceneFrame& Wdc65816::starfox2_scene_frame() const noexcept {
    return impl_->scene_frame;
}

void Wdc65816::set_apu_output_ports(
    const std::array<std::uint8_t, 4>& ports) noexcept {
    impl_->apu_output_connected = true;
    if (!impl_->apu_upload_active) impl_->apu_ports = ports;
}

const SnesPpuState& Wdc65816::ppu_state() const noexcept {
    if(impl_->video_sync_polling && impl_->source_visible_ready) return *impl_->source_visible_ppu;
    return impl_->ppu;
}

const NativeModelDrawState& Wdc65816::native_model_draw() const noexcept {
    return impl_->native_model_draw;
}

void Wdc65816::set_native_model_draw(
    const NativeModelDrawState& state) noexcept {
    impl_->native_model_draw = state;
}

const std::vector<std::uint32_t>& Wdc65816::unknown_superfx_launches()
    const noexcept {
    return impl_->unknown_superfx_launches;
}

std::uint64_t Wdc65816::apu_upload_generation() const noexcept {
    return impl_->apu_upload_generation;
}

void Wdc65816::write_cgram(
    std::uint16_t first_colour,
    std::span<const std::uint16_t> colours) noexcept {
    const auto available = std::min<std::size_t>(
        colours.size(), impl_->ppu.cgram.size() - std::min<std::size_t>(
            first_colour, impl_->ppu.cgram.size()));
    std::copy_n(colours.begin(), available,
        impl_->ppu.cgram.begin() + std::min<std::size_t>(
            first_colour, impl_->ppu.cgram.size()));
}

void Wdc65816::write_vram(
    std::uint16_t byte_offset,
    std::span<const std::uint8_t> bytes) noexcept {
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        impl_->ppu.vram[static_cast<std::uint16_t>(
            byte_offset + static_cast<std::uint16_t>(index))] = bytes[index];
    }
}

void Wdc65816::upload_oam(std::uint32_t source, std::size_t length) {
    length = std::min(length, impl_->ppu.oam.size());
    for (std::size_t index = 0; index < length; ++index) {
        impl_->ppu.oam[index] = impl_->read8(source + static_cast<std::uint32_t>(index));
    }
}

void Wdc65816::begin_superfx_bitmap_frame() {
    if (impl_->bitmap1 == 0U) return;
    if (impl_->m_clrbitmaps != 0U
        && (impl_->read_superfx16(impl_->m_clrbitmaps) & 0x00ffU) == 0U) {
        return;
    }
    constexpr std::size_t bitmap_bytes = 28U * 24U * 32U;
    const auto begin = std::min<std::size_t>(
        static_cast<std::uint16_t>(impl_->bitmap1), impl_->superfx_ram.size());
    const auto length = std::min(
        bitmap_bytes, impl_->superfx_ram.size() - begin);
    std::fill_n(impl_->superfx_ram.begin() + begin, length, std::uint8_t{});
}

void Wdc65816::submit_superfx_bitmap() {
    // TRANSFER_L's FOXIRQ1/2/3 sequence. The 65C816 may draw front-end text
    // directly into BITMAP1 while translated Super FX model calls are drawn
    // by the host. Submitting that source bitmap preserves those native text
    // pixels without duplicating any model geometry.
    impl_->wram[0] = 10U;
    impl_->service_transfer();
    impl_->service_transfer();
    impl_->service_transfer();
}

void Wdc65816::set_bg1_scroll(std::int16_t x, std::int16_t y) noexcept {
    impl_->ppu.bg1_scroll_x = x;
    impl_->ppu.bg1_scroll_y = y;
}

void Wdc65816::tick_ending_video_phase() {
    impl_->tick_ending_video_phase();
}

void Wdc65816::tick_background_video_phase() {
    impl_->tick_background_video_phase();
}

std::optional<bool> Wdc65816::dialogue_speaking(bool alternate) const noexcept {
    return impl_->dialogue_speaking[alternate ? 1U : 0U];
}

void Wdc65816::refresh_background_metadata() {
    // Presentation-only reads from mapped RAM/ROM: never touch I/O, open bus,
    // scroll latches, CPU registers, or the source's raster scheduling.
    impl_->refresh_background_metadata([this](std::uint32_t address) {
        address &= 0xffffffU;
        const auto& page = impl_->pages[address >> kPageBits];
        if (!page.ptr || (address & page.io_mask) == page.io_eq)
            throw std::runtime_error("Background metadata referenced unmapped memory or I/O");
        return page.ptr[address & (kPageSize - 1U)];
    });
}

void Wdc65816::set_bg2_scroll(std::int16_t x, std::int16_t y) noexcept {
    impl_->ppu.bg2_scroll_x = x;
    impl_->ppu.bg2_scroll_y = y;
}

void Wdc65816::draw_planet_sphere(std::uint16_t sprite) {
    impl_->write_superfx16(impl_->msprite, sprite);
    impl_->draw_planet_sphere();
}

void Wdc65816::set_bg2_vertical_offsets_enabled(bool enabled) noexcept {
    impl_->ppu.bg2_vertical_offsets_enabled = enabled;
}

void Wdc65816::capture_bg2_horizontal_offsets(
    std::uint16_t source, bool enabled) noexcept {
    impl_->ppu.bg2_horizontal_offsets_enabled = enabled;
    if (!enabled) return;
    for (std::size_t line = 0; line < impl_->ppu.bg2_horizontal_offsets.size(); ++line) {
        const auto record = static_cast<std::uint16_t>(source + line * 3U);
        const auto value = static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(impl_->wram[
                static_cast<std::uint16_t>(record + 1U)])
            | (static_cast<std::uint16_t>(impl_->wram[
                   static_cast<std::uint16_t>(record + 2U)]) << 8U));
        impl_->ppu.bg2_horizontal_offsets[line] = starfox::bit_cast<std::int16_t>(value);
    }
}

std::size_t Wdc65816::call_long(
    std::uint32_t address,
    Wdc65816Registers& registers,
    std::size_t instruction_limit,
    bool service_transfer_flag) {
    return call(address, registers, instruction_limit,
        service_transfer_flag, true);
}

std::size_t Wdc65816::call_near(
    std::uint32_t address,
    Wdc65816Registers& registers,
    std::size_t instruction_limit,
    bool service_transfer_flag) {
    return call(address, registers, instruction_limit,
        service_transfer_flag, false);
}

std::size_t Wdc65816::call(
    std::uint32_t address,
    Wdc65816Registers& registers,
    std::size_t instruction_limit,
    bool service_transfer_flag,
    bool long_return) {
    STARFOX_3DS_FRAME_PHASE(cpu);
    Impl::CoverageScope coverage_scope{*impl_};
    impl_->task_active = false;
    auto& cpu = impl_->cpu;
    cpu.SetRegister("p", registers.status);
    cpu.SetRegister("a", registers.a);
    cpu.SetRegister("x", registers.x);
    cpu.SetRegister("y", registers.y);
    cpu.SetRegister("d", registers.direct);
    cpu.SetRegister("sp", registers.stack);
    cpu.SetRegister("db", registers.data_bank);
    const auto return_sentinel = long_return
        ? kReturnSentinel
        : (address & 0xff0000U) | (kReturnSentinel & 0xffffU);
    if (long_return) {
        cpu.Push(static_cast<std::uint8_t>(return_sentinel >> 16U));
    }
    cpu.Push(static_cast<std::uint16_t>((kReturnSentinel & 0xffffU) - 1U));
    cpu.SetRegister("pb", address >> 16U);
    cpu.SetRegister("pc", address);

    std::size_t instructions = 0;
    std::array<std::uint32_t, 32> recent_program_counters{};
    std::vector<std::uint32_t> crash_entry_trace;
    std::uint32_t crash_entry{};
    std::uint64_t sprite_loop_start{};
    std::size_t sprite_loop_instruction{};
    while (cpu.program_address() != return_sentinel) {
        if (impl_->service_video_irq()) continue;
        // BGS.ASM's waittrans macro waits for the NMI-side transfer engine to
        // clear TRANS_FLAG at WRAM $0000. During a bounded subroutine call no
        // concurrent SNES NMI runs, so acknowledge those requests here when
        // the caller is explicitly executing a transfer-side routine.
        if (service_transfer_flag && !impl_->video_sync_polling && impl_->wram[0] != 0U) {
            impl_->service_transfer();
        }
        if (service_transfer_flag && !impl_->video_sync_polling) impl_->service_planet_transfer();
        const auto execution_address = cpu.program_address();
        const auto execution_bank = static_cast<std::uint8_t>(
            execution_address >> 16U);
        if ((execution_address & 0xffffU) >= 0x8000U
            && execution_bank != 0x7eU && execution_bank != 0x7fU
            && !impl_->source_linear_rom_bank(execution_bank)
            && (execution_bank & 0x7fU) >= impl_->rom_bank_count) {
            std::ostringstream message;
            message << "65C816 subroutine at $" << std::hex << address
                    << " escaped into unmapped ROM at $"
                    << execution_address;
            throw Wdc65816ExecutionError{message.str(), address,
                execution_address, instructions};
        }
        if (instructions == instruction_limit) {
            std::ostringstream message;
            message << "65C816 subroutine at $" << std::hex << address
                    << " exceeded the instruction limit at $"
                    << cpu.program_address() << " (recent";
            const auto available = std::min(instructions, recent_program_counters.size());
            for (std::size_t age = available; age != 0; --age) {
                const auto index = (instructions - age) % recent_program_counters.size();
                message << " $" << recent_program_counters[index];
            }
            message << ')';
            if (crash_entry != 0U) {
                message << "; entered original crash handler at $" << crash_entry
                        << " after";
                for (const auto pc : crash_entry_trace) {
                    message << " $" << pc;
                }
            }
            throw Wdc65816ExecutionError{message.str(), address,
                cpu.program_address(), instructions};
        }
        const auto pc = cpu.program_address();
        impl_->validate_execution_policy(pc);
        if (!impl_->source_gsu && impl_->service_zero_projection(pc)) continue;
        if (crash_entry == 0U
            && (pc == 0x1fdc9dU || pc == 0x1fdcaaU || pc == 0x1fdcb7U
                || pc == 0x1fdcc4U || pc == 0x1fdcd1U)) {
            crash_entry = pc;
            const auto available = std::min(instructions, recent_program_counters.size());
            crash_entry_trace.reserve(available);
            for (std::size_t age = available; age != 0; --age) {
                const auto index = (instructions - age) % recent_program_counters.size();
                crash_entry_trace.push_back(recent_program_counters[index]);
            }
        }
        if(const auto steps=impl_->native_strat_step(pc,instruction_limit-instructions)) {
            instructions+=steps;
            continue;
        }
        if(const auto steps=impl_->native_collision_step(pc,instruction_limit-instructions)) {
            instructions+=steps;
            continue;
        }
        if(pc==0x02d7af || pc==0x02d7e7 || pc==0x22985f || pc==0x229897) {
            if(const auto steps=impl_->scroll_offsets(pc,instruction_limit-instructions)) {
                instructions+=steps;
                continue;
            }
        }
        if(pc==0x02ed9d || pc==0x02edaf || pc==0x02f774 || pc==0x02f78e) {
            if(const auto steps=impl_->initialize_video_memory(pc,instruction_limit-instructions)) {
                instructions+=steps;
                continue;
            }
        }
        if(pc==0x1fd3b2 || pc==0x1fd3bd || pc==0x0ff611 || pc==0x0ff61c) {
            if(const auto steps=impl_->clear_object_fields(pc,instruction_limit-instructions)) {
                instructions+=steps;
                continue;
            }
        }
        if(Impl::upload_entry(pc) && !impl_->video_sync_polling) {
            if(const auto steps=impl_->transfer_audio_bytes(pc,instruction_limit-instructions,UINT64_MAX)) {
                instructions+=steps;
                continue;
            }
        }
        if(pc==0x1fdea1 || pc==0x108016) {
            if(const auto steps=impl_->install_xroutines(pc,instruction_limit-instructions)) {
                instructions+=steps;
                continue;
            }
        }
        if(!service_transfer_flag && instructions &&
            recent_program_counters[(instructions-1)%recent_program_counters.size()]==pc) {
            if(const auto steps=impl_->copy_rom_to_work_ram(pc,instruction_limit-instructions)) {
                for(std::size_t n=0;n<std::min(steps,recent_program_counters.size());++n)
                    recent_program_counters[(instructions+n)%recent_program_counters.size()]=pc;
                instructions+=steps;
                continue;
            }
        }
        if(pc==0x03d28eU || pc==0x0dc620U) {
            if(const auto steps=impl_->reset_unused_sprites(pc,instruction_limit-instructions)) {
                instructions+=steps;
                continue;
            }
        }
        // CLEARSPRITES_L (Original CONTINUE.ASM, EX GSTRATS2.ASM). Translate the
        // descending STZ spriteblk,X / DEX / BPL loop into a native clear.
        // Retain its first iteration to sample the mapped bus cost and its
        // final iteration for the CPU's exact exit flags and program counter.
        if((pc==0x03df40U || pc==0x0cbd17U) && !impl_->video_sync_polling &&
            cpu.breakpoints.empty() && (cpu.GetStatusRegister()&0x30U)==0x20U &&
            cpu.cpu_state.data_segment_base==0 && impl_->read8(pc)==0x9e &&
            impl_->read8(pc+3)==0xca && impl_->read8(pc+4)==0x10 && impl_->read8(pc+5)==0xfa) {
            const unsigned base=impl_->read8(pc+1)|(unsigned(impl_->read8(pc+2))<<8);
            const unsigned count=cpu.x();
            if(count==544) {
                sprite_loop_start=cpu.cpu_state.cycle;
                sprite_loop_instruction=instructions;
            } else if(count==543 && instructions==sprite_loop_instruction+3 && sprite_loop_start &&
                base==(pc==0x03df40U?0x12ecU:0x154fU) && instruction_limit-instructions>=count*3 &&
                !cpu.cpu_state.pending_interrupts.load(std::memory_order_relaxed)) {
                std::fill_n(impl_->wram.begin()+base+1,count,std::uint8_t{});
                cpu.cpu_state.regs.x.u16=0;
                cpu.cpu_state.cycle+=(cpu.cpu_state.cycle-sprite_loop_start)*count;
                cpu.num_emulated_instructions+=count*3;
                instructions+=count*3;
                continue;
            }
        }
        if(const auto steps=impl_->translated_block(pc,instructions,instruction_limit,
            return_sentinel,{},0,recent_program_counters,service_transfer_flag && !impl_->video_sync_polling)) {
            instructions+=steps;
            continue;
        }
        recent_program_counters[instructions % recent_program_counters.size()]
            = pc;
        impl_->owned_step(pc);
        ++instructions;
    }

    registers.a = cpu.a();
    registers.x = cpu.x();
    registers.y = cpu.y();
    registers.direct = cpu.cpu_state.regs.d.u16;
    registers.stack = cpu.cpu_state.regs.sp.u16;
    registers.data_bank = static_cast<std::uint8_t>(cpu.cpu_state.data_segment_base >> 16U);
    registers.status = cpu.GetStatusRegister();
    return instructions;
}

Wdc65816TaskResult Wdc65816::begin_long_task(
    std::uint32_t address,
    Wdc65816Registers& registers,
    std::span<const std::uint32_t> stop_addresses,
    std::size_t instruction_limit,
    bool service_transfer_flag) {
    auto& cpu = impl_->cpu;
    impl_->task_active = true;
    impl_->task_entry = address;
    impl_->task_return_sentinel = kReturnSentinel;
    cpu.SetRegister("p", registers.status);
    cpu.SetRegister("a", registers.a);
    cpu.SetRegister("x", registers.x);
    cpu.SetRegister("y", registers.y);
    cpu.SetRegister("d", registers.direct);
    cpu.SetRegister("sp", registers.stack);
    cpu.SetRegister("db", registers.data_bank);
    cpu.Push(static_cast<std::uint8_t>(kReturnSentinel >> 16U));
    cpu.Push(static_cast<std::uint16_t>((kReturnSentinel & 0xffffU) - 1U));
    cpu.SetRegister("pb", address >> 16U);
    cpu.SetRegister("pc", address);
    return run_task(registers, stop_addresses, instruction_limit,
        service_transfer_flag);
}

Wdc65816TaskResult Wdc65816::begin_near_task(
    std::uint32_t address,
    Wdc65816Registers& registers,
    std::span<const std::uint32_t> stop_addresses,
    std::size_t instruction_limit,
    bool service_transfer_flag) {
    auto& cpu = impl_->cpu;
    impl_->task_active = true;
    impl_->task_entry = address;
    impl_->task_return_sentinel =
        (address & 0xff0000U) | (kReturnSentinel & 0xffffU);
    cpu.SetRegister("p", registers.status);
    cpu.SetRegister("a", registers.a);
    cpu.SetRegister("x", registers.x);
    cpu.SetRegister("y", registers.y);
    cpu.SetRegister("d", registers.direct);
    cpu.SetRegister("sp", registers.stack);
    cpu.SetRegister("db", registers.data_bank);
    cpu.Push(static_cast<std::uint16_t>(
        (impl_->task_return_sentinel & 0xffffU) - 1U));
    cpu.SetRegister("pb", address >> 16U);
    cpu.SetRegister("pc", address);
    return run_task(registers, stop_addresses, instruction_limit,
        service_transfer_flag);
}

Wdc65816TaskResult Wdc65816::resume_task(
    Wdc65816Registers& registers,
    std::span<const std::uint32_t> stop_addresses,
    std::size_t instruction_limit,
    bool service_transfer_flag) {
    if (!impl_->task_active) {
        throw std::logic_error{"no active 65C816 task to resume"};
    }
    return run_task(registers, stop_addresses, instruction_limit,
        service_transfer_flag);
}

Wdc65816TaskResult Wdc65816::run_task(
    Wdc65816Registers& registers,
    std::span<const std::uint32_t> stop_addresses,
    std::size_t instruction_limit,
    bool service_transfer_flag) {
    STARFOX_3DS_FRAME_PHASE(cpu);
    Impl::CoverageScope coverage_scope{*impl_};
    auto& cpu = impl_->cpu;
    Wdc65816TaskResult result;
    const auto slice_start=cpu.cpu_state.cycle;
    std::uint64_t wait_start{};
    std::size_t wait_instruction{};
    std::array<std::uint32_t, 32> recent_program_counters{};
    bool executed_instruction = false;
    while (true) {
        if (impl_->service_video_irq()) continue;
        const auto pc = cpu.program_address();
        impl_->validate_execution_policy(pc);
        if(executed_instruction && impl_->source_slice_cycles
            && cpu.cpu_state.cycle-slice_start>=impl_->source_slice_cycles) {
            result.stop_address=pc;
            break;
        }
        if (!impl_->source_gsu && impl_->service_zero_projection(pc)) continue;
        if (pc == impl_->task_return_sentinel) {
            impl_->task_active = false;
            result.returned = true;
            break;
        }
        if (executed_instruction
            && std::find(stop_addresses.begin(), stop_addresses.end(), pc)
                != stop_addresses.end()) {
            result.stop_address = pc;
            break;
        }
        if (service_transfer_flag && !impl_->video_sync_polling && impl_->wram[0] != 0U) {
            impl_->service_transfer();
        }
        if (service_transfer_flag && !impl_->video_sync_polling) impl_->service_planet_transfer();
        const auto execution_bank = static_cast<std::uint8_t>(pc >> 16U);
        if ((pc & 0xffffU) >= 0x8000U
            && execution_bank != 0x7eU && execution_bank != 0x7fU
            && !impl_->source_linear_rom_bank(execution_bank)
            && (execution_bank & 0x7fU) >= impl_->rom_bank_count) {
            std::ostringstream message;
            message << "65C816 task at $" << std::hex << impl_->task_entry
                    << " escaped into unmapped ROM at $" << pc;
            impl_->task_active = false;
            throw Wdc65816ExecutionError{message.str(), impl_->task_entry,
                pc, result.instructions};
        }
        if (result.instructions == instruction_limit) {
            std::ostringstream message;
            message << "65C816 task at $" << std::hex << impl_->task_entry
                    << " exceeded the instruction limit at $" << pc
                    << " (P=$" << static_cast<unsigned>(cpu.GetStatusRegister())
                    << " D=$" << cpu.cpu_state.regs.d.u16
                    << " A=$" << cpu.a() << " X=$" << cpu.x()
                    << " Y=$" << cpu.y() << " DB=$" << (cpu.cpu_state.data_segment_base>>16U)
                    << " SP=$" << cpu.cpu_state.regs.sp.u16
                    << " [$84]=$" << static_cast<unsigned>(
                        impl_->wram[static_cast<std::uint16_t>(
                            cpu.cpu_state.regs.d.u16 + 0x84U)])
                    << " [$86]=$" << static_cast<unsigned>(
                        impl_->wram[static_cast<std::uint16_t>(
                            cpu.cpu_state.regs.d.u16 + 0x86U)])
                    << " recent";
            const auto available = std::min(
                result.instructions, recent_program_counters.size());
            for (std::size_t age = available; age != 0; --age) {
                const auto index = (result.instructions - age)
                    % recent_program_counters.size();
                message << " $" << recent_program_counters[index];
            }
            message << ')';
            impl_->task_active = false;
            throw Wdc65816ExecutionError{message.str(), impl_->task_entry,
                pc, result.instructions};
        }
        if(impl_->video_sync_polling && impl_->source_slice_cycles) {
            if(const auto steps=impl_->native_sf2_step(pc,slice_start,
                instruction_limit-result.instructions,stop_addresses)) {
                result.instructions+=steps;
                executed_instruction=true;
                continue;
            }
        }
        if(Impl::upload_entry(pc) && impl_->video_sync_polling && impl_->source_slice_cycles &&
            std::none_of(stop_addresses.begin(),stop_addresses.end(),[&](auto at){
                return (at>=pc && at<pc+32) || (pc==0x03e3f5 && at>=0x03e45b && at<=0x03e465);
            })) {
            const auto boundary=std::min<std::uint64_t>({impl_->next_video_irq,
                impl_->source_next_scanline*228U,slice_start+impl_->source_slice_cycles});
            if(const auto steps=impl_->transfer_audio_bytes(pc,instruction_limit-result.instructions,boundary)) {
                result.instructions+=steps;
                executed_instruction=true;
                continue;
            }
        }
        if((pc==0x7f7e75 || pc==0x7f7e87 || pc==0x7f7e9c || pc==0x7f7eac) && impl_->source_slice_cycles && impl_->video_sync_polling) {
            if(const auto steps=impl_->prepare_path_command(pc,slice_start,
                instruction_limit-result.instructions,stop_addresses)) {
                result.instructions+=steps;
                executed_instruction=true;
                continue;
            }
        }
        if(pc==0x7f744b && impl_->source_slice_cycles && impl_->video_sync_polling &&
            std::none_of(stop_addresses.begin(),stop_addresses.end(),
                [](auto address){return address>=0x7f744b && address<0x7f7453;})) {
            if(const auto steps=impl_->fill_horizontal_scroll(slice_start,instruction_limit-result.instructions)) {
                result.instructions+=steps;
                executed_instruction=true;
                continue;
            }
        }
        // SF2 INTRO.ASM .GAMELOOP: waittrans polls the direct-page
        // transfer flag (LDA $00 / BNE -4). After one taken iteration the
        // register state is invariant until an IRQ or scanline event. Advance
        // only whole iterations, preserving the measured bus-cycle cost.
        if(pc==0x03be96U && impl_->source_slice_cycles && impl_->video_sync_polling
            && cpu.breakpoints.empty() && !cpu.cpu_state.regs.d.u16
            && (cpu.GetStatusRegister()&0x20) && impl_->wram[0]
            && impl_->read8(pc)==0xa5 && !impl_->read8(pc+1)
            && impl_->read8(pc+2)==0xd0 && impl_->read8(pc+3)==0xfc
            && std::find(stop_addresses.begin(),stop_addresses.end(),pc+2)==stop_addresses.end()) {
            const auto now=cpu.cpu_state.cycle;
            if(wait_start && result.instructions==wait_instruction+2 &&
               recent_program_counters[(result.instructions-1)%recent_program_counters.size()]==pc+2 &&
               now>wait_start && !cpu.cpu_state.pending_interrupts.load(std::memory_order_relaxed)) {
                const auto period=now-wait_start;
                const auto boundary=std::min<std::uint64_t>({impl_->next_video_irq,
                    impl_->source_next_scanline*228U,slice_start+impl_->source_slice_cycles});
                if(boundary>now) {
                    const auto loops=std::min<std::uint64_t>((boundary-now)/period,
                        (instruction_limit-result.instructions)/2);
                    if(loops) {
                        cpu.cpu_state.cycle+=loops*period;
                        cpu.num_emulated_instructions+=2*loops;
                        result.instructions+=2*loops;
                        wait_start=0;
                        continue;
                    }
                }
            }
            wait_start=now;
            wait_instruction=result.instructions;
        }
        if(const auto steps=impl_->translated_block(pc,result.instructions,instruction_limit,
            impl_->task_return_sentinel,stop_addresses,slice_start,recent_program_counters,
            service_transfer_flag && !impl_->video_sync_polling)) {
            result.instructions+=steps;
            executed_instruction=true;
            continue;
        }
        recent_program_counters[
            result.instructions % recent_program_counters.size()] = pc;
        impl_->owned_step(pc);
        ++result.instructions;
        executed_instruction = true;
    }

    registers.a = cpu.a();
    registers.x = cpu.x();
    registers.y = cpu.y();
    registers.direct = cpu.cpu_state.regs.d.u16;
    registers.stack = cpu.cpu_state.regs.sp.u16;
    registers.data_bank = static_cast<std::uint8_t>(
        cpu.cpu_state.data_segment_base >> 16U);
    registers.status = cpu.GetStatusRegister();
    return result;
}

} // namespace starfox::simulation
