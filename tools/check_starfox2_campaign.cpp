#include "starfox/simulation/starfox2_session.hpp"
#include "starfox/input/buttons.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

// Controller transcript only. Each row holds a decimal source-slice duration
// and a hexadecimal SNES button mask. Start from a clean in-memory battery.
int main(int argc, char** argv) {
    try {
        if (argc != 4 && argc != 5) throw std::runtime_error("Expected ROM, symbols, input transcript and optional --require-native, --check-initials or --check-initials-input");
        const bool type_initials=argc==5 && std::string_view(argv[4])=="--check-initials-input";
        const bool initials=type_initials || (argc==5 && std::string_view(argv[4])=="--check-initials");
        const bool require_native=initials || (argc==5 && std::string_view(argv[4])=="--require-native");
        if(argc==5 && !require_native)throw std::runtime_error("Unknown campaign checker option");
        starfox::simulation::Starfox2Session game{
            starfox::assets::RomImage::load(argv[1]), starfox::assets::SymbolMap::load(argv[2]),{},0,true,
            require_native?starfox::simulation::ExecutionPolicy::NativeOnly:starfox::simulation::ExecutionPolicy::AllowInterpreter};
        const auto startup_cpu=game.cpu_execution_coverage();const auto startup_gsu=game.gsu_execution_coverage();
        game.reset_execution_coverage();
        const auto report_phase=[](const auto& cpu,const auto& gsu,const char* phase) {
            std::cout<<"execution-coverage phase="<<phase<<" cpu_bootstrap="<<cpu.bootstrap_instructions
                <<" cpu_translated_direct="
                <<cpu.translated_dispatch_instructions-cpu.translated_opcode_mismatches
                <<" cpu_native="<<cpu.native_instructions<<" cpu_generic="<<cpu.generic_instructions
                <<" cpu_opcode_mismatches="<<cpu.translated_opcode_mismatches
                <<" cpu_interrupts="<<cpu.interrupt_entries<<" cpu_debug="<<cpu.debug_instructions
                <<" gsu_translated="<<gsu.translated_instructions<<" gsu_fill="<<gsu.native_fill_instructions
                <<" gsu_plot="<<gsu.native_plot_instructions<<" gsu_generic="<<gsu.generic_instructions
                <<" gsu_bootstrap="<<gsu.bootstrap_instructions<<" first_cpu_generic="<<std::hex<<cpu.first_generic_pc
                <<" first_cpu_mismatch="<<cpu.first_mismatch_pc<<" first_gsu_generic="<<gsu.first_generic_pc<<std::dec<<'\n';
            return cpu.generic_instructions==0 && cpu.translated_opcode_mismatches==0 && gsu.generic_instructions==0;
        };
        const auto report_coverage=[&] {
            const bool startup=report_phase(startup_cpu,startup_gsu,"startup");
            const bool campaign=report_phase(game.cpu_execution_coverage(),game.gsu_execution_coverage(),"campaign");
            return startup && campaign;
        };
        std::ifstream replay(argv[3]);
        if (!replay) throw std::runtime_error("Cannot open campaign input transcript");
        unsigned remaining{}, buttons{}, old_mode = ~0U, ending{}, planets{}, carriers{};
        bool final_base{}, pilot_down{}, map{}, heard_audio{};
        unsigned score_slices{}, active_slices{}, quiet_slices{};
        bool result_seen{};
        for (unsigned i = 0; i < 180000; ++i) {
            // Branch only through the controller. Keep the final approach
            // held five slices longer to exercise the last-pilot loss route.
            if (initials && i >= 77567) {
                buttons = i > 81000 && i % 120 < 16 && !score_slices ? starfox::input::start : 0;
            } else if (initials && !type_initials && i >= 73591) {
                // Retain the original loss route's final turn. Continuing
                // the victory route's rapid fire here also types initials.
                buttons = starfox::input::b | starfox::input::y | starfox::input::right;
            } else if (initials && i >= 70092 && i < 70097) {
                if (!final_base) throw std::runtime_error("Missing final approach");
            } else if (!ending) {
                if (!remaining) {
                    replay >> std::ws;
                    if (replay.eof()) {
                        (void)report_coverage();
                        throw std::runtime_error("Campaign inputs ended before credits at slice "
                            + std::to_string(i) + ", mode " + std::to_string(game.source_word("KW_GAMEMODE"))
                            + ", game frame " + std::to_string(game.source_word("GAMEFRAME")));
                    }
                    if (!(replay >> std::dec >> remaining >> std::hex >> buttons) || !remaining || buttons > 65535)
                        throw std::runtime_error("Invalid campaign input at slice " + std::to_string(i));
                }
                --remaining;
            } else {
                buttons = i > ending + 15000 && i % 240 < 25 ? starfox::input::start : 0;
            }
            const auto frame = game.advance(static_cast<starfox::input::ButtonMask>(buttons));
            if (!heard_audio) for (auto sample : frame.audio) heard_audio |= sample != 0;
            const auto mode = game.source_word("KW_GAMEMODE");
            if (mode != old_mode || i % 5000 == 0) {
                std::cout << i << " mode " << mode << " difficulty " << (game.source_word("KDIFFICULTY") & 255)
                    << " result " << (game.source_word("KX_RESULT") & 255)
                    << " demo " << game.source_word("KW_DEMONUMBER") << " frame " << game.source_word("GAMEFRAME") << std::endl;
                old_mode = mode;
            }
            if (mode == 7) {
                map = true;
                planets = game.source_word("KX_PLANETCLEARCNT") & 255;
                carriers = game.source_word("KX_BATTLESHIPCLEARCNT") & 255;
            }
            pilot_down |= mode == 3;
            final_base |= mode == 1 && game.source_word("KX_MISSIONTYPE") == 8;
            if (initials) {
                result_seen |= final_base && mode == 8 && (game.source_word("KX_RESULT") & 255) == 1;
                if (mode != 9 || !result_seen) {
                    if (score_slices) throw std::runtime_error("Left initials before the audio check completed");
                    continue;
                }
                bool signal{};
                for (auto sample : frame.audio) signal |= sample > 32 || sample < -32;
                active_slices += signal;
                quiet_slices = signal ? 0 : quiet_slices + 1;
                if (quiet_slices >= 120) throw std::runtime_error("Sustained silence at initials");
                if (++score_slices < 1200) continue;
                if (!report_coverage() || active_slices < 600)
                    throw std::runtime_error("Initials native execution or audio coverage failed");
                std::cout << "Initials audio active on " << active_slices << " of 1200 slices\n";
                return 0;
            }
            if (!ending && final_base && mode == 4 && game.source_word("KW_DEMONUMBER") == 28)
                ending = i;
            if (mode == 8 && (game.source_word("KX_RESULT") & 255) == 2 && ending
                    && map && pilot_down && planets == 2 && carriers == 2 && heard_audio
                    && game.battery_data().size() == 310) {
                std::cout << "Campaign cleared, credits and victory result verified\n";
                const bool native=report_coverage();
                if(require_native && !native)throw std::runtime_error("Campaign used generic source instruction execution");
                return 0;
            }
        }
        (void)report_coverage();
        throw std::runtime_error(initials ? "Initials were not reached" : "Victory result was not reached");
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
