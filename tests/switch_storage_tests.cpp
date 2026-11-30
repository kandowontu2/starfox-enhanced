#include "starfox/app/runtime_input.hpp"
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
void check(const std::filesystem::path& directory) {
    using namespace starfox::app;
    if (pregame_settings_path() != directory / "pregame.cfg"
        || hud_layout_settings_path() != directory / "hud-layout.cfg"
        || touch_layout_settings_path() != directory / "touch-layout.cfg"
        || input_bindings_path() != directory / "input-bindings.cfg"
        || starfox_ex_save_ram_path() != directory / "starfox-ex.srm"
        || single_instance_lock_path() != directory / "runtime.lock")
        throw std::runtime_error("Switch writable files escaped the NRO directory");
}
}
int main() {
    using namespace starfox::app;
    check("sdmc:/switch/StarFoxEnhanced");
    set_portable_data_directory("sdmc:/switch/My Renamed Star Fox");
    check("sdmc:/switch/My Renamed Star Fox");
    for (const auto* invalid : {"", "relative/folder", "/host/absolute"}) {
        bool rejected = false;
        try { set_portable_data_directory(invalid); }
        catch (const std::invalid_argument&) { rejected = true; }
        if (!rejected) throw std::runtime_error("Accepted a non-Switch data directory");
        check("sdmc:/switch/My Renamed Star Fox");
    }
    std::cout << "Switch storage policy passed (host-only, no console I/O).\n";
}
