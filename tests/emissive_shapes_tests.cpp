#include "starfox/render/emissive_shapes.hpp"
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {
void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
}
int main() try {
    using namespace starfox;
    constexpr const char* names[]{"LASERLINE","LASER_0","ELASER2","ELASER2_S2","ELASER2A",
        "PLAYERBEAM","RINGLASER","OVALBEAM","BEAM_0","BEAM_1","BEAM_2",
        "BEAM_0S","BEAM_1S","BEAM_2S","BEAM_0M","BEAM_1M","BEAM_2M",
        "BEAM_0B","BEAM_2B","BEAM_2L","BEAM_0SPS","BEAM_1SPS","BEAM_2SPS",
        "WARP_LASER","WARP_LASER_LS","WARP_LASER_L","FIREBR"};
    std::ostringstream text;unsigned address=0x8000;
    for(const auto* name:names){text<<name<<" $"<<std::hex<<address<<'\n';address+=16;}
    text<<"LASERLINE $00FFFF\nPLAYERBEAM $008000\nBOSS_8_0 $008700\n"
        "DRAGON_HEAD $008800\nLAUNCHER $008810\nCORE $008820\nFIREBREATH $008830\n"
        "BEAM_0_VERTICES $008840\nWARP_LASER_FACES $008850\nBEAM_LAUNCHER $008860\n"
        "LASERLINE $018FFF\nBEAM_0 $007FFF\nBOSS_8_0 $028900\n";
    const auto symbols=assets::SymbolMap::parse(text.str());
    const auto beams=render::light_beam_shapes(symbols),unlit=render::unlit_model_shapes(symbols);
    require(beams.size()==28 && unlit.size()==29,"Beam aliases, families or unlit-core cardinality changed");
    for(unsigned value=0x8000;value<address;value+=16) {
        require(beams.contains(std::uint16_t(value)),"A source SF1/EX/SF2 beam family is missing");
        require(unlit.contains(std::uint16_t(value)),"A beam lost its unlit classification");
    }
    require(beams.contains(0xffff) && !beams.contains(0x8700) && unlit.contains(0x8700),
        "The legacy core became a weapon, or an edge header was lost");
    for(unsigned value:{0x7fffU,0x8800U,0x8810U,0x8820U,0x8830U,0x8840U,0x8850U,0x8860U,0x8900U,0x8fffU})
        require(!beams.contains(std::uint16_t(value)) && !unlit.contains(std::uint16_t(value)),
            "A solid mesh, launcher, symbol prefix or bank alias became emissive");
    const auto invalid=assets::SymbolMap::parse("LASERLINE $018000\nBEAM_0 $058100\nBOSS_8_0 $038700\nFIREBR $007FFF\n");
    require(render::light_beam_shapes(invalid).empty() && render::unlit_model_shapes(invalid).empty(),
        "Banked or below-header addresses were truncated into shape identities");
    const auto empty=assets::SymbolMap::parse("");
    require(render::light_beam_shapes(empty).empty() && render::unlit_model_shapes(empty).empty(),
        "A cartridge without beam symbols acquired unrelated emitters");
    std::cout<<"Shared emissive shapes: SF1/EX/SF2 union, exact headers, aliases, core and solid exclusions passed\n";
    return 0;
} catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
