#include "starfox/audio/starfox2_audio.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace {
constexpr std::uint64_t cpu_second = 228U * 262U * 60U;
void require(bool value,const char* message) {
    if (!value) throw std::runtime_error(message);
}

void upload_test_driver(starfox::audio::Starfox2Audio& audio) {
    const auto bus = audio.bus();
    const auto put = [&](unsigned port,unsigned value) {
        bus.write(bus.context,static_cast<std::uint8_t>(port),static_cast<std::uint8_t>(value));
    };
    require(bus.read(bus.context,0) == 0xaa && bus.read(bus.context,1) == 0xbb,
        "SF2 IPL did not expose the ready signature");
    put(2,0); put(3,4); put(1,1); put(0,0xcc);
    // Original test code only: MOV $f4,#$5a; BRA to itself. No game/music
    // assets are needed to exercise upload acknowledgements and port time.
    constexpr std::array<std::uint8_t,5> code{0x8f,0x5a,0xf4,0x2f,0xfe};
    for (unsigned i = 0; i < code.size(); ++i) {
        put(1,code[i]); put(0,i);
        require(bus.read(bus.context,0) == i,"SF2 IPL did not acknowledge a data token");
    }
    put(2,0); put(3,4); put(1,0); put(0,0x40);
    require(audio.driver_loaded(),"SF2 driver did not start");
    require(bus.read(bus.context,0) == 0x40,"SF2 IPL execute token was lost");
}
}

int main() {
    try {
        starfox::audio::Starfox2Audio silent;
        std::size_t total{};
        for (std::uint64_t frame = 1; frame <= 60; ++frame) {
            const auto samples = silent.finish_at_cpu_cycle(cpu_second*frame/60);
            require(samples.size()%2 == 0,"SF2 produced a partial stereo sample");
            total += samples.size();
            for (const auto sample : samples) require(sample == 0,"Unloaded SF2 audio was not silent");
        }
        require(total == 64000,"SF2 video-clock conversion drifted over one second");

        starfox::audio::Starfox2Audio loaded;
        upload_test_driver(loaded);
        const auto bus = loaded.bus();
        require(bus.synchronize != nullptr,"SF2 audio bus has no source clock callback");
        bus.synchronize(bus.context,1000);
        require(bus.read(bus.context,0) == 0x5a,"SF2 driver did not execute at source time");
        total = 0;
        for (std::uint64_t frame = 1; frame <= 60; ++frame)
            total += loaded.finish_at_cpu_cycle(cpu_second*frame/60).size();
        require(total == 64000,"SF2 loaded SPC sample count drifted over one second");
        require(loaded.finish_at_cpu_cycle(cpu_second).empty(),"Draining SF2 audio advanced source time");
        bool backwards_rejected{};
        try { (void)loaded.finish_at_cpu_cycle(cpu_second-1); }
        catch (const std::runtime_error&) { backwards_rejected = true; }
        require(backwards_rejected,"SF2 accepted a backwards source clock");

        // A bank swap must restart the resident program, but a real
        // replacement at the alternate entry must still take precedence.
        for (unsigned pass=1;pass<=2;++pass) {
            auto put=[&](unsigned port,unsigned value) { bus.write(bus.context,port,value); };
            put(0,0x0f);
            put(2,0); put(3,pass==1?0x37:0x08); put(1,1); put(0,0xcc);
            constexpr std::array<std::uint8_t,5> replacement{0x8f,0x66,0xf4,0x2f,0xfe};
            for(unsigned i=0;i<replacement.size();++i) {
                put(1,replacement[i]); put(0,i);
            }
            put(2,0); put(3,8); put(1,0); put(0,0x40);
            require(bus.read(bus.context,0)==0x40,"SF2 bank swap lost execute acknowledgement");
            bus.synchronize(bus.context,cpu_second+1000*pass);
            require(bus.read(bus.context,0)==(pass==1?0x5a:0x66),"SF2 selected the wrong driver entry");
        }

        std::cout << "SF2 IPL/driver ports, source audio cadence and monotonic clock passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
