#include "starfox/render/asteroid_models.hpp"
#include "starfox/app/runtime_input.hpp"
#include "starfox/localization/menu_catalog.hpp"
#include "starfox/render/global_enhancement_options.hpp"
#include "starfox/app/atomic_file.hpp"
#include "starfox/app/android_renderer_window.hpp"
#include "starfox/app/presentation_capture.hpp"
#include "starfox/app/gpu_launch_guard.hpp"
#include "starfox/app/plain_ui_pixels.hpp"
#include "starfox/app/display_guide.hpp"
#include "starfox/app/touch_overlay.hpp"
#include "starfox/input/buttons.hpp"
#include "starfox/render/effect_types.hpp"
#include "starfox/render/display_aspect.hpp"
#include "starfox/render/renderer_backend.hpp"
#include "starfox/render/dlss_preview_history.hpp"
#include "starfox/render/dlss_menu_status.hpp"
#include "starfox/render/reflection_menu_status.hpp"

#include <string_view>
#include <iterator>
#include <SDL3/SDL.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAILED: " << message;
        const auto* error = SDL_GetError();
        if (error != nullptr && *error != '\0') std::cerr << ": " << error;
        std::cerr << '\n';
        std::exit(1);
    }
}

} // namespace

#include "atomic_file_checks.inc"
#include "android_renderer_window_checks.inc"

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view{argv[1]} == "--atomic-write-interruption") {
        const std::filesystem::path root{argv[2]};
        if (!std::filesystem::is_directory(root)) return 2;
        starfox::app::AtomicFile pending{root / "pregame.cfg"};
        if (!pending.write("SFE_PREGAME_V14\nRENDERER_MODE ")) return 3;
        // Parent stops this owned process after observing a live transaction.
        { std::ofstream ready{root / "ready"}; ready << "temporary write live\n";
          ready.close(); if (!ready) return 4; }
        for (;;) SDL_Delay(25);
    }
    if (argc == 3 && std::string_view{argv[1]} == "--atomic-recover-settings") {
        const std::filesystem::path path = std::filesystem::path{argv[2]} / "pregame.cfg";
        starfox::app::PregameSettings settings;
        if (!starfox::app::load_pregame_settings(path, settings)) return 5;
        settings.renderer_mode = 1;
        return !starfox::app::save_pregame_settings(path, settings);
    }
    check_atomic_files();
    check_android_renderer_window();
    {
        using starfox::app::player_buttons;
        using namespace starfox::input;
        const std::array<ButtonMask, 5> pads{a, b, x, y, left_shoulder};
        require(player_buttons(start, pads, 0, 0) == (start | a)
                && player_buttons(start, pads, 0, 1) == b,
            "Default keyboard/P1 gamepad sharing changed");
        require(player_buttons(start, pads, 1, 0) == a
                && player_buttons(start, pads, 1, 1) == start
                && player_buttons(start, pads, 1, 2) == b
                && player_buttons(start, pads, 1, 3) == x
                && player_buttons(start, pads, 1, 4) == y,
            "Keyboard P2 stole a gamepad or leaked into another player");
        require(player_buttons(start, {}, 1, 0) == 0
                && player_buttons(start, {}, 1, 1) == start
                && player_buttons(0, pads, 0, 5) == 0,
            "Disconnected or released devices retained player input");
    }
    {
        using starfox::app::display_guide_visible;
        using starfox::simulation::PregamePage;
        for (const auto page : {PregamePage::main, PregamePage::options,
                 PregamePage::two_d, PregamePage::three_d, PregamePage::cheats,
                 PregamePage::global, PregamePage::stereo, PregamePage::updates}) {
            for (unsigned selection = 0; selection < 80; ++selection)
                require(display_guide_visible(page, selection)
                        == (page == PregamePage::main
                            && (selection == 3 || selection == 43)),
                    "Display guide appeared outside the two display controls");
        }
        // Preset canvases, an Android-like fitted canvas and scaled preview UI.
        // Every edge must be visible; no menu glyph/interior may be overwritten.
        for (const unsigned width : {256U, 358U, 398U, 498U, 523U, 796U}) {
            for (const unsigned scale : {1U, 2U, 4U}) {
                starfox::render::Framebuffer frame{width, 224, scale};
                frame.clear(7);
                starfox::app::draw_display_guide(frame);
                for (unsigned y = 0; y < frame.stored_height(); ++y) {
                    for (unsigned x = 0; x < frame.stored_width(); ++x) {
                        const bool edge = x / scale == 0 || x / scale == width - 1
                            || y / scale == 0 || y / scale == 223;
                        require(frame.get_stored(x, y) == (edge ? 122 : 7),
                            "Display guide changed menu interior or missed a canvas edge");
                    }
                }
            }
        }
        for (const auto extent : {std::array{0U, 224U}, std::array{256U, 0U},
                 std::array{1U, 1U}}) {
            starfox::render::Framebuffer frame{extent[0], extent[1]};
            starfox::app::draw_display_guide(frame);
            require(frame.pixels().empty() || frame.get(0, 0) == 122,
                "Display guide failed for a degenerate canvas");
        }
    }
    {
        starfox::app::PlainUiPixels cache;
        std::array<std::uint8_t,4> pixels{0,1,2,255};
        std::array<starfox::render::Rgba8,3> palette{{{3,4,5,0},{11,12,13,255},{21,22,23,10}}};
        require(cache.update(2,2,pixels,palette),"First plain menu image was not expanded");
        const std::array<std::uint8_t,16> expected{3,4,5,255,11,12,13,255,21,22,23,255,0,0,0,255};
        require(std::equal(cache.rgba().begin(),cache.rgba().end(),expected.begin()),"Plain UI colours/opacity changed");
        require(!cache.update(2,2,pixels,palette),"Unchanged plain menu expanded again");
        palette[0].a=255;
        require(!cache.update(2,2,pixels,palette),"Ignored host alpha invalidated plain menu");
        palette[1].r=31;
        require(cache.update(2,2,pixels,palette) && cache.rgba()[4]==31,"Changed palette left stale menu colours");
        pixels[0]=1;
        require(cache.update(2,2,pixels,palette) && cache.rgba()[0]==31,"Changed glyph left stale menu pixels");
        require(cache.update(4,1,pixels,palette),"Same-count menu resize retained wrong extent");
        require(!cache.update(4,1,pixels,palette),"Resized menu was not retained");
        cache.invalidate();
        require(cache.update(4,1,pixels,palette),"Renderer recreation did not invalidate menu pixels");
        bool rejected=false;
        try {cache.update(3,1,pixels,palette);} catch(const std::invalid_argument&) {rejected=true;}
        require(rejected && !cache.update(4,1,pixels,palette),"Malformed extent corrupted retained menu");
        require(cache.update(4,1,pixels,{}),"Missing palette retained stale colours");
        require(cache.rgba()[0]==0 && cache.rgba()[3]==255,"Missing palette did not produce opaque black");
    }
    using starfox::render::dlss_menu_status;
    require(dlss_menu_status(0,false,true,false,false,false,false)=="OFF","Disabled DLSS shows a failure");
    for(unsigned mode=1;mode<=4;++mode) {
        require(dlss_menu_status(mode,false,false,false,true,false)=="GPU REQUIRED",
            "Software recovery hides the DLSS renderer prerequisite");
        require(dlss_menu_status(mode,true,true,true,true,true)=="MONO ONLY","Stereo DLSS prerequisite missing");
        require(dlss_menu_status(mode,true,false,false,true,false)=="DX12 REQUIRED",
            "Vulkan is misreported as unsupported DLSS hardware");
        require(dlss_menu_status(mode,true,false,true,false,false)=="NO RUNTIME","Missing runtime not identified");
        require(dlss_menu_status(mode,true,false,true,true,false)=="UNSUPPORTED","Unsupported adapter accepted");
        require(dlss_menu_status(mode,true,false,true,true,true,false)=="4.5 MISSING","Missing model ABI not identified");
        require(dlss_menu_status(mode,true,false,true,true,true)==std::array<std::string_view,4>{
            "QUALITY","BALANCED","PERFORMANCE","DLAA"}[mode-1],"Usable DLSS selection mislabeled");
    }
    require(dlss_menu_status(5,true,false,true,true,true)=="UNAVAILABLE","Invalid DLSS mode accepted");
    for(unsigned mode=0;mode<=3;++mode) {
        const auto label=std::array<std::string_view,4>{"OFF","LOW","MEDIUM","HIGH"}[mode];
        for(bool ray_on:{false,true}) for(bool hardware:{false,true}) {
            require(starfox::render::reflection_menu_status(mode,true,hardware,ray_on)==label,
                "Software reflections incorrectly require hardware or RT");
            require(starfox::render::reflection_menu_status(mode,false,hardware,ray_on)==
                (!hardware?"NEEDS HW RT":!ray_on?"RT OFF":label),
                "GPU reflection prerequisite mislabeled");
        }
    }
    require(starfox::render::reflection_menu_status(4,true,false,false)=="UNAVAILABLE",
        "Invalid reflection quality accepted");
    {
        starfox::render::DlssPreviewHistory preview;
        for(unsigned frame=1;frame<=preview.sample_count;++frame) {
            require(!preview.reusable(true,false,7),"DLSS preview reused an incomplete sampling cycle");
            const auto jitter=preview.jitter(true,frame,7);
            require(jitter==starfox::render::temporal_jitter(frame),"DLSS preview did not sample its reconstruction");
            preview.evaluated(true,frame==1,7,jitter);
        }
        const auto held=preview.jitter(true,32,7);
        require(preview.reusable(true,false,7),"Complete DLSS preview did not retain its neural output");
        for(unsigned frame=33;frame<=128;++frame)
            require(preview.jitter(true,frame,7)==held,"Retained DLSS preview continued changing its raster phase");
        require(!preview.reusable(false,false,7) && !preview.reusable(true,true,7)
            && !preview.reusable(true,false,8),"DLSS preview reused across gameplay/reset/settings change");
        require(preview.jitter(false,33,7)==starfox::render::temporal_jitter(33),"DLSS preview froze gameplay jitter");
        preview.evaluated(true,true,7,{.25F,.125F});
        require(preview.samples()==1 && !preview.reusable(true,false,7),"SDK reset reused a stale frozen reconstruction");
        preview.evaluated(false,false,7,{});
        require(preview.samples()==0,"Gameplay retained frozen preview history");
        preview.reset();
        require(!preview.reusable(true,false,0),"Empty epoch-zero preview was published");
    }
    using starfox::app::steam_virtual_gamepad_ids;
    {
        using starfox::app::presentation_capture_frame;
        require(!presentation_capture_frame(0),"capture frame zero must be rejected");
        for(std::uint64_t frame=1;frame<=128;++frame) {
            require(presentation_capture_frame(frame,1,128,4)==((frame-1)%4==0),
                "default sparse capture phases changed");
            require(presentation_capture_frame(frame,65,96,1)==(frame>=65 && frame<=96),
                "bounded consecutive capture missed a jitter phase");
        }
        require(!presentation_capture_frame(65,96,65),"reversed capture window accepted");
        require(!presentation_capture_frame(65,0,96),"zero capture start accepted");
        require(presentation_capture_frame(66,65,96,0),"zero interval must safely mean every frame");
        require(presentation_capture_frame(UINT64_MAX,UINT64_MAX,UINT64_MAX),
            "capture boundary arithmetic overflowed");
    }
    {
        const auto root=std::filesystem::temp_directory_path()/
            ("sfe-gpu-guard-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directory(root);
        const auto config=root/"pregame.cfg";
        {std::ofstream asset{root/"keep.bin"};asset<<"user asset";}
        {starfox::app::GpuLaunchGuard guard{config,"pending"};
            require(!guard.needs_safe_start() && guard.arm() && guard.armed(),"GPU guard did not arm");}
        {starfox::app::GpuLaunchGuard guard{config,"pending"};
            require(guard.needs_safe_start(),"GPU guard destructor erased interrupted-session evidence");
            guard.disarm();require(!guard.needs_safe_start(),"completed GPU shutdown did not clear marker");}
        {starfox::app::GpuLaunchGuard guard{config,"pending",true,"policy"};
            require(guard.needs_safe_start(),"first Android policy must start safely");
            guard.record_policy();require(!guard.needs_safe_start(),"Android policy was not recorded");
            require(guard.arm(),"Android guard did not arm");}
        {starfox::app::GpuLaunchGuard disabled{config,"pending",false};
            require(!disabled.needs_safe_start() && disabled.arm(),"disabled test guard affected startup");
            disabled.disarm();require(std::filesystem::exists(root/"pending"),"disabled guard removed session marker");}
        {starfox::app::GpuLaunchGuard blocked{root/"keep.bin"/"pregame.cfg","pending"};
            require(!blocked.arm(),"guard reported success when journal could not be written");}
        std::filesystem::remove(root/"pending");
        std::filesystem::create_directory(root/"pending");
        {starfox::app::GpuLaunchGuard blocked{config,"pending",true,"policy"};
            require(blocked.needs_safe_start() && !blocked.arm() && !blocked.armed(),
                "blocked journal must reject GPU entry even with an existing policy");
            blocked.disarm();
            require(std::filesystem::is_directory(root/"pending") && blocked.needs_safe_start(),
                "Software recovery removed an unrelated journal-path directory");}
        std::filesystem::remove(root/"pending");
        {starfox::app::GpuLaunchGuard retry{config,"pending",true,"policy"};
            require(!retry.needs_safe_start() && retry.arm(),"GPU could not retry after storage recovered");
            retry.disarm();require(!retry.armed() && !retry.needs_safe_start(),"successful Software switch retained marker");}
        require(std::filesystem::exists(root/"keep.bin"),"GPU recovery deleted user assets");
        for(const auto* filename:{"pending","policy","keep.bin"}) std::filesystem::remove(root/filename);
        require(std::filesystem::remove(root),"guard test directory cleanup failed");
        const auto choices=starfox::render::renderer_backend_choices();
        for(unsigned i=0;i<choices.size();++i) {
            require(starfox::render::renderer_backend_supported(choices[i]),"offered GPU backend unsupported");
            require(starfox::render::cycle_renderer_backend(choices[i],false)==choices[(i+1)%choices.size()],"backend forward cycle");
            require(starfox::render::cycle_renderer_backend(choices[i],true)==choices[(i+choices.size()-1)%choices.size()],"backend reverse cycle");
        }
    }
    {
        using starfox::app::TouchOverlayLayout;
        const auto layout=TouchOverlayLayout::make(852,393,{59,0,793,393});
        const auto tap=[&layout](float x,float y) {
            return layout.hit_test(x/layout.width,y/layout.height);
        };
        require(layout.dpad.x<layout.width*0.25F
            && layout.actions[0].x>layout.width*0.75F,
            "touch groups are not at safe-area screen edges");
        require(tap(layout.dpad.x-layout.unit*2,layout.dpad.y)
            ==starfox::input::left,"touch left is offset from its drawing");
        require(tap(layout.dpad.x+layout.unit*2,layout.dpad.y)
            ==starfox::input::right,"touch right is offset from its drawing");
        require(tap(layout.dpad.x,layout.dpad.y-layout.unit*2)
            ==starfox::input::up,"touch up is offset from its drawing");
        require(tap(layout.dpad.x,layout.dpad.y+layout.unit*2)
            ==starfox::input::down,"touch down is offset from its drawing");
        constexpr std::array<starfox::input::ButtonMask,4> buttons{
            starfox::input::a,starfox::input::b,starfox::input::x,
            starfox::input::y};
        for(std::size_t i=0;i<buttons.size();++i)
            require(tap(layout.actions[i].x,layout.actions[i].y)==buttons[i],
                "touch action is offset from its drawing");
        for(unsigned i=0;i<2;++i) {
            const auto shoulder=layout.shoulders[i];
            const auto system=layout.system[i];
            require(tap((shoulder.left+shoulder.right)/2,
                (shoulder.top+shoulder.bottom)/2)
                    ==(i?starfox::input::right_shoulder:starfox::input::left_shoulder),
                "touch shoulder is offset from its drawing");
            require(tap((system.left+system.right)/2,
                (system.top+system.bottom)/2)
                    ==(i?starfox::input::start:starfox::input::select),
                "touch system button is offset from its drawing");
        }
        const auto left=layout.shoulders[0],right=layout.shoulders[1];
        const auto left_touch=tap((left.left+left.right)/2,(left.top+left.bottom)/2);
        const auto right_touch=tap((right.left+right.right)/2,(right.top+right.bottom)/2);
        require(starfox::app::menu_settings_reset_chord(0,
            static_cast<starfox::input::ButtonMask>(left_touch|right_touch)),
            "two on-screen shoulders did not form the menu reset chord");
        require(starfox::app::menu_settings_reset_chord(left_touch,right_touch),
            "mapped and on-screen shoulders did not form the menu reset chord");
        require(!starfox::app::menu_settings_reset_chord(left_touch,0),
            "one shoulder formed the menu reset chord");
        require(tap(layout.width/2,layout.height/2)==0,
            "touch controls intercept the game centre");
        const auto resized=TouchOverlayLayout::make(1179,546,{80,0,1099,546});
        require(resized.hit_test(resized.actions[0].x/resized.width,
            resized.actions[0].y/resized.height)==starfox::input::a,
            "touch target did not follow window resize");
    }
    {
        using namespace starfox::app;
        TouchLayoutConfig config{};
        const auto base=TouchOverlayLayout::make(1179,546,{80,0,1099,546});
        auto legacy=config;legacy.legacy_sizing=true;
        const auto old=TouchOverlayLayout::make(1179,546,{80,0,1099,546},legacy);
        require(base.unit>old.unit*1.4F,
            "new touch defaults retained the small fixed-pixel size cap");
        TouchLayoutGesture gesture;
        gesture.down(1,base.dpad,base,config);
        gesture.move(1,{base.dpad.x+75,base.dpad.y-42},base,config);
        gesture.up(1,config);
        const auto moved=TouchOverlayLayout::make(1179,546,{80,0,1099,546},config);
        require(moved.dpad.x>base.dpad.x+70 && moved.dpad.y<base.dpad.y-38,
            "D-pad group did not drag in window coordinates");
        require(moved.hit_test((moved.dpad.x-moved.dpad_unit*2)/moved.width,
            moved.dpad.y/moved.height)==starfox::input::left,
            "dragged D-pad hit target disagrees with visual position");
        gesture.down(4,moved.dpad,moved,config);
        gesture.move(4,{moved.dpad.x-500,moved.dpad.y},moved,config);
        gesture.up(4,config);
        const auto edged=TouchOverlayLayout::make(1179,546,{80,0,1099,546},config);
        gesture.down(5,edged.dpad,edged,config);
        gesture.move(5,{edged.dpad.x+20,edged.dpad.y},edged,config);
        gesture.up(5,config);
        const auto unedged=TouchOverlayLayout::make(1179,546,{80,0,1099,546},config);
        require(unedged.dpad.x>edged.dpad.x+15,
            "dragging back from a safe-area edge was stuck behind hidden offset");
        for(std::size_t i=0;i<unedged.actions.size();++i)
            require(unedged.actions[i].x==base.actions[i].x
                && unedged.actions[i].y==base.actions[i].y,
                "moving the D-pad altered the face-button group");
        const auto action_centre=TouchPoint{(unedged.actions[0].x+unedged.actions[3].x)*.5F,
            (unedged.actions[1].y+unedged.actions[2].y)*.5F};
        gesture.down(2,action_centre,unedged,config);
        gesture.down(3,{action_centre.x+40,action_centre.y},unedged,config);
        gesture.move(3,{action_centre.x+90,action_centre.y},unedged,config);
        gesture.up(2,config);
        gesture.up(3,config);
        const auto grown=TouchOverlayLayout::make(1179,546,{80,0,1099,546},config);
        require(grown.action_unit>unedged.action_unit,
            "pinch did not enlarge the four face buttons together");
        constexpr std::array<starfox::input::ButtonMask,4> expected{
            starfox::input::a,starfox::input::b,starfox::input::x,starfox::input::y};
        for(std::size_t i=0;i<expected.size();++i)
            require(grown.hit_test(grown.actions[i].x/grown.width,
                grown.actions[i].y/grown.height)==expected[i],
                "resized face button hit target disagrees with visual position");
        const auto resized=TouchOverlayLayout::make(852,393,{59,0,793,393},config);
        for(std::size_t i=0;i<expected.size();++i)
            require(resized.hit_test(resized.actions[i].x/resized.width,
                resized.actions[i].y/resized.height)==expected[i],
                "custom face-button targets shifted after phone window resize");
        const auto path=std::filesystem::temp_directory_path()
            / "starfox-enhanced-touch-layout-test.cfg";
        require(save_touch_layout(path,config),"touch layout did not save");
        TouchLayoutConfig restored{};
        require(load_touch_layout(path,restored),"touch layout did not load");
        require(std::abs(restored[TouchGroup::dpad].x-config[TouchGroup::dpad].x)<.00001F
            && std::abs(restored[TouchGroup::actions].scale
                -config[TouchGroup::actions].scale)<.00001F && !restored.legacy_sizing,
            "touch layout did not round-trip");
        config[TouchGroup::actions].scale=4.0F;
        config[TouchGroup::dpad].scale=.2F;
        require(save_touch_layout(path,config) && load_touch_layout(path,restored)
            && restored[TouchGroup::actions].scale==4.0F
            && restored[TouchGroup::dpad].scale==.2F,
            "touch layout save/load restored the old pinch size limits");
        const auto large=TouchOverlayLayout::make(1179,546,{80,0,1099,546},restored);
        require(large.action_unit==base.action_unit*4.0F
            && large.dpad_unit==base.dpad_unit*.2F,
            "touch layout silently fitted a custom size back into the viewport");
        gesture.clear();
        const auto small=TouchOverlayLayout::make(1179,546,{80,0,1099,546},config);
        gesture.down(6,small.dpad,small,config);
        gesture.down(7,{small.dpad.x+10,small.dpad.y},small,config);
        gesture.move(7,{small.dpad.x+210,small.dpad.y},small,config);
        gesture.up(6,config);gesture.up(7,config);
        require(config[TouchGroup::dpad].scale>4.0F,
            "pinch gesture still stops at the old maximum scale");
        const auto oversized=TouchOverlayLayout::make(1179,546,{80,0,1099,546},config);
        require(std::isfinite(oversized.dpad.x) && std::isfinite(oversized.dpad.y),
            "oversized touch group produced invalid drag bounds");
        require(save_touch_layout(path,legacy) && load_touch_layout(path,restored)
            && restored.legacy_sizing
            && TouchOverlayLayout::make(1179,546,{80,0,1099,546},restored).unit==old.unit,
            "V1 touch layout did not preserve its saved base sizing");
        std::error_code error;
        std::filesystem::remove(path,error);
        require(!error,"touch layout test file could not be removed");
    }
    require(steam_virtual_gamepad_ids(0x28de,0x1205,0x28de,0x11ff),
        "Steam's Deck metadata hid its virtual transport");
    require(steam_virtual_gamepad_ids(0x045e,0x028e,0x28de,0x11ff),
        "Steam's Xbox metadata hid its virtual transport");
    require(steam_virtual_gamepad_ids(0x28de,0x11ff,0,0),
        "reported Steam virtual IDs require an unavailable transport GUID");
    require(!steam_virtual_gamepad_ids(0x28de,0x1205,0x28de,0x1205)
        && !steam_virtual_gamepad_ids(0x045e,0x028e,0x045e,0x028e)
        && !steam_virtual_gamepad_ids(0,0,0,0),
        "physical or unknown controller was classified as Steam virtual");
    for(unsigned scale:{1U,2U,4U,10U}) {
        using namespace starfox::render;
        const auto w=256U*scale,h=224U*scale;
        const auto presented=presentation_width(w,h);
        require(presented==(h*4U+1U)/3U,"native display is not corrected to 4:3");
        require(presentation_to_raster_x(float(presented),w,h)==float(w),
            "4:3 right-edge pointer does not map back to raster");
        require(presentation_to_raster_x(float(presented)/2,w,h)==float(w)/2,
            "4:3 centre pointer does not map back to raster");
        for(unsigned wide:{360U,400U,520U,800U}) {
            require(presentation_width(wide*scale,h)==wide*scale,
                "native aspect correction changed a wide canvas");
        }
    }
    require(starfox::render::device_fitted_width(224,2400,1080,256,800)==498,
        "mobile canvas did not fill the display aspect");
    require(starfox::render::device_fitted_width(224,1280,800,256,800)==358
        && starfox::render::device_fitted_width(224,1920,1080,256,800)==398
        && starfox::render::device_fitted_width(224,1024,768,256,800)==299,
        "fit canvas did not follow desktop and handheld window sizes");
    require(starfox::render::device_fitted_width(224,0,1080,256,800)==256
        && starfox::render::device_fitted_width(224,8000,1080,256,800)==800,
        "mobile canvas did not handle missing or extreme dimensions");
    {
        starfox::input::InputLatch menu_input;
        menu_input.sample(starfox::input::a);
        require(menu_input.consume().pressed == starfox::input::a,
                "menu A press was not detected");
        // The runtime keeps this latch across preview rebuilds and page changes.
        for (unsigned frame = 0; frame < 480; ++frame) {
            menu_input.sample(starfox::input::a);
            require(menu_input.consume().pressed == 0,
                    "holding menu A repeated its action");
        }
        menu_input.sample(0);
        static_cast<void>(menu_input.consume());
        menu_input.sample(starfox::input::a);
        require(menu_input.consume().pressed == starfox::input::a,
                "menu A did not re-arm after release");
    }
    require(starfox::app::peek_setup_menu(true, true, false),
            "holding Tab did not hide the setup menu");
    require(!starfox::app::peek_setup_menu(true, false, false),
            "releasing Tab did not restore the setup menu");
    require(!starfox::app::peek_setup_menu(false, true, false),
            "menu peek intercepted gameplay Tab");
    require(!starfox::app::peek_setup_menu(true, true, true),
            "menu peek interfered with binding capture or the HUD editor");
    starfox::app::configure_native_gamepad_support();
#if defined(STARFOX_UWP)
    require(SDL_GetHintBoolean(SDL_HINT_JOYSTICK_WGI, false),
            "Xbox Windows Gaming Input backend was disabled at initialization");
#endif
    require(std::strcmp(SDL_GetHint(SDL_HINT_XINPUT_ENABLED), "1") == 0,
            "XInput support was not enabled before SDL initialization");
    // The application must preserve SDL's global-to-device inheritance and
    // explicit launcher choices. Test without initializing physical devices.
    const auto* deck_hint = SDL_GetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK);
    const std::string original_deck_hint = deck_hint ? deck_hint : "";
    const bool had_deck_hint = deck_hint != nullptr;
    const auto* hidapi_hint = SDL_GetHint(SDL_HINT_JOYSTICK_HIDAPI);
    const std::string original_hidapi_hint = hidapi_hint ? hidapi_hint : "";
    const bool had_hidapi_hint = hidapi_hint != nullptr;
    SDL_ResetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK);
    SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_HIDAPI, "0", SDL_HINT_OVERRIDE);
    const char* steam_allow=SDL_getenv_unsafe("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD");
    const std::string saved_steam_allow=steam_allow?steam_allow:"";
    const bool had_steam_allow=steam_allow!=nullptr;
    SDL_unsetenv_unsafe("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD");
    starfox::app::configure_native_gamepad_support();
    require(std::strcmp(SDL_getenv_unsafe("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD"),"1")==0,
        "Steam virtual gamepads remain filtered by default");
    SDL_setenv_unsafe("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD","0",1);
    starfox::app::configure_native_gamepad_support();
    require(std::strcmp(SDL_getenv_unsafe("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD"),"0")==0,
        "Explicit Steam virtual gamepad opt-out was overridden");
    if(had_steam_allow) SDL_setenv_unsafe("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD",saved_steam_allow.c_str(),1);
    else SDL_unsetenv_unsafe("SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD");
    starfox::app::configure_native_gamepad_support();
    require(!SDL_GetHintBoolean(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK,
                SDL_GetHintBoolean(SDL_HINT_JOYSTICK_HIDAPI, true)),
            "application overrode launcher's disabled HIDAPI backend");
    SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK, "0", SDL_HINT_OVERRIDE);
    starfox::app::configure_native_gamepad_support();
    require(!SDL_GetHintBoolean(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK, true),
            "application overrode explicit Deck backend disable");
    SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK, "1", SDL_HINT_OVERRIDE);
    starfox::app::configure_native_gamepad_support();
    require(SDL_GetHintBoolean(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK, false),
            "application overrode explicit Deck backend enable");
    SDL_ResetHint(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK);
    SDL_ResetHint(SDL_HINT_JOYSTICK_HIDAPI);
    if(had_deck_hint) SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_HIDAPI_STEAMDECK,
        original_deck_hint.c_str(), SDL_HINT_OVERRIDE);
    if(had_hidapi_hint) SDL_SetHintWithPriority(SDL_HINT_JOYSTICK_HIDAPI,
        original_hidapi_hint.c_str(), SDL_HINT_OVERRIDE);
    require(SDL_Init(SDL_INIT_GAMEPAD), "SDL gamepad initialization failed");

    SDL_VirtualJoystickDesc description{};
    SDL_INIT_INTERFACE(&description);
    description.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    description.vendor_id = 0x28deU;
    description.product_id = 0x1205U;
    description.naxes = SDL_GAMEPAD_AXIS_COUNT;
    description.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    description.axis_mask = (1U << SDL_GAMEPAD_AXIS_COUNT) - 1U;
    description.button_mask = (1U << SDL_GAMEPAD_BUTTON_COUNT) - 1U;
    description.name = "Steam Deck Builtin Controller";
    const auto identifier = SDL_AttachVirtualJoystick(&description);
    require(identifier != 0U, "virtual Steam Deck could not be attached");

    auto* gamepad = starfox::app::open_preferred_gamepad();
    require(gamepad != nullptr, "preferred Steam Deck gamepad was not opened");
    require(starfox::app::gamepad_device_label(gamepad) == "STEAM DECK",
            "Steam Deck was not identified in the remapping UI");
    require(starfox::app::handheld_menu_layout_default(),
            "raw Steam Deck controller did not enable the native menu layout");
    require(starfox::app::handheld_menu_layout_identity("Valve", "Jupiter")
            && starfox::app::handheld_menu_layout_identity("Valve", "Galileo")
            && starfox::app::handheld_menu_layout_identity("Moorechip", "Retroid Pocket Flip")
            && !starfox::app::handheld_menu_layout_identity("Dell", "Latitude"),
            "handheld menu device identity was misclassified");
    {
        auto generic_description=description;
        generic_description.vendor_id=0x045eU;generic_description.product_id=0x028eU;
        generic_description.name="Indexed generic controller fixture";
        const auto generic_id=SDL_AttachVirtualJoystick(&generic_description);
        require(generic_id!=0,"generic player-order fixture could not attach");
        auto* generic=SDL_OpenGamepad(generic_id);
        require(generic && SDL_SetGamepadPlayerIndex(generic,0) && SDL_SetGamepadPlayerIndex(gamepad,1),
            "indexed player-order fixture could not configure");
        auto* preferred=starfox::app::open_preferred_gamepad();
        require(preferred && SDL_GetGamepadID(preferred)==identifier,
            "indexed generic pad displaced built-in Deck single-player controls");
        SDL_CloseGamepad(preferred);
        auto players=starfox::app::open_player_gamepads();
        require(players.size()==2 && SDL_GetGamepadID(players[0])==generic_id
            && SDL_GetGamepadID(players[1])==identifier,"single-player Deck priority changed multiplayer order");
        for(auto* player:players) SDL_CloseGamepad(player);
        SDL_CloseGamepad(generic);
        require(SDL_DetachVirtualJoystick(generic_id) && SDL_SetGamepadPlayerIndex(gamepad,-1),
            "player-order fixture could not restore virtual devices");
    }
    for (const auto* virtual_name : {"Steam Input compatibility fixture",
                                    "Steam Deck Virtual Controller",
                                    "Steam Virtual Gamepad - Steam Deck"}) {
        auto steam_description=description;
        steam_description.product_id=0x11ffU;
        // Detection must work from Valve's device ID, not a required name.
        steam_description.name=virtual_name;
        const auto steam_id=SDL_AttachVirtualJoystick(&steam_description);
        require(steam_id!=0,"Steam Input virtual fixture could not attach");
        auto* preferred=starfox::app::open_preferred_gamepad();
        require(preferred && SDL_GetGamepadID(preferred)==steam_id,
            "raw Deck controller displaced Steam Input");
        // Exercise the selected SDL stream, not only its identity. Simultaneous
        // raw-device input must not leak into Steam's translated controls.
        auto* translated=SDL_GetGamepadJoystick(preferred);
        auto* raw=SDL_GetGamepadJoystick(gamepad);
        starfox::app::InputBindings translated_bindings;
        require(SDL_SetJoystickVirtualButton(raw,SDL_GAMEPAD_BUTTON_EAST,true),
            "raw duplicate input could not be set");
        for(const auto button:{SDL_GAMEPAD_BUTTON_SOUTH,SDL_GAMEPAD_BUTTON_START}) {
            require(SDL_SetJoystickVirtualButton(translated,button,true),
                "Steam translated input could not be set");
            SDL_UpdateGamepads();
            const auto expected=button==SDL_GAMEPAD_BUTTON_SOUTH
                ?starfox::input::b:starfox::input::start;
            require(translated_bindings.sample_gamepad_only(preferred)==expected,
                "Steam translated button lost or raw duplicate leaked through");
            require(SDL_SetJoystickVirtualButton(translated,button,false),
                "Steam translated input could not be released");
            SDL_UpdateGamepads();
            require(translated_bindings.sample_gamepad_only(preferred)==0,
                "Steam translated release retained raw duplicate input");
        }
        require(SDL_SetJoystickVirtualButton(raw,SDL_GAMEPAD_BUTTON_EAST,false),
            "raw duplicate input could not be released");
        SDL_UpdateGamepads();
        SDL_CloseGamepad(preferred);
        auto players=starfox::app::open_player_gamepads();
        require(players.size()==1 && SDL_GetGamepadID(players.front())==steam_id,
            "raw Deck controller was duplicated as an EX player");
        for(auto* player:players) SDL_CloseGamepad(player);
        require(SDL_DetachVirtualJoystick(steam_id),"Steam Input fixture could not detach");
        preferred=starfox::app::open_preferred_gamepad();
        require(preferred && SDL_GetGamepadID(preferred)==identifier,
            "native Deck fallback failed after Steam Input disconnected");
        SDL_CloseGamepad(preferred);
    }
    auto* joystick = SDL_GetGamepadJoystick(gamepad);
    require(joystick != nullptr, "opened gamepad has no joystick interface");

    starfox::app::InputBindings bindings;
    {
        using Hold = starfox::app::MenuSettingsResetHold;
        Hold hold;
        const auto start = Hold::clock::time_point{std::chrono::seconds{1}};
        require(!hold.update(true,start), "L+R reset fired on press");
        require(!hold.update(true,start+std::chrono::milliseconds{4999}),
            "L+R reset fired before five seconds");
        require(hold.update(true,start+std::chrono::seconds{5}),
            "L+R reset did not fire at five seconds");
        require(!hold.update(true,start+std::chrono::seconds{6}),
            "L+R reset repeated while held");
        require(!hold.update(false,start+std::chrono::seconds{7})
                && !hold.update(true,start+std::chrono::seconds{8})
                && hold.update(true,start+std::chrono::seconds{13}),
            "L+R reset did not require a fresh complete hold");
    }
    {
        SDL_KeyboardEvent key{};
        key.type = SDL_EVENT_KEY_DOWN;
        key.scancode = SDL_SCANCODE_R;
        key.mod = SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT;
        require(bindings.matches_reset_shortcut(key), "default Ctrl+Shift+R did not reset");
        key.mod = SDL_KMOD_LCTRL;
        auto god_key = key;
        god_key.scancode = SDL_SCANCODE_F12;
        god_key.mod = SDL_KMOD_LCTRL | SDL_KMOD_LALT;
        require(bindings.matches_god_mode_shortcut(god_key), "Ctrl+Alt+F12 did not toggle god mode");
        god_key.mod = SDL_KMOD_RCTRL | SDL_KMOD_RALT;
        require(bindings.matches_god_mode_shortcut(god_key), "right-side god-mode modifiers failed");
        god_key.repeat = true;
        require(!bindings.matches_god_mode_shortcut(god_key), "god-mode key repeat retriggered");
        god_key.repeat = false;
        god_key.mod = SDL_KMOD_CTRL;
        require(!bindings.matches_god_mode_shortcut(god_key), "god-mode hotkey accepted missing Alt");
        god_key.mod = SDL_KMOD_CTRL | SDL_KMOD_ALT;
        god_key.type = SDL_EVENT_KEY_UP;
        require(!bindings.matches_god_mode_shortcut(god_key), "key release toggled god mode");
        require(!bindings.matches_reset_shortcut(key), "Ctrl alone incorrectly reset");
        key.mod = SDL_KMOD_RCTRL | SDL_KMOD_RSHIFT;
        require(bindings.matches_reset_shortcut(key), "right-side modifiers did not reset");
        key.repeat = true;
        require(!bindings.matches_reset_shortcut(key), "key repeat retriggered reset");
        key.repeat = false;
        const auto gameplay_binding = bindings.binding_name(starfox::app::BindingDevice::keyboard, 8U);
        require(bindings.bind_reset_key(SDL_SCANCODE_X), "reset suffix could not be remapped");
        require(bindings.binding_name(starfox::app::BindingDevice::keyboard, 8U) == gameplay_binding,
            "reset suffix changed the unrelated gameplay binding");
        require(!bindings.matches_reset_shortcut(key), "old reset suffix remained active");
        key.scancode = SDL_SCANCODE_X;
        require(bindings.matches_reset_shortcut(key), "new reset suffix did not trigger");
        key.mod |= SDL_KMOD_ALT;
        require(!bindings.matches_reset_shortcut(key), "extra Alt modifier incorrectly reset");
        require(!bindings.bind_reset_key(SDL_SCANCODE_LCTRL)
                && !bindings.bind_reset_key(SDL_SCANCODE_ESCAPE), "invalid reset suffix accepted");
        const auto reset_path = std::filesystem::temp_directory_path()
            / (std::string{"sfe-reset-binding-"} + std::to_string(SDL_GetPerformanceCounter()) + ".cfg");
        bindings.save(reset_path);
        starfox::app::InputBindings restored;
        restored.load(reset_path);
        require(restored.binding_name(starfox::app::BindingDevice::keyboard,
                    starfox::app::InputBindings::reset_action) == "CTRL+SHIFT+X",
            "reset binding did not survive save/load");
        std::filesystem::remove(reset_path);
        bindings.reset(starfox::app::BindingDevice::keyboard);
        require(bindings.binding_name(starfox::app::BindingDevice::keyboard,
                    starfox::app::InputBindings::reset_action) == "CTRL+SHIFT+R",
            "keyboard defaults did not restore reset suffix");
    }
    require(bindings.binding_name(starfox::app::BindingDevice::keyboard, 2U)
                == SDL_GetScancodeName(SDL_SCANCODE_APOSTROPHE),
            "keyboard Select did not default to apostrophe");
    bindings.bind_keyboard(2U, SDL_SCANCODE_BACKSPACE);
    bindings.reset(starfox::app::BindingDevice::keyboard);
    require(bindings.binding_name(starfox::app::BindingDevice::keyboard, 2U)
                == SDL_GetScancodeName(SDL_SCANCODE_APOSTROPHE),
            "reset keyboard bindings did not restore apostrophe Select");
    require(SDL_SetJoystickVirtualAxis(
                joystick, SDL_GAMEPAD_AXIS_LEFTX, 24'000),
            "virtual Steam Deck left stick could not move");
    SDL_UpdateGamepads();
    require((bindings.sample(gamepad) & starfox::input::right) != 0U,
            "default Steam Deck/XInput left stick did not steer right");

    require(SDL_SetJoystickVirtualAxis(
                joystick, SDL_GAMEPAD_AXIS_LEFTX, 0),
            "virtual Steam Deck left stick could not centre");
    require(SDL_SetJoystickVirtualButton(
                joystick, SDL_GAMEPAD_BUTTON_SOUTH, true),
            "virtual Steam Deck south button could not press");
    SDL_UpdateGamepads();
    require((bindings.sample(gamepad) & starfox::input::b) != 0U,
            "standard Xbox/Steam south button did not map to SNES B");
    const auto setup_buttons=bindings.sample_fixed_menu_navigation(gamepad,true);
    require((setup_buttons & starfox::input::a)!=0 && (setup_buttons & starfox::input::b)==0,
            "setup confirm leaked gameplay Back mapping");

    require(SDL_SetJoystickVirtualButton(
                joystick, SDL_GAMEPAD_BUTTON_SOUTH, false),
            "virtual Steam Deck south button could not release");
    require(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_EAST,true),"setup back press");
    SDL_UpdateGamepads();
    const auto setup_back=bindings.sample_fixed_menu_navigation(gamepad,true);
    require((setup_back & starfox::input::b)!=0 && (setup_back & starfox::input::a)==0,
            "setup back leaked gameplay Confirm mapping");
    require(SDL_SetJoystickVirtualButton(joystick,SDL_GAMEPAD_BUTTON_EAST,false),"setup back release");
    {
        starfox::app::InputBindings handheld{true};
        for (const auto [button, expected] : std::array{
             std::pair<SDL_GamepadButton, starfox::input::ButtonMask>{
                 SDL_GAMEPAD_BUTTON_SOUTH, starfox::input::b},
             std::pair<SDL_GamepadButton, starfox::input::ButtonMask>{
                 SDL_GAMEPAD_BUTTON_EAST, starfox::input::a}}) {
            require(SDL_SetJoystickVirtualButton(joystick, button, true),
                    "handheld menu button press failed");
            SDL_UpdateGamepads();
            require(handheld.sample_fixed_menu_navigation(gamepad, true) == expected
                    && handheld.sample_gamepad_only(gamepad) == expected,
                    "handheld setup menu disagreed with gameplay face positions");
            require(SDL_SetJoystickVirtualButton(joystick, button, false),
                    "handheld menu button release failed");
            SDL_UpdateGamepads();
        }
    }
    {
        starfox::app::InputBindings remapped;
        for (std::size_t action = 0; action < starfox::app::InputBindings::action_count; ++action)
            remapped.bind_gamepad_button(action, SDL_GAMEPAD_BUTTON_NORTH);
        const std::pair<SDL_GamepadButton,starfox::input::ButtonMask> fixed_buttons[]{
            {SDL_GAMEPAD_BUTTON_DPAD_LEFT,starfox::input::left},
            {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,starfox::input::right},
            {SDL_GAMEPAD_BUTTON_DPAD_UP,starfox::input::up},
            {SDL_GAMEPAD_BUTTON_DPAD_DOWN,starfox::input::down},
            {SDL_GAMEPAD_BUTTON_SOUTH,starfox::input::a},
            {SDL_GAMEPAD_BUTTON_EAST,starfox::input::b},
            {SDL_GAMEPAD_BUTTON_START,starfox::input::start},
        };
        starfox::input::InputLatch navigation;
        for (const auto [button, expected] : fixed_buttons) {
            require(SDL_SetJoystickVirtualButton(joystick,button,true),"fixed navigation press failed");
            SDL_UpdateGamepads();
            const auto held = remapped.sample_fixed_gamepad_navigation(gamepad,true);
            require(held == expected,"gameplay remapping changed save-slot controls");
            navigation.sample(held);
            require(navigation.consume().pressed == expected,"fixed navigation missed press");
            navigation.sample(held);
            require(navigation.consume().pressed == 0,"held slot action repeated");
            require(SDL_SetJoystickVirtualButton(joystick,button,false),"fixed navigation release failed");
            SDL_UpdateGamepads();
            navigation.sample(remapped.sample_fixed_gamepad_navigation(gamepad,true));
            static_cast<void>(navigation.consume());
        }
    }
    const std::pair<SDL_GamepadButton,starfox::input::ButtonMask> deck_buttons[]{
        {SDL_GAMEPAD_BUTTON_SOUTH,starfox::input::b},
        {SDL_GAMEPAD_BUTTON_EAST,starfox::input::a},
        {SDL_GAMEPAD_BUTTON_WEST,starfox::input::y},
        {SDL_GAMEPAD_BUTTON_NORTH,starfox::input::x},
        {SDL_GAMEPAD_BUTTON_START,starfox::input::start},
        {SDL_GAMEPAD_BUTTON_BACK,starfox::input::select},
        {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER,starfox::input::left_shoulder},
        {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,starfox::input::right_shoulder},
        {SDL_GAMEPAD_BUTTON_DPAD_UP,starfox::input::up},
        {SDL_GAMEPAD_BUTTON_DPAD_DOWN,starfox::input::down},
        {SDL_GAMEPAD_BUTTON_DPAD_LEFT,starfox::input::left},
        {SDL_GAMEPAD_BUTTON_DPAD_RIGHT,starfox::input::right},
        {SDL_GAMEPAD_BUTTON_GUIDE,0}, {SDL_GAMEPAD_BUTTON_MISC1,0}};
    for(const auto [button,expected]:deck_buttons) {
        require(SDL_SetJoystickVirtualButton(joystick,button,true),"Deck button press failed");
        SDL_UpdateGamepads();
        require(bindings.sample_gamepad_only(gamepad)==expected,
            "Deck button produced wrong or additional gameplay actions");
        require(SDL_SetJoystickVirtualButton(joystick,button,false),"Deck button release failed");
        SDL_UpdateGamepads();
        require(bindings.sample_gamepad_only(gamepad)==0,"Deck release left input stuck");
    }
    bindings.bind_gamepad_button(
        8U, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1);
    require(SDL_SetJoystickVirtualButton(
                joystick, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, true),
            "virtual Steam Deck paddle could not press");
    SDL_UpdateGamepads();
    require((bindings.sample(gamepad) & starfox::input::a) != 0U,
            "Steam Deck back paddle could not be remapped");

    require(SDL_SetJoystickVirtualButton(
                joystick, SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, false),
            "virtual Steam Deck paddle could not release");
    bindings.reset(starfox::app::BindingDevice::gamepad);
    auto second_description = description;
    second_description.vendor_id = 0x045eU;
    second_description.product_id = 0x028eU;
    second_description.name = "Virtual XInput Controller";
    const auto second_identifier = SDL_AttachVirtualJoystick(
        &second_description);
    require(second_identifier != 0U,
            "second virtual XInput gamepad could not be attached");
    auto* second_gamepad = SDL_OpenGamepad(second_identifier);
    require(second_gamepad != nullptr,
            "second virtual XInput gamepad could not be opened");
    require(SDL_SetGamepadPlayerIndex(gamepad, 0)
                && SDL_SetGamepadPlayerIndex(second_gamepad, 1),
            "virtual gamepads could not be assigned player indexes");
    SDL_CloseGamepad(second_gamepad);
    SDL_CloseGamepad(gamepad);
    gamepad = nullptr;

    auto player_gamepads = starfox::app::open_player_gamepads();
    require(player_gamepads.size() == 2U
                && SDL_GetGamepadID(player_gamepads[0]) == identifier
                && SDL_GetGamepadID(player_gamepads[1]) == second_identifier,
            "multiple native gamepads were not opened in player-index order");
    auto* second_joystick = SDL_GetGamepadJoystick(player_gamepads[1]);
    require(second_joystick != nullptr
                && SDL_SetJoystickVirtualButton(
                    second_joystick, SDL_GAMEPAD_BUTTON_EAST, true),
            "player-two virtual gamepad could not press a button");
    SDL_UpdateGamepads();
    require((bindings.sample_gamepad_only(player_gamepads[1])
                & starfox::input::a) != 0U
                && (bindings.sample_gamepad_only(player_gamepads[0])
                    & starfox::input::a) == 0U,
            "secondary gamepad sampling leaked across EX player slots");
    bindings.set_keyboard_player(1);
    require((bindings.sample_player(player_gamepads, 1) & starfox::input::a) == 0
            && (bindings.sample_player(player_gamepads, 2) & starfox::input::a) != 0,
        "Virtual second pad did not move past the reserved keyboard P2 slot");
    bindings.set_keyboard_player(0);
    require((bindings.sample_player(player_gamepads, 1) & starfox::input::a) != 0,
        "Restoring keyboard P1 did not restore native gamepad slots");
    for (auto* opened : player_gamepads) SDL_CloseGamepad(opened);

#if defined(STARFOX_UWP)
    char* preference_path = SDL_GetPrefPath("StarFoxEnhanced", "StarFoxEnhanced");
    require(preference_path != nullptr, "UWP preference directory is unavailable");
    const auto settings_directory = std::filesystem::path{preference_path};
    SDL_free(preference_path);
    require(starfox::app::hud_layout_settings_path() == settings_directory / "hud-layout.cfg"
            && starfox::app::pregame_settings_path() == settings_directory / "pregame.cfg"
            && starfox::app::starfox_ex_save_ram_path() == settings_directory / "starfox-ex.srm",
            "UWP settings did not stay in writable app storage");
#elif defined(__APPLE__) && !defined(SDL_PLATFORM_IOS)
    const auto executable_directory = std::filesystem::path{SDL_GetBasePath()};
    starfox::app::set_portable_data_directory(executable_directory);
    char* preference_path = SDL_GetPrefPath("StarFoxEnhanced", "StarFoxEnhanced");
    require(preference_path != nullptr, "macOS preference directory is unavailable");
    const auto settings_directory = std::filesystem::path{preference_path};
    SDL_free(preference_path);
    require(settings_directory != executable_directory
            && starfox::app::pregame_settings_path() == settings_directory / "pregame.cfg"
            && starfox::app::input_bindings_path() == settings_directory / "input-bindings.cfg"
            && starfox::app::starfox_ex_save_ram_path() == settings_directory / "starfox-ex.srm"
            && starfox::app::single_instance_lock_path() == settings_directory / "runtime.lock",
        "macOS data path still points into the translocated app bundle");
#else
    const auto executable_directory = std::filesystem::path{SDL_GetBasePath()};
    require(starfox::app::hud_layout_settings_path() == executable_directory / "hud-layout.cfg"
            && starfox::app::pregame_settings_path() == executable_directory / "pregame.cfg"
            && starfox::app::starfox_ex_save_ram_path() == executable_directory / "starfox-ex.srm"
            && starfox::app::input_bindings_path() == executable_directory / "input-bindings.cfg",
        "desktop data did not default beside the executable");
    const auto fixture_root = std::filesystem::temp_directory_path()
        / (std::string{"sfe-portable-"} + std::to_string(SDL_GetPerformanceCounter()));
    const auto portable = fixture_root / "portable";
    const auto legacy = fixture_root / "legacy";
    const auto old_bindings = fixture_root / "bindings";
    std::filesystem::create_directories(portable);
    std::filesystem::create_directories(legacy);
    starfox::app::PregameSettings old_settings;
    old_settings.effect = 5U;
    auto new_settings = old_settings;
    new_settings.effect = 6U;
    require(starfox::app::save_pregame_settings(legacy / "pregame.cfg", old_settings)
            && starfox::app::save_pregame_settings(portable / "pregame.cfg", new_settings),
        "portable fixture settings could not be written");
    require(starfox::app::save_hud_layout(legacy / "hud-layout.cfg", {}), "legacy HUD fixture failed");
    const std::vector<std::uint8_t> old_sram(starfox::app::starfox_ex_save_ram_size, 0x5aU);
    require(starfox::app::save_starfox_ex_save_ram(legacy / "starfox-ex.srm", old_sram),
        "legacy SRAM fixture failed");
    starfox::app::InputBindings old_input;
    old_input.bind_reset_key(SDL_SCANCODE_T);
    old_input.set_keyboard_player(1U);
    old_input.save(old_bindings / "input-bindings.cfg");
    starfox::app::set_portable_data_directory(portable);
    const auto original_cwd = std::filesystem::current_path();
    std::filesystem::current_path(legacy);
    require(starfox::app::pregame_settings_path() == portable / "pregame.cfg"
            && starfox::app::input_bindings_path() == portable / "input-bindings.cfg"
            && starfox::app::single_instance_lock_path() == portable / "runtime.lock",
        "portable data followed the working directory instead of the executable");
    std::filesystem::current_path(original_cwd);
    starfox::app::migrate_legacy_data(portable, legacy, old_bindings);
    starfox::app::migrate_legacy_data(portable, legacy, old_bindings);
    starfox::app::PregameSettings migrated;
    require(starfox::app::load_pregame_settings(portable / "pregame.cfg", migrated)
            && migrated == new_settings, "migration overwrote existing portable settings");
    std::vector<std::uint8_t> migrated_sram;
    require(starfox::app::load_starfox_ex_save_ram(portable / "starfox-ex.srm", migrated_sram)
            && migrated_sram == old_sram, "migration changed SRAM bytes");
    starfox::app::InputBindings migrated_input;
    migrated_input.load();
    require(migrated_input.keyboard_player() == 1U
            && migrated_input.binding_name(starfox::app::BindingDevice::keyboard,
                starfox::app::InputBindings::keyboard_player_action) == "PLAYER 2",
        "Keyboard player assignment was not saved/migrated");
    migrated_input.set_keyboard_player(99U);
    require(migrated_input.keyboard_player() == 1U, "Invalid keyboard player accepted");
    migrated_input.reset(starfox::app::BindingDevice::keyboard);
    require(migrated_input.keyboard_player() == 0U, "Keyboard defaults did not restore P1");
    migrated_input.load();
    require(migrated_input.binding_name(starfox::app::BindingDevice::keyboard,
                starfox::app::InputBindings::reset_action) == "CTRL+SHIFT+T",
        "legacy input bindings were not migrated");
    require(std::filesystem::exists(legacy / "starfox-ex.srm")
            && std::filesystem::exists(portable / "hud-layout.cfg"),
        "migration removed originals or omitted HUD data");
    starfox::app::set_portable_data_directory(executable_directory);
    for (const auto& directory : {portable, legacy, old_bindings}) {
        for (const auto* filename : {"pregame.cfg", "hud-layout.cfg", "starfox-ex.srm", "input-bindings.cfg"}) {
            std::filesystem::remove(directory / filename);
        }
        std::filesystem::remove(directory);
    }
    std::filesystem::remove(fixture_root);
#endif
    const auto pregame_test_path = std::filesystem::temp_directory_path()
        / "starfox-enhanced-pregame-test.cfg";
    require(starfox::app::PregameSettings{}.timing_mode == 1U,
            "new pre-game settings did not default to Original pace");
    require(starfox::app::PregameSettings{}.fullscreen,
            "new settings must default to fullscreen");
    starfox::app::PregameSettings saved_pregame{
        1U, 90U, 5U, true, true,
        3U, true, false, true, 2U, true, 1U, true, false, 5U, 1U, 70U, 30U,
        3U, false, true, 7U, 60U, 6U, 40U};
    saved_pregame.fullscreen = false;
    saved_pregame.aa_type = 6;
    saved_pregame.integer_scaling = true;
    require(starfox::app::save_pregame_settings(
                pregame_test_path, saved_pregame),
            "pre-game settings could not be saved");
    auto loaded_pregame = starfox::app::PregameSettings{};
    for(unsigned mode=0;mode<3;++mode) {
        auto settings=saved_pregame;
        settings.audio_output_options={static_cast<starfox::audio::OutputMode>(mode),37,150,true};
        require(starfox::app::save_pregame_settings(pregame_test_path,settings)
            && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==settings,"audio output preferences failed round trip");
    }
    for(unsigned field=0;field<3;++field) {
        auto invalid=saved_pregame;
        if(field==0)invalid.audio_output_options.mode=static_cast<starfox::audio::OutputMode>(3);
        if(field==1)invalid.audio_output_options.master_volume=101;
        if(field==2)invalid.audio_output_options.stereo_width=151;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid),"invalid audio preference saved");
    }
    for(const auto key:{"AUDIO_OUTPUT_MODE 3","AUDIO_MASTER_VOLUME 101","AUDIO_STEREO_WIDTH 151","AUDIO_NIGHT_MODE 2"}) {
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"audio invalid fixture save failed");
        std::ofstream corrupt{pregame_test_path,std::ios::app};corrupt<<key<<'\n';corrupt.close();
        const auto before=loaded_pregame;
        require(!starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==before,"invalid audio preference changed live settings");
    }
    {
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"audio legacy fixture save failed");
        std::ifstream current{pregame_test_path};std::string old,line;
        while(std::getline(current,line))if(!line.starts_with("AUDIO_"))old+=line+'\n';
        current.close();std::ofstream legacy{pregame_test_path};legacy<<old;legacy.close();
        require(starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame.audio_output_options==starfox::audio::OutputOptions{},"legacy audio preferences lost defaults");
    }
    for(unsigned language=0;language<6;++language)for(const auto key:{"AUDIO","AUDIO OUTPUT","MASTER VOLUME",
            "STEREO WIDTH","NIGHT MODE","STEREO","MONO","HEADPHONE SURROUND","AUDIO MIX","GAME VOLUME","MUSIC + SFX"}) {
        const auto text=starfox::localization::menu_translation(key,language);
        require(language==0 || language==5 ? text.empty() : !text.empty(),"audio menu language coverage differs");
    }
    for(unsigned backend=0;backend<6;++backend) {
        auto settings=saved_pregame;settings.renderer_backend=backend;
        require(starfox::app::save_pregame_settings(pregame_test_path,settings)
            && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==settings,"GPU backend preference did not round trip");
    }
    for(unsigned mode=0;mode<5;++mode) {
        auto settings=saved_pregame;settings.dlss45_mode=mode;
        require(starfox::app::save_pregame_settings(pregame_test_path,settings)
            && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==settings,"separate DLSS 4.5 preference did not round trip");
    }
    {
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"old DLSS config fixture");
        std::ifstream current{pregame_test_path};std::string old,line;
        while(std::getline(current,line)) {
            if(line.starts_with("DLSS45_MODE ") || line.starts_with("RENDERER_BACKEND ")) continue;
            old+=(line.starts_with("SFE_PREGAME_V")?"SFE_PREGAME_V13":line)+"\n";
        }
        current.close();{std::ofstream out{pregame_test_path,std::ios::trunc};out<<old;}
        require(starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==saved_pregame,"legacy file reset unrelated settings or enabled new DLSS model");
    }
    {
        auto invalid=saved_pregame;invalid.dlss45_mode=5;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid),"invalid DLSS 4.5 saved");
        invalid=saved_pregame;invalid.dlss_mode=1;invalid.dlss45_mode=2;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid),"simultaneous DLSS models saved");
        invalid=saved_pregame;invalid.renderer_backend=6;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid),"invalid GPU backend saved");
    }
    for(const auto* invalid:{"DLSS45_MODE 5","DLSS45_MODE -1","RENDERER_BACKEND 6","RENDERER_BACKEND -1","DLSS_MODE 1\nDLSS45_MODE 1"}) {
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"DLSS/backend validation fixture");
        {std::ofstream out{pregame_test_path,std::ios::app};out<<invalid<<'\n';}
        auto unchanged=saved_pregame;
        require(!starfox::app::load_pregame_settings(pregame_test_path,unchanged)
            && unchanged==saved_pregame,"invalid DLSS/backend config partially replaced preferences");
    }
    require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"settings fixture restoration");
    require(starfox::app::load_pregame_settings(
                pregame_test_path, loaded_pregame)
                && loaded_pregame == saved_pregame,
            "pre-game settings did not round-trip");
    {
        std::ifstream current{pregame_test_path};
        std::string legacy, line;
        while (std::getline(current, line)) {
            if (line.starts_with("TWO_D_FILTER ")) continue;
            legacy += (line.starts_with("SFE_PREGAME_V") ? "SFE_PREGAME_V11" : line) + "\n";
        }
        current.close();
        std::ofstream previous{pregame_test_path, std::ios::trunc};
        previous << legacy;
        previous.close();
        auto expected = saved_pregame;
        expected.two_d_filter = expected.enhanced_graphics ? 1U : 0U;
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
                    && loaded_pregame == expected,
                "V11 migration changed unrelated settings or lost the filter");
    }
    for (std::uint8_t filter = 0; filter < 6; ++filter) {
        auto settings = saved_pregame;
        settings.two_d_filter = filter;
        require(starfox::app::save_pregame_settings(pregame_test_path, settings)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == settings, "filter setting did not round-trip");
    }
    {
        require(starfox::app::save_pregame_settings(pregame_test_path, saved_pregame),
            "could not write pre-stereo migration fixture");
        std::ifstream current{pregame_test_path};
        std::string legacy, line;
        while (std::getline(current, line)) {
            if (line.starts_with("STEREO_OUTPUT ")) continue;
            legacy += (line.starts_with("SFE_PREGAME_V") ? "SFE_PREGAME_V12" : line) + "\n";
        }
        current.close();
        std::ofstream previous{pregame_test_path, std::ios::trunc};
        previous << legacy;
        previous.close();
        loaded_pregame.stereo_output = 2;
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == saved_pregame && loaded_pregame.stereo_output == 0,
            "pre-stereo settings did not default to OFF");
    }
    for(const auto size:{std::pair{0U,0U},std::pair{256U,224U},std::pair{1280U,720U},std::pair{16384U,16384U}}) {
        auto settings=saved_pregame;settings.window_width=std::uint16_t(size.first);settings.window_height=std::uint16_t(size.second);
        require(starfox::app::save_pregame_settings(pregame_test_path,settings)
            && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==settings,"fixed window size did not round-trip");
    }
    for(const auto entry:{"WINDOW_WIDTH -1", "WINDOW_WIDTH 16385", "WINDOW_WIDTH 640", "WINDOW_HEIGHT 480"}) {
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"window size fixture");
        {std::ofstream bad{pregame_test_path,std::ios::app};bad<<entry<<'\n';}
        auto unchanged=saved_pregame;
        require(!starfox::app::load_pregame_settings(pregame_test_path,unchanged)
            && unchanged==saved_pregame,"invalid/partial window size replaced settings");
    }
    for(const auto separation:{1U,16U,128U,512U}) for(const auto convergence:{16U,1024U,65535U}) {
        auto settings=saved_pregame;
        settings.stereo_separation=static_cast<std::uint16_t>(separation);
        settings.stereo_convergence=static_cast<std::uint16_t>(convergence);
        require(starfox::app::save_pregame_settings(pregame_test_path,settings)
            && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==settings,"stereo rig did not round-trip");
    }
    for(const auto entry:{"STEREO_SEPARATION 0", "STEREO_SEPARATION 513", "STEREO_CONVERGENCE 15", "STEREO_CONVERGENCE 65536"}) {
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"stereo rig fixture");
        {std::ofstream bad{pregame_test_path,std::ios::app};bad<<entry<<'\n';}
        auto unchanged=saved_pregame;
        require(!starfox::app::load_pregame_settings(pregame_test_path,unchanged)
            && unchanged==saved_pregame,"invalid stereo rig accepted");
    }
    for (const auto depth : {0,16,2048,4096,65535}) {
        auto settings=saved_pregame;settings.stereo_crosshair_depth=std::uint16_t(depth);
        require(starfox::app::save_pregame_settings(pregame_test_path,settings)
            && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame.stereo_crosshair_depth==depth,"reticle depth did not round trip");
    }
    for(const auto depth:{-1,1,15,65536}) {
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"reticle validation fixture failed");
        {std::ofstream bad{pregame_test_path,std::ios::app};bad<<"STEREO_CROSSHAIR_DEPTH "<<depth<<'\n';}
        auto unchanged=saved_pregame;
        require(!starfox::app::load_pregame_settings(pregame_test_path,unchanged) && unchanged==saved_pregame,
            "invalid reticle depth accepted or mutated settings");
    }
    for (std::uint8_t mode = 0; mode < 10; ++mode) {
        auto settings = saved_pregame;
        settings.stereo_output = mode;
        require(starfox::app::save_pregame_settings(pregame_test_path, settings)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == settings, "stereo output did not round-trip");
    }
    for(bool enabled:{false,true}) {
        auto settings=saved_pregame;settings.leia_sr=enabled;
        require(starfox::app::save_pregame_settings(pregame_test_path,settings)
            && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==settings,"native Leia preference did not round-trip");
    }
    for(int invalid:{-1,2,256}) {
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"Leia validation fixture failed");
        {std::ofstream bad{pregame_test_path,std::ios::app};bad<<"LEIA_SR "<<invalid<<'\n';}
        auto unchanged=saved_pregame;
        require(!starfox::app::load_pregame_settings(pregame_test_path,unchanged) && unchanged==saved_pregame,
            "invalid native Leia preference accepted or mutated settings");
    }
    for (const int invalid : {-1, 10, 256}) {
        require(starfox::app::save_pregame_settings(pregame_test_path, saved_pregame),
            "could not write stereo validation fixture");
        std::ofstream bad{pregame_test_path, std::ios::app};
        bad << "STEREO_OUTPUT " << invalid << '\n';
        bad.close();
        auto unchanged = saved_pregame;
        require(!starfox::app::load_pregame_settings(pregame_test_path, unchanged)
            && unchanged == saved_pregame, "invalid stereo output accepted or mutated settings");
    }
    {
        auto settings = saved_pregame;
        settings.stereo_output = 10;
        require(!starfox::app::save_pregame_settings(pregame_test_path, settings),
            "invalid stereo output saved");
    }
    for (std::uint8_t language = 0; language < 6; ++language) {
        auto settings = saved_pregame;
        settings.language = language;
        settings.ray_tracing = (language % 2) == 0;
        settings.infinite_bombs = (language % 2) == 0;
        settings.infinite_lives = (language % 2) != 0;
        settings.infinite_boost = (language % 2) != 0;
        settings.default_laser = language % 3;
        settings.selected_level = language == 0 ? 0U : 11U + language;
        settings.chromatic_aberration = language % 4;
        settings.hdr_effect = language % 4;
        require(starfox::app::save_pregame_settings(pregame_test_path, settings)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == settings, "language setting did not round-trip");
    }
    {
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),
            "could not write thickness migration fixture");
        std::ofstream legacy{pregame_test_path,std::ios::app};
        legacy << "WIREFRAME_THICKNESS 4\n";
        legacy.close();
        require(starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame.wireframe_thickness==1U,
            "legacy line thickness override was not ignored");
    }
    for(std::uint8_t mode=0;mode<=4;++mode) {
        auto settings=saved_pregame;settings.fsr1_mode=mode;settings.dlss_mode=4-mode;
        require(starfox::app::save_pregame_settings(pregame_test_path,settings),"FSR1 mode save failed");
        require(starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame.fsr1_mode==mode && loaded_pregame.dlss_mode==4-mode,
            "FSR1/DLSS preferences must round trip independently");
    }
    {
        auto settings=saved_pregame;settings.fsr1_mode=5;
        require(!starfox::app::save_pregame_settings(pregame_test_path,settings),"Invalid FSR1 mode saved");
        require(starfox::app::save_pregame_settings(pregame_test_path,saved_pregame),"FSR1 fixture save failed");
        std::ofstream corrupt{pregame_test_path,std::ios::app};corrupt<<"FSR1_MODE -1\n";corrupt.close();
        const auto before=loaded_pregame;
        require(!starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==before,"Invalid FSR1 load changed live settings");
    }
    for(std::uint8_t mode=0;mode<=4;++mode) {
        auto settings=saved_pregame;settings.dlss_mode=mode;
        require(starfox::app::save_pregame_settings(pregame_test_path,settings),"DLSS mode save failed");
        require(starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame.dlss_mode==mode,"DLSS mode round trip failed");
    }
    {
        auto settings=saved_pregame;settings.dlss_mode=5;
        require(!starfox::app::save_pregame_settings(pregame_test_path,settings),"Invalid DLSS mode saved");
    }
    for(const bool software_shadows:{false,true}) {
        auto settings=saved_pregame;settings.enhanced_shadows=software_shadows;
        require(starfox::app::save_pregame_settings(pregame_test_path,settings),"software shadows save failed");
        std::ofstream legacy{pregame_test_path,std::ios::app};legacy<<"ENHANCED_SHADOWS 1\n";legacy.close();
        require(starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame.enhanced_shadows==software_shadows,"software shadows round trip/legacy precedence failed");
    }
    for(const bool ray_tracing:{false,true}) {
        for(std::uint8_t level=0;level<4;++level) {
            auto reflection=saved_pregame;reflection.ray_tracing=ray_tracing;reflection.reflective_surfaces=level;
            require(starfox::app::save_pregame_settings(pregame_test_path,reflection)
                && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
                && loaded_pregame.reflective_surfaces==level,"reflection setting round trip failed");
        }
        auto invalid_reflection=saved_pregame;invalid_reflection.reflective_surfaces=4;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid_reflection),
            "invalid reflection intensity saved");
        auto settings=saved_pregame;
        settings.global_enhancements=0x02aaaaaaU&starfox::render::global_enhancement_mask;
        settings.scene_enhancements=0x2a;
        settings.depth_enhancements=15;
        settings.particle_enhancements=15;
        settings.phosphor_persistence=3;
        settings.adaptive_exposure=2;
        settings.water_caustics=3;
        settings.shadow_softness=3;
        settings.camera_response=9;
        settings.volumetric_fog=3;
        settings.motion_blur=3;
        auto invalid_blur=settings;invalid_blur.motion_blur=4;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid_blur),"invalid motion blur saved");
        auto invalid_fog=settings;invalid_fog.volumetric_fog=4;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid_fog),"invalid volumetric fog saved");
        auto invalid_camera=settings;invalid_camera.camera_response=64;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid_camera),"invalid camera response accepted");
        auto invalid_softness=settings;invalid_softness.shadow_softness=4;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid_softness),"invalid shadow softness saved");
        auto invalid_caustics=settings;invalid_caustics.water_caustics=4;
        require(!starfox::app::save_pregame_settings(pregame_test_path,invalid_caustics),
            "invalid water caustics quality saved");
        settings.ray_tracing=ray_tracing;
        for(std::uint8_t quality=1;quality<=3;++quality) {
            settings.ray_tracing_quality=quality;
            settings.motion_blur=quality;
            require(starfox::app::save_pregame_settings(pregame_test_path,settings)
                && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
                && loaded_pregame==settings,"ray quality config round trip failed");
        }
        require(starfox::app::save_pregame_settings(pregame_test_path,settings),
            "could not write shadow migration fixture");
        std::ofstream legacy{pregame_test_path,std::ios::app};
        legacy << "ENHANCED_SHADOWS 1\nGLOBAL_ENHANCEMENTS "
            << (settings.global_enhancements|starfox::render::global_enhancement_retired_mask) << '\n'
            << "SCENE_ENHANCEMENTS " << unsigned(settings.scene_enhancements|192U) << '\n'
            << "CAMERA_RESPONSE " << unsigned(settings.camera_response|48U) << '\n';
        legacy.close();
        require(starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && !loaded_pregame.enhanced_shadows
            && loaded_pregame.global_enhancements==settings.global_enhancements
            && loaded_pregame.scene_enhancements==settings.scene_enhancements
            && loaded_pregame.camera_response==settings.camera_response
            && loaded_pregame.ray_tracing==ray_tracing,
            "legacy Enhanced Shadows changed the ray-tracing choice");
    }
    {
        auto settings = saved_pregame;
        settings.language = 6;
        require(!starfox::app::save_pregame_settings(pregame_test_path, settings),
            "invalid language setting was saved");
    }
    for (std::uint8_t scale = 0; scale < 10; ++scale) {
        auto settings = saved_pregame;
        settings.render_scale = scale;
        require(starfox::app::save_pregame_settings(pregame_test_path, settings)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame.render_scale == scale,
            "render scale configuration override did not round trip");
    }
    {
        auto settings = saved_pregame;
        settings.render_scale = 10;
        require(!starfox::app::save_pregame_settings(pregame_test_path, settings),
            "out-of-range render scale saved");
    }
    {
        // ASTEROID_MODELS is optional: it round-trips, rejects unknown modes,
        // and a file written without it (every upstream build) loads as SPRITE.
        auto settings = saved_pregame;
        settings.asteroid_models = 1U;
        require(starfox::app::save_pregame_settings(pregame_test_path, settings)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == settings, "asteroid models did not round-trip");
        settings.asteroid_models = starfox::render::asteroid_model_mode_count;
        require(!starfox::app::save_pregame_settings(pregame_test_path, settings),
            "invalid asteroid mode was saved");
        settings.asteroid_models = 1U;
        require(starfox::app::save_pregame_settings(pregame_test_path, settings), "asteroid settings not saved");
        std::string text;
        {
            std::ifstream input{pregame_test_path};
            text.assign(std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{});
        }
        const auto key = text.find("ASTEROID_MODELS 1\n");
        require(key != std::string::npos, "asteroid mode missing from settings file");
        text.erase(key, std::string_view{"ASTEROID_MODELS 1\n"}.size());
        {
            std::ofstream output{pregame_test_path, std::ios::trunc};
            output << text;
        }
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame.asteroid_models == 0U, "settings without ASTEROID_MODELS did not default to sprites");
    }
    {
        // HIPOLY_ARWINGS is optional: it round-trips, and a file without it
        // loads with the retail ship.
        auto hipoly = saved_pregame;hipoly.hipoly_arwings = true;
        require(starfox::app::save_pregame_settings(pregame_test_path, hipoly)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == hipoly, "high poly Arwings did not round-trip");
        std::string kept;
        {
            std::ifstream saved{pregame_test_path};
            for (std::string line; std::getline(saved, line);)
                if (line.rfind("HIPOLY_ARWINGS ", 0) != 0) kept += line + '\n';
        }
        std::ofstream{pregame_test_path} << kept;
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && !loaded_pregame.hipoly_arwings, "settings without HIPOLY_ARWINGS did not load the retail ship");
    }
    {
        // PROJECTILE_MODELS is optional: it round-trips, and a file without
        // it loads with the sprites.
        auto projectiles = saved_pregame;projectiles.projectile_models = true;
        require(starfox::app::save_pregame_settings(pregame_test_path, projectiles)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == projectiles, "3D projectiles did not round-trip");
        std::string kept;
        {
            std::ifstream saved{pregame_test_path};
            for (std::string line; std::getline(saved, line);)
                if (line.rfind("PROJECTILE_MODELS ", 0) != 0) kept += line + '\n';
        }
        std::ofstream{pregame_test_path} << kept;
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && !loaded_pregame.projectile_models, "settings without PROJECTILE_MODELS did not load the sprites");
    }
    {
        // EXPLOSION_MODELS is optional: it round-trips, and a file without
        // it loads with the sprites.
        auto explosions = saved_pregame;explosions.explosion_models = true;
        require(starfox::app::save_pregame_settings(pregame_test_path, explosions)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == explosions, "3D explosions did not round-trip");
        std::string kept;
        {
            std::ifstream saved{pregame_test_path};
            for (std::string line; std::getline(saved, line);)
                if (line.rfind("EXPLOSION_MODELS ", 0) != 0) kept += line + '\n';
        }
        std::ofstream{pregame_test_path} << kept;
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && !loaded_pregame.explosion_models, "settings without EXPLOSION_MODELS did not load the sprites");
    }
    {
        // MODERN_DISPLAY_RESOLUTION is optional: it round-trips, and a file
        // without it keeps RENDER UPSCALE's own scale.
        auto display = saved_pregame;display.modern_display_resolution = true;
        require(starfox::app::save_pregame_settings(pregame_test_path, display)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == display, "MODERN display resolution did not round-trip");
        std::string kept;
        {
            std::ifstream saved{pregame_test_path};
            for (std::string line; std::getline(saved, line);)
                if (line.rfind("MODERN_DISPLAY_RESOLUTION ", 0) != 0) kept += line + '\n';
        }
        std::ofstream{pregame_test_path} << kept;
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && !loaded_pregame.modern_display_resolution, "settings without MODERN_DISPLAY_RESOLUTION did not keep the scale");
    }
    {
        // DYNAMIC_LIGHTING is optional: it round-trips, and a file without
        // it loads with the lighting off.
        auto lighting = saved_pregame;lighting.dynamic_lighting = true;
        require(starfox::app::save_pregame_settings(pregame_test_path, lighting)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == lighting, "dynamic lighting did not round-trip");
        std::string kept;
        {
            std::ifstream saved{pregame_test_path};
            for (std::string line; std::getline(saved, line);)
                if (line.rfind("DYNAMIC_LIGHTING ", 0) != 0) kept += line + '\n';
        }
        std::ofstream{pregame_test_path} << kept;
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && !loaded_pregame.dynamic_lighting, "settings without DYNAMIC_LIGHTING did not load with it off");
    }
    {
        // GPU_RENDERER is optional: older files lack it, and a value from a
        // newer build must not reset every other setting.
        auto fast = saved_pregame;fast.gpu_renderer = 1;
        require(starfox::app::save_pregame_settings(pregame_test_path, fast)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == fast, "GPU FAST setting round trip failed");
        std::string kept;
        {
            std::ifstream saved{pregame_test_path};
            for (std::string line; std::getline(saved, line);)
                if (line.rfind("GPU_RENDERER ", 0) != 0) kept += line + '\n';
        }
        std::ofstream{pregame_test_path} << kept;
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame.gpu_renderer == 0U && loaded_pregame.timing_mode == fast.timing_mode,
            "settings without GPU_RENDERER did not load as GPU ACCURATE");
        std::ofstream{pregame_test_path, std::ios::app} << "GPU_RENDERER 3\n";
        require(starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame.gpu_renderer == 0U,
            "unknown GPU_RENDERER value did not fall back to GPU ACCURATE");
        auto modern = saved_pregame;modern.gpu_renderer = 2;
        require(starfox::app::save_pregame_settings(pregame_test_path, modern)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame == modern, "MODERN setting round trip failed");
        auto invalid = saved_pregame;invalid.gpu_renderer = 3;
        require(!starfox::app::save_pregame_settings(pregame_test_path, invalid),
            "invalid GPU renderer setting was saved");
        // 5x-10x render scales belong to GPU FAST.
        auto ten = saved_pregame;ten.gpu_renderer = 1;ten.render_scale = 9;
        require(starfox::app::save_pregame_settings(pregame_test_path, ten)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
            && loaded_pregame.render_scale == 9U, "GPU FAST 10x render scale round trip failed");
        auto accurate_ten = saved_pregame;accurate_ten.render_scale = 9;
        require(starfox::app::save_pregame_settings(pregame_test_path, accurate_ten),
            "explicit 10x configuration override was rejected");
    }
    for (std::uint8_t style = 0; style < starfox::render::effect_count; ++style) {
        auto settings = saved_pregame;
        settings.effect = style;
        settings.world_effect = starfox::render::effect_count - 1U - style;
        settings.effect_intensity = 70U;
        settings.world_effect_intensity = 40U;
        settings.bloom = style % 4U;
        settings.bloom_2d = (style + 2U) % 4U;
        settings.model_smoothing = (style + 1U) % 4U;
        require(starfox::app::save_pregame_settings(pregame_test_path, settings)
            && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame), "model/world styles did not load");
        if(starfox::render::manipulation(static_cast<starfox::render::Effect>(style))) {
            settings.effect=0;settings.manipulation=style;settings.manipulation_intensity=70;
        }
        if(starfox::render::material(static_cast<starfox::render::Effect>(style))) {
            settings.effect=0;settings.material=style;
        }
        if(starfox::render::special_fx(static_cast<starfox::render::Effect>(style))) {settings.effect=0;settings.extra_effects[1]=style;}
        if(starfox::render::manipulation(static_cast<starfox::render::Effect>(settings.world_effect))) {if(!starfox::render::persistence_mode(static_cast<starfox::render::Effect>(settings.world_effect))) settings.extra_effects[0]=settings.world_effect;settings.world_effect=0;}
        if(starfox::render::special_fx(static_cast<starfox::render::Effect>(settings.world_effect))) {settings.extra_effects[2]=settings.world_effect;settings.world_effect=0;}
        require(loaded_pregame==settings,"model/world styles or legacy manipulation migration failed");
        settings.effect=1;settings.manipulation=unsigned(starfox::render::Effect::checker_fold);
        settings.manipulation_intensity=60;
        settings.material=unsigned(starfox::render::Effect::pearl);
        settings.environment={1,5,3,1,3,2};
        settings.planet_select_cheat=true;
        require(starfox::app::save_pregame_settings(pregame_test_path,settings)
            && starfox::app::load_pregame_settings(pregame_test_path,loaded_pregame)
            && loaded_pregame==settings,"independent manipulation failed round-trip");
    }
    for (std::uint8_t level = 0; level <= 3; ++level) {
        // Lighting remains independently configurable alongside all styles.
        auto lighting_settings = saved_pregame;
        lighting_settings.rtx_lighting = level;
        require(starfox::app::save_pregame_settings(pregame_test_path, lighting_settings)
                    && starfox::app::load_pregame_settings(pregame_test_path, loaded_pregame)
                    && loaded_pregame.rtx_lighting == level,
                "lighting intensity did not round-trip");
    }
    {
        std::ofstream legacy_pregame{pregame_test_path, std::ios::trunc};
        legacy_pregame
            << "SFE_PREGAME_V4\n"
            << "EXPERIENCE 0\nTIMING_MODE 0\nPRESENTATION_FPS 60\n"
            << "DISPLAY_MODE 0\nGOD_MODE 0\nSHOW_FPS 0\n"
            << "ANTI_ALIASING 1\nENHANCED_GRAPHICS 1\nSMOOTH_POLYS 0\n"
            << "RTX_LIGHTING 1\nVSYNC 0\nCROSSHAIR_COLOUR 0\n";
    }
    loaded_pregame = {};
    require(starfox::app::load_pregame_settings(
                pregame_test_path, loaded_pregame)
        && loaded_pregame.anti_aliasing == 2U,
            "legacy enabled FXAA was not migrated to medium strength");
    require(loaded_pregame.two_d_filter == 1U,
            "legacy enhanced textures did not migrate to EDGE");
    require(loaded_pregame.rtx_lighting == 3U,
            "legacy lighting On did not retain its original High strength");
    require(loaded_pregame.music_volume == 100U
                && loaded_pregame.sfx_volume == 100U
                && loaded_pregame.renderer_mode == 0U
                && loaded_pregame.render_scale == 0U
                && loaded_pregame.on_screen_controls
                && !loaded_pregame.swap_face_buttons,
            "legacy settings did not migrate to audio/GPU/native-scale defaults");
    std::error_code pregame_remove_error;
    std::filesystem::remove(pregame_test_path, pregame_remove_error);
    require(!pregame_remove_error,
            "pre-game settings test file could not be removed");
    const auto ex_save_test_path = std::filesystem::temp_directory_path()
        / "starfox-enhanced-ex-save-test.srm";
    auto saved_ex_ram = std::vector<std::uint8_t>(
        starfox::app::starfox_ex_save_ram_size);
    for (std::size_t index = 0; index < saved_ex_ram.size(); ++index) {
        saved_ex_ram[index] = static_cast<std::uint8_t>(index * 37U + 11U);
    }
    require(starfox::app::save_starfox_ex_save_ram(
                ex_save_test_path, saved_ex_ram),
            "Star Fox EX cartridge RAM could not be saved");
    auto loaded_ex_ram = std::vector<std::uint8_t>{};
    require(starfox::app::load_starfox_ex_save_ram(
                ex_save_test_path, loaded_ex_ram)
                && loaded_ex_ram == saved_ex_ram,
            "Star Fox EX cartridge RAM did not round-trip exactly");
    require(!starfox::app::save_starfox_ex_save_ram(
                ex_save_test_path,
                std::span<const std::uint8_t>{saved_ex_ram}.first(32U)),
            "truncated Star Fox EX cartridge RAM was accepted");
    std::error_code ex_save_remove_error;
    std::filesystem::remove(ex_save_test_path, ex_save_remove_error);
    require(!ex_save_remove_error,
            "Star Fox EX cartridge RAM test file could not be removed");
    const auto layout_test_path = std::filesystem::temp_directory_path()
        / "starfox-enhanced-hud-layout-test.cfg";
    starfox::render::HudLayoutProfiles saved_layouts{};
    for (std::size_t profile = 0; profile < saved_layouts.size(); ++profile) {
        for (std::size_t element = 0;
             element < saved_layouts[profile].offsets.size(); ++element) {
            const auto marker = static_cast<std::int16_t>(
                profile * saved_layouts[profile].offsets.size() + element + 1U);
            saved_layouts[profile].offsets[element] = {marker,
                static_cast<std::int16_t>(-marker)};
        }
    }
    require(starfox::app::save_hud_layout(
                layout_test_path, saved_layouts),
            "per-video-size HUD layouts could not be saved");
    starfox::render::HudLayoutProfiles loaded_layouts{};
    auto layouts_match = starfox::app::load_hud_layout(
        layout_test_path, loaded_layouts);
    for (std::size_t profile = 0;
         layouts_match && profile < saved_layouts.size(); ++profile) {
        for (std::size_t element = 0;
             element < saved_layouts[profile].offsets.size(); ++element) {
            layouts_match = loaded_layouts[profile].offsets[element].x
                    == saved_layouts[profile].offsets[element].x
                && loaded_layouts[profile].offsets[element].y
                    == saved_layouts[profile].offsets[element].y;
            if (!layouts_match) break;
        }
    }
    require(layouts_match,
            "per-experience HUD layout profiles did not round-trip independently");
    {
        std::ofstream legacy_layout{layout_test_path, std::ios::trunc};
        legacy_layout << "SFE_HUD_LAYOUT_V2\n";
        constexpr std::array profiles{"4_3", "16_9", "16_10", "21_9", "32_9"};
        constexpr std::array elements{
            "LIVES", "SHIELD", "BOMBS_BOOST", "COMMS"};
        for (std::size_t profile = 0; profile < profiles.size(); ++profile) {
            for (const auto* element : elements) {
                legacy_layout << profiles[profile] << ' ' << element << ' '
                              << static_cast<int>(profile + 1U) << " -2\n";
            }
        }
    }
    loaded_layouts = {};
    require(starfox::app::load_hud_layout(layout_test_path, loaded_layouts)
                && loaded_layouts[0][starfox::render::HudElement::lives].x == 1
                && loaded_layouts[6][starfox::render::HudElement::lives].x == 1
                && loaded_layouts[5][starfox::render::HudElement::lives].x == 0
                && loaded_layouts[11][starfox::render::HudElement::lives].x == 0
                && loaded_layouts[4][starfox::render::HudElement::comms].x == 5
                && loaded_layouts[10][starfox::render::HudElement::comms].x == 5,
            "legacy HUD layouts were not migrated into both experiences");
    std::error_code layout_remove_error;
    std::filesystem::remove(layout_test_path, layout_remove_error);
    require(!layout_remove_error, "HUD layout test file could not be removed");

    require(SDL_DetachVirtualJoystick(second_identifier),
            "second virtual XInput gamepad could not be detached");
    require(SDL_DetachVirtualJoystick(identifier),
            "virtual Steam Deck could not be detached");
    SDL_Quit();
    std::cout << "All runtime input tests passed.\n";
    return 0;
}
