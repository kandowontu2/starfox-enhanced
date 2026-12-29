#include "starfox/render/background_renderer.hpp"
#include "starfox/render/tunnel_margin.hpp"
#include "starfox/simulation/game_simulation.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace {
using namespace starfox::render;
using starfox::simulation::SnesPpuState;
std::uint32_t random(std::uint32_t& seed) {
    seed ^= seed << 13U; seed ^= seed >> 17U; seed ^= seed << 5U; return seed;
}
SnesPpuState source(unsigned n) {
    SnesPpuState ppu;
    std::uint32_t seed = 0x659a2217U + n * 0x9e3779b9U;
    for (auto& value : ppu.vram) value = static_cast<std::uint8_t>(random(seed));
    for (auto& value : ppu.cgram) value = static_cast<std::uint16_t>(random(seed) & 32767U);
    for (unsigned i = 0; i < 256; i += 7) ppu.cgram[i] = 0;
    ppu.main_screen = n % 31 ? 2 : 0;
    ppu.tunnel_scene = true;
    ppu.background_mode = n % 3 + 1;
    ppu.bg2_screen_size = n & 3U;
    ppu.bg2_tile_size_16 = (n & 4U) != 0;
    ppu.bg2_character_base = n % 7 ? 0x1000 : 0x7ffe;
    ppu.bg2_screen_base = n % 11 ? 0x6000 : 0x7fff;
    ppu.bg2_scroll_x = static_cast<std::int16_t>(random(seed));
    ppu.bg2_scroll_y = static_cast<std::int16_t>(random(seed));
    ppu.bg2_horizontal_offsets_enabled = n % 3 != 0;
    ppu.bg2_scanline_scroll_enabled = n % 4 != 0;
    ppu.bg2_vertical_offsets_enabled = n % 13 == 0;
    ppu.mosaic = n % 17 ? 0 : 0x32;
    for (unsigned y = 0; y < 224; ++y) {
        ppu.bg2_horizontal_offsets[y] = static_cast<std::int16_t>(random(seed));
        ppu.bg2_scanline_scroll_y[y] = static_cast<std::int16_t>(random(seed));
    }
    if (n % 19 == 0) ppu.vram.fill(0); // Transparent wall and explicit index-zero coverage.
    return ppu;
}
void add(std::uint64_t& hash, std::span<const std::uint8_t> bytes) {
    for (auto value : bytes) { hash ^= value; hash *= 1099511628211ULL; }
}
void number(std::uint64_t& hash, std::uint32_t value) {
    const std::array bytes{std::uint8_t(value), std::uint8_t(value >> 8U),
        std::uint8_t(value >> 16U), std::uint8_t(value >> 24U)};
    add(hash, bytes);
}
std::uint64_t trace() {
    constexpr std::array widths{0U, 1U, 31U, 127U, 256U, 400U, 853U};
    constexpr std::array heights{1U, 17U, 97U, 224U, 240U};
    constexpr std::array origins{-300, -129, -13, 0, 73, 400, 900};
    const BackgroundRenderer renderer;
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned n = 0; n < 210; ++n) {
        const auto ppu = source(n);
        for (const auto pass : {TilePriorityPass::all, TilePriorityPass::low, TilePriorityPass::high}) {
            Framebuffer frame(widths[n % widths.size()], heights[(n / 7) % heights.size()], n % 23 ? 1 : 2);
            frame.enable_layer_tags(true); frame.enable_dither_pairs(n % 5 == 0);
            frame.clear(37); frame.begin_write_coverage();
            for (unsigned i = 0; i < frame.pixels().size(); ++i) frame.set_dither_alternate(i, i % 251);
            const BackgroundUniqueRegion region{0, 0, 192, 224, 1, 127, 4, 128};
            {
                const ScopedLayer tag(frame, PixelLayer::background);
                renderer.draw_bg2(ppu, ppu.bg2_scroll_x, ppu.bg2_scroll_y, frame, pass,
                    origins[(n / 5) % origins.size()], n % 11 != 0, n % 9 != 0, n % 2 != 0,
                    n % 29 ? 0 : 17, n % 37 ? std::span<const BackgroundUniqueRegion>{} : std::span{&region, 1},
                    n % 41 == 0, n % 43 == 0, 73);
            }
            number(hash, n); number(hash, unsigned(pass));
            add(hash, frame.pixels()); add(hash, frame.layer_tags()); add(hash, frame.write_coverage());
            for (const auto pair : frame.dither_pairs()) number(hash, pair);
        }
    }
    // GPU point-command ordering must stay exactly as before the optimization.
    for (unsigned n = 0; n < 18; ++n) {
        const auto ppu = source(n + 1);
        Framebuffer frame(33, 17, n % 3 + 1);
        RasterCommands commands; commands.reset(frame.stored_width(), frame.stored_height());
        frame.record_to(&commands);
        renderer.draw_bg2(ppu, ppu.bg2_scroll_x, ppu.bg2_scroll_y, frame,
            static_cast<TilePriorityPass>(n % 3), n % 2 ? -249 : 17, true, n % 5 != 0, n % 2 != 0);
        number(hash, static_cast<std::uint32_t>(commands.commands.size()));
        for (const auto& c : commands.commands) {
            number(hash, c.left); number(hash, c.top); number(hash, c.right); number(hash, c.bottom);
            number(hash, c.even); number(hash, c.odd); number(hash, c.tag);
        }
    }
    return hash;
}
void benchmark() {
    auto ppu = source(2);
    ppu.main_screen = 2; ppu.mosaic = 0; ppu.background_mode = 1;
    ppu.bg2_vertical_offsets_enabled = false;
    const BackgroundRenderer renderer;
    for (const bool hdma : {false, true}) {
        ppu.bg2_scanline_scroll_enabled = hdma; ppu.bg2_horizontal_offsets_enabled = hdma;
        Framebuffer frame(600, 192); frame.enable_layer_tags(true); frame.begin_write_coverage();
        const auto begin = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < 100; ++i)
            renderer.draw_bg2(ppu, static_cast<std::int16_t>(i), ppu.bg2_scroll_y,
                frame, TilePriorityPass::low, 172, true, true, true);
        std::uint64_t hash = 14695981039346656037ULL;
        add(hash, frame.pixels()); add(hash, frame.layer_tags()); add(hash, frame.write_coverage());
        std::cout << "hdma=" << hdma << " ms="
            << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count()
            << " digest=" << std::hex << hash << std::dec << '\n';
    }
}
} // namespace
int main(int argc, char** argv) try {
    if (argc == 2 && std::string_view{argv[1]} == "--benchmark") { benchmark(); return 0; }
#ifndef STARFOX_SCENE_SOURCE_ONLY
    if(argc>=3 && argc<=5) {
        const auto rom=starfox::assets::RomImage::load(argv[1]);
        const auto symbols=starfox::assets::SymbolMap::load(argv[2]);
        auto game=std::make_unique<starfox::simulation::GameSimulation>(rom,symbols,"LEVEL1_3",std::span<const std::uint8_t>{},true);
        game->set_god_mode(true);
        const auto ticks=argc>=4?std::stoul(argv[3]):1000U;
        if(ticks>8000) throw std::runtime_error("Bounded corridor probe requires <=8000 ticks");
        for(unsigned tick=0;tick<ticks;++tick) (void)game->tick({});
        if(argc==5) {
            const auto current=symbols.find("CURRENTBG").at(0);
            const auto flags=symbols.find("BGFLAGS").at(0);
            game->map().write_native_word(current,std::uint16_t(symbols.find(argv[4]).at(0)-symbols.find("BGLISTS").at(0)));
            game->map().write_native_byte(flags,game->map().read_native_byte(flags)|4U);
            starfox::simulation::Wdc65816Registers registers;
            registers.status=0x24U;
            game->map().call_native_routine(symbols.find("DOBGREQ_L").at(0),registers,10'000'000U,true);
            game->map().refresh_background_metadata();
            game->map().write_native_byte(flags,game->map().read_native_byte(flags)&~4U);
            game->map().restore_map_state_from_native();
            (void)game->tick({});
        }
        const auto& p=game->map().ppu_state();
        if(ticks>=3000) {
            const auto cruiser=symbols.find("SHIP_4").at(0);
            for(auto h:game->objects().active_handles())
                if(game->objects().at(h).shape==cruiser)
                    throw std::runtime_error("Exterior cruiser survived behind-view removal and re-entered the last corridor");
        }
        std::cout<<"corridor probe tick="<<ticks<<" bg="<<game->map().background()
            <<" mode="<<unsigned(p.background_mode)<<'\n';
        const auto& profile=tunnel_margin(p);
        std::cout<<"fit="<<profile.data[0]<<" rowY="<<p.bg2_scanline_scroll_y[0]<<','<<p.bg2_scanline_scroll_y[112]
            <<" hofs="<<p.bg2_horizontal_offsets[0]<<','<<p.bg2_horizontal_offsets[112]
            <<" scan="<<p.bg2_scanline_scroll_enabled<<" vofs="<<p.bg2_vertical_offsets_enabled<<'\n';
        if(!profile.data[0] && !(p.background_mode==2 && !p.bg2_scanline_scroll_enabled))
            throw std::runtime_error("Actual Space Armada tunnel art failed the margin probe");
        Framebuffer before(400,224),after(400,224);
        const BackgroundRenderer renderer;
        renderer.draw_bg2(p,p.bg2_scroll_x,p.bg2_scroll_y,before,TilePriorityPass::all,72);
        renderer.draw_bg2(p,p.bg2_scroll_x,p.bg2_scroll_y,after,TilePriorityPass::all,72,
            true,true,false,0,{},false,false,0,true,true);
        const auto guard=tunnel_ceiling_guard_page(p);
        if(guard) {
            auto continued=p;
            std::fill_n(continued.bg2_scanline_scroll_y.begin(),10,std::int16_t(guard));
            Framebuffer expected(400,224);
            renderer.draw_bg2(continued,p.bg2_scroll_x,p.bg2_scroll_y,expected,TilePriorityPass::all,72,
                true,true,false,0,{},false,false,0,true,true);
            if(expected.pixels()!=after.pixels()) throw std::runtime_error("Source tunnel ceiling guard did not continue its visible page");
        }
        unsigned changed=0;
        for(unsigned y=0;y<224;++y) for(unsigned x=0;x<400;++x) if(before.get(x,y)!=after.get(x,y)) {
            if(x>=72 && x<328 && !(guard && y<10)) throw std::runtime_error("Actual tunnel native scene pixels changed below its hidden top guard");
            ++changed;
        }
        if(changed<1000) throw std::runtime_error("Actual tunnel margins retained flat bars");
        if(profile.data[0]) {
            auto atlas=p;atlas.tunnel_scene=false;
            if(guard) std::fill_n(atlas.bg2_scanline_scroll_y.begin(),10,std::int16_t(guard));
            Framebuffer authored(400,224);
            renderer.draw_bg2(atlas,p.bg2_scroll_x,p.bg2_scroll_y,authored,TilePriorityPass::all,72);
            const int atlas_width=((p.bg2_screen_size&1)?64:32)*(p.bg2_tile_size_16?16:8);
            unsigned compared=0;
            for(unsigned y=0;y<224;++y) for(unsigned x=0;x<400;++x) {
                if(x>=72 && x<328) continue;
                const int scroll=p.bg2_horizontal_offsets_enabled?p.bg2_horizontal_offsets[y]:p.bg2_scroll_x;
                const int source_x=int(x)-72+((scroll+128)&(atlas_width-1))-128;
                if(source_x<0 || source_x>=atlas_width || !authored.get(x,y)) continue;
                if(authored.get(x,y)!=after.get(x,y))
                    throw std::runtime_error("Actual moving corridor replaced available authored ink at the margin");
                ++compared;
            }
            if(compared<1000) throw std::runtime_error("Actual corridor atlas regression missed its margins");
            std::cout<<"Authored moving tunnel margin samples="<<compared<<'\n';
        }
        std::cout<<"Actual corridor source: fit mask="<<profile.data[0]<<", changed presentation pixels="<<changed
            <<", native 256 columns exact below top guard="<<(guard?10:0)<<'\n';
        return 0;
    }
#endif
    const auto hash = trace();
#ifndef STARFOX_TUNNEL_LEGACY_ORACLE
    // Pin this from the separate pre-optimization executable, not from the new path.
    // Baseline background_renderer.cpp SHA256 D0D8963026E2F5EE01C6F2E4689D9443
    // 09FB1D35F53598D1E44777364810DD16, compiled before changing the renderer.
    // Updated for Mode 2 offset-per-tile columns that follow each scanline's
    // fine scroll (the rasters with column offsets and per-scanline HOFS).
    constexpr std::uint64_t expected = 0xef652e2851ccf4a1ULL;
    if (hash != expected) throw std::runtime_error{"tunnel pixels/coverage/tags/dither/commands changed"};
#endif
    std::cout << "PASS 630 tunnel rasters + 18 ordered command streams: " << std::hex << hash << '\n';
    return 0;
} catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
