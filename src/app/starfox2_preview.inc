// SF2 cartridge instruments have their own per-display profiles.
using Sf2Layouts=std::array<starfox::render::Starfox2HudLayout,starfox::render::hud_display_profile_count>;
auto sf2_layout_path() {
    return starfox::app::hud_layout_settings_path().parent_path()/"hud-layout-sf2.cfg";
}
Sf2Layouts load_sf2_layouts() {
    Sf2Layouts layouts{};
    std::ifstream file(sf2_layout_path());
    int profile,widget,x,y;
    while(file>>profile>>widget>>x>>y)
        if(unsigned(profile)<layouts.size() && unsigned(widget)<layouts[0].offsets.size()
            && x>=-4096 && x<=4096 && y>=-224 && y<=224)
            layouts[profile].offsets[widget]={x,y};
    return layouts;
}
bool save_sf2_layouts(const Sf2Layouts& layouts) {
    std::ostringstream data;
    for(unsigned i=0;i<layouts.size();++i)
        for(unsigned j=0;j<layouts[i].offsets.size();++j) {
            const auto d=layouts[i].offsets[j];
            data<<i<<' '<<j<<' '<<d.x<<' '<<d.y<<'\n';
        }
    starfox::app::AtomicFile file{sf2_layout_path()};
    return file.write(data.str()) && file.commit();
}

struct Sf2Preview {
    starfox::simulation::SnesPpuState ppu;
    starfox::simulation::Starfox2SceneFrame scene;
};

// Prefix of tests/fixtures/starfox2-campaign.txt through the first battle.
// A separate session never touches battery data or advances a resumed game.
template<typename Pump>
std::unique_ptr<Sf2Preview> capture_sf2_preview(const starfox::assets::RomImage& rom,
    const starfox::assets::SymbolMap& symbols,Pump pump) {
    starfox::simulation::Starfox2Session session{rom,symbols};
    constexpr struct { unsigned count; std::uint16_t buttons; } replay[]={
        {1434,0x0000},{16,0x1000},{33,0x0000},{5,0x1000},{44,0x0000},{3,0x1000},{30,0x0000},{3,0x1000},
        {1466,0x0000},{15,0x1000},{30,0x0000},{15,0x1000},{40,0x0000},{15,0x8000},{30,0x0000},
        {15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},
        {30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},
        {15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},
        {30,0x0000},{15,0x8000},{620,0x0000},{127,0x0500},{32,0x0900},{15,0x8000},{30,0x0000},
        {15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},
        {30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},
        {15,0x8000},{1,0x0000},{24,0x0900},{5,0x0000},{15,0x8000},{12,0x0000},{13,0x0900},
        {15,0x0800},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},
        {15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},{30,0x0000},{15,0x8000},
        {30,0x0000},{15,0x8000},{18,0x0000},{18,0x8140},{219,0xc100},{1,0x8140},{58,0x8100},
        {22,0x0100},{78,0x8100},{22,0x0100},{7,0x8100},
    };
    unsigned tick=0;
    for(auto step:replay)while(step.count--) {
        if((tick++%64)==0 && !pump(tick))return {};
        (void)session.advance(step.buttons);
    }
    if(session.source_word("KW_GAMEMODE")!=1 || !session.scene_frame().valid)
        throw std::runtime_error("SF2 preview did not reach battle");
    auto result=std::make_unique<Sf2Preview>();
    result->ppu=session.ppu_state();result->scene=session.scene_frame();
    return result;
}

void show_sf2_preview(Window& window,const starfox::app::InputBindings& bindings,SDL_Gamepad* pad,
    const starfox::assets::Starfox2BundlePayload& bundle,std::unique_ptr<Sf2Preview>& snapshot,
    const starfox::simulation::GameSimulation& game,const starfox::render::ScaledTextRenderer& font,
    bool edit) try {
    using namespace starfox;
    auto layouts=load_sf2_layouts();
    auto& layout=layouts[hud_profile_index(game.display_mode(),game.experience())];
    const int width=window.canvas_width(game.display_mode());
    const assets::RomImage rom{bundle.rom};
    const auto symbols=assets::SymbolMap::parse(bundle.symbols);
    render::Framebuffer blank(width,224),caption(width,224);
    render::Palette256 loading{};
    loading[1]={255,255,255,255};
    auto sample=[&] {return bindings.sample_fixed_menu_navigation(pad,true);};
    // Leave quit and device hotplug events queued for the normal app loop.
    struct DrainKeys {
        ~DrainKeys(){ SDL_FlushEvents(SDL_EVENT_KEY_DOWN,SDL_EVENT_KEY_UP); }
    } drain;
    auto previous=sample();
    input::ButtonMask pressed{},held{};
    auto poll=[&] {
        SDL_PumpEvents();
        held=sample();pressed=held&~previous;previous=held;
        return !SDL_HasEvent(SDL_EVENT_QUIT) && !SDL_HasEvent(SDL_EVENT_WINDOW_CLOSE_REQUESTED)
            && !SDL_GetKeyboardState(nullptr)[SDL_SCANCODE_ESCAPE] && !(pressed&input::b);
    };
    if(!snapshot)snapshot=capture_sf2_preview(rom,symbols,[&](unsigned tick){
        if(!poll())return false;
        blank.clear(0);
        font.draw_ascii_compact("RENDERING SF2 "+std::to_string(tick*100/5701)+"%",width/2-72,106,blank,1,0);
        window.present(blank,loading,{});
        return true;
    });
    if(!snapshot)return;
    render::Starfox2Presentation presenter{rom,symbols};
    presenter.capture(snapshot->scene,1,{});
    presenter.draw(width,1,1.0,true);
    auto palette=render::decode_bgr555_palette(snapshot->ppu.cgram);
    std::vector<std::uint8_t> world,rgba;
    render::expand_rgba(presenter.frame(),world,palette);
    render::Starfox2FrameOptions options;
    options.bitmap_screen=&snapshot->scene.screen;
    options.world_frame=&presenter.frame();options.world_rgba=world;
    options.source_origin_x=(width-256)/2;
    options.extend_bitmap_horizontal=width>256;
    options.replace_bitmap=presenter.replaces_native_bitmap();
    options.late_model_pixels=presenter.late_pixels();
    options.hud=&layout;
    render::Starfox2Compositor compositor;
    constexpr const char* labels[]={"SCORE","RADAR","ITEM","BLASTER / SHIELD","TARGET / TIME"};
    unsigned selected=0;
    bool dirty=true;
    Uint64 repeat=0;
    while(poll()) {
        if(pressed&input::start) {
            if(!edit || save_sf2_layouts(layouts))break;
            window.show_temporary_status("SF2 HUD SAVE FAILED");
        }
        if(pressed&input::a) {
            if(edit)selected=(selected+1)%layout.offsets.size();
            edit=true;dirty=true;
        }
        if(edit && (pressed&input::y)){layout={};dirty=true;}
        constexpr auto arrows=input::up|input::down|input::left|input::right;
        if(edit && (held&arrows) && ((pressed&arrows)||SDL_GetTicks()>=repeat)) {
            const auto old=layout.destination(selected,width);
            auto& delta=layout.offsets[selected];
            const auto before=delta;
            delta.x+=int(bool(held&input::right))-int(bool(held&input::left));
            delta.y+=int(bool(held&input::down))-int(bool(held&input::up));
            const auto now=layout.destination(selected,width);
            delta={before.x+now.x-old.x,before.y+now.y-old.y};
            repeat=SDL_GetTicks()+((pressed&arrows)?240:25);
            dirty=true;
        }
        if(dirty) {
            dirty=false;
            compositor.draw(snapshot->ppu,rgba,options);
            caption.clear(0);
            if(edit) {
                const auto r=layout.destination(selected,width);
                font.draw_ascii_compact(std::string(labels[selected])+"  ARROWS MOVE",2,2,caption,1,0);
                font.draw_ascii_compact("X NEXT A RESET ENTER SAVE Z BACK",2,211,caption,1,0);
                for(int y=r.y-1;y<=r.y+r.h;++y)for(int x=r.x-1;x<=r.x+r.w;++x)
                    if(x==r.x-1||x==r.x+r.w||y==r.y-1||y==r.y+r.h)caption.set(x,y,1);
            } else font.draw_ascii_compact("X EDIT HUD   Z BACK",2,211,caption,1,0);
            for(std::size_t i=0;i<caption.pixels().size();++i)if(caption.pixels()[i]) {
                rgba[i*4]=255;rgba[i*4+1]=235;rgba[i*4+2]=96;
            }
            PresentationEffects effects;effects.source_rgba=rgba;
            window.present(compositor.indexed_frame(),palette,{},effects);
            if(std::getenv("STARFOX_TEST_FRAMES")) {
                std::cerr<<"sf2-hud-preview width="<<width<<" edit="<<edit<<"\n";
                break;
            }
        }
        SDL_Delay(12);
    }
} catch(const std::exception& e) {
    if(std::getenv("STARFOX_TEST_FRAMES"))throw;
    window.show_temporary_status(e.what());
}
