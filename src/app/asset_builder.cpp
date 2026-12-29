#include "starfox/assets/runtime_import.hpp"
#include "starfox/assets/starfox2_bundle.hpp"
#include "starfox/assets/embedded.hpp"
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::vector<std::uint8_t> read_file(const std::filesystem::path& path) {
    std::ifstream stream{path, std::ios::binary};
    if (!stream) {
        throw std::runtime_error{"unable to open file: " + path.string()};
    }
    return {
        std::istreambuf_iterator<char>{stream},
        std::istreambuf_iterator<char>{},
    };
}

void write_file(const std::filesystem::path& path,
    std::span<const std::uint8_t> bytes) {
    std::error_code error;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), error);
        if (error) {
            throw std::runtime_error{"unable to create output directory: "
                + error.message()};
        }
    }
    std::ofstream stream{path, std::ios::binary | std::ios::trunc};
    if (!stream) {
        throw std::runtime_error{"unable to create output: " + path.string()};
    }
    stream.write(reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    if (!stream) {
        throw std::runtime_error{"unable to write output: " + path.string()};
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        const bool sf2 = argc > 1 && std::string_view{argv[1]} == "--starfox2";
        const auto first = sf2 ? 2 : 1;
        if (argc <= first || argc > first + 2) {
            std::cerr << "usage: starfox_asset_builder [--starfox2] RETAIL_ROM [OUTPUT_BIN]\n"
                         "Default builds Starfox-Assets.BIN (Original + EX).\n"
                         "--starfox2 builds Starfox2-Assets.BIN for Star Fox 2.\n";
            return 2;
        }
        const auto input = std::filesystem::path{argv[first]};
        const auto output = argc == first + 2
            ? std::filesystem::path{argv[first + 1]}
            : std::filesystem::path{sf2 ? starfox::assets::starfox2_bundle_filename : "Starfox-Assets.BIN"};
        // A mistaken output argument must never destroy the user's cartridge.
        if (std::filesystem::weakly_canonical(input) == std::filesystem::weakly_canonical(output))
            throw std::runtime_error{"input and output must be different files"};
        const auto bytes = read_file(input);
        std::vector<std::uint8_t> bundle;
        std::string source_name;
        if (sf2) {
            auto prepared = starfox::assets::prepare_starfox2_input(bytes,starfox::assets::embedded_asset);
            bundle = std::move(prepared.bundle);
            source_name = std::move(prepared.source_name);
        } else {
            auto prepared = starfox::assets::prepare_runtime_input(bytes, starfox::assets::embedded_asset);
            bundle = std::move(prepared.bundle);
            source_name = std::move(prepared.source_name);
        }
        write_file(output, bundle);
        std::cout << "Validated " << source_name << "\nCreated "
                  << std::filesystem::absolute(output).string() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Asset generation failed: "
                  << error.what() << '\n';
        return 1;
    }
}
