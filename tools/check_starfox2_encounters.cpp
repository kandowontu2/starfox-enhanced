#include "sf2_encounter_stress.hpp"
#include "sf2_path_coverage.hpp"
#include "starfox/render/starfox2_presentation.hpp"
#include "starfox/render/starfox2_frame.hpp"
#include "starfox/render/palette.hpp"
#include <charconv>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <cmath>

namespace {
using namespace starfox;
struct Timings {
    using Clock=std::chrono::steady_clock;
    std::vector<std::int64_t> simulation,composition;
    std::chrono::nanoseconds quiet{},longest{};
    void audio(const starfox::simulation::Starfox2Frame& frame) {
        if(std::any_of(frame.audio.begin(),frame.audio.end(),[](auto value){return value!=0;}))
            quiet={};
        else quiet+=frame.duration;
        longest=std::max(longest,quiet);
    }
    static void record(std::vector<std::int64_t>& times,Clock::time_point start) {
        times.push_back(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-start).count());
    }
    static void report(std::vector<std::int64_t>& times,const char* name) {
        if(times.empty())return;
        std::sort(times.begin(),times.end());
        std::cout<<" "<<name<<"_p99_us="<<times[(times.size()-1)*99/100]
                 <<" "<<name<<"_max_us="<<times.back();
    }
};
unsigned number(std::string_view arg) {
    unsigned result{};
    const auto [end,error]=std::from_chars(arg.data(),arg.data()+arg.size(),result);
    if(error!=std::errc{} || end!=arg.data()+arg.size())throw std::runtime_error("Invalid numeric parameter");
    return result;
}

struct Probe {
    render::Starfox2Presentation presenter;
    render::Starfox2Compositor compositor;
    std::vector<std::uint8_t> rgba,world;
    std::chrono::nanoseconds now{};
    unsigned samples{},models{},fallback{};
    Probe(const assets::RomImage& rom,const assets::SymbolMap& symbols):presenter(rom,symbols){}
    void sample(const simulation::Starfox2Session& game,unsigned epoch,bool render) {
        const auto& scene=game.scene_frame();
        if(scene.generation==presenter.generation())return;
        presenter.capture(scene,epoch,now);
        if(!scene.valid || !render)return;
        // Rotate the scale and field of view independently of the input sweep.
        constexpr unsigned widths[]{256,398,528,800};
        const unsigned width=widths[samples%4],scale=1+(samples/4)%3;
        const auto& ppu=game.ppu_state();
        const auto generation=scene.generation;
        const auto game_frame=game.source_word("GAMEFRAME");
        const double alpha=double(samples%5)/4;
        presenter.draw(width,scale,alpha,game.can_replace_bitmap(),{},true);
        for(const auto& item:presenter.models()) {
            if(!std::isfinite(item.pose.x)||!std::isfinite(item.pose.y)||!std::isfinite(item.pose.z))
                throw std::runtime_error("Invalid model pose");
        }
        models+=presenter.supported_models();fallback+=presenter.rejected_models();
        render::Starfox2FrameOptions options;
        options.world_frame=&presenter.frame();
        options.bitmap_screen=&scene.screen;
        options.source_origin_x=(width-256)/2;
        options.replace_bitmap=presenter.replaces_native_bitmap();
        if(!options.replace_bitmap)options.reference_bitmap_pixels=scene.native_pixels;
        options.extend_bitmap_horizontal=width>256;
        options.colour_windows=presenter.colour_windows();
        options.source_colour_windows=scene.colour_windows;
        options.scroll_epoch=epoch;
        options.scroll_generation=generation;
        options.scroll_alpha=alpha;
        auto palette=render::decode_bgr555_palette(ppu.cgram);
        render::expand_rgba(presenter.frame(),world,palette);
        options.world_rgba=world;
        compositor.draw(ppu,rgba,options);
        const auto expected=std::size_t(width)*224*scale*scale;
        if(rgba.size()!=expected*4 || compositor.indexed_frame().write_coverage().size()!=expected)
            throw std::runtime_error("Invalid composed extent");
        if(game.scene_frame().generation!=generation || game.source_word("GAMEFRAME")!=game_frame)
            throw std::runtime_error("Presentation advanced the simulation");
        ++samples;
    }
};
}

int main(int argc,char** argv) {
    unsigned slice{},battle{},elapsed{},rotation{};
    try {
        if(argc<4 || argc>9)throw std::runtime_error(
            "ROM SYMBOLS REPLAY [battle_ordinal=0 [rotation=0 [duration=768 [--native [offset=0]]]]]");
        const auto target=argc>=5?number(argv[4]):0;
        rotation=argc>=6?number(argv[5]):0;
        const auto duration=argc>=7?number(argv[6]):768;
        const unsigned offset=argc==9?number(argv[8]):0;
        if(rotation>=8 || !duration || duration>180000 || offset>180000 || (argc>=8 && std::string_view(argv[7])!="--native"))
            throw std::runtime_error("Bad rotation, duration or execution policy");
        const auto rom=assets::RomImage::load(argv[1]);
        const auto symbols=assets::SymbolMap::load(argv[2]);
        auto sym=[&](const char* key){
            const auto& values=symbols.find(key);
            if(values.size()!=1)throw std::runtime_error(key);
            return values.front();
        };
        const auto first=sym("ALBLKS"),last=sym("ALLST"),size=sym("AL_SIZE");
        const auto heap=sym("AL_SWORD2"),control=sym("EXAL_CONTROL"),enabled=sym("EXAL_CONTROL_ON");
        auto active=[&](const simulation::Starfox2Session& game){
            const unsigned p=game.source_word("PLAYPT1");
            if(p<first || p>=last || (p-first)%size)return false;
            const auto h=game.source_ram_word(0x7e0000U+p+heap);
            return bool(game.source_ram_word(0x7e0000U+((control+h)&65535U))&enabled);
        };
        simulation::Starfox2Session game(rom,symbols,{},0,false,argc>=8?
            simulation::ExecutionPolicy::NativeOnly:simulation::ExecutionPolicy::AllowInterpreter);
        sf2_path_coverage::Coverage coverage;
        game.set_sf2_command_observer(coverage.observer());
        Probe probe(rom,symbols);
        Timings timings;
        sf2_encounter_stress::Controller controller(symbols);
        std::ifstream replay(argv[3]);
        if(!replay)throw std::runtime_error("Missing replay");
        unsigned remaining{},mask{},previous=~0U,epoch{},ending{},start{},entry_frame{};
        bool engaged=false,branch=false;
        std::cout<<std::unitbuf;
        for(;slice<180000;++slice) {
            const auto mode=game.source_word("KW_GAMEMODE");
            if(mode!=previous) {
                if(engaged && !target) {controller.report(std::cout);controller=sf2_encounter_stress::Controller(symbols);}
                previous=mode;++epoch;engaged=false;probe.presenter.reset();
                entry_frame=game.source_word("GAMEFRAME");
                if(target && battle==target)break;
            }
            if(mode==4 && game.source_word("KW_DEMONUMBER")==28 && !ending)ending=slice;
            // PLAYPT1 and its control flag can still describe the previous
            // encounter on the slice where the campaign first changes mode.
            if(mode==1 && !engaged && game.source_word("GAMEFRAME")!=entry_frame && active(game)) {
                engaged=true;++battle;
                std::cout<<"battle="<<battle<<" slice="<<slice<<" stage="<<game.source_word("KGAMEMAPPTR")
                    <<" mission="<<game.source_word("KX_MISSIONTYPE")<<" difficulty="<<(game.source_word("KDIFFICULTY")&255)<<'\n';
                start=slice;
            }
            if(engaged && battle==target && slice-start>=offset && active(game))branch=true;
            if(branch) {
                if(elapsed==duration)break;
                mask=controller.held(game,elapsed++,rotation);
            } else if(ending) {
                if(mode==8)break;
                mask=slice>ending+15000 && slice%240<25?input::start:0;
            } else {
                if(!remaining) {
                    if(!(replay>>std::dec>>remaining)) {
                        if(replay.eof())break;
                        throw std::runtime_error("Malformed replay duration");
                    }
                    if(!(replay>>std::hex>>mask) || !remaining || mask>65535)
                        throw std::runtime_error("Malformed replay input");
                }
                --remaining;
            }
            const auto begin=Timings::Clock::now();
            const auto frame=game.advance(static_cast<input::ButtonMask>(mask));
            if(branch || !target) {
                Timings::record(timings.simulation,begin);
                timings.audio(frame);
            }
            if(frame.duration.count()<=0 || frame.audio.size()%2)throw std::runtime_error("Bad clock or stereo samples");
            probe.now+=frame.duration;
            if(mode==1 && engaged && game.source_word("KW_GAMEMODE")==1 && (branch || !target)) {
                controller.observe(game,slice,static_cast<input::ButtonMask>(mask));
                const auto before=probe.samples;
                const auto draw_start=Timings::Clock::now();
                probe.sample(game,epoch,branch || slice%37==0);
                if(before!=probe.samples)Timings::record(timings.composition,draw_start);
            }
        }
        if(controller.encounter_observations())controller.report(std::cout);
        coverage.json(std::cout);std::cout<<"\n";
        std::cout<<"stress-summary battles="<<battle<<" slices="<<slice<<" branch_duration="<<elapsed
            <<" rendered="<<probe.samples<<" supported="<<probe.models<<" rejected="<<probe.fallback
            <<" longest_silence_ms="<<std::chrono::duration_cast<std::chrono::milliseconds>(timings.longest).count();
        Timings::report(timings.simulation,"simulation");
        Timings::report(timings.composition,"composition");
        std::cout<<'\n';
        if(!probe.samples || !battle || (target && (!branch || !controller.encounter_observations())))
            throw std::runtime_error("No playable encounter reached");
        if(target && duration>=768 && !controller.all_directions())
            throw std::runtime_error("Encounter ended before all eight directions were exercised");
        if(!target && (!ending || game.source_word("KW_GAMEMODE")!=8 || (game.source_word("KX_RESULT")&255)!=2))
            throw std::runtime_error("Campaign did not reach victory results");
        return 0;
    } catch(const std::exception& e) {
        std::cerr<<"battle="<<battle<<" slice="<<slice<<" elapsed="<<elapsed<<" rotation="<<rotation<<" "<<e.what()<<'\n';
        return 1;
    }
}
