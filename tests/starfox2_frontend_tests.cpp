#include "starfox/simulation/game_simulation.hpp"
#include "starfox/input/buttons.hpp"
#include <iostream>
#include <stdexcept>

int main(int argc,char** argv) {
    using namespace starfox;
    using simulation::Experience;
    try {
        if(argc!=3)throw std::runtime_error("usage: starfox2_frontend_tests ORIGINAL_SOURCE_ROM SYMBOLS");
        const auto rom=assets::RomImage::load(argv[1]);
        const auto symbols=assets::SymbolMap::load(argv[2]);
        auto game=std::make_unique<simulation::GameSimulation>(rom,symbols,"BOOT");
        const auto require=[](bool value,const char* reason){if(!value)throw std::runtime_error(reason);};
        const auto press=[&](input::ButtonMask button){return game->tick({0,button,0});};
        for (auto experience : {Experience::original, Experience::starfox_ex, Experience::starfox2}) {
            unsigned environment_rows{};
            for (auto id : simulation::pregame_menu_order(simulation::PregamePage::two_d, experience))
                environment_rows += id >= 36 && id <= 41;
            require(environment_rows == (experience == Experience::starfox2 ? 0U : 6U),
                "Sky and ground controls must be exclusive to Original and EX");
        }
        require(!game->starfox2_supported(),"SF2 enabled in an unsupported frontend by default");
        (void)press(input::right);require(game->experience()==Experience::starfox_ex,"EX selector failed");
        (void)press(input::right);require(game->experience()==Experience::original,"Unsupported SF2 was selectable");
        (void)press(input::left);require(game->experience()==Experience::starfox_ex,"Reverse cycle did not skip unsupported SF2");
        game->set_experience(Experience::starfox2);
        require(!press(input::start).experience_launch_requested && game->in_setup_menu(),
            "Unsupported SF2 selection accidentally launched Original");
        game->set_starfox2_supported(true);game->set_experience(Experience::starfox_ex);
        (void)press(input::right);require(game->experience()==Experience::starfox2,"Flat frontend could not select SF2");
        require(press(input::start).experience_launch_requested && game->in_setup_menu(),
            "Supported SF2 did not request its host handoff");
        const auto saved=game->save_state();
        game->set_starfox2_supported(false);
        auto unsupported=game->restored_state(saved);
        require(!unsupported->starfox2_supported() && unsupported->experience()==Experience::starfox2,
            "Save state changed the frontend capability");
        require(!unsupported->tick({0,input::start,0}).experience_launch_requested
            && unsupported->in_setup_menu(),"Restored unsupported SF2 launched Original");
        game->set_starfox2_supported(true);
        auto supported=game->restored_state(saved);
        require(supported->starfox2_supported(),"State restore lost a supported host capability");
        std::cout<<"SF2 frontend capability, selector, Start handoff and state restore passed\n";
    }catch(const std::exception& error){std::cerr<<error.what()<<'\n';return 1;}
}
