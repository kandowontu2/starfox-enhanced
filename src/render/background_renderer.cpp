#include "starfox/render/background_renderer.hpp"
#include "tilemap_coordinates.hpp"
#include "starfox/render/tunnel_margin.hpp"
#include "starfox/render/row_workers.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace starfox::render {
namespace {

using detail::wrap_tilemap_coordinate;

int source_scroll(const simulation::SnesPpuState& ppu,unsigned index,int row,int fallback) noexcept {
    return ppu.source_scroll_enabled ? ppu.source_scroll[index][std::clamp(row,0,223)] : fallback;
}

// Row-band approach suggested by mtoensing/sternenfuchs (issue #13).
// Each participant keeps its own decoder caches across claimed bands. The
// counter balances detailed ground rows against inexpensive sky rows without
// allocating a job or creating a thread for each band.
struct BackgroundBands {
    std::atomic<std::uint32_t>* next{};
    std::uint32_t rows{};
    std::uint32_t step{8U};
    bool pending{true};
    bool claim(std::uint32_t& first,std::uint32_t& last) noexcept {
        if(!next) {
            if(!pending) return false;
            pending=false;first=0;last=rows;return true;
        }
        first=next->fetch_add(step,std::memory_order_relaxed);
        last=std::min(rows,first+step);
        return first<rows;
    }
};
template<class Body> void background_bands(RowWorkers* workers,
    std::uint32_t rows,bool parallel,const Body& body,std::uint32_t step=8U) {
#if defined(STARFOX_SCENE_SOURCE_ONLY)
    // The standalone cartridge rasterizer has no desktop worker pool.
    (void)workers;
    (void)parallel;
    body(BackgroundBands{nullptr,rows,step});
#else
    if(!parallel || !workers || workers->worker_count()==1U) {
        body(BackgroundBands{nullptr,rows,step});return;
    }
    std::atomic<std::uint32_t> next{};
    workers->parallel_rows(rows,[&](std::uint32_t,std::uint32_t) {
        body(BackgroundBands{&next,rows,step});
    });
#endif
}

std::uint16_t vram_word(
    const simulation::SnesPpuState& ppu, std::uint32_t word_address) noexcept {
    const auto offset = (word_address & 0x7fffU) * 2U;
    return static_cast<std::uint16_t>(ppu.vram[offset])
        | (static_cast<std::uint16_t>(ppu.vram[offset + 1U]) << 8U);
}

std::uint8_t tile_pixel_4bpp(
    const simulation::SnesPpuState& ppu,
    std::uint16_t character_base,
    std::uint16_t tile,
    std::uint32_t x,
    std::uint32_t y) noexcept {
    if ((tile & 0x4000U) != 0U) x = 7U - x;
    if ((tile & 0x8000U) != 0U) y = 7U - y;
    const auto tile_number = static_cast<std::uint32_t>(tile & 0x03ffU);
    const auto base = (static_cast<std::uint32_t>(character_base) * 2U
        + tile_number * 32U + y * 2U) & 0xffffU;
    const auto plane01 = static_cast<std::uint16_t>(ppu.vram[base])
        | (static_cast<std::uint16_t>(ppu.vram[(base + 1U) & 0xffffU]) << 8U);
    const auto plane23 = static_cast<std::uint16_t>(ppu.vram[(base + 16U) & 0xffffU])
        | (static_cast<std::uint16_t>(ppu.vram[(base + 17U) & 0xffffU]) << 8U);
    const auto mask = static_cast<std::uint8_t>(0x80U >> x);
    return static_cast<std::uint8_t>(
        ((plane01 & mask) != 0U ? 1U : 0U)
        | ((plane01 & (static_cast<std::uint16_t>(mask) << 8U)) != 0U ? 2U : 0U)
        | ((plane23 & mask) != 0U ? 4U : 0U)
        | ((plane23 & (static_cast<std::uint16_t>(mask) << 8U)) != 0U ? 8U : 0U));
}

std::uint8_t tile_pixel_2bpp(
    const simulation::SnesPpuState& ppu,
    std::uint16_t character_base,
    std::uint16_t tile,
    std::uint32_t x,
    std::uint32_t y) noexcept {
    if ((tile & 0x4000U) != 0U) x = 7U - x;
    if ((tile & 0x8000U) != 0U) y = 7U - y;
    const auto tile_number = static_cast<std::uint32_t>(tile & 0x03ffU);
    const auto base = (static_cast<std::uint32_t>(character_base) * 2U
        + tile_number * 16U + y * 2U) & 0xffffU;
    const auto planes = static_cast<std::uint16_t>(ppu.vram[base])
        | (static_cast<std::uint16_t>(ppu.vram[(base + 1U) & 0xffffU]) << 8U);
    const auto mask = static_cast<std::uint8_t>(0x80U >> x);
    return static_cast<std::uint8_t>(
        ((planes & mask) != 0U ? 1U : 0U)
        | ((planes & (static_cast<std::uint16_t>(mask) << 8U)) != 0U ? 2U : 0U));
}

std::uint8_t tile_pixel_8bpp(
    const simulation::SnesPpuState& ppu,
    std::uint16_t character_base,
    std::uint16_t tile,
    std::uint32_t x,
    std::uint32_t y) noexcept {
    if ((tile & 0x4000U) != 0U) x = 7U - x;
    if ((tile & 0x8000U) != 0U) y = 7U - y;
    const auto tile_number = static_cast<std::uint32_t>(tile & 0x03ffU);
    const auto base = (static_cast<std::uint32_t>(character_base) * 2U
        + tile_number * 64U + y * 2U) & 0xffffU;
    const auto mask = static_cast<std::uint8_t>(0x80U >> x);
    std::uint8_t colour{};
    for (std::uint32_t pair = 0; pair < 4U; ++pair) {
        const auto pair_base = (base + pair * 16U) & 0xffffU;
        if ((ppu.vram[pair_base] & mask) != 0U) {
            colour = static_cast<std::uint8_t>(colour | (1U << (pair * 2U)));
        }
        if ((ppu.vram[(pair_base + 1U) & 0xffffU] & mask) != 0U) {
            colour = static_cast<std::uint8_t>(colour | (2U << (pair * 2U)));
        }
    }
    return colour;
}

bool selected_priority(std::uint16_t tile, TilePriorityPass pass) noexcept {
    if (pass == TilePriorityPass::all) return true;
    const auto high = (tile & 0x2000U) != 0U;
    return high == (pass == TilePriorityPass::high);
}

struct TileSample {
    std::uint16_t tile{};
    std::uint32_t x{};
    std::uint32_t y{};
};

TileSample tile_sample(std::uint16_t tile, std::int32_t source_x,
    std::int32_t source_y, bool tile_size_16) noexcept {
    if (!tile_size_16) {
        return {tile, static_cast<std::uint32_t>(source_x) & 7U,
            static_cast<std::uint32_t>(source_y) & 7U};
    }
    auto x = static_cast<std::uint32_t>(source_x) & 15U;
    auto y = static_cast<std::uint32_t>(source_y) & 15U;
    if ((tile & 0x4000U) != 0U) x = 15U - x;
    if ((tile & 0x8000U) != 0U) y = 15U - y;
    // A 16x16 SNES character is four ordinary 8x8 characters. Horizontal
    // neighbours are consecutive; the lower pair starts 16 characters later.
    const auto character = static_cast<std::uint16_t>((tile & 0x03ffU)
        + (x >= 8U ? 1U : 0U) + (y >= 8U ? 16U : 0U));
    return {static_cast<std::uint16_t>((tile & 0x3c00U)
                | (character & 0x03ffU)),
        x & 7U, y & 7U};
}

std::int32_t mosaic_coordinate(
    std::int32_t coordinate,
    std::uint8_t mosaic,
    std::uint8_t layer_mask) noexcept {
    if ((mosaic & layer_mask) == 0U) return coordinate;
    const auto size = static_cast<std::int32_t>((mosaic >> 4U) + 1U);
    auto remainder = coordinate % size;
    if (remainder < 0) remainder += size;
    return coordinate - remainder;
}

template<unsigned bits>
std::array<std::uint8_t, 16> decoded_tile_row(
    const simulation::SnesPpuState& ppu, std::uint16_t character_base,
    std::uint16_t tile, std::int32_t source_y, bool large) noexcept {
    std::array<std::uint8_t, 16> result{};
    const unsigned edge = large ? 16U : 8U;
    const unsigned palette = bits == 8U ? 0U : ((tile >> 10U) & 7U) * (1U << bits);
    for (unsigned column = 0; column < edge; column += 8U) {
        const auto sample = tile_sample(tile, int(column), source_y, large);
        const unsigned y = sample.tile & 0x8000U ? 7U - sample.y : sample.y;
        const unsigned base = (unsigned(character_base) * 2U
            + unsigned(sample.tile & 1023U) * bits * 8U + y * 2U) & 65535U;
        std::array<std::uint8_t, bits> planes{};
        for (unsigned plane = 0; plane < bits; ++plane)
            planes[plane] = ppu.vram[(base + (plane / 2U) * 16U + (plane & 1U)) & 65535U];
        for (unsigned x = 0; x < 8; ++x) {
            const unsigned mask = tile & 0x4000U ? 1U << x : 128U >> x;
            unsigned ink = unsigned((planes[0] & mask) != 0U)
                | (unsigned((planes[1] & mask) != 0U) << 1U);
            if constexpr (bits >= 4U) ink |= (unsigned((planes[2] & mask) != 0U) << 2U)
                | (unsigned((planes[3] & mask) != 0U) << 3U);
            if constexpr (bits == 8U) ink |= (unsigned((planes[4] & mask) != 0U) << 4U)
                | (unsigned((planes[5] & mask) != 0U) << 5U)
                | (unsigned((planes[6] & mask) != 0U) << 6U)
                | (unsigned((planes[7] & mask) != 0U) << 7U);
            result[column + x] = ink ? std::uint8_t(palette + ink) : 0;
        }
    }
    return result;
}

// Ordinary rows keep one tilemap word, priority, palette and set of bitplanes
// for all 8/16 texels. Mosaic, unique artwork, rolled offsets and tunnel edge
// clamping retain their existing coordinate-aware path below.
template<unsigned bits>
void draw_tile_scanline(const simulation::SnesPpuState& ppu, Framebuffer& target,
    TilePriorityPass priority, std::uint16_t screen_base, std::uint16_t character_base,
    unsigned pages_wide, bool large, int width_pixels, int source_y, int scroll_x,
    int origin, unsigned first_x, unsigned final_x, unsigned screen_y,
    bool transparent_black = false) noexcept {
    const unsigned shift = large ? 4U : 3U, edge = 1U << shift;
    const unsigned tile_y = unsigned(source_y) >> shift;
    for (unsigned x = first_x; x < final_x;) {
        const auto source_x = wrap_tilemap_coordinate(int(x) - origin + scroll_x, width_pixels);
        const unsigned tile_x = unsigned(source_x) >> shift;
        const unsigned entry = ((tile_x >> 5U) + (tile_y >> 5U) * pages_wide) * 1024U
            + (tile_y & 31U) * 32U + (tile_x & 31U);
        const unsigned inset = unsigned(source_x) & (edge - 1U);
        const unsigned count = std::min(edge - inset, final_x - x);
        const auto tile = vram_word(ppu, unsigned(screen_base) + entry);
        if (selected_priority(tile, priority)) {
            auto row = decoded_tile_row<bits>(ppu, character_base, tile, source_y, large);
            if (transparent_black) for (auto& ink : row)
                if ((ppu.cgram[ink] & 32767U) == 0U) ink = 0;
            target.set_indexed_row(int(x), int(screen_y), std::span(row).subspan(inset, count));
        }
        x += count;
    }
}

// Mode 2 obtains each eight-pixel column's scroll from BG3. SF2 swaps
// the bitmap and scenery planes, so its intro nebula needs these offsets
// on BG1 as well as on BG2. Source HDMA also changes the BG3 table row.
void draw_source_mode2(const simulation::SnesPpuState& ppu, Framebuffer& target,
    unsigned layer, TilePriorityPass priority, int origin, bool extend,
    unsigned inset, bool transparent_black,std::span<const std::uint16_t> vertical_offsets={},
    std::span<const std::uint16_t> horizontal_offsets={}) noexcept {
    const bool second = layer == 1U;
    const auto size = second ? ppu.bg2_screen_size : ppu.bg1_screen_size;
    const bool large = second ? ppu.bg2_tile_size_16 : ppu.bg1_tile_size_16;
    const unsigned shift = large ? 4U : 3U;
    const int width = int((size & 1U ? 64U : 32U) << shift);
    const int height = int((size & 2U ? 64U : 32U) << shift);
    const auto screen = second ? ppu.bg2_screen_base : ppu.bg1_screen_base;
    const auto characters = second ? ppu.bg2_character_base : ppu.bg1_character_base;
    const unsigned pages = size & 1U ? 2U : 1U;
    const unsigned opt_shift = ppu.bg3_tile_size_16 ? 4U : 3U;
    const int opt_width = int((ppu.bg3_screen_size & 1U ? 64U : 32U) << opt_shift);
    const int opt_height = int((ppu.bg3_screen_size & 2U ? 64U : 32U) << opt_shift);
    const unsigned opt_pages = ppu.bg3_screen_size & 1U ? 2U : 1U;
    const unsigned enable = 0x2000U << layer;
    const int first = extend ? 0 : std::max(0, origin + int(std::min(inset, 128U)));
    const int final = extend ? int(target.width())
        : std::min(int(target.width()), origin + 256 - int(std::min(inset, 128U)));
    const auto offset_word = [&](int x, int y,unsigned axis) {
        const unsigned tx = unsigned(wrap_tilemap_coordinate(x, opt_width)) >> opt_shift;
        const unsigned ty = unsigned(wrap_tilemap_coordinate(y, opt_height)) >> opt_shift;
        const auto slot=((tx >> 5U) + (ty >> 5U) * opt_pages) * 1024U
            + (ty & 31U) * 32U + (tx & 31U);
        if(axis && slot<vertical_offsets.size())return vertical_offsets[slot];
        if(!axis && slot<horizontal_offsets.size())return horizontal_offsets[slot];
        return vram_word(ppu,ppu.bg3_screen_base+slot);
    };
    for (unsigned y = 0; y < target.height(); ++y) {
        const int scroll_x = source_scroll(ppu, layer * 2U, int(y), second ? ppu.bg2_scroll_x : ppu.bg1_scroll_x);
        const int scroll_y = source_scroll(ppu, layer * 2U + 1U, int(y), second ? ppu.bg2_scroll_y : ppu.bg1_scroll_y);
        const int opt_x = source_scroll(ppu, 4U, int(y), ppu.bg3_scroll_x);
        const int opt_y = source_scroll(ppu, 5U, int(y), ppu.bg3_scroll_y);
        const int sample_y = mosaic_coordinate(int(y), ppu.mosaic, std::uint8_t(1U << layer));
        struct OffsetLine { double intercept{}, slope{}; unsigned count{}; } fitted[2];
        if (extend) for (unsigned axis = 0; axis < 2; ++axis) {
            double sum_x{}, sum_y{}, sum_xx{}, sum_xy{};
            int previous{}, unwrapped{};
            for (unsigned column = 0; column < 31; ++column) {
                const auto value = offset_word(opt_x + int(column * 8), opt_y + int(axis * 8),axis);
                if (!(value & enable)) continue;
                const int raw = value & 1023U;
                int delta = (raw - previous) & 1023;
                if (delta > 511) delta -= 1024;
                unwrapped = fitted[axis].count ? unwrapped + delta : raw;
                previous = raw;
                const double cx = column, cy = unwrapped;
                sum_x += cx; sum_y += cy; sum_xx += cx * cx; sum_xy += cx * cy;
                ++fitted[axis].count;
            }
            const double count = fitted[axis].count, denominator = count * sum_xx - sum_x * sum_x;
            if (count) {
                fitted[axis].slope = denominator ? (count * sum_xy - sum_x * sum_y) / denominator : 0;
                fitted[axis].intercept = (sum_y - fitted[axis].slope * sum_x) / count;
            }
        }
        const auto offset = [&](int column, unsigned axis) {
            if (!extend || (column >= 0 && column <= 240)) {
                const auto word=unsigned(offset_word(opt_x + column, opt_y + int(axis * 8),axis));
                // The first offset is disabled underneath SF2's left guard.
                // Continue the other 30 enabled columns through that gap.
                if (!extend || column!=0 || (word&enable) || fitted[axis].count!=30)
                    return word;
            }
            const auto& fit = fitted[axis];
            return fit.count ? enable | (unsigned(int(std::lround(fit.intercept
                + fit.slope * (double(column) / 8.0)))) & 1023U) : 0U;
        };
        for (int x = first; x < final;) {
            const int logical_x = mosaic_coordinate(x - origin, ppu.mosaic, std::uint8_t(1U << layer));
            int horizontal = scroll_x, vertical = scroll_y;
            // The first partially visible tile has no preceding BG3 fetch.
            if (extend || logical_x >= 8 - (scroll_x & 7) || logical_x < 0) {
                const int column = ((logical_x + (scroll_x & 7)) & ~7) - 8;
                const auto h = offset(column, 0), v = offset(column, 1);
                if (h & enable) horizontal = (h & (horizontal_offsets.empty()?0x03f8U:0x03ffU)) + (scroll_x & 7);
                if (v & enable) vertical = (v & 0x03ffU) + 1;
            }
            const int sy = wrap_tilemap_coordinate(sample_y + vertical, height);
            if (!(ppu.mosaic & (1U << layer))) {
                // BG3 supplies a single offset pair until the next fetch
                // boundary, even in the negative-X widescreen margin. The
                // shifted source tile can change sooner (interpolated low
                // bits), so let draw_tile_scanline split it independently.
                const int remaining = 8 - ((logical_x + (scroll_x & 7)) & 7);
                const int next = std::min(final, x + remaining);
                draw_tile_scanline<4>(ppu, target, priority, screen, characters, pages,
                    large, width, sy, horizontal, origin, unsigned(x), unsigned(next), y,
                    transparent_black);
                x = next;
                continue;
            }
            const int destination = x++;
            const int sx = wrap_tilemap_coordinate(logical_x + horizontal, width);
            const unsigned tx = unsigned(sx) >> shift, ty = unsigned(sy) >> shift;
            const auto tile = vram_word(ppu, screen + ((tx >> 5U) + (ty >> 5U) * pages) * 1024U
                + (ty & 31U) * 32U + (tx & 31U));
            if (!selected_priority(tile, priority)) continue;
            const auto sample = tile_sample(tile, sx, sy, large);
            const auto ink = tile_pixel_4bpp(ppu, characters, sample.tile, sample.x, sample.y);
            const auto colour = std::uint8_t(((tile >> 10U) & 7U) * 16U + ink);
            if (ink && !(transparent_black && !(ppu.cgram[colour] & 32767U)))
                target.set(destination, int(y), colour);
        }
    }
}

} // namespace

void draw_mode2_scenery(const simulation::SnesPpuState& ppu,Framebuffer& target,unsigned layer,
    TilePriorityPass priority,int origin,bool extend,std::span<const std::uint16_t> vertical_offsets) noexcept {
    draw_source_mode2(ppu,target,layer,priority,origin,extend,0,false,vertical_offsets);
}

void draw_mode2_scenery(const simulation::SnesPpuState& ppu,Framebuffer& target,unsigned layer,
    TilePriorityPass priority,int origin,bool extend,std::span<const std::uint16_t> vertical_offsets,
    std::span<const std::uint16_t> horizontal_offsets) noexcept {
    draw_source_mode2(ppu,target,layer,priority,origin,extend,0,false,vertical_offsets,horizontal_offsets);
}

std::uint8_t tunnel_border_index(const simulation::SnesPpuState& ppu,
    unsigned screen_y,unsigned screen_x) noexcept {
    const unsigned row=std::min(screen_y,223U);
    const unsigned width=(ppu.bg2_screen_size&1U)?64U:32U;
    const unsigned height=(ppu.bg2_screen_size&2U)?64U:32U;
    const unsigned edge=ppu.bg2_tile_size_16?16U:8U;
    const unsigned x=(screen_x+unsigned(ppu.bg2_horizontal_offsets_enabled
        ?ppu.bg2_horizontal_offsets[row]:ppu.bg2_scroll_x))&(width*edge-1);
    const unsigned y=(row+unsigned(ppu.bg2_scanline_scroll_enabled
        ?ppu.bg2_scanline_scroll_y[row]:ppu.bg2_scroll_y))&(height*edge-1);
    const unsigned tx=x/edge,ty=y/edge;
    const unsigned entry=((ty/32)*(width/32)+tx/32)*1024+(ty%32)*32+tx%32;
    const auto tile=vram_word(ppu,ppu.bg2_screen_base+entry);
    const auto sample=tile_sample(tile,int(x),int(y),ppu.bg2_tile_size_16);
    const auto ink=tile_pixel_4bpp(ppu,ppu.bg2_character_base,sample.tile,sample.x,sample.y);
    if(ink) return std::uint8_t(((tile>>10)&7U)*16+ink);
    unsigned darkest=std::numeric_limits<unsigned>::max();
    std::uint8_t result=0;
    for(unsigned i=0;i<256;++i) {
        const auto c=ppu.cgram[i];
        const unsigned luma=77U*(c&31U)+150U*((c>>5)&31U)+29U*((c>>10)&31U);
        if(luma<darkest) {darkest=luma;result=std::uint8_t(i);}
    }
    return result;
}

std::uint8_t mode1_layer_index(const simulation::SnesPpuState& ppu,unsigned layer,
    unsigned screen_x,unsigned screen_y) noexcept {
    if(layer!=2U && layer!=3U) return 0;
    const bool bg3=layer==3U;
    if(!(ppu.main_screen&(bg3?4U:2U))) return 0;
    const auto size=bg3?ppu.bg3_screen_size:ppu.bg2_screen_size;
    const bool large=bg3?ppu.bg3_tile_size_16:ppu.bg2_tile_size_16;
    const unsigned width=(size&1U)?64U:32U,height=(size&2U)?64U:32U,edge=large?16U:8U;
    const unsigned x=(screen_x+unsigned(bg3?ppu.bg3_scroll_x:ppu.bg2_scroll_x))&(width*edge-1);
    const unsigned y=(screen_y+unsigned(bg3?ppu.bg3_scroll_y:ppu.bg2_scroll_y))&(height*edge-1);
    const unsigned tx=x/edge,ty=y/edge;
    const unsigned entry=((ty/32)*(width/32)+tx/32)*1024+(ty%32)*32+tx%32;
    const auto tile=vram_word(ppu,unsigned(bg3?ppu.bg3_screen_base:ppu.bg2_screen_base)+entry);
    const auto sample=tile_sample(tile,int(x),int(y),large);
    if(bg3) {
        const auto ink=tile_pixel_2bpp(ppu,ppu.bg3_character_base,sample.tile,sample.x,sample.y);
        return ink?std::uint8_t(((tile>>10)&7U)*4U+ink):std::uint8_t(0);
    }
    const auto ink=tile_pixel_4bpp(ppu,ppu.bg2_character_base,sample.tile,sample.x,sample.y);
    return ink?std::uint8_t(((tile>>10)&7U)*16U+ink):std::uint8_t(0);
}

std::uint8_t tunnel_wall_index(const simulation::SnesPpuState& ppu) noexcept {
    return tunnel_border_index(ppu,112,0);
}

void BackgroundRenderer::draw_bg1(
    const simulation::SnesPpuState& ppu,
    Framebuffer& target,
    TilePriorityPass priority,
    std::int32_t horizontal_origin,
    bool extend_horizontal,
    std::uint32_t horizontal_inset,
    bool transparent_cgram_black,
    bool mosaic_staging_inset,
    bool text_outline) const noexcept {
    if ((ppu.main_screen & 0x01U) == 0U
        || (ppu.background_mode != 1U && ppu.background_mode != 2U
            && ppu.background_mode != 3U)) return;
    if (ppu.source_scroll_enabled && ppu.background_mode == 2U) {
        draw_source_mode2(ppu, target, 0U, priority, horizontal_origin,
            extend_horizontal, horizontal_inset, transparent_cgram_black);
        return;
    }
    const auto width_tiles = (ppu.bg1_screen_size & 1U) != 0U ? 64U : 32U;
    const auto height_tiles = (ppu.bg1_screen_size & 2U) != 0U ? 64U : 32U;
    const auto pages_wide = width_tiles / 32U;
    const auto tile_shift = ppu.bg1_tile_size_16 ? 4U : 3U;
    const auto tile_edge = 1U << tile_shift;
    const auto width_pixels = static_cast<std::int32_t>(width_tiles * tile_edge);
    const auto height_pixels = static_cast<std::int32_t>(height_tiles * tile_edge);
    const auto outline_sample=[&](int x,int y) {
        if(y<0 || y>=int(target.height()) || x+horizontal_origin<0
            || x+horizontal_origin>=int(target.width())) return false;
        if(!extend_horizontal) {
            const int inset=int(std::min<std::uint32_t>(horizontal_inset,128U));
            const int step=mosaic_staging_inset && (ppu.mosaic&1U)?(ppu.mosaic>>4U)+1:1;
            if(x<((inset+step-1)/step)*step
                || x>=std::min(256,((256-inset+step-1)/step)*step)) return false;
        }
        const auto scroll_x=source_scroll(ppu,0,y,ppu.bg1_scroll_x);
        const auto scroll_y=source_scroll(ppu,1,y,ppu.bg1_scroll_y);
        x=wrap_tilemap_coordinate(mosaic_coordinate(x,ppu.mosaic,1)+scroll_x,width_pixels);
        y=wrap_tilemap_coordinate(mosaic_coordinate(y,ppu.mosaic,1)+scroll_y,height_pixels);
        const unsigned tx=unsigned(x)>>tile_shift,ty=unsigned(y)>>tile_shift;
        const auto tile=vram_word(ppu,ppu.bg1_screen_base
            +((tx>>5)+(ty>>5)*pages_wide)*1024+(ty&31)*32+(tx&31));
        if(!selected_priority(tile,priority)) return false;
        const auto sample=tile_sample(tile,x,y,ppu.bg1_tile_size_16);
        const auto ink=ppu.background_mode==3
            ?tile_pixel_8bpp(ppu,ppu.bg1_character_base,sample.tile,sample.x,sample.y)
            :tile_pixel_4bpp(ppu,ppu.bg1_character_base,sample.tile,sample.x,sample.y);
        const unsigned index=ppu.background_mode==3?ink:((tile>>10)&7)*16+ink;
        return ink && !(transparent_cgram_black && !(ppu.cgram[index]&32767));
    };
    for (std::uint32_t screen_y = 0; screen_y < target.height(); ++screen_y) {
        const auto scroll_x=source_scroll(ppu,0,int(screen_y),ppu.bg1_scroll_x);
        const auto scroll_y=source_scroll(ppu,1,int(screen_y),ppu.bg1_scroll_y);
        const auto sample_y = mosaic_coordinate(
            static_cast<std::int32_t>(screen_y), ppu.mosaic, 0x01U);
        const auto source_y = wrap_tilemap_coordinate(sample_y
            + scroll_y, height_pixels);
        const auto tile_y = static_cast<std::uint32_t>(source_y) >> tile_shift;
        const auto inset = static_cast<std::int32_t>(
            std::min<std::uint32_t>(horizontal_inset, 128U));
        const int step=mosaic_staging_inset && (ppu.mosaic&1U)?(ppu.mosaic>>4U)+1:1;
        const int left_inset=((inset+step-1)/step)*step;
        const int right_limit=int(std::min<std::int32_t>(256,((256-inset+step-1)/step)*step));
        const auto first_x = extend_horizontal ? 0U
            : static_cast<std::uint32_t>(std::max<std::int32_t>(
                horizontal_origin + left_inset, 0));
        const auto final_x = extend_horizontal ? target.width()
            : std::min(target.width(), static_cast<std::uint32_t>(
                std::max<std::int32_t>(horizontal_origin + right_limit, 0)));
        if (!text_outline && (ppu.mosaic & 1U) == 0U) {
            auto first = first_x, final = final_x;
            if (ppu.tunnel_scene && extend_horizontal && priority == TilePriorityPass::high) {
                first = std::max(first, static_cast<std::uint32_t>(
                    std::max<std::int32_t>(horizontal_origin, 0)));
                final = std::min(final, static_cast<std::uint32_t>(
                    std::max<std::int32_t>(horizontal_origin + 256, 0)));
            }
            if (ppu.background_mode == 3U)
                draw_tile_scanline<8>(ppu, target, priority, ppu.bg1_screen_base, ppu.bg1_character_base,
                    pages_wide, ppu.bg1_tile_size_16, width_pixels, source_y, scroll_x,
                    horizontal_origin, first, final, screen_y, transparent_cgram_black);
            else draw_tile_scanline<4>(ppu, target, priority, ppu.bg1_screen_base, ppu.bg1_character_base,
                pages_wide, ppu.bg1_tile_size_16, width_pixels, source_y, scroll_x,
                horizontal_origin, first, final, screen_y, transparent_cgram_black);
            continue;
        }
        for (auto screen_x = first_x; screen_x < final_x; ++screen_x) {
            const auto logical_x = static_cast<std::int32_t>(screen_x)
                - horizontal_origin;
            if(ppu.tunnel_scene && extend_horizontal && priority==TilePriorityPass::high
                && (logical_x<0 || logical_x>=256)) continue;
            const auto sample_x = mosaic_coordinate(
                logical_x, ppu.mosaic, 0x01U);
            const auto source_x = wrap_tilemap_coordinate(sample_x
                + scroll_x, width_pixels);
            const auto tile_x = static_cast<std::uint32_t>(source_x) >> tile_shift;
            const auto page = (tile_x >> 5U) + (tile_y >> 5U) * pages_wide;
            const auto entry = page * 0x400U
                + (tile_y & 31U) * 32U + (tile_x & 31U);
            const auto tile = vram_word(ppu,
                static_cast<std::uint32_t>(ppu.bg1_screen_base) + entry);
            const bool selected=selected_priority(tile,priority);
            if (!selected && !text_outline) continue;
            const auto sample = tile_sample(
                tile, source_x, source_y, ppu.bg1_tile_size_16);
            const auto colour = !selected?0:ppu.background_mode == 3U
                ? tile_pixel_8bpp(ppu, ppu.bg1_character_base, sample.tile,
                    sample.x, sample.y)
                : tile_pixel_4bpp(ppu, ppu.bg1_character_base, sample.tile,
                    sample.x, sample.y);
            if (colour != 0U) {
                auto indexed_colour = ppu.background_mode == 3U ? colour
                    : static_cast<std::uint8_t>(
                        ((tile >> 10U) & 7U) * 16U + colour);
                if (transparent_cgram_black
                    && (ppu.cgram[indexed_colour] & 0x7fffU) == 0U) {
                    if(text_outline && (outline_sample(logical_x-1,int(screen_y))
                        || outline_sample(logical_x+1,int(screen_y))
                        || outline_sample(logical_x,int(screen_y)-1)
                        || outline_sample(logical_x,int(screen_y)+1))) target.set(int(screen_x),int(screen_y),255);
                    continue;
                }
                if(text_outline) {
                    const auto c=ppu.cgram[indexed_colour];
                    const unsigned r=c&31,g=(c>>5)&31,b=(c>>10)&31;
                    // Sum alone treats dark brown/red/blue as bright text.
                    // Keep vivid highlights, but lift low-luminance letters.
                    if(r+g+b<=24 || 54*r+183*g+19*b<16*256) indexed_colour=254;
                }
                target.set(static_cast<std::int32_t>(screen_x),
                    static_cast<std::int32_t>(screen_y), indexed_colour);
            } else if(text_outline && (outline_sample(logical_x-1,int(screen_y))
                || outline_sample(logical_x+1,int(screen_y))
                || outline_sample(logical_x,int(screen_y)-1)
                || outline_sample(logical_x,int(screen_y)+1))) {
                target.set(int(screen_x),int(screen_y),255);
            }
        }
    }
}

void BackgroundRenderer::draw_bg2(
    const simulation::SnesPpuState& ppu,
    std::int32_t scroll_x,
    std::int32_t scroll_y,
    Framebuffer& target,
    TilePriorityPass priority,
    std::int32_t horizontal_origin,
    bool extend_horizontal,
    bool wrap_horizontal,
    bool transparent_cgram_black,
    std::uint32_t single_occurrence_top_rows,
    std::span<const BackgroundUniqueRegion> unique_regions,
    bool ending_star_extension, bool game_over_star_extension,
    std::uint32_t sky_source_min, bool continue_ground, bool extend_tunnel_diagonals,
    std::array<unsigned,2> surface_continuation_rows) const noexcept {
    if ((ppu.main_screen & 0x02U) == 0U) return;
    if (ppu.source_scroll_enabled && ppu.background_mode == 2U) {
        draw_source_mode2(ppu, target, 1U, priority, horizontal_origin,
            extend_horizontal, 0U, transparent_cgram_black);
        return;
    }
    const int ceiling_guard=extend_tunnel_diagonals?tunnel_ceiling_guard_page(ppu):0;
    const auto row_scroll_y=[&](int y) -> int {
        if(ppu.source_scroll_enabled) return source_scroll(ppu,3,y,scroll_y);
        if(ceiling_guard && y>=0 && y<10) return ceiling_guard;
        return ppu.bg2_scanline_scroll_enabled
            ?int(ppu.bg2_scanline_scroll_y[std::clamp(y,0,223)]):scroll_y;
    };
    const auto width_tiles = (ppu.bg2_screen_size & 1U) != 0U ? 64U : 32U;
    const auto height_tiles = (ppu.bg2_screen_size & 2U) != 0U ? 64U : 32U;
    const auto pages_wide = width_tiles / 32U;
    const auto tile_shift = ppu.bg2_tile_size_16 ? 4U : 3U;
    const auto tile_edge = 1U << tile_shift;
    const auto width_pixels = static_cast<std::int32_t>(width_tiles * tile_edge);
    const auto height_pixels = static_cast<std::int32_t>(height_tiles * tile_edge);
    auto black_colour = std::uint8_t{};
    auto darkest = std::numeric_limits<unsigned>::max();
    for (std::size_t index = 0U; index < ppu.cgram.size(); ++index) {
        const auto colour = ppu.cgram[index];
        const auto luma = 77U * (colour & 31U)
            + 150U * ((colour >> 5U) & 31U) + 29U * ((colour >> 10U) & 31U);
        // EX palette transitions need not contain exact RGB black. Falling
        // back to index zero in that case can paint the wide margin peach.
        if (luma < darkest) {
            darkest = luma;
            black_colour = static_cast<std::uint8_t>(index);
            if (luma == 0U) break;
        }
    }
    const auto wall_colour=ppu.tunnel_scene?tunnel_wall_index(ppu):black_colour;
    std::array<std::uint16_t, 32> vertical_offsets{};
    if (ppu.background_mode == 2U && ppu.bg2_vertical_offsets_enabled) {
        for (std::size_t index = 0; index < vertical_offsets.size(); ++index) {
            vertical_offsets[index] = vram_word(
                ppu, 0x2fa0U + static_cast<std::uint32_t>(index));
        }
    }
    const auto vertical_value = [&vertical_offsets](std::size_t index) {
        return static_cast<std::int32_t>(vertical_offsets[index] & 0x1fffU);
    };
    const auto vertical_valid = [&vertical_offsets](std::size_t index) {
        return (vertical_offsets[index] & 0x4000U) != 0U;
    };
    const auto signed_difference = [](std::int32_t to, std::int32_t from) {
        auto difference = (to - from) & 0x1fff;
        if (difference > 4'095) difference -= 8'192;
        return difference;
    };
    auto first_valid = vertical_offsets.size();
    auto last_valid = vertical_offsets.size();
    for (std::size_t index = 0; index < vertical_offsets.size(); ++index) {
        if (!vertical_valid(index)) continue;
        if (first_valid == vertical_offsets.size()) first_valid = index;
        last_valid = index;
    }
    const auto extrapolated_delta = first_valid != vertical_offsets.size()
            && last_valid != first_valid
        ? signed_difference(vertical_value(last_valid), vertical_value(first_valid))
        : 0;
    const auto extrapolated_span = first_valid != vertical_offsets.size()
            && last_valid != first_valid
        ? static_cast<std::int32_t>(last_valid - first_valid)
        : 1;
    const auto expanded_mode2 = extend_horizontal && target.width() > 256U
        && ppu.background_mode == 2U && ppu.bg2_vertical_offsets_enabled;
    const bool bounded_surface=expanded_mode2 && !ppu.tunnel_scene
        && surface_continuation_rows[0]<surface_continuation_rows[1]
        && surface_continuation_rows[1]<=unsigned(height_pixels);
    // Tunnel cross-sections and generated star patches use the original
    // unwrapped world phase; only ordinary landscape banks are periodic fits.
    const bool landscape_roll = !ppu.tunnel_scene && !ending_star_extension && !game_over_star_extension;
    // The six cartridge roll tables are integer-quantised samples of one
    // straight horizon. Repeating those steps beyond x=0/255 makes the added
    // columns change angle at each join, and using one edge pair makes the
    // extension warble whenever that pair quantises to a different value.
    // Recover the underlying line from every valid sample. This is used only
    // for expanded presentation; the 256-pixel cartridge raster remains exact.
    auto fitted_intercept = 0.0;
    auto fitted_slope = 0.0;
    auto fitted_samples = std::size_t{};
    auto sum_x = 0.0;
    auto sum_y = 0.0;
    auto sum_xx = 0.0;
    auto sum_xy = 0.0;
    auto previous_raw = std::int32_t{};
    auto previous_unwrapped = std::int32_t{};
    auto have_previous = false;
    for (std::size_t index = 0; index < vertical_offsets.size(); ++index) {
        if (!vertical_valid(index)) continue;
        // The source can fold each column at the atlas boundary, not just
        // at the 13-bit register boundary. Unwrap in texture space before
        // fitting: e.g. 255 -> 0 on a 256-row atlas is one pixel, not -255.
        const auto period = landscape_roll ? height_pixels : 8192;
        const auto raw = vertical_value(index) & (period - 1);
        auto fit_difference = (raw - previous_raw) & (period - 1);
        if (fit_difference > period / 2 - 1) fit_difference -= period;
        const auto unwrapped = have_previous
            ? previous_unwrapped + fit_difference
            : bounded_surface ? signed_difference(vertical_value(index),0) : raw;
        const auto x = static_cast<double>(index + 1U);
        const auto y = static_cast<double>(unwrapped);
        sum_x += x;
        sum_y += y;
        sum_xx += x * x;
        sum_xy += x * y;
        ++fitted_samples;
        previous_raw = raw;
        previous_unwrapped = unwrapped;
        have_previous = true;
    }
    if (fitted_samples != 0U) {
        const auto count = static_cast<double>(fitted_samples);
        const auto denominator = count * sum_xx - sum_x * sum_x;
        fitted_slope = fitted_samples > 1U && denominator != 0.0
            ? (count * sum_xy - sum_x * sum_y) / denominator : 0.0;
        fitted_intercept = (sum_y - fitted_slope * sum_x) / count;
    }
    const auto extended_vertical_offset = [&vertical_value, &vertical_valid,
                                               extrapolated_delta,
                                               extrapolated_span,
                                               expanded_mode2](
                                              std::int32_t visible_column,
                                              std::int32_t fallback) {
        if (visible_column >= 1 && visible_column <= 32) {
            const auto index = static_cast<std::size_t>(visible_column - 1);
            return vertical_valid(index) ? vertical_value(index) : fallback;
        }
        const auto wrap_offset = [](std::int32_t offset) {
            offset %= 8'192;
            return offset < 0 ? offset + 8'192 : offset;
        };
        const auto extend_slope = [extrapolated_delta, extrapolated_span](
                                      std::int32_t anchor,
                                      std::int32_t distance) {
            // The cartridge's six roll tables are deliberately quantised
            // staircases. An edge pair can therefore be equal even though the
            // table as a whole still slopes. Continue the full-table gradient
            // instead of magnifying one quantisation step (or freezing it)
            // across an ultrawide margin.
            return anchor + extrapolated_delta * distance / extrapolated_span;
        };
        if (visible_column <= 0 && vertical_valid(0)) {
            // Retail Mode 2's left guard and its first offset column share an
            // entry. Repeating that guard into the added margin produces a
            // conspicuous flat tile and then a bend. Expanded presentation
            // instead treats the first table entry as virtual column one and
            // continues through column zero without duplicating its phase.
            // Preserve the cartridge-width guard exactly in 4:3.
            const auto distance = expanded_mode2
                ? visible_column - 1 : std::min<std::int32_t>(visible_column + 1, 0);
            return wrap_offset(extend_slope(vertical_value(0), distance));
        }
        if (visible_column > 32 && vertical_valid(31)) {
            return wrap_offset(extend_slope(
                vertical_value(31), visible_column - 32));
        }
        return fallback;
    };

    const auto extend_ground_down = continue_ground && !bounded_surface
        && expanded_mode2 && target.height() > 192U;
    const auto first_x = extend_horizontal ? 0U
        : static_cast<std::uint32_t>(std::max<std::int32_t>(horizontal_origin, 0));
    const auto final_x = extend_horizontal ? target.width()
        : std::min(target.width(), static_cast<std::uint32_t>(
            std::max<std::int32_t>(horizontal_origin + 256, 0)));
    if (first_x >= final_x) return;
    // Command recording appends to one ordered list and must stay serial.
    const bool parallel_background=row_workers && row_workers->worker_count()!=1U && !target.command_buffer()
        && target.height()>=96U
        && std::uint64_t(final_x-first_x)*target.height()>=32768U;
    const auto* tunnel_margin_profile=extend_tunnel_diagonals && ppu.tunnel_scene
        && extend_horizontal && target.width()>256?&tunnel_margin(ppu):nullptr;
    // Keep the actual tile-quantized boundaries until the atlas ends. Fitting
    // inside it introduces a visible join at x=0/255, especially when banking.
    const bool moving_tunnel_atlas=tunnel_margin_profile && tunnel_margin_profile->data[0]
        && width_pixels>256;
    const auto moving_tunnel_row=[&](int y,int row_y) {
        if(!moving_tunnel_atlas || y<0 || y>=224
            || ((row_y&511)!=24 && (row_y&511)!=280)) return false;
        const unsigned part=((row_y&511)==280?2U:0U)+(y>=112);
        return (tunnel_margin_profile->data[0]&(1U<<part))!=0;
    };
    // Nucleus/boss rooms are complete, static Mode 2 cross-sections, not
    // alternating HDMA corridor pages. Their 512-pixel atlas already contains
    // the missing ceiling/floor diagonals outside the native 256 columns.
    // Use that authored ink before holding the outermost atlas edge; clamping
    // at the viewport edge instead stretched these surfaces into wide bars.
    const bool authored_tunnel_extension=extend_tunnel_diagonals && ppu.tunnel_scene
        && extend_horizontal && target.width()>256 && width_pixels>256
        && ppu.background_mode==2 && !ppu.bg2_scanline_scroll_enabled;
    if (ppu.tunnel_scene && extend_horizontal && wrap_horizontal
        && !authored_tunnel_extension
        && !target.command_buffer() && (ppu.mosaic & 2U) == 0U
        && !(ppu.background_mode == 2U && ppu.bg2_vertical_offsets_enabled)
        && unique_regions.empty() && !single_occurrence_top_rows
        && !ending_star_extension && !game_over_star_extension) {
        // The source-aware fallback clamps the low/all pass's margins to
        // logical x=0/255, over an opaque wall. Decode each native tile row
        // once and write each repeated edge once. High-priority margins stay
        // untouched; low priority deliberately includes the full tunnel.
        const auto native_first = unsigned(std::clamp<std::int64_t>(
            horizontal_origin, first_x, final_x));
        const auto native_last = unsigned(std::clamp<std::int64_t>(
            std::int64_t(horizontal_origin) + 256, native_first, final_x));
        background_bands(row_workers,target.height(),parallel_background,[&](BackgroundBands bands) {
        std::uint32_t first_row,last_row;
        while(bands.claim(first_row,last_row)) for (unsigned y=first_row;y<last_row;++y) {
            const int row_x = source_scroll(ppu,2,int(y),ppu.bg2_horizontal_offsets_enabled && y < ppu.bg2_horizontal_offsets.size()
                ? ppu.bg2_horizontal_offsets[y] : scroll_x);
            const int row_y = row_scroll_y(int(y));
            const bool authored_row=moving_tunnel_row(int(y),row_y);
            const auto source_y = wrap_tilemap_coordinate(int(y) + row_y, height_pixels);
            const auto edge_colour = [&](int logical_x) {
                const auto source_x = wrap_tilemap_coordinate(logical_x + row_x, width_pixels);
                const unsigned tile_x = unsigned(source_x) >> tile_shift;
                const unsigned tile_y = unsigned(source_y) >> tile_shift;
                const unsigned entry = ((tile_x >> 5U) + (tile_y >> 5U) * pages_wide) * 1024U
                    + (tile_y & 31U) * 32U + (tile_x & 31U);
                const auto tile = vram_word(ppu, unsigned(ppu.bg2_screen_base) + entry);
                const auto row = decoded_tile_row<4>(ppu, ppu.bg2_character_base,
                    tile, source_y, ppu.bg2_tile_size_16);
                const auto ink = row[unsigned(source_x) & (tile_edge - 1U)];
                return ink && !(transparent_cgram_black && (ppu.cgram[ink] & 32767U) == 0U)
                    ? ink : wall_colour;
            };
            const auto margin=[&](unsigned first,unsigned last,int native_edge) {
                const auto fallback=edge_colour(native_edge);
                if(tunnel_margin_profile && tunnel_margin_profile->data[0]) {
                    const int atlas_scroll=wrap_tilemap_coordinate(row_x+128,width_pixels)-128;
                    // Keep the existing bulk row writer at high render scales;
                    // a fitted surface has only a few colour runs per margin.
                    auto run_start=first;
                    auto run_colour=fallback;
                    for(unsigned x=first;x<last;++x) {
                        const int logical=int(x)-horizontal_origin;
                        const int atlas_x=logical+atlas_scroll;
                        const auto ink=authored_row && atlas_x>=0 && atlas_x<width_pixels
                            ?std::optional<std::uint8_t>{edge_colour(logical)}
                            :tunnel_margin_profile->sample(logical,int(y),atlas_scroll,row_y);
                        const auto colour=ink?*ink:fallback;
                        if(x!=first && colour!=run_colour) {
                            target.set_solid_indexed_row(int(run_start),int(y),x-run_start,run_colour);
                            run_start=x;
                        }
                        run_colour=colour;
                    }
                    target.set_solid_indexed_row(int(run_start),int(y),last-run_start,run_colour);
                } else target.set_solid_indexed_row(int(first),int(y),last-first,fallback);
            };
            if (priority != TilePriorityPass::high && native_first > first_x)
                margin(first_x,native_first,0);
            draw_tile_scanline<4>(ppu, target,
                priority == TilePriorityPass::low ? TilePriorityPass::all : priority,
                ppu.bg2_screen_base, ppu.bg2_character_base, pages_wide, ppu.bg2_tile_size_16,
                width_pixels, source_y, row_x, horizontal_origin,
                native_first, native_last, y, transparent_cgram_black);
            if (priority != TilePriorityPass::high && native_last < final_x)
                margin(native_last,final_x,255);
        }
        });
        return;
    }
    if ((ppu.mosaic & 2U) == 0U && !expanded_mode2
        && !(ppu.background_mode == 2U && ppu.bg2_vertical_offsets_enabled)
        && !(ppu.tunnel_scene && extend_horizontal)
        && !(ppu.background_mode == 1U && ppu.bg2_scanline_scroll_enabled && extend_horizontal)
        && unique_regions.empty() && !single_occurrence_top_rows
        && !ending_star_extension && !game_over_star_extension) {
        background_bands(row_workers,target.height(),parallel_background,[&](BackgroundBands bands) {
        std::uint32_t first_row,last_row;
        while(bands.claim(first_row,last_row)) for (unsigned y=first_row;y<last_row;++y) {
            const int row_x = source_scroll(ppu,2,int(y),ppu.bg2_horizontal_offsets_enabled && y < ppu.bg2_horizontal_offsets.size()
                ? ppu.bg2_horizontal_offsets[y] : scroll_x);
            const int row_y = row_scroll_y(int(y));
            auto first = first_x, final = final_x;
            if (!wrap_horizontal) {
                first = unsigned(std::clamp<std::int64_t>(std::int64_t(horizontal_origin) - row_x, first, final));
                final = unsigned(std::clamp<std::int64_t>(std::int64_t(horizontal_origin) - row_x + width_pixels, first, final));
            }
            draw_tile_scanline<4>(ppu, target, priority, ppu.bg2_screen_base, ppu.bg2_character_base,
                pages_wide, ppu.bg2_tile_size_16, width_pixels,
                wrap_tilemap_coordinate(int(y) + row_y, height_pixels), row_x,
                horizontal_origin, first, final, y, transparent_cgram_black);
        }
        });
        return;
    }
    // A Mode 2 offset-per-tile column is one BG2 tile as it lies on the
    // screen, so its edges follow the fine horizontal scroll of the line
    // being drawn. BG2 scrolls per scanline (HDMA), so those edges move from
    // line to line; aligning every line to one frame-wide phase split tiles
    // between two offsets, a one-line step every 8 pixels that shows as
    // vertical seams in the clouds while steering. Columns are therefore
    // resolved per fine-scroll phase, each phase on first use.
    constexpr auto no_column_scroll = std::numeric_limits<std::int32_t>::min();
    const bool column_offsets = ppu.background_mode == 2U && ppu.bg2_vertical_offsets_enabled;
    std::array<std::vector<std::int32_t>, 8> column_scroll_y_by_phase;
    const auto column_scroll_y_for = [&](std::int32_t row_scroll_x)
        -> const std::vector<std::int32_t>& {
        const auto phase = row_scroll_x & 7;
        auto& column_scroll_y = column_scroll_y_by_phase[static_cast<std::size_t>(phase)];
        if (!column_offsets || !column_scroll_y.empty()) return column_scroll_y;
        column_scroll_y.resize(final_x - first_x, no_column_scroll);
        for (auto screen_x = first_x; screen_x < final_x; ++screen_x) {
            const auto logical_x = static_cast<std::int32_t>(screen_x)
                - horizontal_origin;
            const auto column_coordinate = logical_x + phase;
            if (expanded_mode2 && fitted_samples != 0U) {
                // Evaluate at pixel precision across the complete wide view.
                // That removes both the 8-pixel staircase in the extensions
                // and the derivative change where they meet the native area.
                const auto visible_column =
                    static_cast<double>(column_coordinate) / 8.0;
                // A periodic coordinate needs a translation-invariant tie
                // rule: -0.5 and height-0.5 must select the same atlas row.
                // Compare the fraction explicitly (as the GPU does), rather
                // than rounding x+.5 and losing a bit at an integer boundary.
                const auto fitted = fitted_intercept + fitted_slope * visible_column;
                const auto magnitude = std::abs(fitted);
                auto rounded = static_cast<std::int32_t>(magnitude);
                const auto fraction = magnitude - rounded;
                rounded += landscape_roll && fitted < 0 ? fraction > .5 : fraction >= .5;
                auto value = fitted < 0 ? -rounded : rounded;
                value %= 8'192;
                if (value < 0) value += 8'192;
                column_scroll_y[screen_x - first_x] = value;
            } else {
                const auto visible_column = column_coordinate >= 0
                    ? column_coordinate / 8
                    : -((-column_coordinate + 7) / 8);
                column_scroll_y[screen_x - first_x] = extended_vertical_offset(
                    visible_column, no_column_scroll);
            }
        }
        return column_scroll_y;
    };
    std::vector<std::uint8_t> last_opaque_ground;
    std::vector<std::int32_t> previous_ground_source_y;
    std::vector<std::uint8_t> ground_source_wrapped;
    if (extend_ground_down) {
        // Rolled Corneria ground can live in either BG2 priority pass. Keep a
        // continuation colour for both; tracking only the low pass left the
        // final one or two wide-mode strips transparent whenever the ground
        // tile was high priority, exposing CGRAM colour zero as a blue wedge.
        last_opaque_ground.resize(final_x - first_x, 0U);
        previous_ground_source_y.resize(final_x - first_x, -1);
        ground_source_wrapped.resize(final_x - first_x, false);
    }

    // This cache is normally lazy. Resolve its eight possible fine-scroll
    // phases before sharing it; workers only read these immutable vectors.
    if(parallel_background) for(int phase=0;phase<8;++phase) column_scroll_y_for(phase);
    // Wide ground retains history down each column. Split that case into
    // column strips instead of rows: every strip still visits ALL source rows
    // in order and owns disjoint history and framebuffer cells. Other passes
    // use row bands. Both layouts keep each participant's decoder cache local.
    const bool column_bands=parallel_background && extend_ground_down;
    background_bands(row_workers,column_bands?final_x-first_x:target.height(),parallel_background,[&](BackgroundBands bands) {

    // Decode each referenced 8x8 character and tilemap entry once per pass.
    // Wide Mode 2 otherwise reread four planar VRAM bytes and reconstructed
    // the same nibble for every output pixel—well over 170,000 times per
    // 32:9 frame. Animated VRAM remains exact because this cache lives only
    // for the duration of the current PPU snapshot.
    std::array<std::uint8_t, 1024U * 64U> decoded_characters;
    std::array<std::uint8_t, 1024U> decoded_character_valid{};
    const auto cached_character_pixel = [&ppu, &decoded_characters,
                                             &decoded_character_valid,
                                             character_base =
                                                 ppu.bg2_character_base](
                                            const TileSample& sample) {
        const auto character = static_cast<std::size_t>(sample.tile & 0x03ffU);
        const auto character_offset = character * 64U;
        if (decoded_character_valid[character] == 0U) {
            for (std::uint32_t y = 0U; y < 8U; ++y) {
                for (std::uint32_t x = 0U; x < 8U; ++x) {
                    decoded_characters[character_offset + y * 8U + x] =
                        tile_pixel_4bpp(ppu, character_base,
                            static_cast<std::uint16_t>(character), x, y);
                }
            }
            decoded_character_valid[character] = 1U;
        }
        auto x = sample.x;
        auto y = sample.y;
        if ((sample.tile & 0x4000U) != 0U) x = 7U - x;
        if ((sample.tile & 0x8000U) != 0U) y = 7U - y;
        return decoded_characters[character_offset + y * 8U + x];
    };
    std::array<std::uint16_t, 4096U> decoded_tilemap;
    std::array<std::uint8_t, 4096U> decoded_tilemap_valid{};
    const auto cached_tilemap_word = [&ppu, &decoded_tilemap,
                                         &decoded_tilemap_valid,
                                         screen_base = ppu.bg2_screen_base](
                                        std::uint32_t entry) {
        const auto index = static_cast<std::size_t>(entry & 0x0fffU);
        if (decoded_tilemap_valid[index] == 0U) {
            decoded_tilemap[index] = vram_word(ppu,
                static_cast<std::uint32_t>(screen_base) + entry);
            decoded_tilemap_valid[index] = 1U;
        }
        return decoded_tilemap[index];
    };
    // Select the native coverage/tag writer once, outside the costly rolled /
    // mosaic / unique-art path. A borrowed row removes repeated scale, bounds,
    // command and dither checks without another staging image or changed ink.
    const auto draw_rows = [&](auto row_at) {
        std::uint32_t band_first,band_last;
        while(bands.claim(band_first,band_last)) {
        const auto first_row=column_bands?0U:band_first;
        const auto last_row=column_bands?target.height():band_last;
        const auto band_first_x=column_bands?first_x+band_first:first_x;
        const auto band_last_x=column_bands?first_x+band_last:final_x;
        for (std::uint32_t screen_y=first_row;screen_y<last_row;++screen_y) {
            const auto write = row_at(screen_y);
            const auto sample_y = mosaic_coordinate(
                static_cast<std::int32_t>(screen_y), ppu.mosaic, 0x02U);
            const auto row_scroll_x = source_scroll(ppu,2,int(screen_y),ppu.bg2_horizontal_offsets_enabled
                && sample_y >= 0
                && static_cast<std::size_t>(sample_y)
                    < ppu.bg2_horizontal_offsets.size()
                ? static_cast<std::int32_t>(ppu.bg2_horizontal_offsets[
                    static_cast<std::size_t>(sample_y)])
                : scroll_x);
            const auto unique_scroll_x = unique_regions.empty() ? 0
                : wrap_tilemap_coordinate(row_scroll_x + width_pixels / 2, width_pixels) - width_pixels / 2;
            const auto& column_scroll_y = column_scroll_y_for(row_scroll_x);
            const int atlas_scroll=moving_tunnel_atlas
                ?wrap_tilemap_coordinate(row_scroll_x+128,width_pixels)-128:row_scroll_x;
            const bool authored_row=moving_tunnel_row(sample_y,row_scroll_y(sample_y));
            for (auto screen_x = band_first_x; screen_x < band_last_x; ++screen_x) {
                const auto logical_x = static_cast<std::int32_t>(screen_x)
                    - horizontal_origin;
                const int atlas_x=logical_x+atlas_scroll;
                const bool authored_moving_margin=authored_row && atlas_x>=0 && atlas_x<width_pixels;
                if(tunnel_margin_profile && priority!=TilePriorityPass::high
                    && (logical_x<0 || logical_x>=256) && !authored_moving_margin) {
                    const int row_y=row_scroll_y(sample_y);
                    if(const auto ink=tunnel_margin_profile->sample(logical_x,sample_y,atlas_scroll,row_y)) {
                        write(screen_x,*ink);continue;
                    }
                }
                if (ppu.tunnel_scene && extend_horizontal
                    && priority == TilePriorityPass::high
                    && (logical_x < 0 || logical_x >= 256)) {
                    // The low pass already widens the full tunnel cross-section.
                    // Do not paint a second, wrapped high-priority copy over it.
                    continue;
                }
                if (ppu.tunnel_scene && extend_horizontal
                    && priority != TilePriorityPass::high
                    && (logical_x < 0 || logical_x >= 256)) {
                    // Widen one authored cross-section rather than tiling tunnels.
                    // Transparent outer texels retain the closed side-wall colour.
                    write(screen_x, wall_colour);
                }
                const auto sample_x = mosaic_coordinate(
                    ppu.tunnel_scene && extend_horizontal && priority!=TilePriorityPass::high
                        && !authored_tunnel_extension && !authored_moving_margin
                        ? std::clamp<std::int32_t>(logical_x, 0, 255) : logical_x,
                    ppu.mosaic, 0x02U);
                const auto sampled_screen_x = std::clamp(
                    sample_x + horizontal_origin,
                    static_cast<std::int32_t>(first_x),
                    static_cast<std::int32_t>(final_x - 1U));
                const auto register_scroll_y = row_scroll_y(sample_y);
                const auto tile_scroll_y = column_scroll_y.empty() ? no_column_scroll
                    : column_scroll_y[static_cast<std::size_t>(sampled_screen_x) - first_x];
                // A valid Mode 2 per-tile offset replaces BG2VOFS, including
                // scanline/HDMA writes. Invalid entries still use that register.
                const auto current_scroll_y = tile_scroll_y != no_column_scroll
                    ? tile_scroll_y : register_scroll_y;
                auto source_y = wrap_tilemap_coordinate(
                    sample_y + current_scroll_y,
                    height_pixels);
                if(bounded_surface) {
                    // A planet is one sky-to-surface atlas occurrence, not a
                    // vertically repeated tile. Preserve its banked horizon
                    // and continue the lower edge instead of wrapping to stars.
                    const int offset=(current_scroll_y&8191)>4095
                        ?(current_scroll_y&8191)-8192:(current_scroll_y&8191);
                    source_y=std::clamp<std::int32_t>(sample_y+offset,0,int(surface_continuation_rows[1])-1);
                }
                if(expanded_mode2 && screen_y<144U && (logical_x<0 || logical_x>=256)
                    && sky_source_min<unsigned(height_pixels) && source_y<int(sky_source_min))
                    source_y=int(sky_source_min);
                const auto column_index = screen_x - first_x;
                if (!previous_ground_source_y.empty()) {
                    const auto previous_source_y =
                        previous_ground_source_y[column_index];
                    if (screen_y >= 144U && previous_source_y >= 0
                        && source_y < previous_source_y
                        && previous_source_y - source_y > height_pixels / 2) {
                        // A rolled floor that reaches the bottom of its 256-line
                        // tilemap must continue with its last ground colour. The
                        // wrapped source row is opaque sky, so transparency-only
                        // continuation still exposed a blue wedge at the front.
                        ground_source_wrapped[column_index] = true;
                    }
                    previous_ground_source_y[column_index] = source_y;
                    if (ground_source_wrapped[column_index]) {
                        const auto ground = last_opaque_ground[column_index];
                        if (ground != 0U) {
                            write(screen_x, ground);
                        }
                        continue;
                    }
                }
                auto unwrapped_source_x = sample_x + row_scroll_x;
                if(authored_tunnel_extension && (logical_x<0 || logical_x>=256)) {
                    const auto centred_scroll=((row_scroll_x+128)&(width_pixels-1))-128;
                    unwrapped_source_x=std::clamp<std::int32_t>(sample_x+centred_scroll,0,width_pixels-1);
                }
                if ((ending_star_extension || game_over_star_extension) && extend_horizontal
                    && (logical_x < 0 || logical_x >= 256)
                    && (game_over_star_extension || unwrapped_source_x < 0 || unwrapped_source_x >= width_pixels)) {
                    // The upper-left 256x128 of BG_CRED contains only stars.
                    // Keep the entire first atlas occurrence intact (nebulae
                    // included), then extend using stable 32x32 star patches.
                    // Hash world cells, not frame/time, to avoid shimmer.
                    const auto cell_x = static_cast<std::uint32_t>(unwrapped_source_x) >> 5U;
                    const auto cell_y = static_cast<std::uint32_t>(sample_y + current_scroll_y) >> 5U;
                    auto seed = cell_x * 0x9e3779b9U ^ cell_y * 0x85ebca6bU;
                    seed ^= seed >> 16U; seed *= 0x7feb352dU; seed ^= seed >> 15U;
                    unwrapped_source_x = static_cast<std::int32_t>((seed & 7U) * 32U)
                        + (unwrapped_source_x & 31);
                    source_y = static_cast<std::int32_t>(((seed >> 3U) & 3U) * 32U)
                        + ((sample_y + current_scroll_y) & 31);
                    if(game_over_star_extension) {
                        // BG_AND combines the dense stars and Andross in one
                        // atlas. Only rows 0..31 and 160..223 are star-only.
                        const auto patch=(seed>>3U)%3U;
                        source_y=int(patch?128U+patch*32U:0U)+((sample_y+current_scroll_y)&31);
                    }
                }
                const auto tile_y = static_cast<std::uint32_t>(source_y) >> tile_shift;
                // Scanline scrolling also drives open water (Titania). It is not
                // evidence of a closed tunnel. Actual tunnel margins were handled
                // above via tunnel_scene; water continues its edge material below.
                // A scrolling 256-pixel title tilemap normally wraps the portion
                // that leaves one side back onto the other. In a wide viewport we
                // instead draw that one tilemap occurrence beyond the native
                // boundary. This exposes the complete EX logo without duplicating
                // the wrapped fragment—or the whole logo—across the margins.
                if (!wrap_horizontal && (unwrapped_source_x < 0
                        || unwrapped_source_x >= width_pixels)) {
                    continue;
                }
                if (single_occurrence_top_rows != 0U
                    && screen_y < single_occurrence_top_rows
                    && (static_cast<std::int32_t>(screen_x) < horizontal_origin
                        || static_cast<std::int32_t>(screen_x)
                            >= horizontal_origin + 256)
                    && (unwrapped_source_x < 0
                        || unwrapped_source_x >= width_pixels)) {
                    // A few space stages combine a singular distant planet in
                    // the upper tilemap with a deliberately repeatable straight
                    // horizon below it. Expose the rest of the same authored map
                    // occurrence in wide margins, but do not wrap a second moon
                    // or planet into view. The native 256-pixel window and the
                    // lower horizontal surface retain exact cartridge wrapping.
                    write(screen_x, black_colour);
                    continue;
                }
                auto source_x = wrap_tilemap_coordinate(unwrapped_source_x, width_pixels);
                if (ppu.background_mode == 1U
                    && ppu.bg2_scanline_scroll_enabled && !ppu.tunnel_scene
                    && extend_horizontal && (logical_x < 0 || logical_x >= 256)) {
                    // Mode 1 water's BG2 contains one bridge/floor cross-section; BG3 is
                    // its independently repeating mountain/sky backdrop. Expose
                    // one scrolled BG2 tilemap, then continue its edge material
                    // rather than wrapping a second bridge into ultrawide edges.
                    // Mode 2 open water (EX 6-2) is a repeating landscape instead.
                    const auto water_x = wrap_tilemap_coordinate(128 + row_scroll_x, width_pixels) + sample_x - 128;
                    source_x = std::clamp<std::int32_t>(water_x, 0, width_pixels - 1);
                }
                const auto tile_x = static_cast<std::uint32_t>(source_x) >> tile_shift;
                const auto page = (tile_x >> 5U) + (tile_y >> 5U) * pages_wide;
                const auto entry = page * 0x400U
                    + (tile_y & 31U) * 32U + (tile_x & 31U);
                const auto tile = cached_tilemap_word(entry);
                if (!selected_priority(tile, ppu.tunnel_scene && extend_horizontal
                        && priority==TilePriorityPass::low ? TilePriorityPass::all : priority)) {
                    if (!last_opaque_ground.empty() && screen_y >= 144U) {
                        const auto ground = last_opaque_ground[screen_x - first_x];
                        if (ground != 0U) {
                            write(screen_x, ground);
                        }
                    }
                    continue;
                }
                const auto sample = tile_sample(
                    tile, source_x, source_y, ppu.bg2_tile_size_16);
                auto colour = cached_character_pixel(sample);
                auto palette = static_cast<std::uint8_t>((tile >> 10U) & 7U);
                if (colour == 0U && !last_opaque_ground.empty()
                    && screen_y >= 144U) {
                    const auto ground = last_opaque_ground[screen_x - first_x];
                    if (ground != 0U) {
                        write(screen_x, ground);
                    }
                    continue;
                }
                if (colour != 0U) {
                    auto indexed_colour = static_cast<std::uint8_t>(
                        palette * 16U + colour);
                    // Scroll registers wrap; 8191 is -1, not a distant copy of
                    // the map. Anchor the unique occurrence around the view.
                    const auto unique_source_x = sample_x + unique_scroll_x;
                    for (const auto& region : unique_regions) {
                        const bool suppress_every=region.replacement_x_offset>=0 && (region.replacement_x_offset
                            & BackgroundUniqueRegion::suppress_every_copy)!=0;
                        const bool suppress_all=region.replacement_x_offset>=0 && (region.replacement_x_offset
                            & BackgroundUniqueRegion::suppress_all_side_copies)!=0;
                        const auto replacement_offset=(suppress_all || suppress_every)
                            ?region.replacement_x_offset&~(BackgroundUniqueRegion::suppress_all_side_copies|BackgroundUniqueRegion::suppress_every_copy)
                            :region.replacement_x_offset;
                        if ((suppress_every || (extend_horizontal
                            && (logical_x < 0 || logical_x >= 256)
                            && (suppress_all || unique_source_x < 0 || unique_source_x >= width_pixels)))
                            && source_x >= region.left && source_x < region.right
                            && source_y >= region.top && source_y < region.bottom
                            && indexed_colour >= region.first_colour
                            && indexed_colour <= region.last_colour) {
                            indexed_colour = region.replacement_colour;
                            if(replacement_offset) {
                                const auto replacement_x=wrap_tilemap_coordinate(source_x+replacement_offset,width_pixels);
                                const auto rx=std::uint32_t(replacement_x)>>tile_shift;
                                const auto replacement_entry=((rx>>5U)+(tile_y>>5U)*pages_wide)*0x400U
                                    +(tile_y&31U)*32U+(rx&31U);
                                const auto replacement_tile=cached_tilemap_word(replacement_entry);
                                const auto ink=cached_character_pixel(tile_sample(replacement_tile,replacement_x,source_y,ppu.bg2_tile_size_16));
                                indexed_colour=ink?std::uint8_t(((replacement_tile>>10U)&7U)*16U+ink):region.replacement_colour;
                            }
                            break;
                        }
                    }
                    if (transparent_cgram_black
                        && (ppu.cgram[indexed_colour] & 0x7fffU) == 0U) {
                        continue;
                    }
                    if (!last_opaque_ground.empty()) {
                        last_opaque_ground[screen_x - first_x] = indexed_colour;
                    }
                    write(screen_x, indexed_colour);
                }
            }
        }
        }
    };
    if (target.native_indexed_row(0)) {
        draw_rows([&](std::uint32_t y) {
            const auto row = target.native_indexed_row(y);
            return [row](std::uint32_t x, std::uint8_t ink) { row.set(x, ink); };
        });
    } else {
        // Scaled, dithered and recording targets preserve every original
        // point write, including repeated wall writes and command ordering.
        draw_rows([&](std::uint32_t y) {
            return [&, y](std::uint32_t x, std::uint8_t ink) {
                target.set(std::int32_t(x), std::int32_t(y), ink);
            };
        });
    }
    },column_bands?32U:8U);
}

void BackgroundRenderer::draw_bg3(
    const simulation::SnesPpuState& ppu,
    Framebuffer& target,
    TilePriorityPass priority,
    std::int32_t horizontal_origin,
    bool extend_horizontal) const noexcept {
    if ((ppu.main_screen & 0x04U) == 0U) return;
    const auto width_tiles = (ppu.bg3_screen_size & 1U) != 0U ? 64U : 32U;
    const auto height_tiles = (ppu.bg3_screen_size & 2U) != 0U ? 64U : 32U;
    const auto pages_wide = width_tiles / 32U;
    const auto tile_shift = ppu.bg3_tile_size_16 ? 4U : 3U;
    const auto tile_edge = 1U << tile_shift;
    const auto width_pixels = static_cast<std::int32_t>(width_tiles * tile_edge);
    const auto height_pixels = static_cast<std::int32_t>(height_tiles * tile_edge);

    for (std::uint32_t screen_y = 0; screen_y < target.height(); ++screen_y) {
        const auto scroll_x=source_scroll(ppu,4,int(screen_y),ppu.bg3_scroll_x);
        const auto scroll_y=source_scroll(ppu,5,int(screen_y),ppu.bg3_scroll_y);
        const auto sample_y = mosaic_coordinate(
            static_cast<std::int32_t>(screen_y), ppu.mosaic, 0x04U);
        const auto source_y = wrap_tilemap_coordinate(sample_y
            + scroll_y, height_pixels);
        const auto tile_y = static_cast<std::uint32_t>(source_y) >> tile_shift;
        const auto first_x = extend_horizontal ? 0U
            : static_cast<std::uint32_t>(std::max<std::int32_t>(horizontal_origin, 0));
        const auto final_x = extend_horizontal ? target.width()
            : std::min(target.width(), static_cast<std::uint32_t>(
                std::max<std::int32_t>(horizontal_origin + 256, 0)));
        if ((ppu.mosaic & 4U) == 0U) {
            draw_tile_scanline<2>(ppu, target, priority, ppu.bg3_screen_base, ppu.bg3_character_base,
                pages_wide, ppu.bg3_tile_size_16, width_pixels, source_y, scroll_x,
                horizontal_origin, first_x, final_x, screen_y);
            continue;
        }
        for (auto screen_x = first_x; screen_x < final_x; ++screen_x) {
            const auto logical_x = static_cast<std::int32_t>(screen_x)
                - horizontal_origin;
            const auto sample_x = mosaic_coordinate(
                logical_x, ppu.mosaic, 0x04U);
            const auto source_x = wrap_tilemap_coordinate(sample_x
                + scroll_x, width_pixels);
            const auto tile_x = static_cast<std::uint32_t>(source_x) >> tile_shift;
            const auto page = (tile_x >> 5U) + (tile_y >> 5U) * pages_wide;
            const auto entry = page * 0x400U
                + (tile_y & 31U) * 32U + (tile_x & 31U);
            const auto tile = vram_word(ppu,
                static_cast<std::uint32_t>(ppu.bg3_screen_base) + entry);
            if (!selected_priority(tile, priority)) continue;
            const auto sample = tile_sample(
                tile, source_x, source_y, ppu.bg3_tile_size_16);
            const auto colour = tile_pixel_2bpp(ppu, ppu.bg3_character_base,
                sample.tile, sample.x, sample.y);
            if (colour == 0U) continue;
            const auto palette = static_cast<std::uint8_t>((tile >> 10U) & 7U);
            target.set(static_cast<std::int32_t>(screen_x),
                static_cast<std::int32_t>(screen_y),
                static_cast<std::uint8_t>(palette * 4U + colour));
        }
    }
}

void BackgroundRenderer::draw_title_foreground(
    const simulation::SnesPpuState& ppu,
    std::int32_t bg2_scroll_x,
    std::int32_t bg2_scroll_y,
    Framebuffer& target,
    std::int32_t horizontal_origin,
    bool include_bg1_overlay,
    bool extend_bg2_unwrapped) const noexcept {
    // TITLE's Mode 1 contract splits CP's BG2 tilemap around the Super FX
    // model: low-priority black/backdrop tiles stay behind it, while the
    // high-priority roster/logo tiles remain in front. Reapplying every BG2
    // tile lets the backdrop cut a black wedge into the model; omitting BG2
    // entirely lets the model cover the roster. Restore only its foreground
    // priority pass (including the retail PUSH START prompt and its black
    // outline), followed by BG1 and high-priority BG3 artwork.
    draw_bg2(ppu, bg2_scroll_x, bg2_scroll_y, target,
        TilePriorityPass::high, horizontal_origin, extend_bg2_unwrapped,
        !extend_bg2_unwrapped, false);
    if (include_bg1_overlay) {
        // Only tile colour zero is transparent. BG2's prompt outline and
        // other opaque black foreground pixels must cover the model too.
        draw_bg1(ppu, target, TilePriorityPass::all,
            horizontal_origin, false, extend_bg2_unwrapped ? 16U : 0U, false);
    }
    draw_bg3(ppu, target, TilePriorityPass::high,
        horizontal_origin, false);
}

} // namespace starfox::render
