#include "starfox/render/palette.hpp"
#include "starfox/render/starfox2_frame.hpp"
#include "starfox/render/starfox2_presentation.hpp"
#include "starfox/simulation/starfox2_session.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

// Exercise the final compositor. A moving offscreen buffer by itself does
// not prove the player sees the interpolation on the active bitmap plane.
int main(int argc, char** argv) {
    using namespace starfox;
    try {
        if (argc != 4) throw std::runtime_error("Expected ROM, symbols and controller transcript");
        const auto rom = assets::RomImage::load(argv[1]);
        const auto symbols = assets::SymbolMap::load(argv[2]);
        const assets::ShapeDecoder decoder{rom, symbols};
        for (const auto descriptor : {0x4004, 0x4084, 0x4984, 0x4a84, 0x4b84}) {
            const auto texture = decoder.texture(descriptor);
            if (!texture) throw std::runtime_error("SF2 texture selector rejected");
            for (unsigned y=0;y<=texture->v_mask;++y) for (unsigned x=0;x<=texture->u_mask;++x) {
                const auto packed = rom.read8(texture->address + 256*y + x);
                if (texture->texels[y*(texture->u_mask+1)+x] != ((descriptor&128) ? packed>>4 : packed&15))
                    throw std::runtime_error("Wrong SF2 texture plane");
            }
        }
        simulation::Starfox2Session game{rom, symbols};
        render::Starfox2Presentation presenter{rom, symbols};
        render::Starfox2Compositor compositor, native;
        std::ifstream inputs(argv[3]);
        std::chrono::nanoseconds time{};
        unsigned ticks{}, buttons{};
        bool map_verified{}, motion{}, intro_motion{};
        constexpr unsigned width = 398, origin = (width - 256) / 2;
        std::vector<std::uint8_t> world, first, second;
        for (unsigned i = 0; i < 6700 && (!motion || i <= 5700); ++i) {
            if (!ticks && (!(inputs >> std::dec >> ticks >> std::hex >> buttons) || !ticks))
                throw std::runtime_error("Invalid input transcript");
            --ticks;
            time += game.advance(static_cast<input::ButtonMask>(buttons)).duration;
            const auto& scene = game.scene_frame();
            const auto& ppu = game.ppu_state();
            const bool changed = scene.generation != presenter.generation();
            if (changed) presenter.capture(scene, game.source_word("KW_GAMEMODE"), time);
            if (i == 84 || i == 5700) {
                presenter.draw(width, 1, 1., game.can_replace_bitmap());
                if (i == 84) {
                    const auto models = presenter.models();
                    const bool recovered = std::any_of(scene.draws.begin(), scene.draws.end(), [&](const auto& draw) {
                        return draw.native_culled && std::any_of(models.begin(), models.end(), [&](const auto& model) {
                            return model.key == (std::uint64_t(draw.source_key) << 1);
                        });
                    });
                    if (!recovered) throw std::runtime_error("Missing widescreen intro models");
                } else {
                    // The close beam crosses the old right edge with its origin behind the camera.
                    const auto edge = origin + scene.screen.x1 * 8 + scene.screen.width;
                    const auto coverage = presenter.frame().write_coverage();
                    bool crosses{};
                    for (unsigned y = 0; y < 224; ++y)
                        crosses |= coverage[y * width + edge - 1] && coverage[y * width + edge + 1];
                    if (!crosses) throw std::runtime_error("Flight beam clipped at original viewport");
                }
            }
            const bool intro = i < 1200 && game.source_word("KW_GAMEMODE") == 4;
            if (i != 220 && i != 3000 && ((!intro && i < 5400) || (intro && intro_motion) || !changed || scene.draws.empty())) continue;
            const auto compose = [&](double alpha, auto& output) {
                presenter.draw(width, 1, alpha, game.can_replace_bitmap());
                render::expand_rgba(presenter.frame(), world, render::decode_bgr555_palette(ppu.cgram));
                render::Starfox2FrameOptions options;
                options.bitmap_screen = &scene.screen;
                if (!presenter.replaces_native_bitmap()) options.reference_bitmap_pixels = scene.native_pixels;
                options.world_frame = &presenter.frame();
                options.world_rgba = world;
                options.source_origin_x = origin;
                options.replace_bitmap = presenter.replaces_native_bitmap();
                options.extend_bitmap_horizontal = true;
                compositor.draw(ppu, output, options);
            };
            compose(.25, first);
            if (i == 220) {
                native.draw(ppu, second);
                unsigned gold{}, retained{};
                for (unsigned y=84;y<140;++y) for (unsigned x=20;x<236;++x) {
                    const auto j=(y*width+origin+x)*4, k=(y*256+x)*4;
                    if (second[k]>200 && second[k+1]>80 && second[k+2]<100) {
                        ++gold;
                        if (first[j]>=200 && first[j+1]>=80 && first[j+2]<100) ++retained;
                    }
                }
                if (gold<1000) throw std::runtime_error("Missing source lettering");
                // The cycling fire texture can differ from the previous VRAM transfer.
                if (retained*10 < gold*8) throw std::runtime_error("Opening lettering lost source fire palette");
                continue;
            }
            if (i == 3000) {
                native.draw(ppu, second);
                for (unsigned y = 0; y < 224; ++y)
                    if (!std::equal(second.begin() + y * 1024, second.begin() + (y + 1) * 1024,
                            first.begin() + (y * width + origin) * 4))
                        throw std::runtime_error("3D drawing leaked into the mission briefing");
                map_verified = true;
                continue;
            }
            compose(.75, second);
            for (unsigned y = 0; y < 224; ++y) {
                const auto offset = (y * width + origin) * 4;
                (intro ? intro_motion : motion) |= !std::equal(first.begin() + offset, first.begin() + offset + 1024,
                    second.begin() + offset);
            }
        }
        if (!intro_motion) throw std::runtime_error("Intro did not interpolate in native viewport");
        if (!map_verified || !motion) throw std::runtime_error("No interpolated flight in native viewport");
        std::cout << "Verified original briefing and composited in-flight motion\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
