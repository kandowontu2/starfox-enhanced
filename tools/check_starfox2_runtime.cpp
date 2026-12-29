#include "starfox/assets/rom.hpp"
#include "starfox/simulation/wdc65816.hpp"
#include "starfox/audio/starfox2_audio.hpp"
#include "starfox/render/background_renderer.hpp"
#include "starfox/render/palette.hpp"
#include "starfox/render/sprite_renderer.hpp"
#include "starfox/render/starfox2_frame.hpp"
#include "../third_party/lodepng/lodepng.h"
#include <array>
#include <iostream>
#include <stdexcept>
#include <fstream>
#include <filesystem>
#include <cstdlib>

// Runs source-built SF2 headlessly through the shared cartridge adapter.
// Unsupported GSU launches are failures, so a blank frame cannot count as a
// successful port. No retail assets are embedded in this checker.
int main(int argc, char** argv) {
    try {
        if (argc < 3 || argc > 5) throw std::runtime_error("usage: check_starfox2_runtime SF2.SFC SYMBOLS.TXT [FRAMES [OUTPUT_PNG]]");
        const auto frames = argc >= 4 ? std::stoul(argv[3]) : 120;
        const auto rom = starfox::assets::RomImage::load(argv[1]);
        const auto symbols = starfox::assets::SymbolMap::load(argv[2]);
        const auto address = [&](const char* name) {
            const auto& entries = symbols.find(name);
            if (entries.size() != 1) throw std::runtime_error(std::string("Missing/ambiguous SF2 symbol ")+name);
            return entries.front();
        };
        starfox::audio::Starfox2Audio audio;
        starfox::simulation::Wdc65816 cpu(rom,&symbols);
        cpu.connect_apu_bus(audio.bus());
        cpu.set_superfx_execution(true);
        cpu.set_video_sync_polling(true);
        starfox::simulation::Wdc65816Registers registers;
        registers.status = 0x34;
        registers.stack = 0x2ff;
        const std::array boundaries{address("TRANSFER_L")};
        // BOOTNMI's physical controller/region probes belong to SNES hardware.
        // The host supplies input and video, while the source still owns RAM
        // initialization, battery data and the complete INTRO game sequence.
        starfox::simulation::Wdc65816TaskResult result;
        if(std::getenv("STARFOX2_CHECK_RESET_BOOT")) {
            result=cpu.begin_long_task(address("STARTBOOT"),registers,boundaries,5'000'000,true);
        } else {
        cpu.call_long(address("STARTSFX_L"),registers,5'000'000,true);
        cpu.call_near(address("INITIALISE_RAM"),registers,5'000'000,true);
        cpu.call_long(address("CHECK_BACKUPRAM_L"),registers,5'000'000,true);
        const auto driver = address("FOX2SND");
        registers.a = static_cast<std::uint8_t>(driver >> 16);
        registers.y = static_cast<std::uint16_t>(driver);
        registers.status = 0x24;
        cpu.call_long(address("TRANSFERSOUNDPROG_L"),registers,5'000'000,true);
        if (!audio.driver_loaded()) throw std::runtime_error("SF2 SPC driver did not load");
        (void)audio.finish_at_cpu_cycle(cpu.source_cpu_cycles());
        cpu.call_long(address("INITIALISE_L"),registers,5'000'000,true);
        result = cpu.begin_long_task(address("INTRO_L"),registers,boundaries,5'000'000,true);
        }
        for (unsigned frame = 0; frame < frames; ++frame) {
            (void)audio.finish_at_cpu_cycle(cpu.source_cpu_cycles());
            if (result.returned) throw std::runtime_error("SF2 boot returned unexpectedly");
            if (!cpu.unknown_superfx_launches().empty()) {
                std::cerr << "Unsupported SF2 GSU entries";
                for (auto entry : cpu.unknown_superfx_launches()) std::cerr << " $" << std::hex << entry;
                std::cerr << '\n';
                return 1;
            }
            result = cpu.resume_task(registers,boundaries,5'000'000,true);
        }
        if (argc == 5) {
            cpu.refresh_source_video();
            const auto& ppu = cpu.ppu_state();
            std::vector<std::uint8_t> rgba;
            starfox::render::Starfox2Compositor{}.draw(ppu,rgba);
            const auto error = lodepng::encode(argv[4],rgba,256,224);
            if (error) throw std::runtime_error(lodepng_error_text(error));
            std::cout << "Captured SF2 background layers, mode " << unsigned(ppu.background_mode)
                << ", main screen " << unsigned(ppu.main_screen) << '\n';
            const auto dump = [&](const char* suffix, auto bytes) {
                auto path = std::filesystem::path(argv[4]);
                path.replace_extension(suffix);
                std::ofstream file(path,std::ios::binary);
                file.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());
            };
            dump(".vram",std::span{ppu.vram});
            dump(".oam",std::span{ppu.oam});
            std::array<std::uint8_t,512> colours{};
            for (std::size_t i = 0; i < ppu.cgram.size(); ++i) {
                colours[i*2] = static_cast<std::uint8_t>(ppu.cgram[i]);
                colours[i*2+1] = static_cast<std::uint8_t>(ppu.cgram[i]>>8);
            }
            dump(".cgram",std::span{colours});
            std::vector<std::uint8_t> memory(131072);
            cpu.read_bytes(0x7e0000,memory);
            dump(".wram",std::span{memory});
            memory.resize(65536);
            cpu.read_bytes(0x700000,memory);
            dump(".gsuram",std::span{memory});
            std::cout << "OBSEL=" << unsigned(ppu.object_select)
                << " BG1=" << ppu.bg1_character_base << '/' << ppu.bg1_screen_base
                << " scroll=" << ppu.bg1_scroll_x << ',' << ppu.bg1_scroll_y
                << " BG2=" << ppu.bg2_character_base << '/' << ppu.bg2_screen_base
                << " scroll=" << ppu.bg2_scroll_x << ',' << ppu.bg2_scroll_y << '\n';
            std::cout << "BG1 flags=" << ppu.bg1_tile_size_16 << '/' << unsigned(ppu.bg1_screen_size)
                << " BG2 flags=" << ppu.bg2_tile_size_16 << '/' << unsigned(ppu.bg2_screen_size)
                << " mosaic=" << unsigned(ppu.mosaic) << " cycles=" << cpu.source_cpu_cycles() << '\n';
            for(unsigned row:{0U,16U,100U,200U}) std::cout << "HDMA " << row << '='
                << ppu.source_scroll[0][row] << ',' << ppu.source_scroll[1][row] << '/'
                << ppu.source_scroll[2][row] << ',' << ppu.source_scroll[3][row] << '\n';
            for (const auto* name : {"KW_GAMEMODE","KW_DEMONUMBER"})
                std::cout << name << '=' << cpu.read16(address(name)) << '\n';
            std::cout << "HDMAEN_GC=" << unsigned(cpu.read8(address("HDMAEN_GC"))) << '\n';
            for(unsigned channel:{2U,3U}) {
                std::cout << "channel" << channel << ':';
                for(unsigned i=0;i<8;++i) std::cout << ' ' << std::hex << unsigned(cpu.read8(0x4300+channel*16+i));
                std::cout << std::dec << '\n';
            }
        }
        std::cout << frames << " SF2 source frame boundaries executed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
