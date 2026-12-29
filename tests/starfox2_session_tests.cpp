#include "starfox/simulation/starfox2_session.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value,const char* reason) {if(!value)throw std::runtime_error(reason);}
}
int main(int argc,char** argv) {
    using namespace starfox;
    static_assert(offsetof(simulation::Starfox2DrawPacket, native_culled) == 17U);
    static_assert(offsetof(simulation::Starfox2DrawPacket, x) == 18U);
    static_assert(sizeof(simulation::Starfox2DrawPacket) == 88U);
    try {
        if(argc!=3)throw std::runtime_error("usage: starfox2_session_tests SOURCE_ROM SYMBOLS");
        const auto image=assets::RomImage::load(argv[1]);
        const auto symbols=assets::SymbolMap::load(argv[2]);
        simulation::Starfox2Session first{image,symbols};
        const auto initial=first.battery_data();
        require(!initial.empty(),"SF2 did not create battery data");
        {
            simulation::Starfox2Session restored{image,symbols,initial};
            require(restored.battery_data()==initial,"Valid SF2 battery data changed at boot");
        }
        {
            auto corrupt=initial;corrupt[0]^=1;
            simulation::Starfox2Session repaired{image,symbols,corrupt};
            require(repaired.battery_data()!=corrupt,"Source accepted a corrupt battery header");
        }
        {
            auto truncated=initial;truncated.pop_back();
            bool rejected=false;
            try {simulation::Starfox2Session invalid{image,symbols,truncated};}
            catch(const std::runtime_error& error) {
                rejected=std::string_view(error.what()).find("battery save size")!=std::string_view::npos;
            }
            require(rejected,"Truncated SF2 battery save was accepted");
        }
        std::uint64_t duration{}, samples{};
        for(unsigned slice=0;slice<240;++slice) {
            auto frame=first.advance(0);
            require(frame.duration.count()>0 && frame.duration<std::chrono::milliseconds(20),
                "Source task failed to yield at its video quantum");
            require(!(frame.audio.size()&1U),"SF2 audio was not stereo aligned");
            duration+=frame.duration.count();samples+=frame.audio.size()/2;
        }
        const auto expected=duration*32000.0/1e9;
        require(std::abs(double(samples)-expected)<32,
            "SF2 audio and simulation timelines drifted apart");
        bool captured_culled{};
        for(unsigned slice=240;slice<1800 && !captured_culled;++slice) {
            (void)first.advance(0);
            const auto& scene=first.scene_frame();
            for(const auto& draw:scene.draws) if(draw.native_culled) {
                captured_culled=true;
                require(!draw.shadow && !draw.native_owner && draw.z>0
                    && draw.shape_address>=0x8000 && draw.point_pointer && draw.face_pointer,
                    "Culled model capture invented source raster ownership or incomplete geometry");
                require(!(draw.draw_flags&(4U|16U|32U|64U)),
                    "Culled capture interpreted a shadow, particle, sprite or text record as a model");
            }
        }
        require(captured_culled,"Opening source scene did not retain horizontal-cull models for wider presentation");
        std::cout<<"SF2 battery round-trip/corruption/size and session audio cadence passed: "
            <<initial.size()<<" bytes, "<<samples<<" sample frames / "<<duration<<" ns\n";
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
