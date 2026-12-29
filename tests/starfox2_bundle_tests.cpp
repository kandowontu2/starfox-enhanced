#include "starfox/assets/starfox2_bundle.hpp"
#include "starfox/assets/bps.hpp"
#include "starfox/simulation/experience.hpp"
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace starfox::simulation;
static_assert(static_cast<int>(Experience::original) == 0);
static_assert(static_cast<int>(Experience::starfox_ex) == 1);
static_assert(static_cast<int>(Experience::starfox2) == 2);
static_assert(valid_experience_id(2) && !valid_experience_id(3) && !valid_experience_id(-1));
static_assert(cycle_experience(Experience::original,true) == Experience::starfox2);
static_assert(cycle_experience(Experience::starfox2,false) == Experience::original);
void require(bool value,const char* message) { if (!value) throw std::runtime_error(message); }
template<class Action> void rejects(Action action) {
    try { action(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Invalid SF2 input accepted");
}
std::vector<std::uint8_t> read(const std::filesystem::path& path) {
    std::ifstream file(path,std::ios::binary);
    if (!file) throw std::runtime_error("Cannot open SF2 test resource: "+path.string());
    return {std::istreambuf_iterator<char>{file},{}};
}
std::array<std::vector<std::uint8_t>,3> resources;
std::span<const std::uint8_t> resource(int id) {
    if (id < 130 || id > 132) throw std::runtime_error("Unexpected SF2 resource ID");
    return resources[id-130];
}
void append(std::vector<std::uint8_t>& output,std::uint32_t value) {
    for (unsigned shift=0;shift<32;shift+=8) output.push_back(static_cast<std::uint8_t>(value>>shift));
}
void seal(std::vector<std::uint8_t>& bundle) {
    bundle.resize(bundle.size()-4);
    append(bundle,starfox::assets::crc32(bundle));
}
}
int main(int argc,char** argv) {
    using namespace starfox::assets;
    try {
        const auto root = std::filesystem::path(__FILE__).parent_path().parent_path();
        resources = {read(root/"assets/patches/starfox2-retail-to-source.bps"),
            read(root/"assets/symbols/starfox2.txt"),read(root/"assets/patches/starfox2-japan-to-usa.bps")};
        rejects([] { (void)prepare_starfox2_input({},resource); });
        for (const auto size : {8U,1048576U,1049088U,1048604U}) {
            std::vector<std::uint8_t> invalid(size);
            rejects([&] { (void)prepare_starfox2_input(invalid,resource); });
            rejects([&] { (void)decode_starfox2_bundle(invalid,resource); });
        }
        std::vector<std::uint8_t> canonical_source;
        for (int argument=1;argument<argc;++argument) {
            const auto rom = read(argv[argument]);
            const auto prepared = prepare_starfox2_input(rom,resource);
            const auto decoded = decode_starfox2_bundle(prepared.bundle,resource);
            require(decoded.rom.size() == 2097152,"SF2 source cartridge has incorrect size");
            require(decoded.symbols.find("INTRO_L") != std::string::npos
                && decoded.symbols.find("MSETUPSCREEN") != std::string::npos,"SF2 source symbols missing");
            const auto source_path = root/"upstream-ultrastarfox2/SF2.SFC";
            if (std::filesystem::exists(source_path)) require(decoded.rom == read(source_path),"SF2 does not match exact assembled source");
            if (!canonical_source.empty()) require(decoded.rom == canonical_source,"SF2 regions did not canonicalize");
            canonical_source = decoded.rom;
            require(prepare_starfox2_input(prepared.bundle,resource).bundle == prepared.bundle,"SF2 reimport changed");
            auto headered = rom;
            headered.insert(headered.begin(),512,0xa5);
            require(prepare_starfox2_input(headered,resource).bundle == prepared.bundle,"Copier header changed SF2 assets");
            std::vector<std::uint8_t> legacy{'S','F','2','A','S','0','0','1'};
            append(legacy,1); append(legacy,argument==1?0:1); append(legacy,1048576); append(legacy,crc32(rom));
            // Derive the variant from cartridge content, independent of fixture order.
            legacy[12] = crc32(rom)==0x87653732U?0:1;
            legacy.insert(legacy.end(),rom.begin(),rom.end()); append(legacy,crc32(legacy));
            require(prepare_starfox2_input(legacy,resource).bundle == prepared.bundle,"Legacy SF2 companion did not migrate");
            for (const auto offset : {0U,8U,12U,16U,20U,24U,28U,32U,36U,100000U}) {
                auto damaged = prepared.bundle;
                damaged[offset] ^= 1;
                rejects([&] { (void)prepare_starfox2_input(damaged,resource); });
                rejects([&] { (void)decode_starfox2_bundle(damaged,resource); });
                if (offset != 16U) {
                    seal(damaged);
                    rejects([&] { (void)decode_starfox2_bundle(damaged,resource); });
                }
            }
            auto changed = rom; changed[12345] ^= 1;
            rejects([&] { (void)prepare_starfox2_input(changed,resource); });
            resources[0][20] ^= 1;
            rejects([&] { (void)decode_starfox2_bundle(prepared.bundle,resource); });
            resources[0][20] ^= 1;
            auto symbols = resources[1];
            resources[1].clear();
            for (const auto byte : symbols) { if (byte=='\n') resources[1].push_back('\r'); resources[1].push_back(byte); }
            require(decode_starfox2_bundle(prepared.bundle,resource).symbols == decoded.symbols,"Symbol newline convention broke SF2 compatibility");
            resources[1] = std::move(symbols);
            std::cout << prepared.source_name << ": exact source reconstruction, legacy migration, reimport and corruption checks passed\n";
        }
        std::cout << "SF2 source companion validation passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
