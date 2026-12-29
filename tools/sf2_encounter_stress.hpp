#pragma once

#include "starfox/input/buttons.hpp"
#include "starfox/simulation/starfox2_session.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <ostream>
#include <stdexcept>
#include <set>
#include <utility>

// Controller-only encounter probes. Starfox2Session has no state restore API;
// the caller must replay an identical input prefix into each independent
// in-memory session before selecting a rotation. This helper never writes a
// battery, mutates source RAM, or advances the session itself.
namespace sf2_encounter_stress {
class Controller {
public:
    explicit Controller(const starfox::assets::SymbolMap& symbols) {
        const auto lookup=[&](const char* name) {
            const auto& addresses=symbols.find(name);
            if(addresses.size()!=1)throw std::runtime_error(name);
            return addresses.front();
        };
        base_=lookup("ALBLKS");stride_=lookup("AL_SIZE");count_=lookup("NUMBER_AL");
        yaw_=lookup("AL_ROTY");x_=lookup("AL_WORLDX");y_=lookup("AL_WORLDY");z_=lookup("AL_WORLDZ");
    }
    static constexpr unsigned direction_slices=96;
    static constexpr std::array<starfox::input::ButtonMask,8> directions{{
        starfox::input::up,starfox::input::up|starfox::input::right,
        starfox::input::right,starfox::input::down|starfox::input::right,
        starfox::input::down,starfox::input::down|starfox::input::left,
        starfox::input::left,starfox::input::up|starfox::input::left
    }};
    [[nodiscard]] starfox::input::ButtonMask held(
        const starfox::simulation::Starfox2Session& game,unsigned slice,unsigned rotation=0) const {
        using namespace starfox::input;
        if(game.source_word("KW_GAMEMODE")!=1)return 0;
        ButtonMask result=directions[(slice/direction_slices+rotation)%directions.size()];
        // PLAYER.ASM swaps vertical Arwing input for control types B/D.
        // Compass directions here describe physical joypad input, leaving
        // source inversion intact. Report the selected controller below.
        const bool classic=bool(game.source_word("PLAYER_CONTROLTYPEABXY")&1U);
        // TALCS.INC: B fire, Y boost, A brake/jump, X special/bomb.
        // PLAYER.ASM .swapABXY remaps the classic controller layout.
        const ButtonMask fire=classic?y:b,boost=classic?x:y;
        const ButtonMask brake=classic?b:a,bomb=classic?a:x;
        if(slice%12U<9U)result|=fire;
        if(slice%180U<64U)result|=boost;
        if(slice%180U>=90U && slice%180U<114U)result|=brake;
        if(slice%192U>=64U && slice%192U<68U)result|=bomb;
        if(slice%192U>=80U && slice%192U<83U)result|=starfox::input::select;
        return result;
    }
    void observe(const starfox::simulation::Starfox2Session& game,unsigned slice,
        starfox::input::ButtonMask buttons) {
        (void)slice;
        ++observations_;
        const auto mode=game.source_word("KW_GAMEMODE");
        modes_.insert(mode);
        if(mode!=1)return;
        ++encounter_observations_;
        const unsigned identity=(game.source_word("PLAYER_CONTROLTYPE")&255U)
            |((game.source_word("PLAYER_CONTROLTYPEABXY")&255U)<<8U);
        controllers_.insert(identity);
        encounters_.insert({game.source_word("KGAMEMAPPTR"),game.source_word("KX_MISSIONTYPE")});
        const bool classic=identity&256U;
        using namespace starfox::input;
        const ButtonMask direction=buttons&(up|down|left|right);
        for(unsigned i=0;i<directions.size();++i)direction_counts_[i]+=direction==directions[i];
        fire_+=bool(buttons&(classic?y:b));boost_+=bool(buttons&(classic?x:y));
        brake_+=bool(buttons&(classic?b:a));bomb_+=bool(buttons&(classic?a:x));
        transform_+=bool(buttons&starfox::input::select);
        // PLROTY is not updated by the live SF2 flight controls. Follow
        // PLAYPT1 to the active actor, using its 256 heading values per revolution.
        const unsigned player=game.source_word("PLAYPT1");
        if(player<base_ || player>=base_+stride_*count_ || (player-base_)%stride_)return;
        const auto word=[&](unsigned field){return game.source_ram_word(0x7e0000U+player+field);};
        const std::array<int,3> position{{
            std::int16_t(word(x_)),std::int16_t(word(y_)),std::int16_t(word(z_))}};
        for(unsigned axis=0;axis<3;++axis) {
            minimum_[axis]=std::min(minimum_[axis],position[axis]);
            maximum_[axis]=std::max(maximum_[axis],position[axis]);
        }
        headings_[word(yaw_)&255U]=true;
        // Absolute signed source coordinates, 8x8 cells of 8192 units.
        areas_[unsigned(position[0]+32768)/8192U+8U*(unsigned(position[2]+32768)/8192U)]=true;
    }
    void report(std::ostream& out) const {
        out<<"sf2-encounter-stress controller=deterministic-eight-way-v1 checkpoint=caller-replayed"
            <<" direction_slices="<<direction_slices<<" observations="<<observations_
            <<" encounter_observations="<<encounter_observations_;
        out<<" modes=";for(auto mode:modes_)out<<mode<<',';
        out<<" controller_ids=";
        for(unsigned identity:controllers_)out<<"vertical:"<<(identity&255U)
            <<"/abxy:"<<(identity>>8U)<<',';
        out<<" stage_missions=";
        for(const auto& encounter:encounters_)out<<encounter.first<<'/'<<encounter.second<<',';
        out<<" physical_direction_samples=";
        constexpr std::array<const char*,8> names{{"U","UR","R","DR","D","DL","L","UL"}};
        for(unsigned i=0;i<names.size();++i)out<<names[i]<<':'<<direction_counts_[i]<<',';
        out<<" action_samples=fire:"<<fire_<<",boost:"<<boost_<<",brake:"<<brake_
            <<",bomb:"<<bomb_<<",transform:"<<transform_;
        if(encounter_observations_)out<<" xyz_range="<<minimum_[0]<<':'<<maximum_[0]<<','
            <<minimum_[1]<<':'<<maximum_[1]<<','<<minimum_[2]<<':'<<maximum_[2];
        out<<" observed_heading_values="<<std::count(headings_.begin(),headings_.end(),true)
            <<" observed_xz_cells="<<std::count(areas_.begin(),areas_.end(),true);
        out<<" headings=";
        for(unsigned i=0;i<headings_.size();++i)if(headings_[i])out<<i<<',';
        out<<" cells=";
        for(unsigned i=0;i<areas_.size();++i)if(areas_[i])out<<i<<',';
        out<<'\n';
    }
    [[nodiscard]] std::uint64_t encounter_observations() const noexcept {return encounter_observations_;}
    [[nodiscard]] bool all_directions() const noexcept {
        return std::all_of(direction_counts_.begin(),direction_counts_.end(),[](auto n){return n!=0;});
    }
private:
    unsigned base_,stride_,count_,yaw_,x_,y_,z_;
    std::uint64_t observations_{},encounter_observations_{},fire_{},boost_{},brake_{},bomb_{},transform_{};
    std::array<std::uint64_t,8> direction_counts_{};
    std::array<int,3> minimum_{{std::numeric_limits<int>::max(),std::numeric_limits<int>::max(),std::numeric_limits<int>::max()}};
    std::array<int,3> maximum_{{std::numeric_limits<int>::min(),std::numeric_limits<int>::min(),std::numeric_limits<int>::min()}};
    std::array<bool,256> headings_{};
    std::array<bool,64> areas_{};
    std::set<unsigned> modes_,controllers_;
    std::set<std::pair<unsigned,unsigned>> encounters_;
};
} // namespace sf2_encounter_stress
