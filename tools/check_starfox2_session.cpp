#include "starfox/assets/rom.hpp"
#include "starfox/assets/bps.hpp"
#include "starfox/input/buttons.hpp"
#include "starfox/simulation/starfox2_session.hpp"
#include "starfox/render/starfox2_frame.hpp"
#include "starfox/render/starfox2_presentation.hpp"
#include "starfox/render/palette.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

// Keep the material and animation frame from the real fight. Move the
// isolated burst through each edge at a controlled depth so changes to
// flight AI cannot turn this into a check of empty sky.
static void check_fireball(const starfox::assets::RomImage& rom,
    const starfox::assets::SymbolMap& symbols, const starfox::simulation::Starfox2SceneFrame& scene,
    starfox::simulation::Starfox2SpritePacket sprite) {
    using namespace std::chrono_literals;
    starfox::simulation::Starfox2SceneFrame sample;
    sample.valid=true;
    sample.screen=scene.screen;
    const int mid=sample.screen.width/2;
    const int top=sample.screen.y1*8;
    const int origin=72+sample.screen.x1*8;
    sprite.z=128;
    sprite.source_extent=sprite.projected_extent=144;
    sprite.projected_y=80;
    sprite.y=80-sprite.vanish_y;
    for(int side:{-1,1}) {
        starfox::render::Starfox2Presentation reference{rom,symbols}, crossing{rom,symbols};
        for(int delta:{-12,12}) {
            ++sample.generation;
            ++sprite.source_cycles;
            const auto time=delta<0?0ms:50ms;
            sprite.projected_x=mid+side*delta;
            sprite.x=sprite.projected_x-sprite.vanish_x;
            sample.sprites={sprite};
            reference.capture(sample,1,time);
            sprite.projected_x+=side*mid;
            sprite.x+=side*mid;
            sample.sprites={sprite};
            crossing.capture(sample,1,time);
        }
        for(unsigned phase=0;phase<=4;++phase) {
            reference.draw(400,2,phase*.25,true);
            crossing.draw(400,2,phase*.25,true);
            unsigned outside=0;
            for(int y=top+8;y<top+152;++y)for(int dx=-86;dx<=86;++dx) {
                const int x=origin+mid+dx;
                const auto ink=reference.frame().get(x,y);
                if(ink!=crossing.frame().get(x+side*mid,y))
                    throw std::runtime_error("Meteor fireball changed at the original viewport edge");
                outside+=ink!=0 && dx*side>0;
            }
            if(outside<100)throw std::runtime_error("Missing Meteor fireball in widescreen margin");
        }
    }
}

// Headless source-flow check: no private assets are embedded, no audio plays.
int main(int argc, char** argv) {
    try {
        std::cout << std::unitbuf;
        if (argc < 4 || argc > 5 || (argc == 5 && std::string_view{argv[4]} != "--gameplay"
                && std::string_view{argv[4]} != "--walker" && std::string_view{argv[4]} != "--meteor"
                && std::string_view{argv[4]} != "--meteor-fireball"))
            throw std::runtime_error{"usage: check_starfox2_session SF2.SFC SYMBOLS.TXT FRAMES [--gameplay|--walker|--meteor|--meteor-fireball]"};
        const bool gameplay = argc == 5;
        const bool walker = gameplay && std::string_view{argv[4]} == "--walker";
        const bool fireball=gameplay && std::string_view{argv[4]}=="--meteor-fireball";
        const bool meteor = fireball || (gameplay && std::string_view{argv[4]} == "--meteor");
        const unsigned seed_delay=meteor && std::getenv("STARFOX2_SEED_DELAY")
            ?unsigned(std::stoul(std::getenv("STARFOX2_SEED_DELAY"))):60U;
        if(seed_delay>3600)throw std::runtime_error{"STARFOX2_SEED_DELAY must be 0..3600 source-frame durations"};
        const auto symbols = starfox::assets::SymbolMap::load(argv[2]);
        const auto symbol = [&](const char* name) {
            const auto& values = symbols.find(name);
            if (values.size() != 1) throw std::runtime_error{"Missing SF2 smoke symbol: " + std::string{name}};
            return values.front();
        };
        starfox::simulation::Starfox2Session game{
            starfox::assets::RomImage::load(argv[1]),symbols,{},0,false,meteor
                ?starfox::simulation::ExecutionPolicy::NativeOnly
                :starfox::simulation::detail::legacy_game_execution_policy()};
        struct BombTrace {std::uint16_t child{};bool active{},observed{};} bomb;
        if(meteor) {
            bomb.child=std::uint16_t(symbol("PBOMEFFECT_CHILD"));
            game.set_sf2_command_observer({&bomb,[](void* context,std::uint16_t pc) {
                auto& trace=*static_cast<BombTrace*>(context);
                trace.observed|=trace.active && pc==trace.child;
            },nullptr});
            std::cout<<"meteor-route seed_delay="<<seed_delay<<" native_only=1\n";
        }
        bool meteor_control{},meteor_bomb{};
        unsigned meteor_bomb_slice{}, wide_window_slices{};
        std::uint64_t audio_samples{}, nonzero_audio_samples{}, duration_ns{};
        unsigned previous_mode = ~0U;
        unsigned previous_title_menu = ~0U, pulses{}, idle_map_ticks{};
        bool reached_menu{}, reached_difficulty{}, reached_campaign{}, reached_map{};
        bool holding_start{};
        std::uint64_t release_at{}, next_press_at{};
        bool reached_pilot_select{}, holding_action{}, saw_flight{}, saw_walker{};
        unsigned action_mode = ~0U, battle_ticks{}, target_planet = ~0U;
        unsigned battle_visual_changes{};
        std::uint32_t previous_battle_vram{};
        bool have_battle_vram{};
        std::uint64_t action_release_at{}, next_action_at{}, battle_start_ns{};
        bool battle_control_started{};
        constexpr std::uint64_t press_ns = 250'000'000;
        constexpr std::uint64_t release_ns = 500'000'000;
        const auto action_pulse = [&](starfox::input::ButtonMask button) {
            if (holding_action && duration_ns >= action_release_at) {
                holding_action = false;
                next_action_at = duration_ns + release_ns;
            }
            if (!holding_action && duration_ns >= next_action_at) {
                holding_action = true;
                action_release_at = duration_ns + press_ns;
            }
            return holding_action ? button : starfox::input::ButtonMask{};
        };
        struct CombatFields {
            unsigned base{},stride{},count{},x{},y{},z{},pitch{},yaw{},vx{},vy{},vz{},hp{},
                collision{},invisible{},remove{},radar{},enemy{},power{},enemy1{},enemy2{};
        } combat;
        if(meteor)combat={symbol("ALBLKS"),symbol("AL_SIZE"),symbol("NUMBER_AL"),
            symbol("AL_WORLDX"),symbol("AL_WORLDY"),symbol("AL_WORLDZ"),symbol("AL_ROTX"),symbol("AL_ROTY"),
            symbol("AL_VX"),symbol("AL_VY"),symbol("AL_VZ"),symbol("AL_HP"),symbol("AL_COLLFLAGS"),
            symbol("AL_SFLAGS4"),symbol("AL_SFLAGS6"),symbol("ALX_RADAROBJ"),symbol("RA_ENEMY"),
            symbol("EXAL_WEAP_POWER"),symbol("COLLTYPE_ENEMY1"),symbol("COLLTYPE_ENEMY2")};
        unsigned intercept_target{},charge_release_until{};
        const auto intercept_input=[&](unsigned tick,unsigned player,unsigned heap) {
            using namespace starfox::input;
            const bool classic=bool(game.source_word("PLAYER_CONTROLTYPEABXY")&1U);
            const auto fire=classic?y:b,boost=classic?x:y,brake=classic?b:a;
            const auto word=[&](unsigned at){return unsigned(game.source_ram_word(0x7e0000U|(at&65535U)));};
            const auto byte=[&](unsigned at){return word(at)&255U;};
            const auto signed_word=[&](unsigned at){return int(std::int16_t(word(at)));};
            const auto valid=[&](unsigned at){return at>=combat.base && at<combat.base+combat.stride*combat.count
                && (at-combat.base)%combat.stride==0;};
            if(!valid(player))return ButtonMask{};
            const int px=signed_word(player+combat.x),py=signed_word(player+combat.y),pz=signed_word(player+combat.z);
            const double yaw=byte(player+combat.yaw),pitch=int(std::int8_t(byte(player+combat.pitch)));
            const auto wrap=[](double angle){return angle-std::floor((angle+128.)/256.)*256.;};
            constexpr double to_angle=128./3.14159265358979323846;
            unsigned chosen=0;
            double best=1e30,distance=0;
            for(unsigned at=game.source_word("ALLST"),n=0;at && n<combat.count;++n,at=word(at)) {
                if(!valid(at))break;
                if(at==player || !byte(at+combat.hp) || (byte(at+combat.invisible)&2U)
                    || (byte(at+combat.remove)&8U))continue;
                const unsigned collision=byte(at+combat.collision)&0xf0U;
                if(byte(combat.radar+at)!=combat.enemy && collision!=combat.enemy1 && collision!=combat.enemy2)continue;
                const double dx=signed_word(at+combat.x)-px,dy=signed_word(at+combat.y)-py,dz=signed_word(at+combat.z)-pz;
                const double range=std::sqrt(dx*dx+dy*dy+dz*dz);
                double score=range+45.*std::abs(wrap(-std::atan2(dx,dz)*to_angle-yaw));
                if(at==intercept_target)score*=.65;
                if(score<best){best=score;chosen=at;distance=range;}
            }
            intercept_target=chosen;
            if(!chosen) {
                if(tick%600U==0)std::cout<<"meteor-route intercept tick="<<tick<<" target=none"
                    <<" player="<<px<<','<<py<<','<<pz<<" player_hp="<<(game.source_word("P1_HP")&255U)<<'\n';
                return ButtonMask((tick%100U<78U?fire:0)|((tick/400U)%2U?left:right));
            }
            const double lead=std::min(5.,distance/650.);
            const double dx=signed_word(chosen+combat.x)-px+signed_word(chosen+combat.vx)*lead;
            const double dy=signed_word(chosen+combat.y)-py+signed_word(chosen+combat.vy)*lead;
            const double dz=signed_word(chosen+combat.z)-pz+signed_word(chosen+combat.vz)*lead;
            const double ye=wrap(-std::atan2(dx,dz)*to_angle-yaw);
            const double pe=std::clamp(std::atan2(dy,std::hypot(dx,dz))*to_angle,-38.,38.)-pitch;
            ButtonMask held=0;
            if(ye>1.5)held|=left;else if(ye< -1.5)held|=right;
            const bool reverse=bool(game.source_word("PLAYER_CONTROLTYPE")&128U);
            if(pe>1.5)held|=reverse?down:up;else if(pe< -1.5)held|=reverse?up:down;
            if(std::abs(ye)>28.)held|=brake|(ye>0?left_shoulder:right_shoulder);
            else if(distance>8000. && std::abs(ye)<15.)held|=boost;
            else if(distance<3500.)held|=brake;
            const auto charge=byte(heap+combat.power+1U),maximum=game.source_word("P1_MAXMETER")&255U;
            if(tick>=charge_release_until && maximum && charge>=maximum && std::abs(ye)<14.
                && std::abs(pe)<14. && distance<12000.)charge_release_until=tick+18U;
            if(tick>=charge_release_until)held|=fire;
            if(tick%600U==0)std::cout<<"meteor-route intercept tick="<<tick<<" target="<<chosen
                <<" target_hp="<<byte(chosen+combat.hp)<<" range="<<int(distance)
                <<" yaw_error="<<int(ye)<<" pitch_error="<<int(pe)<<" charge="<<charge
                <<" player_hp="<<(game.source_word("P1_HP")&255U)<<'\n';
            return held;
        };
        for (unsigned i = 0, frames = std::stoul(argv[3]); i < frames; ++i) {
            bomb.active=false;
            const auto mode_before = game.source_word("KW_GAMEMODE");
            const auto title_menu = game.source_word("TIW_SPRMODE") & 255U;
            const bool title = mode_before == 0
                && (game.source_word("KW_DEMONUMBER") & 255U) == 4;
            if (!title) {
                holding_start = false;
                previous_title_menu = ~0U;
            } else {
                reached_menu |= title_menu == 1;
                reached_difficulty |= title_menu == 2;
                if (title_menu != previous_title_menu) {
                    std::cout << "frame=" << i << " title_menu=" << title_menu << '\n';
                    previous_title_menu = title_menu;
                    holding_start = false;
                    next_press_at = duration_ns + release_ns;
                    // INTRO.ASM .gameselect captures KW_RNDPLANETPTR before
                    // opening difficulty selection. Delay that controller edge.
                    if(meteor && title_menu==1)next_press_at+=std::uint64_t(seed_delay)*16'666'667ULL;
                }
                // Source controller reads occur at IRQ/game boundaries, not
                // once per host slice. Hold for real source time, then let
                // the source see a release before sending another edge.
                if (holding_start && duration_ns >= release_at) {
                    holding_start = false;
                    next_press_at = duration_ns + release_ns;
                }
                if (!holding_start && duration_ns >= next_press_at
                    && !(game.source_word("KW_KEYENABLETIMER") & 255U)) {
                    holding_start = true;
                    release_at = duration_ns + press_ns;
                    ++pulses;
                }
            }
            starfox::input::ButtonMask input = holding_start ? starfox::input::start : 0;
            if (gameplay && idle_map_ticks >= 1000 && !title) {
                if (action_mode != mode_before) {
                    holding_action = false;
                    next_action_at = duration_ns + release_ns;
                    action_mode = mode_before;
                    if (mode_before == 1) {
                        battle_control_started=false;battle_ticks=0;
                        intercept_target=charge_release_until=0;
                    }
                }
                if (mode_before == 6) {
                    reached_pilot_select = true;
                    input = action_pulse(starfox::input::b);
                } else if (mode_before == 2 || (meteor && mode_before == 3)) {
                    input = action_pulse(starfox::input::b);
                } else if (mode_before == 7 && !reached_pilot_select) {
                    // Start skips the source's first map explanation and
                    // enters real pilot selection; no game state is changed.
                    input = action_pulse(starfox::input::start);
                } else if (mode_before == 7 && reached_pilot_select) {
                    if (game.source_word("KX_MESSAGEDEMOWAIT")) {
                        // Easy mode gives Pepper a second briefing after
                        // pilot selection. A player acknowledges it before
                        // cursor control is enabled.
                        input = action_pulse(starfox::input::b);
                    } else {
                    const auto node_address = [&](unsigned index) {
                        return symbol("KX_PLANETLIST") + index*symbol("PLANETLISTLEN");
                    };
                    if (target_planet == ~0U) {
                        int nearest_distance = 1'000'000;
                        const int ship_x = (game.source_word("MMX_ARWINGPOSX") >> 8U) & 255U;
                        const int ship_y = (game.source_word("MMX_ARWINGPOSY") >> 8U) & 255U;
                        for (unsigned candidate = 0; candidate < symbol("PLANETKAZUMAX"); ++candidate) {
                            const auto node = node_address(candidate);
                            const auto flag = game.source_ram_word(node+symbol("MMX_PLANETFLAG"));
                            if ((flag & symbol("MMPNF_PLANET")) && (flag & symbol("MMPNF_SENRYOU"))
                                && !(flag & symbol("MMPNF_COMPLETE"))
                                && (!meteor || game.source_ram_word(node+symbol("MMX_STAGE"))==symbol("STG_STG5"))) {
                                const int x = game.source_ram_word(node+symbol("MMX_PLANETCX")) & 255U;
                                const int y = game.source_ram_word(node+symbol("MMX_PLANETCY")) & 255U;
                                const int distance = (x-ship_x)*(x-ship_x)+(y-ship_y)*(y-ship_y);
                                if (distance < nearest_distance) {
                                    nearest_distance = distance;
                                    target_planet = candidate;
                                }
                            }
                        }
                        if (target_planet != ~0U) std::cout << "frame=" << i << " target_planet="
                            << target_planet << " ship=" << ship_x << ',' << ship_y << '\n';
                        else if(meteor) {
                            std::cout<<"meteor-route absent seed_delay="<<seed_delay
                                <<"; retry with another STARFOX2_SEED_DELAY (controller timing only)\n";
                            return 2;
                        }
                    }
                    if (target_planet != ~0U) {
                        const auto node = node_address(target_planet);
                        const int x = game.source_ram_word(node+symbol("MMX_PLANETCX")) & 255U;
                        const int y = game.source_ram_word(node+symbol("MMX_PLANETCY")) & 255U;
                        const int cursor_x = game.source_word("MMX_CURPOSX") & 255U;
                        const int cursor_y = game.source_word("MMX_CURPOSY") & 255U;
                        const bool hit_planet = game.source_word("MMX_CURSORFLAG2") & symbol("CURF2_HITPLANET");
                        if (std::getenv("STARFOX2_TRACE_MAP") && i % 300 == 0) {
                            std::cout << "map-trace frame=" << i << " cursor=" << cursor_x << ',' << cursor_y
                                << " target=" << x << ',' << y << " hit=" << hit_planet
                                << " total=" << game.source_word("KW_MISTOTALFLAG")
                                << " freeze=" << game.source_word("KW_MISMAPFREEZEFLAG")
                                << " seq=" << game.source_word("KX_MISMAPSEQ")
                                << " player_seq=" << game.source_word("KX_MMPLAYERSEQ")
                                << " cont=" << game.source_word("CONT0") << '\n';
                        }
                        if (std::abs(x-cursor_x) <= 6 && std::abs(y-cursor_y) <= 6 && hit_planet) {
                            input = action_pulse(starfox::input::b);
                        } else {
                            holding_action = false;
                            input = 0;
                            if (x-cursor_x > 2) input |= starfox::input::right;
                            if (cursor_x-x > 2) input |= starfox::input::left;
                            if (y-cursor_y > 2) input |= starfox::input::down;
                            if (cursor_y-y > 2) input |= starfox::input::up;
                        }
                    }
                    }
                } else if (mode_before == 1) {
                    input = starfox::input::b | starfox::input::y;
                    input |= (battle_ticks/60)%2 ? starfox::input::left : starfox::input::right;
                    const auto player = game.source_word("PLAYPT1");
                    const auto heap = game.source_ram_word(0x7e0000U | (player+symbol("AL_SWORD2")));
                    const auto shape = game.source_ram_word(0x7e0000U | (symbol("EXAL_SHAPENO")+heap)) & 255U;
                    saw_flight |= ((shape >> 4U) & 15U) == symbol("TYPE_ARWING");
                    const bool control = game.source_ram_word(0x7e0000U | (symbol("EXAL_CONTROL")+heap))
                        & symbol("EXAL_CONTROL_ON");
                    if (control) {
                        if (!battle_control_started) {
                            battle_control_started = true;
                            battle_start_ns = duration_ns;
                            std::cout << "frame=" << i << " battle_controls=enabled stage="
                                << game.source_word("KGAMEMAPPTR") << " vehicle=" << (shape >> 4U)
                                << " control_type=" << game.source_ram_word(0x7e0000U | (symbol("EXAL_CTLTYPE")+heap))
                                << '\n';
                        }
                        // Select is the source's on-planet transformation
                        // key. Send it after the launch animation releases
                        // control rather than spending its edge in a demo.
                        if (duration_ns-battle_start_ns >= 2'000'000'000ULL
                            && duration_ns-battle_start_ns < 2'250'000'000ULL)
                            input |= starfox::input::select;
                        ++battle_ticks;
                    }
                    if(meteor && control) {
                        const bool classic=bool(game.source_word("PLAYER_CONTROLTYPEABXY")&1U);
                        const auto fire=classic?starfox::input::y:starfox::input::b;
                        const auto special=classic?starfox::input::a:starfox::input::x;
                        input=fire|((battle_ticks/96U)%2U?starfox::input::left:starfox::input::right);
                        if(game.source_word("KGAMEMAPPTR")==symbol("STG_STG5")
                            && game.source_word("KX_MISSIONTYPE")==symbol("MISTYP_PLANET")) {
                            if(!meteor_control) {
                                meteor_control=true;bomb.observed=false;
                                std::cout<<"meteor-route control slice="<<i<<" stage=4 mission=0\n";
                            }
                            bomb.active=true;
                            if(fireball)input=fire|(battle_ticks<120?starfox::input::left:0);
                            // The previous encounter's control flag can
                            // survive the fly-in. Retry a released special
                            // edge until the source actually spawns the bomb.
                            if(!bomb.observed && battle_ticks>=360U &&
                                (battle_ticks-360U)%180U<18U)input|=special;
                        } else {
                            // Follow actual hostile actors through yaw/pitch
                            // changes and release charged shots while aligned.
                            // Specials remain available for the Meteor check.
                            input=intercept_input(battle_ticks,player,heap);
                        }
                    }
                    if (walker && control) {
                        if (game.source_word("KX_MISSIONTYPE") == symbol("MISTYP_PLANET")) {
                            input = starfox::input::up | starfox::input::b;
                            if (battle_ticks > 210 && battle_ticks < 232) input |= starfox::input::select;
                            saw_walker |= (shape >> 4U) == symbol("TYPE_ROBOT");
                        } else {
                            // Clear the interception to continue toward the planet.
                            input = (battle_ticks % 100 < 78 ? starfox::input::b : 0)
                                | ((battle_ticks / 400) % 2 ? starfox::input::left : starfox::input::right)
                                | (battle_ticks % 550 < 20 ? starfox::input::x : 0);
                        }
                    }
                }
            }
            const auto frame = game.advance(input);
            if(fireball && bomb.active && bomb.observed && game.scene_frame().valid) {
                const auto& scene=game.scene_frame();
                // EXPLOSION5 names both a bank-zero shape and a banked script.
                const auto& explosions=symbols.find("EXPLOSION5");
                for(const auto& packet:scene.sprites) {
                    if(!packet.projected_valid || packet.texture_extent!=64
                        || std::find(explosions.begin(),explosions.end(),packet.shape_address)==explosions.end())continue;
                    check_fireball(starfox::assets::RomImage::load(argv[1]),symbols,scene,packet);
                    std::cout<<"meteor-fireball slice="<<i<<" edges=2 phases=5\n";
                    return 0;
                }
            }
            // First capture is a zero-radius setup. Wait until both the
            // current and delayed windows extend past both native edges.
            const auto& windows=game.scene_frame().colour_windows;
            if(meteor && bomb.active && bomb.observed && game.scene_frame().valid
                && std::count_if(windows.begin(),windows.end(),[](const auto& c) {
                    return c.radius>0 && c.center_x-c.radius<-24 && c.center_x+c.radius>280;
                })>=2) {
                // Sample the last slice of this five-slice pose. The colour
                // fades from five blue steps to three while geometry holds.
                if(++wide_window_slices==5) {
                    meteor_bomb=true;meteor_bomb_slice=i;
                    std::cout<<"meteor-route live_bomb slice="<<i<<" generation="<<game.scene_frame().generation
                        <<" circles="<<game.scene_frame().colour_windows.size()<<'\n';
                }
            } else wide_window_slices=0;
            if (mode_before == 1) {
                const auto hash = starfox::assets::crc32(game.ppu_state().vram);
                battle_visual_changes += have_battle_vram && hash != previous_battle_vram;
                previous_battle_vram = hash;
                have_battle_vram = true;
            }
            audio_samples += frame.audio.size();
            for (const auto sample : frame.audio) nonzero_audio_samples += sample != 0;
            duration_ns += frame.duration.count();
            const auto mode = game.source_word("KW_GAMEMODE");
            reached_campaign |= reached_difficulty && mode == 4
                && (game.source_word("KW_DEMONUMBER") & 255U) == 8;
            reached_map |= mode == 7;
            if (mode == 7) ++idle_map_ticks;
            if (mode != previous_mode) {
                std::cout << "frame=" << i << " mode=" << mode << '\n';
                previous_mode = mode;
            }
            if ((meteor_bomb && !fireball) || (!gameplay && idle_map_ticks >= 1000)
                || (gameplay && !meteor && battle_ticks >= 300 && (!walker || saw_walker))) break;
        }
        if (game.battery_data().size() != 310 || duration_ns == 0 || audio_samples == 0
            || nonzero_audio_samples == 0)
            throw std::runtime_error{"SF2 session produced no time, audio or battery data"};
        std::cout << "duration_ns=" << duration_ns << " audio_samples=" << audio_samples
            << " nonzero_audio_samples=" << nonzero_audio_samples
            << " battery_bytes=" << game.battery_data().size() << " reached_map=" << reached_map
            << " idle_map_ticks=" << idle_map_ticks << " pulses=" << pulses
            << " pilot_select=" << reached_pilot_select << " battle_ticks=" << battle_ticks
            << " flight=" << saw_flight << " walker=" << saw_walker
            << " battle_visual_changes=" << battle_visual_changes
            << " demo=" << game.source_word("KW_DEMONUMBER")
            << " title_menu=" << game.source_word("TIW_SPRMODE") << '\n';
        if (!reached_menu || !reached_difficulty || !reached_campaign || !reached_map
            || idle_map_ticks < 1000)
            throw std::runtime_error{"SF2 did not complete title/difficulty/campaign/map smoke check within the slice budget"};
        if(fireball)throw std::runtime_error("No large explosion material captured on Meteor");
        if(meteor && (!meteor_control || !meteor_bomb || !bomb.observed))
            throw std::runtime_error{"Meteor route did not observe the source bomb child and a live colour window within the slice budget"};
        if (gameplay && !meteor && (!reached_pilot_select || battle_ticks < 300 || !saw_flight
                || !battle_visual_changes || (walker && !saw_walker)))
            throw std::runtime_error{"SF2 did not reach and exercise the first campaign battle within the slice budget"};
        std::vector<std::uint8_t> rgba;
        const char* output=std::getenv("STARFOX2_CAPTURE_BATTLE");
        if(output || meteor) {
            if(!gameplay || game.source_word("KW_GAMEMODE")!=1 || !battle_control_started)
                throw std::runtime_error{"Battle capture requires an active controller-driven campaign battle"};
            // PPM avoids adding a PNG encoder to the ordinary smoke checker.
            // One selected frame is retained; there is no frame-dump sequence.
            starfox::render::Starfox2Compositor compositor;
            if(meteor) {
                const auto& scene=game.scene_frame();
                const auto rom=starfox::assets::RomImage::load(argv[1]);
                starfox::render::Starfox2Presentation presenter{rom,symbols};
                presenter.capture(scene,1,std::chrono::nanoseconds(duration_ns));
                presenter.draw(400,2,1.,true,{},true);
                starfox::render::Starfox2FrameOptions options;
                options.world_frame=&presenter.frame();
                options.bitmap_screen=&scene.screen;
                options.source_origin_x=72;
                options.replace_bitmap=presenter.replaces_native_bitmap();
                options.extend_bitmap_horizontal=true;
                options.colour_windows=presenter.colour_windows();
                options.source_colour_windows=scene.colour_windows;
                std::vector<std::uint8_t> world;
                starfox::render::expand_rgba(presenter.frame(),world,
                    starfox::render::decode_bgr555_palette(game.ppu_state().cgram));
                options.world_rgba=world;
                compositor.draw(game.ppu_state(),rgba,options);
                if(rgba.size()!=800*448*4)throw std::runtime_error("Invalid Meteor capture size");
                // The window adds three BGR555 blue steps over the sky and
                // ground. Require tint beyond both edges and none past the arc.
                for(int side:{0,1}) {
                    unsigned matches=0;
                    for(int y=70;y<340;y+=2) {
                        const auto pixel=[&](int x) {
                            return rgba.data()+4*(800*y+(side?799-x:x));
                        };
                        const auto outer=pixel(10), inner=pixel(124);
                        const int delta=inner[2]-outer[2];
                        if(inner[0]==outer[0] && inner[1]==outer[1] && (delta==24 || delta==25))
                            ++matches;
                    }
                    std::cout<<"meteor-route side="<<side<<" tinted_rows="<<matches<<'\n';
                    if(matches<20)throw std::runtime_error("Meteor bomb clipped or stretched at native edge");
                }
            } else compositor.draw(game.ppu_state(),rgba);
        }
        if(output) {
            const auto path=std::filesystem::path(output);
            std::ofstream image(path,std::ios::binary);
            image<<(meteor?"P6\n800 448\n255\n":"P6\n256 224\n255\n");
            for(std::size_t offset=0;offset<rgba.size();offset+=4)
                image.write(reinterpret_cast<const char*>(rgba.data()+offset),3);
            if(!image)throw std::runtime_error{"Could not write selected SF2 battle capture"};
            auto receipt_path=path;receipt_path.replace_extension(".json");
            std::ofstream receipt(receipt_path);
            const auto& ppu=game.ppu_state();
            const auto& line=ppu.source_raster[112];
            receipt<<"{\n  \"source_flow\": \"ordinary controller input through title, pilot selection and campaign map\",\n"
                <<"  \"duration_ns\": "<<duration_ns<<",\n  \"battle_ticks\": "<<battle_ticks
                <<",\n  \"mode\": "<<game.source_word("KW_GAMEMODE")
                <<",\n  \"stage\": "<<game.source_word("KGAMEMAPPTR")
                <<",\n  \"flight_observed\": "<<(saw_flight?"true":"false")
                <<",\n  \"walker_observed\": "<<(saw_walker?"true":"false")
                <<",\n  \"battle_visual_changes\": "<<battle_visual_changes
                <<",\n  \"meteor_bomb\": "<<(meteor_bomb?"true":"false")
                <<",\n  \"meteor_bomb_slice\": "<<meteor_bomb_slice
                <<",\n  \"background_mode\": "<<unsigned(ppu.background_mode)
                <<",\n  \"main_screen\": "<<unsigned(line.main)
                <<",\n  \"sub_screen\": "<<unsigned(line.sub)
                <<",\n  \"display\": "<<unsigned(line.display)
                <<",\n  \"colour_window\": "<<unsigned(line.colour_window)
                <<",\n  \"colour_math\": "<<unsigned(line.colour_math)<<"\n}\n";
            if(!receipt)throw std::runtime_error{"Could not write SF2 battle capture receipt"};
            std::cout<<"Captured active source battle: "<<path.string()<<'\n';
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
