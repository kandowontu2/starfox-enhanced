#pragma once
#include "starfox/vr/openxr_input.hpp"
#include "starfox/vr/menu_stick.hpp"
#include "starfox/vr/presentation.hpp"
#include "starfox/localization/menu_catalog.hpp"
#include "starfox/render/effect_types.hpp"
#include "starfox/audio/output_options.hpp"
#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <vector>
#include <span>
namespace starfox::vr {
class FrameMenu {
public:
    enum class Page { main,options,cheats,three_d,two_d,presentation,exit_confirmation,reset_confirmation,audio };
    Page page{Page::main};
    PresentationPreferences presentation;
    unsigned recenter_revision{};
    bool exit_requested{};
    // One-shot, consumed by the application: rebuild at INTROMAP, keep saves.
    bool reset_requested{};
    bool open{true},god_mode{},extended{},alternate_available{},runtime{};
    // GOD MODE's third setting: survival without God Mode's bomb changes
    // (stored as 2 in God Mode's preference byte; never both on).
    bool invincibility{};
    bool infinite_bombs{},infinite_boost{},infinite_lives{},swap_face_buttons{};
    bool unlocked_pace{true};
    bool msu_available{},msu_music{};
    bool ray_tracing{},ray_tracing_available{};
    bool enhanced_sky{};
    bool preview{}; // Session-only: never resume a game into preview automatically.
    unsigned model_effect{},world_effect{},model_intensity{100},world_intensity{100};
    static constexpr std::array<unsigned,11> supported_effects{0,1,4,8,9,10,11,13,14,15,16};
    static std::string_view style_name(unsigned style) noexcept {
        // Preserve existing VR display names; IDs are shared with desktop.
        if(style==14) return "POSTERIZE";
        if(style==15) return "CYANOTYPE";
        if(style==16) return "WARM FILM";
        return style<render::effect_names.size()?render::effect_names[style]:"OFF";
    }
    static unsigned next_style(unsigned current,bool world=false) noexcept {
        for(size_t i=0;i<supported_effects.size();++i)
            if(supported_effects[i]==current) {
                auto next=supported_effects[(i+1)%supported_effects.size()];
                return world && next==1?4:next;
            }
        return 0;
    }
    // Preserve the user's preference across devices without treating it as
    // hardware capability. Unsupported headsets never activate the renderer.
    bool ray_tracing_enabled() const noexcept {return ray_tracing && ray_tracing_available;}
    unsigned language{},selection{},revision{},default_laser{},selected_level{};
    unsigned music_volume{100},sfx_volume{100},crosshair_colour{};
    audio::OutputOptions audio_output{};
    static constexpr unsigned audio_row=12;
    unsigned steer_sensitivity_index{};
    // OpenXR haptic strength, percent (0..100, default 60 = 0.6).
    unsigned haptics_percent{60};
    // SFX_VR_HAPTICS (0..1) wins over the saved percent and is never saved.
    std::optional<float> haptics_override;
    // Display refresh: 0 = 90 Hz (default), 1 = 120 Hz, 2 = the system setting
    // (no request). SFX_VR_REFRESH_RATE overrides the saved choice.
    unsigned refresh_choice{};
    std::optional<float> refresh_override;
    std::optional<float> refresh_target() const noexcept {
        if(refresh_override) return refresh_override;
        if(refresh_choice==2) return std::nullopt;
        return refresh_choice==1?120.F:90.F;
    }
    float haptics_strength() const noexcept {
        return haptics_override?*haptics_override:float(std::min(haptics_percent,100U))/100.F;
    }
    static constexpr std::array<unsigned,5> steer_sensitivities{100,40,55,70,85};
    std::array<std::vector<unsigned>,2> level_choices{{{0},{0}}};
    // Versioned preferences deliberately exclude navigation, level jumps and
    // cartridge availability. Those belong to the current session only.
    std::array<uint8_t,33> preferences() const noexcept {
        const auto output=audio::sanitize_output_options(audio_output);
        return {'S','F','V','R',10,uint8_t(language),uint8_t(invincibility?2U:god_mode?1U:0U),
            uint8_t(default_laser),uint8_t(msu_music),uint8_t(music_volume),
            uint8_t(sfx_volume),uint8_t(unsigned(unlocked_pace)|(unsigned(ray_tracing)<<1)|(unsigned(enhanced_sky)<<2)
                |(steer_sensitivity_index<<3)),uint8_t(crosshair_colour),
            uint8_t(swap_face_buttons),uint8_t(infinite_bombs),uint8_t(unsigned(infinite_boost)|(unsigned(infinite_lives)<<1)),
            uint8_t(model_effect),uint8_t(world_effect),uint8_t(model_intensity),uint8_t(world_intensity),
            uint8_t(presentation.cockpit),uint8_t(presentation.world_scale),uint8_t(presentation.head_translation),
            uint8_t(presentation.origin_x+100),uint8_t(presentation.origin_y+100),uint8_t(presentation.origin_z+100),uint8_t(presentation.follow_ship_rotation),
            uint8_t(std::min(haptics_percent,100U)),uint8_t(std::min(refresh_choice,2U)),
            uint8_t(output.mode),output.master_volume,output.stereo_width,uint8_t(output.night_mode)};
    }
    bool restore_preferences(std::span<const uint8_t> bytes) noexcept {
        if((bytes.size()!=16 && bytes.size()!=20 && bytes.size()!=26 && bytes.size()!=27 && bytes.size()!=28 && bytes.size()!=29 && bytes.size()!=33) || bytes[0]!='S' || bytes[1]!='F' || bytes[2]!='V'
            || bytes[3]!='R' || (bytes[4]<1 || bytes[4]>10) || bytes[5]>=6 || bytes[7]>=3
            || bytes[9]>100 || bytes[10]>100 || bytes[12]>=8) return false;
        if(bytes.size()!=(bytes[4]>=10?33U:bytes[4]>=9?29U:bytes[4]>=8?28U:bytes[4]>=7?27U:bytes[4]>=6?26U:bytes[4]>=4?20U:16U)) return false;
        if(bytes[4]>=4) {
            for(unsigned i:{16U,17U}) {
                bool valid=false;for(auto effect:supported_effects) valid|=bytes[i]==effect;
                if(!valid) return false;
            }
            if(bytes[17]==1 || bytes[18]>100 || bytes[19]>100) return false;
        }
        for(const auto index:{6,8,13,14}) if(bytes[index]>1) return false;
        if(bytes[15]>(bytes[4]>=3?3:1)) return false;
        if(bytes[4]>=5) {
            if((bytes[11]>>3)>=steer_sensitivities.size()) return false;
        } else if(bytes[11]>(bytes[4]==1?1:3)) return false;
        if(bytes[4]>=6 && (bytes[20]>1 || bytes[21]>=6 || bytes[22]>=5
            || bytes[23]>200 || bytes[24]>200 || bytes[25]>200)) return false;
        if(bytes[4]>=7 && bytes[26]>1) return false;
        if(bytes[4]>=8 && bytes[27]>100) return false;
        if(bytes[4]>=9 && bytes[28]>2) return false;
        if(bytes[4]>=10 && (bytes[29]>2 || bytes[30]>100 || bytes[31]>150 || bytes[32]>1))return false;
        presentation={};
        if(bytes[4]>=6) presentation={bytes[20]!=0,bytes[22],bytes[21],int(bytes[23])-100,int(bytes[24])-100,int(bytes[25])-100};
        if(bytes[4]>=7) presentation.follow_ship_rotation=bytes[26]!=0;
        haptics_percent=bytes[4]>=8?bytes[27]:60; // v1-v7 keep the 0.6 default
        refresh_choice=bytes[4]>=9?bytes[28]:0; // v1-v8 keep 90 Hz
        language=bytes[5];god_mode=bytes[6]==1;invincibility=bytes[6]==2;default_laser=bytes[7];msu_music=bytes[8];
        music_volume=bytes[9];sfx_volume=bytes[10];unlocked_pace=(bytes[11]&1)!=0;
        ray_tracing=bytes[4]>=2 && (bytes[11]&2)!=0;
        enhanced_sky=bytes[4]>=5 && (bytes[11]&4)!=0;
        steer_sensitivity_index=bytes[4]>=5?bytes[11]>>3:0;
        crosshair_colour=bytes[12];swap_face_buttons=bytes[13];
        infinite_bombs=bytes[14];infinite_boost=(bytes[15]&1)!=0;
        infinite_lives=bytes[4]>=3 && (bytes[15]&2)!=0;++revision;
        model_effect=bytes[4]>=4?bytes[16]:0;world_effect=bytes[4]>=4?bytes[17]:0;
        model_intensity=bytes[4]>=4?bytes[18]:100;world_intensity=bytes[4]>=4?bytes[19]:100;
        audio_output=bytes[4]>=10?audio::OutputOptions{static_cast<audio::OutputMode>(bytes[29]),bytes[30],bytes[31],bytes[32]!=0}:audio::OutputOptions{};
        return true;
    }
    unsigned row_count() const noexcept {
        switch(page) {
        case Page::presentation: return 10;
        case Page::exit_confirmation: case Page::reset_confirmation: return 2;
        case Page::main: return runtime?7:6; // RESET GAME only mid-game
        case Page::options: return 13;
        case Page::audio: return 7;
        case Page::three_d: return ray_tracing_available?5:4;
        case Page::two_d: return 5;
        default: return 7;
        }
    }
    // Main page rows: 0..3 settings, 4 RESUME/START GAME, [5 RESET GAME], last QUIT TO STEAM.
    unsigned reset_row() const noexcept {return 5;}
    unsigned quit_row() const noexcept {return runtime?6:5;}
    // Audio displays before Back while both existing action IDs stay stable.
    unsigned row_at_display(unsigned row) const noexcept {
        if(page==Page::options) {
            if(row==audio_row-1)return audio_row;
            if(row==audio_row)return audio_row-1;
        }
        return row;
    }
    unsigned display_selection() const noexcept {return row_at_display(selection);}
    unsigned first_visible_row() const noexcept {const auto row=display_selection();return row<6?0:row-5;}
    VrControls gameplay_controls(VrControls controls) const noexcept {
        // Native mapping is Y=fire, X=boost, A=bomb, B=brake.
        // Keep menu confirmation unchanged when gameplay buttons are swapped.
        if(swap_face_buttons) {
            std::swap(controls.fire,controls.boost);
            std::swap(controls.bomb,controls.brake);
        }
        const float gain=float(steer_sensitivities[steer_sensitivity_index%steer_sensitivities.size()])/100.F;
        controls.steer.x*=gain;controls.steer.y*=gain;
        return controls;
    }
    std::string level_name() const {
        return selected_level?"LEVEL"+std::to_string(selected_level/10)+"_"+std::to_string(selected_level%10):"OFF";
    }
    void open_runtime() noexcept {
        runtime=true;open=true;page=Page::main;selection=4;selected_level=0;
        armed_=false;back_armed_=false;direction_held_=true;++revision;
    }
    // Back on any page, equivalent to its BACK row (physical B, L View short
    // press). On the runtime main page it resumes; on the pre-game main page
    // there is nowhere to go back to.
    void back() noexcept {
        switch(page) {
        case Page::main: if(!runtime) return; open=false;break;
        case Page::options: page=Page::main;selection=3;break;
        case Page::cheats: page=Page::options;selection=0;break;
        case Page::three_d: page=Page::options;selection=6;break;
        case Page::two_d: page=Page::options;selection=7;break;
        case Page::presentation: page=Page::options;selection=10;break;
        case Page::audio: page=Page::options;selection=audio_row;break;
        case Page::exit_confirmation: page=Page::main;selection=quit_row();break;
        case Page::reset_confirmation: page=Page::main;selection=reset_row();break;
        }
        ++revision;
    }
    void sample(const VrControls& input,bool focused) {
        const bool confirm=(input.menu_confirm_active?input.menu_confirm:input.fire) || input.menu;
        if(!focused) {armed_=back_armed_=false;direction_held_=true;menu_stick_.reset();return;}
        const auto cardinal=menu_stick_.sample(input.steer.x,input.steer.y);
        const int direction=cardinal==starfox::input::up?-1:cardinal==starfox::input::down?1:0;
        if(!confirm) armed_=true;
        if(!input.bomb) back_armed_=true;
        if(!direction) direction_held_=false;
        if(!open) return;
        if(direction && !direction_held_) {
            const unsigned rows=row_count();
            selection=row_at_display((display_selection()+rows+direction)%rows);direction_held_=true;++revision;
        }
        bool confirmed=false;
        if(confirm && armed_) {
            confirmed=true;armed_=false;
            if(page==Page::main) {
                if(selection==0 && alternate_available && !runtime) {extended=!extended;selected_level=0;}
                else if(selection==1) unlocked_pace=!unlocked_pace;
                else if(selection==2 && !extended && msu_available) msu_music=!msu_music;
                else if(selection==3) {page=Page::options;selection=0;}
                else if(selection==4) open=false;
                else if(runtime && selection==reset_row()) {page=Page::reset_confirmation;selection=0;}
                else if(selection==quit_row()) {page=Page::exit_confirmation;selection=0;}
            } else if(page==Page::options) {
                if(selection==0) {page=Page::cheats;selection=0;}
                else if(selection==1) crosshair_colour=(crosshair_colour+1)%8;
                else if(selection==2) swap_face_buttons=!swap_face_buttons;
                else if(selection==3) music_volume=(music_volume+10)%110;
                else if(selection==4) sfx_volume=(sfx_volume+10)%110;
                else if(selection==5) language=(language+1)%6;
                else if(selection==6) {page=Page::three_d;selection=0;}
                else if(selection==7) {page=Page::two_d;selection=0;}
                else if(selection==8) steer_sensitivity_index=(steer_sensitivity_index+1)%steer_sensitivities.size();
                else if(selection==9) haptics_percent=(std::min(haptics_percent,100U)+10)%110;
                else if(selection==10) {page=Page::presentation;selection=0;}
                else if(selection==audio_row) {page=Page::audio;selection=0;}
                else {page=Page::main;selection=3;}
            } else if(page==Page::audio) {
                audio_output=audio::sanitize_output_options(audio_output);
                const auto volume=[](unsigned value){return value>=100?0U:std::min(value+10U,100U);};
                if(selection==0)audio_output.mode=static_cast<audio::OutputMode>((unsigned(audio_output.mode)+1U)%3U);
                else if(selection==1)audio_output.master_volume=uint8_t(volume(audio_output.master_volume));
                else if(selection==2)music_volume=volume(music_volume);
                else if(selection==3)sfx_volume=volume(sfx_volume);
                else if(selection==4)audio_output.stereo_width=uint8_t(audio_output.stereo_width>=150?0U:std::min(unsigned(audio_output.stereo_width)+25U,150U));
                else if(selection==5)audio_output.night_mode=!audio_output.night_mode;
                else {page=Page::options;selection=audio_row;}
            } else if(page==Page::exit_confirmation) {
                if(selection==1) exit_requested=true;
                else {page=Page::main;selection=quit_row();}
            } else if(page==Page::reset_confirmation) {
                if(selection==1) reset_requested=true;
                else {page=Page::main;selection=reset_row();}
            } else if(page==Page::presentation) {
                if(selection==0) presentation.cockpit=!presentation.cockpit;
                else if(selection==1) presentation.follow_ship_rotation=!presentation.follow_ship_rotation;
                else if(selection==2) presentation.world_scale=(presentation.world_scale+1)%6;
                else if(selection==3) presentation.head_translation=(presentation.head_translation+1)%5;
                else if(selection>=4 && selection<=6) {
                    int& value=selection==4?presentation.origin_x:selection==5?presentation.origin_y:presentation.origin_z;
                    value=value>=100?-100:value+5;
                } else if(selection==7) ++recenter_revision;
                else if(selection==8) refresh_choice=(refresh_choice+1)%3;
                else {page=Page::options;selection=10;}
            } else if(page==Page::three_d) {
                if(selection==0) model_effect=next_style(model_effect);
                else if(selection==1) model_intensity=(model_intensity+25)%125;
                else if(selection==2) preview=!preview;
                else if(selection==3 && ray_tracing_available) {ray_tracing=!ray_tracing;}
                else {page=Page::options;selection=6;}
            } else if(page==Page::two_d) {
                if(selection==0) world_effect=next_style(world_effect,true);
                else if(selection==1) world_intensity=(world_intensity+25)%125;
                else if(selection==2) preview=!preview;
                else if(selection==3) enhanced_sky=!enhanced_sky;
                else {page=Page::options;selection=7;}
            } else {
                if(selection==0) {
                    // OFF, ON, INVINCIBILITY.
                    if(invincibility) invincibility=false;
                    else if(god_mode) {god_mode=false;invincibility=true;}
                    else god_mode=true;
                }
                else if(selection==1) {
                    const auto& choices=level_choices[extended?1:0];
                    if(!choices.empty()) {
                        size_t index=0;
                        for(size_t i=0;i<choices.size();++i) if(choices[i]==selected_level) {index=i;break;}
                        selected_level=choices[(index+1)%choices.size()];
                    }
                } else if(selection==2) default_laser=(default_laser+1)%3;
                else if(selection==3) infinite_bombs=!infinite_bombs;
                else if(selection==4) infinite_boost=!infinite_boost;
                else if(selection==5) infinite_lives=!infinite_lives;
                else {page=Page::options;selection=0;}
            }
            ++revision;
        }
        // Physical B (bomb on every profile) or a View short press goes back.
        // B must be released once after the menu opens, like confirmation.
        if(!confirmed && ((input.bomb && back_armed_) || input.select_pressed)) {
            back_armed_=false;back();
        }
    }
    std::string title() const {return page==Page::audio?"AUDIO":page==Page::exit_confirmation?"QUIT TO STEAM?":page==Page::reset_confirmation?"RESET GAME?":page==Page::presentation?"VR PRESENTATION":page==Page::cheats?"CHEATS":page==Page::options?"OPTIONS":page==Page::three_d?"3D OPTIONS":page==Page::two_d?"2D OPTIONS":"STAR FOX ENHANCED";}
    std::vector<std::string> labels() const {
        if(page==Page::audio) {
            const auto output=audio::sanitize_output_options(audio_output);
            constexpr const char* modes[]{"STEREO","MONO","HEADPHONE SURROUND"};
            return {std::string("AUDIO OUTPUT: ")+modes[unsigned(output.mode)],
                "MASTER VOLUME: "+std::to_string(output.master_volume)+"%",
                "MUSIC VOLUME: "+std::to_string(music_volume)+"%","SFX VOLUME: "+std::to_string(sfx_volume)+"%",
                "STEREO WIDTH: "+std::to_string(output.stereo_width)+"%",std::string("NIGHT MODE: ")+(output.night_mode?"ON":"OFF"),"BACK"};
        }
        if(page==Page::exit_confirmation) return {"NO / BACK","YES / QUIT TO STEAM"};
        if(page==Page::reset_confirmation) return {"NO / BACK","YES / RESET GAME"};
        if(page==Page::presentation) return {
            std::string("CAMERA: ")+(presentation.cockpit?"COCKPIT":"EXISTING"),
            std::string("FOLLOW SHIP ROTATION: ")+(presentation.follow_ship_rotation?"ON":"OFF"),
            "WORLD SCALE: "+std::to_string(int(presentation.scale()*100))+"%",
            "HEAD TRANSLATION: "+std::to_string(presentation.head_translation*50)+"%",
            "COCKPIT X: "+std::to_string(presentation.origin_x)+" CM",
            "COCKPIT Y: "+std::to_string(presentation.origin_y)+" CM",
            "COCKPIT Z: "+std::to_string(presentation.origin_z)+" CM","RECENTER",
            "REFRESH RATE: "+(refresh_override?std::to_string(int(*refresh_override+.5F))+" HZ ENV"
                :refresh_choice==2?std::string("SYSTEM"):refresh_choice==1?std::string("120 HZ"):std::string("90 HZ")),"BACK"};
        if(page==Page::three_d || page==Page::two_d) {
            const bool models=page==Page::three_d;
            std::vector<std::string> rows{
                std::string(models?"MODEL EFFECTS: ":"WORLD EFFECTS: ")+std::string(style_name(models?model_effect:world_effect)),
                std::string(models?"MODEL EFFECT INTENSITY: ":"WORLD EFFECT INTENSITY: ")+std::to_string(models?model_intensity:world_intensity)+"%"};
            rows.push_back(std::string("PREVIEW: ")+(preview?"ON":"OFF"));
            if(!models) rows.push_back(std::string("ENHANCED SKY: ")+(enhanced_sky?"ON":"OFF"));
            if(models && ray_tracing_available) rows.push_back(std::string("RAY TRACING: ")+(ray_tracing?"ON":"OFF"));
            rows.push_back("BACK");return rows;
        }
        if(page==Page::cheats) return {std::string("GOD MODE: ")+(invincibility?"INVINCIBILITY":god_mode?"ON":"OFF"),
            "LEVEL SELECT: "+level_name(),
            std::string("DEFAULT LASER: ")+(default_laser==2?"BEAM":default_laser==1?"DUAL":"SINGLE"),
            std::string("INFINITE BOMBS: ")+(infinite_bombs?"ON":"OFF"),
            std::string("INFINITE BOOST: ")+(infinite_boost?"ON":"OFF"),
            std::string("INFINITE LIVES: ")+(infinite_lives?"ON":"OFF"),"BACK"};
        constexpr const char* languages[]{"ENGLISH","JAPANESE","GERMAN","FRENCH","SPANISH","ENGLISH (EUROPE)"};
        constexpr const char* colours[]{"GREEN","WHITE","BLUE","RED","YELLOW","CYAN","MAGENTA","ORANGE"};
        if(page==Page::options) return {"CHEATS",std::string("CROSSHAIR COLOR: ")+colours[crosshair_colour%8],
            std::string("SWAP A/B + Y/X: ")+(swap_face_buttons?"ON":"OFF"),
            "MUSIC VOLUME: "+std::to_string(music_volume)+"%","SFX VOLUME: "+std::to_string(sfx_volume)+"%",
            std::string("LANGUAGE: ")+languages[language<6?language:0],"3D OPTIONS","2D OPTIONS",
            "STICK SENSITIVITY: "+std::to_string(steer_sensitivities[steer_sensitivity_index%steer_sensitivities.size()])+"%",
            "HAPTICS STRENGTH: "+(haptics_override?std::to_string(int(*haptics_override*100.F+.5F))+"% ENV"
                :std::to_string(std::min(haptics_percent,100U))+"%"),"VR PRESENTATION","BACK","AUDIO"};
        std::vector<std::string> rows{std::string("EXPERIENCE: ")+(extended?"STARFOX EX":"ORIGINAL")+(runtime?" (LOCKED)":alternate_available?"":" (ONLY)"),
            std::string("PACE/SPEED: ")+(unlocked_pace?"UNLOCKED 20 HZ":"ORIGINAL"),
            std::string("MSU-1 MUSIC: ")+(extended?"Only For SF1":msu_available?(msu_music?"ON":"OFF"):"NOT FOUND"),
            "OPTIONS",runtime?"RESUME":"START GAME"};
        if(runtime) rows.push_back("RESET GAME");
        rows.push_back("QUIT TO STEAM");
        return rows;
    }
    std::array<std::u32string_view,2> localized_help() const {
        constexpr std::array<std::array<std::u32string_view,2>,6> help{{
            {U"STICK: MOVE",U"MENU: SELECT"},{U"スティック: 移動",U"MENU: 決定"},
            {U"STICK: BEWEGEN",U"MENU: AUSWÄHLEN"},{U"STICK : DÉPLACER",U"MENU : VALIDER"},
            {U"PALANCA: MOVER",U"MENU: ELEGIR"},{U"STICK: MOVE",U"MENU: SELECT"}}};
        return help[language<6?language:0];
    }
    std::u32string translate(std::string_view key) const {
        const auto translated=localization::menu_translation(key,language);
        return translated.empty()?std::u32string(key.begin(),key.end()):std::u32string(translated);
    }
    std::vector<std::u32string> localized_labels() const {
        std::vector<std::u32string> result;
        for(const auto& label:labels()) {
            const auto colon=label.find(": ");
            if(colon==std::string::npos) {result.push_back(translate(label));continue;}
            const auto key=label.substr(0,colon),value=label.substr(colon+2);
            if(key=="LANGUAGE") {
                constexpr const char32_t* names[]{U"ENGLISH",U"日本語",U"DEUTSCH",U"FRANÇAIS",U"ESPAÑOL",U"ENGLISH (EUROPE)"};
                result.push_back(translate(key)+U": "+names[language<6?language:0]);
            } else {
                const auto suffix=value.find(" (");
                auto translated=translate(suffix==std::string::npos?value:value.substr(0,suffix));
                if(suffix!=std::string::npos) translated+=U" ("+translate(runtime?"LOCKED":"ONLY")+U")";
                result.push_back(translate(key)+U": "+translated);
            }
        }
        return result;
    }
private:
    MenuStick menu_stick_;
    bool armed_{},back_armed_{},direction_held_{true};
};
}
