#pragma once

#include <cstdlib>

namespace starfox::simulation {
enum class ExecutionPolicy { NativeOnly, AllowInterpreter };

namespace detail {
// Staged, test-only opt-in for legacy normal-game constructors. Explicit
// policy overloads never consult the environment; diagnostics are independent.
inline ExecutionPolicy legacy_game_execution_policy() noexcept {
    const auto* value = std::getenv("STARFOX_TEST_NATIVE_ONLY");
    return value && value[0] == '1' && value[1] == '\0'
        ? ExecutionPolicy::NativeOnly : ExecutionPolicy::AllowInterpreter;
}
}
}
