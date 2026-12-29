#pragma once

#include <array>
#include <string_view>

namespace starfox::simulation {

// These IDs are stored in pregame.cfg. Menu order can change independently.
enum class Experience {
    original = 0,
    starfox_ex = 1,
    starfox2 = 2,
};

struct ExperienceEntry {
    Experience id;
    std::string_view label;
};

inline constexpr std::array experience_menu{
    ExperienceEntry{Experience::original, "ORIGINAL"},
    ExperienceEntry{Experience::starfox_ex, "STARFOX EX"},
    ExperienceEntry{Experience::starfox2, "STARFOX 2"},
};

constexpr bool valid_experience_id(int value) {
    for (const auto& entry : experience_menu)
        if (static_cast<int>(entry.id) == value) return true;
    return false;
}

constexpr std::string_view experience_label(Experience id) {
    for (const auto& entry : experience_menu)
        if (entry.id == id) return entry.label;
    return "UNAVAILABLE";
}

constexpr Experience cycle_experience(Experience current, bool backwards) {
    const auto count = experience_menu.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (experience_menu[i].id == current)
            return experience_menu[(i + (backwards ? count - 1 : 1)) % count].id;
    }
    return Experience::original;
}

} // namespace starfox::simulation
