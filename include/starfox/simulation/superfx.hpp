#pragma once

#include "starfox/simulation/execution_policy.hpp"

#include <cstddef>
#include <cstdint>
#include <array>
#include <memory>
#include <span>

namespace starfox::simulation {
struct SuperFxExecutionCoverage {
    std::uint64_t translated_instructions{},native_fill_instructions{},native_plot_instructions{};
    std::uint64_t generic_instructions{},bootstrap_instructions{};
    std::uint32_t first_generic_pc{UINT32_MAX};
};
struct SuperFxInstructionState {
    std::uint32_t address{};
    std::uint8_t opcode{};
    std::array<std::uint16_t, 16> registers{};
};

struct SuperFxPlotState {
    std::uint8_t x{}, y{}, colour{}, bits_per_pixel{};
    std::uint16_t screen_base{}, screen_height{};
};

// Called only at requested instruction addresses and STOP instructions. The
// watched-address storage and context must outlive the observer connection.
// Reinstall the observer when changing the contents of the address list.
struct SuperFxInstructionObserver {
    void* context{};
    std::span<const std::uint32_t> addresses;
    void (*before_instruction)(void*, const SuperFxInstructionState&){};
    void (*plot)(void*, const SuperFxPlotState&){};
    // Permits batching across plot callbacks. The callback may record pixels,
    // but must not mutate the GSU, its memory, or the observer connection or
    // watched addresses, including indirectly through another callback.
    bool plot_is_read_only{false};
};

class SuperFx {
public:
    SuperFx(std::span<const std::uint8_t> rom, std::span<std::uint8_t> ram);
    SuperFx(std::span<const std::uint8_t> rom, std::span<std::uint8_t> ram, ExecutionPolicy policy);
    ~SuperFx();
    SuperFx(const SuperFx&) = delete;
    SuperFx& operator=(const SuperFx&) = delete;
    [[nodiscard]] std::uint8_t read_io(std::uint16_t address);
    void write_io(std::uint16_t address, std::uint8_t value);
    [[nodiscard]] std::size_t run(std::size_t instruction_limit = 20'000'000);
    [[nodiscard]] bool irq_pending() const noexcept;
    [[nodiscard]] ExecutionPolicy execution_policy() const noexcept;
    void set_instruction_observer(SuperFxInstructionObserver observer) noexcept;
    // Opt-in per-instance counters; callbacks retain their usual semantics.
    void set_execution_diagnostics(bool enabled) noexcept;
    void reset_execution_coverage() noexcept;
    [[nodiscard]] SuperFxExecutionCoverage execution_coverage() const noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace starfox::simulation
