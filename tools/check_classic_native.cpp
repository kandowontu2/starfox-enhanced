// Bounded, startup-inclusive SF1/EX native execution audit.
// Reads one caller-supplied cartridge/symbol pair; writes no assets or audio.
// Link against the existing starfox_core and its normal static dependencies.
#include "starfox/assets/rom.hpp"
#include "starfox/audio/spc700_audio.hpp"
#include "starfox/input/buttons.hpp"
#include "starfox/simulation/game_simulation.hpp"

#include <charconv>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {
bool require_native = false;
namespace sim = starfox::simulation;
constexpr const char* control_schedule = "exercise-v1 period=240 origin=map_start gate=gameplay fire=Y "
    "lr=left40/right40 ud=up60/down60 boost=X:40-47 brake=B:100-107 "
    "roll=L:160-161,164-165/R:200-201,204-205 bomb=A:220";

starfox::input::ButtonMask exercise_buttons(unsigned tick) {
    using namespace starfox::input;
    const auto phase = tick % 240U;
    ButtonMask held = ButtonMask(y | ((phase / 40U) % 2U ? right : left)
        | ((phase / 60U) % 2U ? down : up));
    if (phase >= 40U && phase < 48U) held |= x;
    if (phase >= 100U && phase < 108U) held |= b;
    if ((phase >= 160U && phase < 162U) || (phase >= 164U && phase < 166U)) held |= left_shoulder;
    if ((phase >= 200U && phase < 202U) || (phase >= 204U && phase < 206U)) held |= right_shoulder;
    if (phase == 220U) held |= a;
    return held;
}

void help(std::ostream& out) {
    out << "Usage: check_classic_native ROM SYMBOLS [options]\n"
        << "  --maps-only [N]     Audit the supported level-entry catalog; default 30 ticks\n"
        << "  --gameplay-ticks N  Opening gameplay duration; default 240 source ticks\n"
        << "  --intro-ticks N     Intro completion limit; default 600 SF1 / 2200 EX\n"
        << "  --require-native    Reject interpreter fallback, including startup\n"
        << "  --exercise-controls Deterministic gameplay fire/steering/boost/brake/roll/bombs\n"
        << "  --help             Show this help\n"
        << "Tick limits: 1..20000. Default: startup + complete intro + opening LEVEL1_1.\n"
        << "PASS covers only the selected entries, inputs and tick bounds.\n"
        << "Controls use zero-based ticks, reset per map, no Start/Select; L/R mean shoulders.\n"
        << control_schedule << '\n';
}

unsigned ticks(std::string_view value) {
    unsigned result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()
        || result == 0 || result > 20000)
        throw std::invalid_argument("Tick limits must be decimal integers in 1..20000");
    return result;
}

bool receipt(const char* cartridge, const std::string& entry, const char* phase,
             const sim::GameSimulation& game, unsigned count, bool exercise_controls = false) {
    const auto c = game.map().execution_coverage();
    const auto g = game.map().superfx_execution_coverage();
    const auto& unknown = game.map().unknown_superfx_launches();
    std::cout << cartridge << ' ' << entry << ' ' << phase << " ticks=" << count
        << " flow=" << unsigned(game.flow_state())
        << " translated=" << c.translated_dispatch_instructions
        << " native=" << c.native_instructions << " generic=" << c.generic_instructions
        << " hidden_mismatch=" << c.translated_opcode_mismatches
        << " bootstrap=" << c.bootstrap_instructions << " interrupts=" << c.interrupt_entries
        << " debug=" << c.debug_instructions << " gsu_generic=" << g.generic_instructions
        << " unknown_gsu=" << unknown.size() << " first_generic=$" << std::hex << c.first_generic_pc
        << " first_mismatch=$" << c.first_mismatch_pc << " first_gsu_generic=$" << g.first_generic_pc
        << " first_unknown_gsu=$" << (unknown.empty() ? UINT32_MAX : unknown.front()) << std::dec
        << " controls=" << (exercise_controls ? control_schedule : "none") << '\n';
    const bool executed = c.translated_dispatch_instructions + c.native_instructions != 0;
    const bool clean = executed && !c.generic_instructions && !c.translated_opcode_mismatches
        && !c.debug_instructions && !g.generic_instructions && unknown.empty();
    if (!clean) std::cerr << "FAIL native coverage: " << cartridge << ' ' << entry << ' ' << phase << '\n';
    return clean;
}

bool audit(const char* cartridge, const starfox::assets::RomImage& rom,
           const starfox::assets::SymbolMap& symbols, const std::string& entry,
           unsigned limit, bool intro, bool exercise_controls = false) {
    std::cout << "BEGIN " << cartridge << ' ' << entry << " diagnostics=1\n" << std::flush;
    sim::GameSimulation game{rom, symbols, entry, {}, !intro, true,
        require_native ? starfox::simulation::ExecutionPolicy::NativeOnly
                       : starfox::simulation::ExecutionPolicy::AllowInterpreter};
    game.set_timing_mode(sim::TimingMode::original_speed);
    const bool controls = exercise_controls && !intro;
    bool ok = receipt(cartridge, entry, "startup", game, 0, controls);
    starfox::input::InputLatch input;
    starfox::audio::Spc700Audio audio;
    std::uint32_t exit_intro{};
    if (intro) {
        const auto& addresses = symbols.find("EXITINTRO");
        if (addresses.empty()) throw std::runtime_error("Missing EXITINTRO symbol");
        exit_intro = addresses.front();
        for (unsigned frame = 0; frame < 24; ++frame) game.present_frame();
    }
    unsigned count = 0;
    bool reached = false;
    try {
        for (; count < limit;) {
            input.sample(controls && game.flow_state() == sim::GameFlowState::gameplay
                ? exercise_buttons(count) : starfox::input::ButtonMask{});
            const auto result = game.tick(input.consume());
            // Advance the original SPC cadence, retaining no PCM output.
            (void)audio.render_logic_tick(result.audio_port_writes);
            game.synchronize_apu_output_ports(audio.output_ports());
            ++count;
            if (intro && game.map().read_native_byte(exit_intro)) {reached = true; break;}
            if (!intro && game.flow_state() == sim::GameFlowState::gameplay) reached = true;
        }
    } catch (...) {
        (void)receipt(cartridge, entry, "exception", game, count, controls);
        throw;
    }
    ok = receipt(cartridge, entry, "final", game, count, controls) && ok;
    if (!reached) {
        std::cerr << "FAIL phase coverage: " << entry
            << (intro ? " did not reach EXITINTRO" : " did not enter gameplay") << '\n';
        ok = false;
    }
    return ok;
}

bool audit_maps(const char* cartridge, const starfox::assets::RomImage& rom,
                const starfox::assets::SymbolMap& symbols, bool original, unsigned limit,
                bool exercise_controls = false) {
    std::vector<std::uint8_t> levels;
    bool ok;
    {
        sim::GameSimulation catalog{rom, symbols, "LEVEL1_1", {}, true, true};
        levels = catalog.selectable_levels();
        ok = receipt(cartridge, "LEVEL1_1", "map_catalog_startup", catalog, 0, exercise_controls);
    }
    // The actual supported selector restricts these to shipped routes, as in
    // the simulation substrate tests. OFF and arbitrary data labels are excluded.
    const unsigned expected = original ? 19U : 40U;
    unsigned attempted = 0, passed = 0;
    for (auto id : levels) {
        if (!id) continue;
        const auto entry = "LEVEL" + std::to_string(id / 10U) + '_' + std::to_string(id % 10U);
        ++attempted;
        try {
            const bool clean = audit(cartridge, rom, symbols, entry, limit, false, exercise_controls);
            passed += clean;
            ok = clean && ok;
        } catch (const sim::Wdc65816ExecutionError& error) {
            std::cerr << "FAIL map exception: " << entry << " execution_entry=$" << std::hex
                << error.entry_address() << " execution_pc=$" << error.program_address() << std::dec
                << " instructions=" << error.instructions() << ": " << error.what() << '\n';
            ok = false;
        } catch (const std::exception& error) {
            std::cerr << "FAIL map exception: " << entry << ": " << error.what() << '\n';
            ok = false;
        }
    }
    std::cout << "MAPS " << cartridge << " passed=" << passed << " attempted=" << attempted
        << " expected=" << expected << " source_ticks_each=" << limit
        << " controls=" << (exercise_controls ? control_schedule : "none") << '\n';
    if (attempted != expected) {
        std::cerr << "FAIL supported level-entry catalog count\n";
        ok = false;
    }
    return ok;
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view{argv[1]} == "--help") {help(std::cout); return 0;}
        if (argc < 3) {help(std::cerr); return 2;}
        bool maps_only = false, exercise_controls = false;
        unsigned map_ticks = 30, gameplay_ticks = 240, intro_ticks = 0;
        for (int index = 3; index < argc; ++index) {
            const std::string_view option{argv[index]};
            if (option == "--help") {help(std::cout); return 0;}
            if (option == "--require-native") require_native = true;
            else if (option == "--exercise-controls") exercise_controls = true;
            else if (option == "--maps-only") {
                maps_only = true;
                if (index + 1 < argc && std::string_view{argv[index + 1]}.find("--") != 0)
                    map_ticks = ticks(argv[++index]);
            } else if (option == "--gameplay-ticks" || option == "--intro-ticks") {
                if (index + 1 == argc) throw std::invalid_argument("Missing tick limit");
                (option == "--gameplay-ticks" ? gameplay_ticks : intro_ticks) = ticks(argv[++index]);
            } else throw std::invalid_argument("Unknown option: " + std::string(option));
        }
        const auto rom = starfox::assets::RomImage::load(argv[1]);
        const auto symbols = starfox::assets::SymbolMap::load(argv[2]);
        if (symbols.find("LEVEL1_1").empty() || symbols.find("INTROMAP").empty())
            throw std::invalid_argument("Supply a matching supported SF1/EX cartridge and symbol table");
        const bool original = symbols.find("PLANETSEQ2_L").empty();
        const char* cartridge = original ? "SF1" : "EX";
        bool ok;
        if (maps_only) ok = audit_maps(cartridge, rom, symbols, original, map_ticks, exercise_controls);
        else {
            ok = audit(cartridge, rom, symbols, "INTROMAP", intro_ticks ? intro_ticks : original ? 600U : 2200U, true);
            ok = audit(cartridge, rom, symbols, "LEVEL1_1", gameplay_ticks, false, exercise_controls) && ok;
        }
        std::cout << (ok ? "PASS" : "FAIL") << " bounded startup-inclusive classic native coverage\n";
        return ok ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "Classic native checker: " << error.what() << '\n';
        return 2;
    }
}
