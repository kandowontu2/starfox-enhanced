#include "starfox/simulation/starfox2_session.hpp"
#include "starfox/assets/starfox2_localization.hpp"
#include "starfox/audio/starfox2_audio.hpp"
#include "starfox/simulation/wdc65816.hpp"
#include <array>
#include <cstdlib>
#include <stdexcept>
#include <string>

namespace starfox::simulation {

struct Starfox2Session::Impl {
    assets::RomImage rom;
    assets::SymbolMap symbols;
    audio::Starfox2Audio audio;
    Wdc65816 cpu;
    Wdc65816Registers registers;
    Wdc65816TaskResult task;
    std::array<std::uint32_t, 1> boundaries;
    std::uint32_t battery_begin{}, battery_size{};
    std::uint64_t previous_cycles{}, duration_remainder{};
    static constexpr std::size_t instruction_budget = 5'000'000;
    static constexpr std::uint64_t logical_bus_hz = 228U * 262U * 60U;

    std::uint32_t symbol(std::string_view name) const {
        const auto& values = symbols.find(std::string{name});
        if (values.size() != 1)
            throw std::runtime_error{"Missing or ambiguous SF2 symbol: " + std::string{name}};
        return values.front();
    }
    void call(std::string_view name) {
        cpu.call_long(symbol(name), registers, instruction_budget, true);
    }
    void sound(std::string_view name, bool program = false) {
        const auto data = symbol(name);
        registers.a = static_cast<std::uint8_t>(data >> 16U);
        registers.y = static_cast<std::uint16_t>(data);
        registers.status = 0x24; // source KSoundTrans: a8, i16
        if (!program) {
            const auto flag = symbol("KW_SOUNDFLAG");
            cpu.write8(flag, static_cast<std::uint8_t>(cpu.read8(flag)
                & ~symbol("KSF_ADDRCHANGE")));
        }
        call(program ? "TRANSFERSOUNDPROG_L" : "INITIAL_SOUND_L");
        (void)audio.finish_at_cpu_cycle(cpu.source_cpu_cycles());
    }
    void start_game_flow(bool test_ending=false) {
        call("READ_BACKUPRAM_COINDATA_L");
        call("READ_BACKUPRAM_SOUNDMODE_L");
        registers.status = 0x34;
        call("INITIALISE_L");
        if(test_ending) {
            // INTRO_L writes the title demo number during setup. Select the
            // ending only at its dispatch point, before the table lookup.
            const std::array dispatch{symbol("JUMP_DEMO")};
            task=cpu.begin_long_task(symbol("INTRO_L"),registers,dispatch,instruction_budget,true);
            if(task.returned || task.stop_address!=dispatch.front())
                throw std::runtime_error{"SF2 ending test missed demo dispatch"};
            cpu.write16(symbol("KW_DEMONUMBER"),28);
            return;
        }
        task = cpu.begin_long_task(symbol("INTRO_L"), registers, boundaries,
            instruction_budget, true);
    }
    Impl(assets::RomImage image, assets::SymbolMap names,
        std::span<const std::uint8_t> battery, std::uint8_t language,bool diagnostics,ExecutionPolicy policy)
        : rom(assets::localize_starfox2_rom(image.bytes(), names, language)),
          symbols(std::move(names)), cpu(rom, &symbols,policy),
          boundaries{symbol("TRANSFER_L")} {
        cpu.set_execution_diagnostics(diagnostics);
        battery_begin = symbol("M_BACKUPRAM_START");
        const auto end = symbol("M_BACKUPRAM_END");
        if (battery_begin < 0x700000U || end <= battery_begin || end > 0x710000U)
            throw std::runtime_error{"Invalid SF2 battery RAM layout"};
        battery_size = end - battery_begin;
        if (!battery.empty()) {
            if (battery.size() != battery_size)
                throw std::runtime_error{"Invalid SF2 battery save size"};
            cpu.write_bytes(battery_begin, battery);
        }
        cpu.connect_apu_bus(audio.bus());
        cpu.set_superfx_execution(true);
        cpu.set_video_sync_polling(true);
        registers.status = 0x34;
        registers.stack = 0x2ff;
        // Physical region/controller probes are host responsibilities. Keep
        // the remaining source initialization and sound-overlay order.
        call("STARTSFX_L");
        cpu.call_near(symbol("INITIALISE_RAM"), registers, instruction_budget, true);
        call("CHECK_BACKUPRAM_L");
        cpu.write16(symbol("BACKUP_WRITEFLAG"), 0);
        sound("FOX2SND", true);
        if (!audio.driver_loaded()) throw std::runtime_error{"SF2 sound driver did not load"};
        sound("FFSET1");
        sound("FFSET2");
        cpu.set_source_slice_cycles(228U * 262U);
        start_game_flow(std::getenv("STARFOX_TEST_HIDDEN") && std::getenv("STARFOX_TEST_FRAMES")
            && std::getenv("STARFOX_TEST_DATA_DIRECTORY") && std::getenv("STARFOX_TEST_SF2_ENDING"));
        (void)audio.finish_at_cpu_cycle(cpu.source_cpu_cycles());
        previous_cycles = cpu.source_cpu_cycles();
    }
};

Starfox2Session::Starfox2Session(assets::RomImage rom, assets::SymbolMap symbols,
    std::span<const std::uint8_t> battery, std::uint8_t language,bool diagnostics)
    : Starfox2Session(std::move(rom),std::move(symbols),battery,language,diagnostics,
        detail::legacy_game_execution_policy()) {}
Starfox2Session::Starfox2Session(assets::RomImage rom,assets::SymbolMap symbols,
    std::span<const std::uint8_t> battery,std::uint8_t language,bool diagnostics,ExecutionPolicy policy)
    : impl_(std::make_unique<Impl>(std::move(rom),std::move(symbols),battery,language,diagnostics,policy)) {}
ExecutionPolicy Starfox2Session::execution_policy() const noexcept {return impl_->cpu.execution_policy();}
Starfox2Session::~Starfox2Session() = default;
void Starfox2Session::set_sf2_command_observer(Starfox2CommandObserver observer) noexcept {
    impl_->cpu.set_sf2_command_observer(observer);
}
void Starfox2Session::set_execution_diagnostics(bool enabled) noexcept {impl_->cpu.set_execution_diagnostics(enabled);}
void Starfox2Session::reset_execution_coverage() noexcept {impl_->cpu.reset_execution_coverage();}
Wdc65816ExecutionCoverage Starfox2Session::cpu_execution_coverage() const noexcept {return impl_->cpu.execution_coverage();}
SuperFxExecutionCoverage Starfox2Session::gsu_execution_coverage() const noexcept {return impl_->cpu.superfx_execution_coverage();}

Starfox2Frame Starfox2Session::advance(input::ButtonMask primary, input::ButtonMask secondary) {
    auto& state = *impl_;
    state.cpu.write16(0x4218, primary);
    state.cpu.write16(0x421a, secondary);
    if (state.task.returned) {
        // BOOTNMI restarts the source after an ending; preserve battery data.
        state.registers.status = 0x34;
        state.registers.stack = 0x2ff;
        state.registers.data_bank = 0;
        state.registers.direct = 0;
        state.call("STARTSFX_L");
        state.cpu.call_near(state.symbol("INITIALISE_RAM"), state.registers,
            Impl::instruction_budget, true);
        state.start_game_flow();
    } else {
        state.task = state.cpu.resume_task(state.registers, state.boundaries,
            Impl::instruction_budget, true);
    }
    const auto cycles = state.cpu.source_cpu_cycles();
    const auto numerator = (cycles - state.previous_cycles) * 1'000'000'000ULL
        + state.duration_remainder;
    state.previous_cycles = cycles;
    state.duration_remainder = numerator % Impl::logical_bus_hz;
    state.cpu.refresh_source_video();
    return {std::chrono::nanoseconds{numerator / Impl::logical_bus_hz},
        state.audio.finish_at_cpu_cycle(cycles)};
}

const SnesPpuState& Starfox2Session::ppu_state() const noexcept { return impl_->cpu.ppu_state(); }
const Starfox2SceneFrame& Starfox2Session::scene_frame() const noexcept {
    return impl_->cpu.starfox2_scene_frame();
}
std::vector<std::uint8_t> Starfox2Session::battery_data() const {
    std::vector<std::uint8_t> result(impl_->battery_size);
    impl_->cpu.read_bytes(impl_->battery_begin, result);
    return result;
}
std::uint16_t Starfox2Session::source_word(std::string_view name) const {
    return source_ram_word(impl_->symbol(name));
}
std::uint16_t Starfox2Session::source_ram_word(std::uint32_t address) const {
    const auto value = impl_->cpu.peek_ram16(address);
    if (!value) throw std::invalid_argument{"SF2 inspection address is outside RAM"};
    return *value;
}
} // namespace starfox::simulation
