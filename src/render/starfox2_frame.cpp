#include "starfox/render/starfox2_frame.hpp"
#include "starfox/render/background_renderer.hpp"
#include "starfox/render/sprite_renderer.hpp"
#include "starfox/render/row_workers.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace starfox::render {
namespace {
template<class Ink>
std::optional<unsigned> charge_left(const Ink& ink) {
    // DISPLAY.ASM uses x=219-capacity and width=capacity+3 in bitmap
    // coordinates. MBOXES adds two rounded side columns. All pilots share
    // full-screen x239; their capacities are 35, 25 and 10 (PLAYERS.INC).
    for(unsigned left:{198U,208U,223U}) {
        bool outline=true;
        for(unsigned x=left+2;x<238;++x)
            for(unsigned y:{168U,175U})outline&=(ink(x,y)&15U)==10;
        for(unsigned y:{169U,174U})
            outline&=(ink(left+1,y)&15U)==10 && (ink(238,y)&15U)==10;
        for(unsigned y=170;y<174;++y)
            outline&=(ink(left,y)&15U)==10 && (ink(239,y)&15U)==10;
        if(outline)return left;
    }
    return std::nullopt;
}
}
std::optional<unsigned> starfox2_charge_left(const simulation::Starfox2SceneFrame& scene) {
    const auto& s=scene.screen;
    if(!scene.bitmap_layers_valid || s.x1!=2 || s.y1!=2 || s.width!=224 || s.visible_height<160
        || scene.native_pixels.size()!=std::size_t(s.width)*s.visible_height)return std::nullopt;
    return charge_left([&](unsigned x,unsigned y){return scene.native_pixels[(y-16)*224+x-16];});
}
bool starfox2_move_charge(const simulation::Starfox2SceneFrame& scene,const simulation::SnesPpuState& ppu,
    const Starfox2HudLayout& layout,unsigned width) {
    const auto d=layout.destination(3,width);
    if((d.x==206+int(width-256)/2 && d.y==157) || !starfox2_charge_left(scene))return false;
    for(unsigned i=0;i<512;i+=4)
        if(ppu.oam[i]==206 && ppu.oam[i+1]==173 && ppu.oam[i+2]==148)return true;
    return false;
}
void draw_starfox2_frame(const simulation::SnesPpuState& ppu,Framebuffer& frame) noexcept {
    frame.clear(0);
    BackgroundRenderer background;
    SpriteRenderer sprites;
    const auto bg1=[&](TilePriorityPass pass) {background.draw_bg1(ppu,frame,pass,0,false);};
    const auto bg2=[&](TilePriorityPass pass) {background.draw_bg2(ppu,ppu.bg2_scroll_x,ppu.bg2_scroll_y,
        frame,pass,0,false,true,false,0,{},false,false,0,false);};
    const auto bg3=[&](TilePriorityPass pass) {background.draw_bg3(ppu,frame,pass,0,false);};
    const auto object=[&](std::uint8_t pass) {sprites.draw_objects(ppu,frame,pass,0,false);};
    if(ppu.background_mode==1) {
        bg3(TilePriorityPass::low);
        object(0);
        if(!ppu.bg3_high_priority) bg3(TilePriorityPass::high);
        object(1);
        bg2(TilePriorityPass::low);bg1(TilePriorityPass::low);
        object(2);
        bg2(TilePriorityPass::high);bg1(TilePriorityPass::high);
        object(3);
        if(ppu.bg3_high_priority) bg3(TilePriorityPass::high);
    } else {
        bg2(TilePriorityPass::low);object(0);
        bg1(TilePriorityPass::low);object(1);
        bg2(TilePriorityPass::high);object(2);
        bg1(TilePriorityPass::high);object(3);
    }
}

namespace {
using simulation::SourceRasterLine;
bool window_mask(const SourceRasterLine& line,unsigned layer,unsigned x) noexcept {
    const auto selection=(line.window_select[layer/2]>>((layer&1U)*4U))&15U;
    if(!(selection&10U)) return false;
    bool first=x>=line.window_edges[0] && x<=line.window_edges[1];
    bool second=x>=line.window_edges[2] && x<=line.window_edges[3];
    first^=bool(selection&1U);second^=bool(selection&4U);
    if(!(selection&2U)) return second;
    if(!(selection&8U)) return first;
    const auto logic=layer<4 ? (line.background_window_logic>>(layer*2U))&3U
        : (line.object_window_logic>>((layer-4)*2U))&3U;
    if(logic==0) return first||second;
    if(logic==1) return first&&second;
    if(logic==2) return first!=second;
    return first==second;
}
bool mission_stripe_window(const SourceRasterLine& line) noexcept {
    // WIPEGAME.ASM w4init_common and set_w4: duplicate inverted windows,
    // OR logic, and an opening attached to either edge of the source view.
    // Ordinary playfield guards (16..239) are not moving wipe endpoints.
    return line.window_select==std::array<std::uint8_t,3>{255,255,15}
        && !line.background_window_logic && !line.object_window_logic
        && line.main_window==31 && line.sub==3 && line.colour_window==2
        && (line.colour_math==0x10 || line.colour_math==0x50) && !line.fixed_colour
        && line.window_edges[0]==line.window_edges[2] && line.window_edges[1]==line.window_edges[3]
        && (!line.window_edges[0] || line.window_edges[1]==255 || line.window_edges[0]>line.window_edges[1]);
}
bool selected_region(unsigned mode,bool inside) noexcept {
    return mode==3 || (mode==1 && !inside) || (mode==2 && inside);
}
// A15 ends at the sides of the portrait. Beyond it VRAM contains unrelated
// tiles. Continue the cloud into space, using only inks from the outer sky.
// Coordinates are relative to the portrait so resizing never moves a star.
void extend_game_over(Framebuffer& target,int origin) {
    const int width=int(target.width());
    const auto hash=[](unsigned x,unsigned y) {
        unsigned h=x*0x9e3779b9u+y*0x85ebca6bu;
        h^=h>>16;h*=0x7feb352du;h^=h>>15;h*=0x846ca68bu;
        return h^(h>>16);
    };
    for(int side:{-1,1}) {
        const int edge=origin+(side<0?16:239);
        if(edge<0 || edge>=width || edge-side*23<0 || edge-side*23>=width)continue;
        std::array<unsigned,256> count{};
        for(int y=0;y<224;++y)for(int d=0;d<24;++d)
            ++count[target.get(edge-side*d,y)];
        // Rare isolated inks are stars. Keep their relative colour frequencies
        // without reflecting recognisable constellations or stretching pixels.
        std::array<std::uint8_t,24*224> stars;
        unsigned n=0;
        for(int y=1;y<223;++y)for(int d=1;d<23;++d) {
            const int x=edge-side*d;
            const auto ink=target.get(x,y);
            if(ink && count[ink]<48 && ink!=target.get(x-1,y) && ink!=target.get(x+1,y)
                && ink!=target.get(x,y-1) && ink!=target.get(x,y+1))stars[n++]=ink;
        }
        for(int y=0;y<224;++y)for(int d=1;edge+side*d>=0 && edge+side*d<width;++d) {
            const auto h=hash(side*d,y);
            std::uint8_t ink=0;
            if(d<64) {
                const float bend=std::sin(y*.061f+d*.09f)+.45f*std::sin(y*.19f-d*.13f);
                const int row=std::clamp(y+int(d*(.18f*bend+.21f*side)),0,223);
                const int inset=std::min(23,int(d*(.48f+.18f*bend)) + int((h>>8)%3));
                const auto cloud=target.get(edge-side*inset,row);
                if(count[cloud]>=48 && int(h&31)+d+int(8*bend)<54)ink=cloud;
            }
            if(h%4620<n)ink=stars[h%4620];
            target.pixels()[y*width+edge+side*d]=ink;
        }
    }
}
struct Pixel {std::uint8_t ink{},layer{5};bool bitmap{},world{};};
}

struct Starfox2Compositor::Impl {
    Framebuffer indexed{256,224};
    std::array<Framebuffer,7> passes{Framebuffer{256,224},Framebuffer{256,224},
        Framebuffer{256,224},Framebuffer{256,224},Framebuffer{256,224},
        Framebuffer{256,224},Framebuffer{256,224}};
    std::array<Framebuffer,2> scenery{Framebuffer{256,224},Framebuffer{256,224}};
    std::array<std::uint8_t,256*224> object_priority{};
    simulation::SnesPpuState drawing;
    BackgroundRenderer background;
    SpriteRenderer sprites;
    // Pass IDs 0/1 BG1 low/high, 2/3 BG2, 4/5 BG3, 6..9 OBJ priorities.
    std::array<unsigned,11> order{};
    unsigned order_size{};
    std::array<std::uint16_t,2048> bitmap_tiles{};
    std::array<std::uint16_t,2048> bitmap_guards{};
    std::array<std::uint8_t,256*224> bitmap_passes{};
    std::array<std::uint8_t,256*224> guard_passes{};
    std::array<std::uint8_t,256*224> late_artwork{};
    bool bitmap_valid{};
    bool scenery_valid{};
    int scenery_origin{};
    unsigned bitmap_background{};
    const simulation::Starfox2Screen* drawing_bitmap_screen{};
    RowWorkers workers;
    unsigned ink_step{1};
    std::vector<std::uint8_t> resident_colours;
    std::vector<std::uint32_t> model_math;
    unsigned visible_layers{};
    bool credits{};
    struct Scroll {
        std::uint64_t generation{},epoch{};
        unsigned layer{},mode{},base{},characters{},size{};
        bool scanlines{};
        std::int16_t x{},y{};
        std::array<std::int16_t,224> horizontal{},vertical{};
        unsigned offset_base{},offset_size{};
        bool large_offsets{};
        std::array<std::uint16_t,4096> offsets{};
    } prior_scroll,latest_scroll;
    std::array<std::uint16_t,4096> vertical_offsets{};
    std::array<std::uint16_t,4096> horizontal_offsets{};
    unsigned offset_count{};
    bool horizontal_offsets_changed{};
    struct SceneryOffset { double value{};bool enabled{}; };
    struct SceneryFit { double intercept{},slope{};unsigned count{}; };
    struct SceneryRow {
        double x{},y{};int table_x{},table_y{};
        std::array<SceneryFit,2> fit{},prior_fit{};
    };
    std::array<SceneryRow,224> fractional_rows{};
    bool fractional_scenery{};
    double scroll_alpha{},offset_alpha{};
    struct CameraClock {
        double start{-1.},last_transfer{-1.},duration{.05};
        double sample(double now) const {
            return start<0 ? 1. : std::clamp((now-start)/duration,0.,1.);
        }
        void begin(double tick,double cadence) {
            // A four-slice transfer following a three-slice one can land
            // one refresh after the previous endpoint was already shown.
            // Carry that refresh into the new segment, never across a stop.
            const double late=tick-(start+duration);
            start=tick;
            if(late>0. && tick-last_transfer<=duration*1.5)
                start-=std::min(late,cadence/3.);
            last_transfer=tick;
            duration=cadence;
        }
    } pan_clock,roll_clock;
    double job_tick{-1.},cadence{.05};
    static double scroll_value(int a,int b,int period,double alpha) noexcept {
        const int delta=((b-a+period/2)&(period-1))-period/2;
        return std::abs(delta)>=96?b:a+delta*alpha;
    }
    unsigned scenery_offset_slot(const SceneryRow& row,int column,unsigned axis) const noexcept {
        const unsigned shift=drawing.bg3_tile_size_16?4U:3U;
        const unsigned columns=(drawing.bg3_screen_size&1U)?64U:32U;
        const unsigned rows=(drawing.bg3_screen_size&2U)?64U:32U;
        const unsigned tx=(unsigned(row.table_x+column)&((columns<<shift)-1U))>>shift;
        const unsigned ty=(unsigned(row.table_y+int(axis*8U))&((rows<<shift)-1U))>>shift;
        return ((tx>>5U)+(ty>>5U)*(columns/32U))*1024U+(ty&31U)*32U+(tx&31U);
    }
    SceneryOffset scenery_offset(const SceneryRow& row,int column,unsigned axis) const noexcept {
        const auto slot=scenery_offset_slot(row,column,axis);
        const auto a=prior_scroll.offsets[slot],b=latest_scroll.offsets[slot];
        const unsigned enable=bitmap_background==2?0x2000U:0x4000U;
        const unsigned mask=axis?1023U:1016U;
        double value=b&mask;
        if(a&b&enable) {
            const auto size=bitmap_background==2?drawing.bg1_screen_size:drawing.bg2_screen_size;
            value=scroll_value(a&mask,b&mask,(size&(axis?2U:1U))?512:256,offset_alpha);
        }
        return {value,bool(b&enable)};
    }
    void prepare_fractional_scroll(int width,int height) {
        const unsigned layer=bitmap_background==2?0U:1U;
        if(indexed.draw_scale()==1 || (drawing.background_mode!=1 && drawing.background_mode!=2)
            || (drawing.mosaic&(1U<<layer))
            || (layer==0?drawing.bg1_tile_size_16:drawing.bg2_tile_size_16))return;
        bool fractional=false;
        const auto part=[&](double value) { fractional|=std::abs(value-std::round(value))>1e-8;return value; };
        for(unsigned y=0;y<224;++y) {
            auto& row=fractional_rows[y];row={};
            row.x=part(scroll_value(latest_scroll.scanlines?prior_scroll.horizontal[y]:prior_scroll.x,
                latest_scroll.scanlines?latest_scroll.horizontal[y]:latest_scroll.x,width,scroll_alpha));
            row.y=part(scroll_value(latest_scroll.scanlines?prior_scroll.vertical[y]:prior_scroll.y,
                latest_scroll.scanlines?latest_scroll.vertical[y]:latest_scroll.y,height,scroll_alpha));
            if(!offset_count)continue;
            row.table_x=drawing.source_scroll[4][y];row.table_y=drawing.source_scroll[5][y];
            for(unsigned axis=0;axis<2;++axis)for(bool prior:{false,true}) {
                double sx{},sy{},sxx{},sxy{},previous{},unwrapped{};
                auto& fit=prior?row.prior_fit[axis]:row.fit[axis];
                for(unsigned column=0;column<31;++column) {
                    const auto slot=scenery_offset_slot(row,int(column*8U),axis);
                    const auto word=prior?prior_scroll.offsets[slot]:latest_scroll.offsets[slot];
                    if(!(word&(0x2000U<<layer)))continue;
                    const double raw=word&1023U;
                    if(!prior)part(scenery_offset(row,int(column*8U),axis).value);
                    double delta=raw-previous;
                    delta-=std::floor((delta+512.)/1024.)*1024.;
                    unwrapped=fit.count?unwrapped+delta:raw;previous=raw;
                    sx+=column;sy+=unwrapped;sxx+=column*column;sxy+=column*unwrapped;++fit.count;
                }
                const double count=fit.count,denominator=count*sxx-sx*sx;
                if(count) {fit.slope=denominator?(count*sxy-sx*sy)/denominator:0.;fit.intercept=(sy-fit.slope*sx)/count;}
            }
        }
        fractional_scenery=fractional;
    }
    void interpolate_scroll(const Starfox2FrameOptions& options) {
        offset_count=0;fractional_scenery=false;horizontal_offsets_changed=false;
        if(!bitmap_valid || !options.scroll_generation) {
            latest_scroll.generation=0;
            return;
        }
        // Only the scenery plane moves. The bitmap, text, sprites and window
        // bounds must remain in their own coordinate systems.
        const bool bg1=bitmap_background==2;
        const unsigned channel=bg1?0:2;
        auto& x=bg1?drawing.bg1_scroll_x:drawing.bg2_scroll_x;
        auto& y=bg1?drawing.bg1_scroll_y:drawing.bg2_scroll_y;
        auto& horizontal=drawing.source_scroll[channel];
        auto& vertical=drawing.source_scroll[channel+1];
        const unsigned base=bg1?drawing.bg1_screen_base:drawing.bg2_screen_base;
        const unsigned characters=bg1?drawing.bg1_character_base:drawing.bg2_character_base;
        const unsigned size=bg1?drawing.bg1_screen_size:drawing.bg2_screen_size;
        const bool columns=drawing.background_mode==2 && drawing.source_scroll_enabled;
        const unsigned entries=columns?1024U*((drawing.bg3_screen_size&1U)?2:1)
            *((drawing.bg3_screen_size&2U)?2:1):0U;
        auto& last=latest_scroll;
        bool cut=!last.generation || last.epoch!=options.scroll_epoch ||
            last.layer!=channel || last.mode!=drawing.background_mode || last.base!=base ||
            last.characters!=characters || last.size!=size || last.scanlines!=drawing.source_scroll_enabled ||
            (columns && (last.offset_base!=drawing.bg3_screen_base || last.offset_size!=drawing.bg3_screen_size
                || last.large_offsets!=drawing.bg3_tile_size_16)) ||
            options.scroll_generation<last.generation || options.scroll_generation-last.generation>1;
        // SCREEN.ASM publishes the camera's full 10-bit horizontal angle,
        // even when the scenery repeats every 256 pixels. Astropolis camera
        // cuts such as 400 -> 940 otherwise alias to a small tilemap move.
        // Reset the whole pair when a late transfer changes most visible
        // rows; isolated HDMA rows must retain their normal interpolation.
        if(!cut) {
            const auto jump=[](int a,int b) {
                return std::abs(((b-a+512)&1023)-512)>=96;
            };
            if(!last.scanlines)cut=jump(last.x,x);
            else {
                unsigned samples=0,jumps=0;
                const unsigned enable=bg1?1U:2U;
                for(unsigned line=0;line<224;++line) {
                    if(drawing.source_raster_enabled) {
                        const auto& raster=drawing.source_raster[line];
                        if((raster.display&128U) || !(raster.display&15U) ||
                            !((raster.main|raster.sub)&enable))continue;
                    } else if(!(visible_layers&enable))continue;
                    ++samples;jumps+=jump(last.horizontal[line],horizontal[line]);
                }
                cut=samples>=16 && jumps>samples/2;
            }
        }
        // The sky registers and BG3 roll table transfer on separate source
        // ticks. A model job can arrive between them or after both. Keep
        // each pair until its own next transfer, even across job boundaries.
        const bool timed=options.scroll_tick>=0.;
        cut|=timed!=(job_tick>=0.) || (timed && options.scroll_tick<job_tick);
        const bool advance=cut || last.generation!=options.scroll_generation;
        if(cut) {
            pan_clock={};roll_clock={};cadence=.05;
        } else if(timed && advance) {
            const double interval=options.scroll_tick-job_tick;
            if(interval>.01 && interval<.1)cadence=interval;
        }
        if(advance)job_tick=options.scroll_tick;
        const bool pan_changed=last.scanlines ? last.horizontal!=horizontal || last.vertical!=vertical
                                              : last.x!=x || last.y!=y;
        if(timed && pan_changed && !cut) {
            prior_scroll.x=last.x;prior_scroll.y=last.y;
            prior_scroll.horizontal=last.horizontal;prior_scroll.vertical=last.vertical;
            pan_clock.begin(options.scroll_tick,cadence);
        }
        if(!timed && advance)prior_scroll=last;
        if(cut)last={options.scroll_generation,options.scroll_epoch,channel,drawing.background_mode,
            base,characters,size,drawing.source_scroll_enabled,x,y,horizontal,vertical,
            drawing.bg3_screen_base,drawing.bg3_screen_size,drawing.bg3_tile_size_16};
        last.generation=options.scroll_generation;
        last.x=x;last.y=y;
        if(last.scanlines){last.horizontal=horizontal;last.vertical=vertical;}
        bool roll_changed=false;
        const unsigned enable=bg1?0x2000U:0x4000U;
        for(unsigned i=0;i<entries;++i) {
            const auto address=((last.offset_base+i)&0x7fffU)*2U;
            const auto word=drawing.vram[address]|(unsigned(drawing.vram[address+1])<<8U);
            if(timed && !cut && !roll_changed && ((word|last.offsets[i])&enable)
                && ((word^last.offsets[i])&(enable|1023U))) {
                prior_scroll.offsets=last.offsets;
                roll_clock.begin(options.scroll_tick,cadence);
                roll_changed=true;
            }
            last.offsets[i]=std::uint16_t(word);
        }
        if(cut)prior_scroll=last;
        scroll_alpha=timed?pan_clock.sample(options.scroll_sample):std::max(0.,options.scroll_alpha);
        offset_alpha=timed?roll_clock.sample(options.scroll_sample):scroll_alpha;
        if((!timed && !std::isfinite(options.scroll_alpha)) || (scroll_alpha>=1. && offset_alpha>=1.))return;
        const auto blend=[&](int a,int b,int period) {
            // Take the short way around a tilemap wrap, never pan across a cut.
            return std::int16_t(std::lround(scroll_value(a,b,period,scroll_alpha)));
        };
        const int tile=(bg1?drawing.bg1_tile_size_16:drawing.bg2_tile_size_16)?16:8;
        const int w=tile*((size&1)?64:32),h=tile*((size&2)?64:32);
        // SF2 rolls and pitches its sky via BG3 vertical offsets even
        // when both Y scroll registers are stationary. Keep the same
        // source pair as the camera, including repeated fractional poses.
        offset_count=entries;
        for(unsigned i=0;i<entries;++i) {
            const auto a=prior_scroll.offsets[i],b=last.offsets[i];
            vertical_offsets[i]=b;
            horizontal_offsets[i]=(b&0xfc00U)|(b&1016U);
            if(a!=b && (a&b&enable)) {
                vertical_offsets[i]=(b&0xfc00U)|(unsigned(std::lround(scroll_value(a&1023,b&1023,h,offset_alpha)))&1023U);
                horizontal_offsets[i]=(b&0xfc00U)|(unsigned(std::lround(scroll_value(a&1016,b&1016,w,offset_alpha)))&1023U);
                horizontal_offsets_changed|=bool((a^b)&1016U&unsigned(w-1));
            }
        }
        x=blend(prior_scroll.x,last.x,w);y=blend(prior_scroll.y,last.y,h);
        if(last.scanlines)for(unsigned line=0;line<224;++line) {
            horizontal[line]=blend(prior_scroll.horizontal[line],last.horizontal[line],w);
            vertical[line]=blend(prior_scroll.vertical[line],last.vertical[line],h);
        }
        // Game Over's cloud continuation is authored from the native edge
        // image; a raw tilemap fetch would repeat scenery into deep space.
        if(!options.game_over)prepare_fractional_scroll(w,h);
    }
    // One worker owns a complete output scanline. Both priority passes
    // and both screens read the same scenery plane and offset table.
    struct RowSampler {
        bool valid{},extended{};
        int column{};
        double horizontal{},vertical{};
        unsigned last_x{~0U},last_y{},priority{};
        std::uint8_t ink{};
    };
    std::uint8_t fractional_scenery_ink(RowSampler& cache,unsigned pass,int x,unsigned y,
        unsigned phase_x,unsigned phase_y,bool extend) const noexcept {
        const unsigned layer=pass/2U;
        const auto& row=fractional_rows[y];
        const double scale=indexed.draw_scale();
        const double logical_x=x+phase_x/scale;
        double horizontal=row.x,vertical=row.y;
        if(offset_count) {
            const double low=row.x-std::floor(row.x/8.)*8.;
            if(extend || logical_x>=8.-low || logical_x<0.) {
                const int column=int(std::floor((logical_x+low)/8.))*8-8;
                const auto offset=[&](unsigned axis) {
                    const auto& fit=row.fit[axis];
                    if(!extend || (column>=0 && column<=240)) {
                        const auto value=scenery_offset(row,column,axis);
                        if(!extend || column!=0 || value.enabled || fit.count!=30)return value;
                    }
                    // Interpolate the source's rounded endpoint fits. A
                    // stationary rolled sky must keep its exact edge rows
                    // while only the horizontal camera coordinate changes.
                    const auto amount=[&](const SceneryFit& f) {
                        return int(unsigned(std::lround(f.intercept+f.slope*(column/8.)))&(axis?1023U:1016U));
                    };
                    double value=amount(fit);
                    const auto& prior=row.prior_fit[axis];
                    if(fit.count && prior.count) {
                        const auto size=bitmap_background==2?drawing.bg1_screen_size:drawing.bg2_screen_size;
                        value=scroll_value(amount(prior),int(value),(size&(axis?2U:1U))?512:256,offset_alpha);
                    }
                    return SceneryOffset{value,fit.count!=0};
                };
                if(!cache.valid || cache.column!=column || cache.extended!=extend) {
                    const auto h=offset(0),v=offset(1);
                    cache.horizontal=h.enabled?h.value+low:row.x;
                    cache.vertical=v.enabled?v.value+1.:row.y;
                    cache.column=column;
                    cache.extended=extend;
                    cache.valid=true;
                }
                horizontal=cache.horizontal;
                vertical=cache.vertical;
            }
        }
        const auto size=layer?drawing.bg2_screen_size:drawing.bg1_screen_size;
        const unsigned columns=(size&1U)?64U:32U,rows=(size&2U)?64U:32U;
        unsigned sx=unsigned(int(std::floor(logical_x+horizontal)))&(columns*8U-1U);
        unsigned sy=unsigned(int(std::floor(y+phase_y/scale+vertical)))&(rows*8U-1U);
        if(sx==cache.last_x && sy==cache.last_y)
            return cache.priority==(pass&1U)?cache.ink:0;
        cache.last_x=sx;cache.last_y=sy;
        const unsigned tx=sx/8U,ty=sy/8U;
        const unsigned base=layer?drawing.bg2_screen_base:drawing.bg1_screen_base;
        const unsigned slot=((tx>>5U)+(ty>>5U)*(columns/32U))*1024U+(ty&31U)*32U+(tx&31U);
        const unsigned address=((base+slot)&32767U)*2U;
        const unsigned tile=drawing.vram[address]|(unsigned(drawing.vram[address+1U])<<8U);
        cache.priority=(tile>>13U)&1U;
        sx&=7U;sy&=7U;
        if(tile&16384U)sx=7U-sx;
        if(tile&32768U)sy=7U-sy;
        const unsigned characters=layer?drawing.bg2_character_base:drawing.bg1_character_base;
        const unsigned pixel=(characters*2U+(tile&1023U)*32U+sy*2U)&65535U;
        unsigned ink=0;
        for(unsigned bit=0;bit<4;++bit)
            ink|=((drawing.vram[(pixel+(bit/2U)*16U+(bit&1U))&65535U]>>(7U-sx))&1U)<<bit;
        cache.ink=ink?std::uint8_t(((tile>>10U)&7U)*16U+ink):0;
        return cache.priority==(pass&1U)?cache.ink:0;
    }
    Impl() {indexed.enable_layer_tags(true);indexed.begin_write_coverage();}
    void prepare_bitmap(const simulation::SnesPpuState& ppu,const Starfox2FrameOptions& options) {
        credits=options.credits;
        bitmap_valid=false;
        bitmap_tiles.fill(0xffff);
        bitmap_guards.fill(0xffff);
        bitmap_passes.fill(255);
        guard_passes.fill(255);
        late_artwork.fill(0);
        identify_bitmap(ppu,options);
        interpolate_scroll(options);
        draw_planes(ppu,options);
        if(!bitmap_valid)return;
        const unsigned low=(bitmap_background-1)*2;
        classify_pixels(options,low);
    }
    void identify_bitmap(const simulation::SnesPpuState& ppu,const Starfox2FrameOptions& options) {
        if(!options.bitmap_screen || options.bitmap_background>2) return;
        const auto& screen=*options.bitmap_screen;
        const unsigned columns=screen.width/8,rows=screen.visible_height/8,stride=screen.height/8;
        if(!columns || !rows || columns>32 || rows>32 || stride<rows
            || screen.width%8 || screen.height%8 || screen.visible_height%8
            || columns*stride*(screen.two_screens || screen.glasses?2U:1U)>1024
            || screen.x1+columns>32 || screen.y1+rows>32
            || (screen.two_screens && (screen.x2+columns>32 || screen.y2<screen.y1+rows
                || screen.y2+rows>32))) return;
        if(!options.reference_bitmap_pixels.empty()
            && (screen.two_screens || screen.glasses
                || options.reference_bitmap_pixels.size()!=std::size_t(screen.width)*screen.visible_height)) return;
        const auto draw=[&](unsigned base,unsigned x,unsigned y,unsigned character) {
            for(unsigned row=0;row<rows;++row) for(unsigned column=0;column<columns;++column)
                bitmap_tiles[base+(y+row)*32+x+column]=static_cast<std::uint16_t>(character+row+column*stride);
        };
        draw(0,screen.x1,screen.y1,screen.palette1);
        if(screen.two_screens) draw(0,screen.x2,screen.y2,columns*stride+screen.palette2);
        else if(screen.glasses) draw(1024,screen.x1,screen.y1,columns*stride+screen.palette2);
        if(options.extend_bitmap_horizontal && !screen.no_border) {
            const unsigned blank=screen.blank_character*((screen.two_screens || screen.glasses)?2U:1U)+screen.blank_palette;
            const unsigned entries=screen.glasses && !screen.two_screens?2048U:1024U;
            // The same blank tile surrounds the bitmap above and below as
            // well as at its sides. Open only exact source guards, so the
            // native center and added columns reveal equal scenery height.
            if(blank<0xffff) for(unsigned entry=0;entry<entries;++entry) {
                // Credits keep native text above/below their model area.
                // Open only the side guards alongside that area.
                const unsigned row=(entry%1024U)/32U;
                if(credits && (row*8U+8U<=screen.y1*8U+credit_sky_top || row*8U>=screen.y1*8U+150U))continue;
                if(bitmap_tiles[entry]==0xffff) bitmap_guards[entry]=std::uint16_t(blank);
            }
        }
        const auto matches=[&](unsigned layer) {
            const unsigned enabled=1U<<(layer-1);
            const bool visible=ppu.source_raster_enabled
                ?std::any_of(ppu.source_raster.begin(),ppu.source_raster.end(),[&](const auto& line){return (line.main|line.sub)&enabled;})
                :(ppu.main_screen&enabled)!=0;
            if(!visible) return 0U;
            if(layer==1?ppu.bg1_tile_size_16:ppu.bg2_tile_size_16) return 0U;
            const unsigned base=layer==1?ppu.bg1_screen_base:ppu.bg2_screen_base;
            const unsigned size=layer==1?ppu.bg1_screen_size:ppu.bg2_screen_size;
            const unsigned count=(size&1U?2U:1U)*(size&2U?2U:1U)*1024U;
            unsigned score=0;
            for(unsigned entry=0;entry<std::min<unsigned>(count,bitmap_tiles.size());++entry) {
                if(bitmap_tiles[entry]==0xffff) continue;
                const unsigned address=((base+entry)*2U)&65535U;
                const unsigned tile=ppu.vram[address]|(unsigned(ppu.vram[(address+1)&65535U])<<8U);
                score+=tile==bitmap_tiles[entry];
            }
            return score;
        };
        const unsigned first=matches(1),second=matches(2);
        if(!options.bitmap_background && first==second) return;
        bitmap_background=options.bitmap_background?options.bitmap_background:second>first?2U:1U;
        if(!(bitmap_background==1?first:second)) return;
        drawing_bitmap_screen=options.bitmap_screen;
        bitmap_valid=true;
    }
    void classify_pixels(const Starfox2FrameOptions& options,unsigned low) {
        // Tile identity and priority do not vary within the source tilemap.
        // Classify each entry once, rather than re-reading VRAM and computing
        // the same coordinates for low/high bitmap and guard tests per pixel.
        std::array<std::uint8_t,2048> tile_passes,tile_guards;
        std::array<unsigned,2048> reference_bases;
        tile_passes.fill(255);tile_guards.fill(255);
        const unsigned layer=bitmap_background-1;
        const bool second=layer==1;
        const unsigned base=second?drawing.bg2_screen_base:drawing.bg1_screen_base;
        const unsigned size=second?drawing.bg2_screen_size:drawing.bg1_screen_size;
        const unsigned columns=(size&1U)?64U:32U,rows=(size&2U)?64U:32U;
        // Credits text is protected by credits_model_row. Comparing the
        // moving band with a different VRAM transfer would reinsert parts
        // of the previous 1x model over the interpolated host pose.
        const bool references=!options.reference_bitmap_pixels.empty() &&
            !(credits && options.replace_bitmap);
        const auto& screen=*drawing_bitmap_screen;
        // FRIENDS.ASM opens the portrait on its own. The text appears later
        // and VRAM may be several transfers behind MESSAGECOUNT. Read the
        // displayed 4bpp bitmap's border inks in local bitmap coordinates.
        unsigned face_top=0,face_end=0,box_top=0,box_end=0,box_notch=177;
        if(screen.visible_height>=40 && screen.width>=179) {
            const auto chars=second?drawing.bg2_character_base:drawing.bg1_character_base;
            const auto ink_at=[&](unsigned x,unsigned y) {
                const unsigned tile=(screen.palette1+x/8*(screen.height/8)+y/8)&1023U;
                const unsigned addr=chars*2+tile*32+(y%8)*2;
                unsigned ink=0;
                for(unsigned bit=0;bit<4;++bit)
                    ink|=((drawing.vram[(addr+bit%2+(bit/2)*16)&65535U]>>(7-x%8))&1U)<<bit;
                return ink;
            };
            // FRIENDS can move a speaking message between its three anchors
            // before the corresponding bitmap reaches displayed VRAM. Prove
            // each displayed panel by its border: the live WRAM hint can also
            // clear before the closing bitmap transfer is displayed.
            for(const unsigned origin:{35U,139U,151U}) {
                if(origin<6 || origin>screen.visible_height-40U)continue;
                const unsigned mid=origin+20;
                // The four opening sprites run in reverse on close. A wall
                // can have the same ink as both edges, even past the corners.
                if(!face_end)for(unsigned height:{40U,24U,10U,2U}) {
                    const unsigned top=mid-height/2,end=top+height;
                    const auto side=[&](unsigned x) {
                        const unsigned inside=x==33?34:63;
                        if(height==2)return ink_at(x,top)==12 && ink_at(x,mid)==12 &&
                            ink_at(inside,top)==13 && ink_at(inside,mid)==13;
                        if(ink_at(inside,top+2)!=9 || ink_at(inside,top)!=13 ||
                            ink_at(inside,end-1)!=13)return false;
                        for(unsigned y=top+1;y<end-1;++y)if(ink_at(x,y)!=13)return false;
                        return true;
                    };
                    if(side(33) && side(64)) {face_top=top;face_end=end;break;}
                }
                // MMESSAGE.MC uses a white border or a cycling warning ink.
                // Require matching rules above and below the text, not a
                // rectangle inferred from a nonzero pixel in the scene.
                const auto border=[&](unsigned y) {
                    const auto ink=ink_at(72,y);
                    if(ink!=14 && (ink<1 || ink>4))return 0U;
                    // The post-title transmission clears x178 instead of
                    // x177. Both layouts have one notch and one border pixel.
                    const auto a=ink_at(177,y),b=ink_at(178,y);
                    if(ink_at(68,y) || !((!a && b==ink) || (a==ink && !b)))return 0U;
                    for(unsigned x=76;x<=174;x+=4)if(ink_at(x,y)!=ink)return 0U;
                    return ink;
                };
                if(!box_end)for(unsigned y=origin-6;y<mid;++y) {
                    const auto c=border(y);
                    if(!c)continue;
                    const unsigned bottom=2*mid-y;
                    for(unsigned delta=0;delta<=3;++delta) {
                        const unsigned b=bottom-delta;
                        if(b>=screen.visible_height || border(b)!=c || ink_at(68,mid)!=c ||
                           ink_at(178,mid)!=c || ink_at(69,y+1)!=c || ink_at(177,b-1)!=c)continue;
                        if(ink_at(177,y)!=ink_at(177,b))continue;
                        box_notch=ink_at(177,y)?178:177;
                        box_top=y;box_end=b+1;break;
                    }
                    if(box_end)break;
                }
                if(face_end && box_end)break;
            }
        }
        const bool radio=face_end || box_end;
        for(unsigned entry=0;entry<tile_passes.size();++entry) {
            if(bitmap_tiles[entry]==0xffff && bitmap_guards[entry]==0xffff)continue;
            const unsigned address=((base+entry)*2U)&65535U;
            const unsigned tile=drawing.vram[address]|(unsigned(drawing.vram[(address+1)&65535U])<<8U);
            const auto pass=std::uint8_t(low+unsigned(bool(tile&8192U)));
            if(bitmap_tiles[entry]!=0xffff && tile==bitmap_tiles[entry]) {
                tile_passes[entry]=pass;
                if(references || radio) {
                    const unsigned character=((tile&1023U)-(screen.palette1&1023U))&1023U;
                    const unsigned stride=screen.height/8U,column=character/stride,row=character%stride;
                    reference_bases[entry]=column<screen.width/8U && row<screen.visible_height/8U
                        ?row*8U*screen.width+column*8U:UINT32_MAX;
                }
            } else if(options.extend_bitmap_horizontal && bitmap_guards[entry]!=0xffff
                && tile==bitmap_guards[entry])tile_guards[entry]=pass;
        }
        const unsigned mosaic=(drawing.mosaic&(1U<<layer))?(drawing.mosaic>>4U)+1U:1U;
        workers.parallel_rows(224,[&](unsigned first_row,unsigned last_row) {
        for(unsigned y=first_row;y<last_row;++y) {
            const auto scroll_x=drawing.source_scroll_enabled?drawing.source_scroll[layer*2][y]
                :second?drawing.bg2_scroll_x:drawing.bg1_scroll_x;
            const auto scroll_y=drawing.source_scroll_enabled?drawing.source_scroll[layer*2+1][y]
                :second?drawing.bg2_scroll_y:drawing.bg1_scroll_y;
            const unsigned sy=unsigned(int(mosaic>1?y-y%mosaic:y)+scroll_y)&(rows*8U-1U);
            const unsigned ty=sy>>3U,row_entry=(ty>>5U)*(columns/32U)*1024U+(ty&31U)*32U;
            for(unsigned x=0;x<256;++x) {
                const unsigned sx=unsigned(int(mosaic>1?x-x%mosaic:x)+scroll_x)&(columns*8U-1U);
                const unsigned tx=sx>>3U,entry=row_entry+(tx>>5U)*1024U+(tx&31U);
                if(entry>=tile_passes.size())continue;
                const auto offset=y*256+x;
                const auto pass=tile_passes[entry];
                bitmap_passes[offset]=pass;guard_passes[offset]=tile_guards[entry];
                if(pass!=255 && (references || radio)) {
                    const unsigned tile=bitmap_tiles[entry];
                    const unsigned px=tile&16384U?7U-(sx&7U):sx&7U;
                    const unsigned py=tile&32768U?7U-(sy&7U):sy&7U;
                    const unsigned reference=reference_bases[entry]==UINT32_MAX?UINT32_MAX
                        :reference_bases[entry]+py*screen.width+px;
                    const unsigned ink=passes[pass].pixels()[offset]&15U;
                    if(radio && reference!=UINT32_MAX) {
                        const unsigned bx=reference%screen.width,by=reference/screen.width;
                        const bool corner=face_end-face_top>2 && (bx==33 || bx==64)
                            && (by==face_top || by+1==face_end);
                        const bool box_corner=(bx==68 || bx==box_notch) && (by==box_top || by+1==box_end);
                        late_artwork[offset]=(bx>=33 && bx<65 && by>=face_top && by<face_end && !corner)
                            || (bx>=68 && bx<=178 && by>=box_top && by<box_end && !box_corner);
                    } else late_artwork[offset]=reference>=options.reference_bitmap_pixels.size()
                        || ink!=(options.reference_bitmap_pixels[reference]&15U);
                }
            }
        }
        });
    }
    Framebuffer hud_source{256,224},hud_canvas{256,224};
    bool move_hud(const Starfox2HudLayout& layout,int width) {
        // The OBJ table is packed dynamically. Identify the battle HUD by
        // its labels, never by fixed OAM slots. Leave world cursors in place.
        const auto& oam=drawing.oam;
        bool battle=false,changed=false;
        for(int k=0;k<512;k+=4)
            if(oam[k]==206 && oam[k+1]==173 && oam[k+2]==148)battle=true;
        for(unsigned j=0;j<layout.source.size();++j) {
            const auto r=layout.source[j],d=layout.destination(j,width);
            changed|=d.x!=r.x+(width-256)/2 || d.y!=r.y;
        }
        if(!battle || !changed)return false;
        auto hud=drawing;
        for(int k=0;k<512;k+=4) {
            const int x=oam[k],y=oam[k+1],tile=oam[k+2];
            const bool instrument=tile!=78 && (
                (x>=184 && y<=55) ||
                (x>=62 && x<=94 && y==17) || (x>=206 && y>=157 && y<=198) ||
                (x>=16 && x<48 && y>=182 && y<=198) ||
                (x>=112 && x<=187 && y<=31));
            // Hide by moving offscreen horizontally, preserving OAM size bits.
            auto& hidden=instrument?drawing.oam:hud.oam;
            hidden[k]=0;hidden[512+k/16]|=1U<<((k/4%4)*2);
        }
        hud_source.clear(0);hud_canvas.resize(width,224);hud_canvas.clear(0);
        object_priority.fill(255);
        sprites.draw_objects(hud,hud_source,std::nullopt,0,false,false,nullptr,false,nullptr,
            SpriteSelection::all,object_priority);
        for(unsigned j=0;j<layout.source.size();++j) {
            const auto r=layout.source[j],d=layout.destination(j,width);
            for(int y=0;y<r.h;++y)for(int x=0;x<r.w;++x) {
                const auto ink=hud_source.get(r.x+x,r.y+y);
                // Radar masking sprites are behind the actual background.
                if(ink && object_priority[(r.y+y)*256+r.x+x]!=0)hud_canvas.pixels()[(d.y+y)*width+d.x+x]=ink;
            }
        }
        return true;
    }
    bool hud_active{},gauge_active{},charge_separated{};
    unsigned gauge_left{208};
    bool gauge(unsigned x,unsigned y) const {return starfox2_charge_pixel(x,y,gauge_left);}
    void move_gauge(const Starfox2FrameOptions& options) {
        // The rounded charge bar is late GSU artwork, not an OBJ. Read its
        // palette indices from the same frame as the rest of the battle.
        gauge_active=false;
        charge_separated=options.charge_source!=nullptr;
        if(!hud_active || !bitmap_valid || !options.world_frame || indexed.height()!=224 ||
            options.source_origin_x<0 || unsigned(options.source_origin_x)+256>indexed.width())return;
        if(options.charge_source && !starfox2_charge_left(*options.charge_source))return;
        const auto d=options.hud->destination(3,indexed.width());
        const auto ink=[&](unsigned x,unsigned y) -> unsigned {
            if(options.charge_source) {
                const auto& source=*options.charge_source;
                return ((source.screen.palette1>>10U)&7U)*16U+source.native_pixels[(y-16)*224+x-16];
            }
            if(options.replace_bitmap)
                return options.world_frame->get(int(x)+options.source_origin_x,y);
            const auto pass=bitmap_passes[y*256+x];
            return pass<4?passes[pass].get(x,y):0;
        };
        const auto left=charge_left(ink);
        if(!left)return;
        gauge_left=*left;
        gauge_active=true;
        for(unsigned y=168;y<176;++y)for(unsigned x=gauge_left;x<240;++x)if(gauge(x,y)) {
            const int dest_x=d.x+int(x)-206,dest_y=d.y+int(y)-157;
            if(dest_x>=0 && dest_x<int(indexed.width()) && dest_y>=0 && dest_y<int(indexed.height()))
                hud_canvas.pixels()[std::size_t(dest_y)*indexed.width()+dest_x]=ink(x,y);
        }
    }
    void prepare(const simulation::SnesPpuState& ppu,const Starfox2FrameOptions& options) {
        drawing=ppu;drawing.main_screen=31;
        visible_layers=ppu.main_screen;
        if(ppu.source_raster_enabled) {
            visible_layers=0;
            for(const auto& line:ppu.source_raster)visible_layers|=line.main|line.sub;
        }
        // HDMA starts one line after unblank on the intro. Repair only an
        // uninitialised scroll pair followed by two stable, visible lines.
        if(ppu.background_mode==2 && ppu.source_scroll_enabled && ppu.source_raster_enabled) {
            for(unsigned y=1;y+2<224;++y) {
                if(!(ppu.source_raster[y-1].display&128) ||
                    ((ppu.source_raster[y].display|ppu.source_raster[y+1].display|
                      ppu.source_raster[y+2].display)&128))continue;
                for(unsigned b:{0U,2U}) {
                    auto& xoff=drawing.source_scroll[b];auto& yoff=drawing.source_scroll[b+1];
                    if(!xoff[y] && !yoff[y] && xoff[y+1]==xoff[y+2] && yoff[y+1]==yoff[y+2]) {
                        xoff[y]=xoff[y+1];yoff[y]=yoff[y+1];
                    }
                }
                break;
            }
        }
        for(auto& pass:passes) pass.clear(0);
        hud_active=options.hud && indexed.width()>=256 && move_hud(*options.hud,indexed.width());
        object_priority.fill(255);
        if(visible_layers&16U)
            sprites.draw_objects(drawing,passes[6],std::nullopt,0,false,false,nullptr,false,nullptr,
                SpriteSelection::all,object_priority);
        order_size=0;
        const auto add=[&](unsigned pass){order[order_size++]=pass;};
        if(ppu.background_mode==1) {
            add(4);add(6);if(!ppu.bg3_high_priority)add(5);
            add(7);add(2);add(0);add(8);add(3);add(1);add(9);
            if(ppu.bg3_high_priority)add(5);
        }else {add(2);add(6);add(0);add(7);add(3);add(8);add(1);add(9);}
    }
    void draw_planes(const simulation::SnesPpuState& ppu,const Starfox2FrameOptions& options) {
        const auto width=indexed.width();
        scenery_valid=bitmap_valid && options.extend_bitmap_horizontal && width>256;
        scenery_origin=options.source_origin_x;
        // Each priority pass writes a separate buffer. For the sky, the
        // extended tilemap already covers the entire native area as well.
        const unsigned count=ppu.background_mode==1?6:4;
        workers.parallel_rows(16*count,[&](unsigned first,unsigned last) {
            for(unsigned pass=(first+15)/16;pass*16<last;++pass) {
                if(!(visible_layers&(1U<<(pass/2))))continue;
                // Both pick() and pick_margin() fetch this plane straight
                // from VRAM at subpixel positions. Its rounded tilemap
                // would never be sampled. Keep the bitmap and HUD passes.
                if(fractional_scenery && pass<4 && pass/2!=bitmap_background-1)continue;
                const auto priority=(pass&1)?TilePriorityPass::high:TilePriorityPass::low;
                const bool wide=scenery_valid && pass<4 && pass/2!=bitmap_background-1;
                auto& target=wide?scenery[pass&1]:passes[pass];
                if(wide){target.resize(width,224);target.clear(0);}
                const auto origin=wide?scenery_origin:0;
                if(offset_count && pass<4 && pass/2!=bitmap_background-1)
                    draw_mode2_scenery(drawing,target,pass/2,priority,origin,wide,
                        {vertical_offsets.data(),offset_count},{horizontal_offsets.data(),horizontal_offsets_changed?offset_count:0U});
                else if(pass<2)background.draw_bg1(drawing,target,priority,origin,wide);
                else if(pass<4)background.draw_bg2(drawing,drawing.bg2_scroll_x,drawing.bg2_scroll_y,
                    target,priority,origin,wide,true,false,0,{},false,false,0,false);
                else background.draw_bg3(drawing,target,priority,0,false);
                if(wide && options.game_over)extend_game_over(target,origin);
            }
        });
    }
    // WIPE.ASM opens the sky at TECHDATA_POS2 (screen row 54), ten
    // lines before MBOXES.MC permits geometry below the name.
    static constexpr unsigned credit_sky_top=54U-16U;
    bool credits_model_row(unsigned y,unsigned first=48U) const noexcept {
        if(!credits || !bitmap_valid)return true;
        const bool second=bitmap_background==2;
        const int scroll=drawing.source_scroll_enabled?drawing.source_scroll[second?3:1][y]
            :second?drawing.bg2_scroll_y:drawing.bg1_scroll_y;
        const unsigned map_height=((second?drawing.bg2_screen_size:drawing.bg1_screen_size)&2U)?512U:256U;
        const unsigned row=unsigned(int(y)+scroll)&(map_height-1U);
        const unsigned top=drawing_bitmap_screen->y1*8U;
        // MBOXES.MC clears local y<48 before FRIENDS.ASM prints the name
        // at y24. Its technical text starts at y150, below cly2=149.
        return row>=top+first && row<top+150U;
    }
    Pixel pick(RowSampler& cache,const SourceRasterLine& line,
        unsigned x,unsigned y,unsigned window_x,bool sub,bool world,bool replace_bitmap,Pixel* world_front=nullptr,
        unsigned phase_x=0,unsigned phase_y=0) const noexcept {
        if(world_front)*world_front={};
        const auto result=[&](Pixel pixel) {
            if(world_front && !world_front->world)*world_front=pixel;
            return pixel;
        };
        const auto enabled=sub?line.sub:line.main;
        const auto mask=sub?line.sub_window:line.main_window;
        const auto offset=y*256+x;
        const auto bitmap_priority=bitmap_valid?unsigned(bool(drawing_bitmap_screen->palette1&8192U)):0U;
        for(unsigned i=order_size;i;--i) {
            const auto pass=order[i-1];
            const auto layer=pass>=6?4U:pass/2U;
            if(!(enabled&(1U<<layer)) || ((mask&(1U<<layer)) && window_mask(line,layer,window_x))) continue;
            if(pass>=6 && object_priority[offset]!=pass-6) continue;
            const bool bitmap=bitmap_passes[offset]==pass;
            if(bitmap && gauge_active && gauge(x,y)) {
                if(world_front)*world_front={0,static_cast<std::uint8_t>(layer),true,true};
                if(world && charge_separated)return result({0,static_cast<std::uint8_t>(layer),true,true});
                continue;
            }
            const bool preserve_native=bitmap && (late_artwork[offset] || !credits_model_row(y));
            // A blank guard can have a different priority from the model
            // bitmap. Keep host geometry on its model pass through the guard
            // instead of changing its depth order at the original boundary.
            const bool world_guard=credits_model_row(y) && guard_passes[offset]!=255 && layer==bitmap_background-1
                && (pass&1U)==bitmap_priority;
            // Resolve resident-model depth during the same priority walk as
            // the source ink. Once its bitmap pass is reached, lower artwork
            // can change the source pixel but cannot cover host geometry.
            if((bitmap || world_guard) && !preserve_native && world_front && !world_front->world)
                *world_front={0,static_cast<std::uint8_t>(layer),true,true};
            if((bitmap || world_guard) && world && !preserve_native)
                return result({0,static_cast<std::uint8_t>(layer),true,true});
            if(scenery_valid && guard_passes[offset]==pass && credits_model_row(y,credit_sky_top)) continue;
            if(bitmap && replace_bitmap && !preserve_native) continue;
            // Mode 2's first native tile cannot receive BG3 offsets. Its
            // bitmap guard normally hides that column; use the continuing
            // scenery underneath an opened widescreen guard as well.
            const bool scenery_guard=scenery_valid && pass<4
                && layer!=bitmap_background-1;
            const auto ink=fractional_scenery && pass<4 && layer!=bitmap_background-1
                ?fractional_scenery_ink(cache,pass,int(x),y,phase_x,phase_y,scenery_valid)
                :scenery_guard?scenery[pass&1U].get(int(x)+scenery_origin,y)
                    :passes[pass>=6?6:pass].pixels()[offset];
            if(ink) return result({ink,static_cast<std::uint8_t>(layer),bitmap && !preserve_native,false});
        }
        return result({});
    }
    Pixel pick_margin(RowSampler& cache,const SourceRasterLine& line,unsigned x,unsigned y,
        unsigned canvas_x,bool sub,bool world,Pixel* world_front=nullptr,
        unsigned phase_x=0,unsigned phase_y=0) const noexcept {
        if(world_front)*world_front={};
        const auto result=[&](Pixel pixel) {
            if(world_front && !world_front->world)*world_front=pixel;
            return pixel;
        };
        if(!credits_model_row(y,credit_sky_top))return result({});
        const bool model_row=credits_model_row(y);
        const auto enabled=sub?line.sub:line.main;
        const auto mask=sub?line.sub_window:line.main_window;
        const auto bitmap_layer=bitmap_background-1;
        if(!scenery_valid) {
            // The bitmap can still supply margin geometry without a wide
            // scenery buffer. Its source visibility and wipe apply here too.
            if(!model_row || !bitmap_valid || !(enabled&(1U<<bitmap_layer))
                || ((mask&(1U<<bitmap_layer)) && window_mask(line,bitmap_layer,x)))return result({});
            if(world_front)*world_front={0,static_cast<std::uint8_t>(bitmap_layer),true,true};
            return world?Pixel{0,static_cast<std::uint8_t>(bitmap_layer),true,true}:Pixel{};
        }
        const auto bitmap_priority=unsigned(bool(drawing_bitmap_screen->palette1&8192U));
        for(unsigned i=order_size;i;--i) {
            const auto pass=order[i-1];
            // Never repeat source sprites, HUD/text plane or bitmap tiles.
            if(pass>=4) continue;
            const auto layer=pass/2U;
            if(!(enabled&(1U<<layer))) continue;
            // Wipes mask both scenery and geometry. Test before granting the
            // GPU ownership, including the first pixel outside each guard.
            if((mask&(1U<<layer)) && window_mask(line,layer,x)) continue;
            if(layer==bitmap_layer) {
                if(!model_row)continue;
                if((pass&1U)==bitmap_priority && world_front && !world_front->world)
                    *world_front={0,static_cast<std::uint8_t>(layer),true,true};
                if(world && (pass&1U)==bitmap_priority)
                    return result({0,static_cast<std::uint8_t>(layer),true,true});
                continue;
            }
            const auto ink=fractional_scenery
                ?fractional_scenery_ink(cache,pass,int(canvas_x)-scenery_origin,y,phase_x,phase_y,true)
                :scenery[pass&1U].get(canvas_x,y);
            if(ink) return result({ink,static_cast<std::uint8_t>(layer),false,false});
        }
        return result({});
    }
    // Reproduce MCIRCLE.MC before the source clamps the edges to 16..240.
    struct Span { int left=1,right=0; };
    using CircleRows=std::array<Span,224>;
    CircleRows circle_rows{};
    bool circle_active{};
    static CircleRows circle(const simulation::Starfox2ColourWindowCircle& c,int shift) {
        CircleRows rows{};
        const auto plot=[&](int dy,int dx) {
            const int row=c.center_y+dy+shift;
            if(row>=0 && row<224)rows[row]={c.center_x-dx,c.center_x+dx};
        };
        int x=0,y=c.radius,error=1-y;
        for(;;) {
            plot(y,x);plot(-y,x);plot(x,y);plot(-x,y);
            if(x>=y)break;
            ++x;
            if(error>=0){--y;error-=2*y;}
            error+=2*x+1;
        }
        return rows;
    }
    // HDMA can still be displaying an earlier circle when the next Super FX
    // calculation finishes. Fit x²+y² = 2*cx*x + 2*cy*y + constant using
    // each visible edge independently. A large off-centre blast may never
    // have two visible edges on the same scanline.
    void recover_visible_arc(const simulation::SnesPpuState& ppu) {
        double count=0,sx=0,sy=0,sxx=0,sxy=0,syy=0,sv=0,sxv=0,syv=0;
        int low=256,high=0;
        bool clipped=false;
        for(int y=0;y<224;++y) {
            const auto& l=ppu.source_raster[y];
            if((l.window_select[2]>>4)!=2 || l.colour_window!=0x10 || !l.fixed_colour)continue;
            const int a=l.window_edges[0],b=l.window_edges[1];
            if(a>b)continue;
            if(a<16 || b>240)return;
            clipped|=a==16 || b>=239;
            low=std::min(low,b-a);high=std::max(high,b-a);
            for(int x:{a,b}) {
                if(x<=16 || x>=239)continue;
                const double v=x*x+y*y;
                ++count;sx+=x;sy+=y;sxx+=x*x;sxy+=x*y;syy+=y*y;
                sv+=v;sxv+=x*v;syv+=y*v;
            }
        }
        if(!clipped || count<6 || high-low<4)return;
        const double xx=sxx-sx*sx/count,xy=sxy-sx*sy/count,yy=syy-sy*sy/count;
        const double xv=sxv-sx*sv/count,yv=syv-sy*sv/count;
        const double det=xx*yy-xy*xy;
        if(det<=0)return;
        const double cx=(xv*yy-yv*xy)/(2*det),cy=(yv*xx-xv*xy)/(2*det);
        const double r2=(sv-2*cy*sy-2*cx*sx)/count+cy*cy+cx*cx;
        if(r2<=0 || r2>1024*1024 || std::abs(cy)>1024 || std::abs(cx)>1024)return;
        const auto rows=circle({0,0,std::int16_t(std::lround(cx)),std::int16_t(std::lround(cy)),
            std::int16_t(std::lround(std::sqrt(r2)))},0);
        int hits=0,misses=0;
        for(int y=0;y<224;++y) {
            const auto& l=ppu.source_raster[y];
            if((l.window_select[2]>>4)!=2 || l.colour_window!=0x10)continue;
            const int a=l.window_edges[0],b=l.window_edges[1];
            if(a>b)continue;
            if(std::abs(std::max(16,rows[y].left)-a)>2 ||
               std::abs(std::min(239,rows[y].right)-b)>2)++misses;
            else ++hits;
        }
        if(hits>=6 && misses<=hits/16){circle_rows=rows;circle_active=true;}
    }
    void prepare_circle(const simulation::SnesPpuState& ppu,const Starfox2FrameOptions& options) {
        circle_active=false;
        if(!ppu.source_raster_enabled)return;
        const auto raw=options.source_colour_windows.empty()?options.colour_windows:options.source_colour_windows;
        int best=-1;
        for(std::size_t i=0;i<raw.size();++i) {
            const auto& candidate=raw[i];
            if(candidate.radius<=0)continue;
            for(int shift:{0,-1,1}) {
                const auto rows=circle(candidate,shift);
                int hits=0,misses=0,curved=0,exterior=0;
                for(unsigned y=0;y<224;++y) {
                    const auto& l=ppu.source_raster[y];
                    if((l.window_select[2]>>4)!=2 || !(l.display&15) || (l.display&128))continue;
                    const int a=l.window_edges[0],b=l.window_edges[1];
                    if(a==1 && b==0)continue; // Outside the HDMA transfer.
                    const auto [left,right]=rows[y];
                    if(a>b) {
                        if(left<=right && left<240 && right>=16)++misses;
                        // MCIRCLE.MC .offscreen stores 200..100 when this
                        // row lies outside the cartridge picture. Do not
                        // confuse this with an inactive HDMA transfer.
                        else if(left<=right && a==200 && b==100)++exterior;
                        continue;
                    }
                    if(left>right || std::abs(std::max(16,left)-a)>1 || std::abs(std::min(240,right)-b)>1) {
                        ++misses;continue;
                    }
                    ++hits;
                    if(a>16 || b<239)++curved;
                }
                // Only a live source invocation can identify the fully
                // saturated phase when neither arc remains on the SNES screen.
                // A blast can have fewer than three visible rows as it
                // crosses the old edge. Accept only a live, identified
                // source with matching offscreen rows, and always prefer
                // an actual visible arc over this weaker evidence.
                const bool outside=hits<3 && exterior>=3 && !misses &&
                    candidate.source_cycles && candidate.source_key;
                const int score=outside?0:hits-misses;
                if((!curved && (!candidate.source_cycles || misses)) ||
                    (!outside && hits<3) || misses>hits/8 || score<=best)continue;
                best=score;
                circle_active=true;
                circle_rows=i<options.colour_windows.size() && candidate.source_key==options.colour_windows[i].source_key
                    && candidate.source_cycles==options.colour_windows[i].source_cycles
                    ?circle(options.colour_windows[i],shift):rows;
            }
        }
        if(!circle_active && scenery_valid)recover_visible_arc(ppu);
    }
    bool colour_mask(const SourceRasterLine& line,int native_x,unsigned y,const Starfox2FrameOptions& options) const {
        int x=std::clamp(native_x,0,255);
        if((line.window_select[2]>>4)==2) {
            if(circle_active && !(line.window_edges[0]==1 && line.window_edges[1]==0))
                return native_x>=circle_rows[y].left && native_x<=circle_rows[y].right;
            if(scenery_valid) {
                const int left=options.bitmap_screen->x1*8;
                const int right=left+options.bitmap_screen->width-1;
                if(line.window_edges[0]==left && line.window_edges[1]==right)x=std::clamp(x,left,right);
            }
        }
        return window_mask(line,5,x);
    }
};
bool starfox2_fixed_model_math_supported(const simulation::SnesPpuState& ppu) noexcept {
    if(!ppu.source_raster_enabled)return true;
    for(const auto& line:ppu.source_raster) {
        if((line.display&128U) || !(line.display&15U))continue;
        // The descriptor applies INIDISP after fixed colour math. Leave
        // model palette entries at full strength throughout a fade.
        if(line.colour_window&192U)return false;
        // Foreground OBJ/BG3 math may also sample a model on the subscreen.
        // Its final CPU artwork colour would then depend on unread GPU ink.
        if((line.colour_window&2U) && (line.colour_math&63U))return false;
        const unsigned layers=line.colour_math&3U;
        if(layers && layers!=3U)return false;
    }
    return true;
}
std::optional<std::uint8_t> starfox2_model_brightness(const simulation::SnesPpuState& ppu,
    unsigned top,unsigned bottom) noexcept {
    if(!ppu.source_raster_enabled)return 15;
    std::optional<std::uint8_t> brightness;
    for(unsigned y=top;y<bottom && y<ppu.source_raster.size();++y) {
        const auto& line=ppu.source_raster[y];
        // These rows are opaque black foreground in draw().
        if((line.display&128U) || !(line.display&15U))continue;
        if(brightness && *brightness!=(line.display&15U))return std::nullopt;
        brightness=line.display&15U;
        if(line.colour_window&192U)return std::nullopt;
        if(!(line.colour_math&3U))continue;
        // The intro enables BG math before opening its circular window.
        // Check the actual region, including reversed edges and inversion.
        const auto mode=(line.colour_window>>4U)&3U;
        if(mode==3)continue;
        if(!mode)return std::nullopt;
        if(mode==1 && (line.window_select[2]>>4)==2 &&
           line.window_edges[0]>line.window_edges[1])continue;
        for(unsigned x=0;x<256;++x)
            if(!selected_region(mode,window_mask(line,5,x)))return std::nullopt;
    }
    return brightness.value_or(15);
}

Starfox2Compositor::Starfox2Compositor():impl_(std::make_unique<Impl>()){}
Starfox2Compositor::~Starfox2Compositor()=default;
const Framebuffer& Starfox2Compositor::indexed_frame() const noexcept {return impl_->indexed;}
std::span<const std::uint32_t> Starfox2Compositor::model_colour_math() const noexcept {return impl_->model_math;}
void Starfox2Compositor::draw(const simulation::SnesPpuState& ppu,std::vector<std::uint8_t>& rgba) {
    draw(ppu,rgba,{});
}
void Starfox2Compositor::draw(const simulation::SnesPpuState& ppu,std::vector<std::uint8_t>& rgba,
    const Starfox2FrameOptions& options) {
    compose(ppu,rgba,options,false);
}
bool Starfox2Compositor::draw_resident(const simulation::SnesPpuState& ppu,
    const Starfox2FrameOptions& options, Palette256& palette) {
    impl_->model_math.clear();
    if(!options.world_frame || !options.resident_models || !options.world_rgba.empty())return false;
    if(options.fixed_model_math && !starfox2_fixed_model_math_supported(ppu))return false;
    compose(ppu,impl_->resident_colours,options,true);
    if(!remap_palette(impl_->resident_colours,palette,true)) {
        impl_->model_math.clear();
        return false;
    }
    return true;
}
void Starfox2Compositor::compose(const simulation::SnesPpuState& ppu,std::vector<std::uint8_t>& rgba,
    const Starfox2FrameOptions& options,bool compact) {
    impl_->model_math.clear();
    const auto* world=options.world_frame;
    // With a resident model batch the host frame contains only source inks,
    // all constant across the subpixels of each native pixel.
    const bool indexed_only=world && options.resident_models && options.world_rgba.empty();
    const bool empty_world=!indexed_only && world && world->tracks_write_coverage()
        && world->write_coverage().size()==world->pixels().size()
        && std::none_of(world->write_coverage().begin(),world->write_coverage().end(),
            [](std::uint8_t covered){return covered!=0;});
    if(world && (!world->tracks_write_coverage() || world->write_coverage().size()!=world->pixels().size()
        || (!indexed_only && !(empty_world && options.world_rgba.empty())
            && options.world_rgba.size()!=world->pixels().size()*4U)
        || !world->width() || !world->height()))
        throw std::invalid_argument{"SF2 host geometry requires matching RGBA and explicit coverage"};
    impl_->indexed.set_draw_scale(world?world->draw_scale():1U);
    impl_->indexed.resize(world?world->width():256U,world?world->height():224U);
    const auto width=impl_->indexed.stored_width(),height=impl_->indexed.stored_height();
    const auto scale=impl_->indexed.draw_scale();
    impl_->prepare(ppu,options);impl_->prepare_bitmap(ppu,options);
    impl_->prepare_circle(ppu,options);
    // With no selected host geometry every PPU result (including windows,
    // fades, HUD and colour math) is constant across a logical pixel. Resolve
    // that sample once and expand its finished ink/colour/masks below.
    const bool native_inks=indexed_only || (!options.resident_models && world
        && (empty_world || !impl_->bitmap_valid));
    // The mission IRQ releases forced blank at line 14, before the first
    // window transfer and the 192-line bitmap at 16. Those two guard rows
    // expose stale scroll or backdrop ink above geometry across the canvas.
    // Keep this scanout guard when a transfer has already retired the
    // bitmap tilemap but its source screen descriptor is still displayed.
    const auto* screen=options.bitmap_screen;
    const bool early_unblank=screen && screen->y1==2
        && screen->visible_height==192 && ppu.source_raster_enabled
        && (ppu.source_raster[13].display&128U) && (ppu.source_raster[208].display&128U)
        && !(ppu.source_raster[16].display&128U);
    // Scenery can cross an output pixel before advancing a whole source
    // pixel. Keep its subpixels while bitmap/HUD/window coordinates stay native.
    const auto step=impl_->ink_step=native_inks && !impl_->fractional_scenery?scale:1U;
    impl_->move_gauge(options);
    // The battle radar uses half-add OBJ over the subscreen. Its second
    // operand can be a GPU model that isn't in the CPU backing artwork.
    // Addition commutes, so pass the OBJ colour as the shader's fixed
    // operand wherever the bitmap wins the subscreen priority walk.
    const bool blend_hud=compact && indexed_only && options.blend_model_under_hud
        && !options.fixed_model_math && impl_->bitmap_valid && ppu.source_raster_enabled
        && std::any_of(ppu.source_raster.begin(),ppu.source_raster.end(),[](const auto& line) {
            return line.colour_math==0x50 && (line.colour_window&2U) && line.display==15;
        });
    if(blend_hud)impl_->model_math.assign(std::size_t(width/scale)*(height/scale),15U<<19);
    const bool fixed_math=compact && options.fixed_model_math;
    if(fixed_math)impl_->model_math.resize(std::size_t(width/scale)*(height/scale));
    rgba.resize(compact?std::size_t(width/step)*(height/step)*4U:std::size_t(width)*height*4U);
    impl_->indexed.clear(0);
    std::fill(impl_->indexed.layer_tags().begin(),impl_->indexed.layer_tags().end(),
        static_cast<std::uint8_t>(PixelLayer::two_d));
    // Workers own complete native rows, including every subpixel. The PPU
    // and geometry buffers remain immutable until all rows have joined.

    impl_->workers.parallel_rows(height/scale,[&](unsigned first,unsigned last) {
    for(unsigned stored_y=first*scale;stored_y<last*scale;stored_y+=step) {
        const auto native_y=int(stored_y/scale)-options.source_origin_y;
        const unsigned y=unsigned(std::clamp(native_y,0,223));
        SourceRasterLine fallback;fallback.display=15;fallback.main=ppu.main_screen;
        const auto& line=ppu.source_raster_enabled?ppu.source_raster[y]:fallback;
        const unsigned brightness=((line.display&128U) || (early_unblank && y>=14 && y<16))
            ?0U:line.display&15U;
        const bool wide_stripe=impl_->bitmap_valid && screen && screen->x1==2 && screen->width==224
            && options.extend_bitmap_horizontal && width/scale>256 && mission_stripe_window(line);
        Impl::RowSampler sampler;
        auto native_index=std::size_t(stored_y/step)*(width/step);
        for(unsigned stored_x=0;stored_x<width;stored_x+=step,++native_index) {
            const auto i=std::size_t(stored_y)*width+stored_x;
            // Native art is constant inside a scaled pixel. Resolve windows
            // and colour math just once unless geometry covers either sample.
            if(!indexed_only && !impl_->fractional_scenery && scale>1 && (stored_y%scale || stored_x%scale)) {
                const auto base=i-(stored_y%scale)*width-stored_x%scale;
                if((!world || (!world->write_coverage()[base] && !world->write_coverage()[i]))
                    && (options.late_model_pixels.empty() ||
                        (base<options.late_model_pixels.size() && i<options.late_model_pixels.size()
                            && options.late_model_pixels[base]==options.late_model_pixels[i]))) {
                    impl_->indexed.pixels()[i]=impl_->indexed.pixels()[base];
                    impl_->indexed.layer_tags()[i]=impl_->indexed.layer_tags()[base];
                    impl_->indexed.write_coverage_data()[i]=impl_->indexed.write_coverage_data()[base];
                    std::copy_n(rgba.data()+base*4,4,rgba.data()+i*4);
                    continue;
                }
            }
            const auto native_x=int(stored_x/scale)-options.source_origin_x;
            const unsigned x=unsigned(std::clamp(native_x,0,255));
            const unsigned phase_x=stored_x%scale,phase_y=stored_y%scale;
            const auto logical_index=std::size_t(stored_y/scale)*(width/scale)+stored_x/scale;
            // The wide picture opens the source bitmap's side guards. Map
            // this source wipe's 16..239 picture across the full canvas too,
            // so a two-pixel tail in a guard cannot close an entire margin.
            // Use the same coordinate for native, margin and subscreen walks.
            const unsigned window_x=wide_stripe?screen->x1*8U+(stored_x/scale)*screen->width/(width/scale):x;
            const bool source_visible=native_x>=0 && native_x<256 && native_y>=0 && native_y<224;
            const bool covered=world && impl_->bitmap_valid && world->write_coverage()[i];
            const bool margin=native_y>=0 && native_y<224 && (native_x<0 || native_x>=256);
            const auto hud=impl_->hud_active && (line.main&16) ? impl_->hud_canvas.get(stored_x/scale,y):0;
            const bool need_front=!hud && options.resident_models && brightness && impl_->bitmap_valid &&
                (!(i<options.late_model_pixels.size() && options.late_model_pixels[i]) || (impl_->gauge_active && impl_->gauge(x,y)));
            Pixel front;
            const auto pixel=hud?Pixel{static_cast<std::uint8_t>(hud),4,false,false}:source_visible?impl_->pick(sampler,line,x,y,window_x,false,covered,options.replace_bitmap,need_front?&front:nullptr,phase_x,phase_y)
                :margin?impl_->pick_margin(sampler,line,window_x,y,stored_x/scale,false,covered,need_front?&front:nullptr,phase_x,phase_y):Pixel{};
            if(need_front) {
                if(front.world || (impl_->gauge_active && impl_->gauge(x,y))) impl_->indexed.write_coverage_data()[i]=0;
            }
            impl_->indexed.pixels()[i]=pixel.world?world->pixels()[i]:pixel.ink;
            if(brightness && (pixel.bitmap || pixel.world)) impl_->indexed.layer_tags()[i]=pixel.world && world->layer_tags_enabled()
                ?world->layer_tags()[i]:static_cast<std::uint8_t>(PixelLayer::three_d);
            // Modes 0 and 3 are unconditional for both clipping and math.
            const unsigned clip_mode=line.colour_window>>6U;
            const unsigned math_mode=(line.colour_window>>4U)&3U;
            const bool colour_window=((clip_mode==1 || clip_mode==2) || (math_mode==1 || math_mode==2))
                && impl_->colour_mask(line,native_x,y,options);
            const bool clip=selected_region(clip_mode,colour_window);
            const auto colour_word=[&](Pixel selected) {
                if(!selected.world) return unsigned(ppu.cgram[selected.ink]&32767U);
                if(indexed_only)return unsigned(ppu.cgram[world->pixels()[i]]&32767U);
                return unsigned(options.world_rgba[i*4]>>3U)
                    |(unsigned(options.world_rgba[i*4+1]>>3U)<<5U)
                    |(unsigned(options.world_rgba[i*4+2]>>3U)<<10U);
            };
            unsigned main=clip?0U:colour_word(pixel);
            const bool allow_math=!selected_region(math_mode,colour_window);
            // The fixed-colour path requires identical BG1 and BG2 enables.
            // Reuse the PPU window decision, including widescreen circles,
            // instead of traversing the entire canvas a second time.
            if(fixed_math) {
                const bool model_blend=allow_math && (line.colour_math&3U);
                impl_->model_math[logical_index]=(line.fixed_colour&32767U)
                    |(unsigned(model_blend)<<15U)|(unsigned(bool(line.colour_math&128U))<<16U)
                    |(unsigned(bool(line.colour_math&64U) && !clip)<<17U)
                    |(unsigned(clip)<<18U)|(brightness<<19U);
            }
            const bool math=(line.colour_math&(1U<<pixel.layer))
                && !(pixel.layer==4 && pixel.ink<192U)
                && allow_math;
            if(clip && !math) impl_->indexed.layer_tags()[i]=static_cast<std::uint8_t>(PixelLayer::two_d);
            unsigned other=line.fixed_colour;
            bool half=(line.colour_math&64U) && !clip;
            if(math && (line.colour_window&2U)) {
                Pixel sub_front;
                auto* probe=blend_hud && pixel.layer==4 && line.colour_math==0x50
                    && brightness==15 && !clip && !covered ? &sub_front:nullptr;
                const auto sub=source_visible?impl_->pick(sampler,line,x,y,window_x,true,covered,options.replace_bitmap,probe,phase_x,phase_y)
                    :margin?impl_->pick_margin(sampler,line,window_x,y,stored_x/scale,true,covered,probe,phase_x,phase_y):Pixel{};
                if(sub_front.world) {
                    impl_->indexed.write_coverage_data()[i]=0;
                    impl_->model_math[logical_index]=main|(1U<<15)|(1U<<17)|(15U<<19);
                }
                if(sub.layer==5) half=false;
                else other=colour_word(sub);
            }
            const auto offset=(compact?native_index:i)*4;
            for(unsigned component=0;component<3;++component) {
                int value=(main>>(component*5))&31U;
                if(math) {
                    const int secondary=(other>>(component*5))&31U;
                    value=(line.colour_math&128U)?value-secondary:value+secondary;
                    if(half)value=std::max(0,value)>>1;
                    value=std::clamp(value,0,31);
                }
                const auto expanded=!indexed_only && pixel.world && !math && !clip?unsigned(options.world_rgba[offset+component])
                    :(unsigned(value)<<3)|(unsigned(value)>>2);
                rgba[offset+component]=static_cast<std::uint8_t>(expanded*brightness/15U);
            }
            rgba[offset+3]=255;
            if(step>1) {
                std::fill_n(impl_->indexed.pixels().data()+i+1,step-1,impl_->indexed.pixels()[i]);
                std::fill_n(impl_->indexed.layer_tags().data()+i+1,step-1,impl_->indexed.layer_tags()[i]);
                std::fill_n(impl_->indexed.write_coverage_data()+i+1,step-1,impl_->indexed.write_coverage()[i]);
                if(!compact)for(unsigned k=1;k<step;++k)std::copy_n(rgba.data()+offset,4,rgba.data()+offset+k*4);
            }
        }
        const auto row=std::size_t(stored_y)*width;
        for(unsigned k=1;k<step;++k) {
            const auto dest=row+k*width;
            for(auto* data:{impl_->indexed.pixels().data(),impl_->indexed.layer_tags().data(),impl_->indexed.write_coverage_data()})
                std::copy_n(data+row,width,data+dest);
            if(!compact)std::copy_n(rgba.data()+4*row,width*4,rgba.data()+4*dest);
        }
    }
    });
}

bool Starfox2Compositor::prepare_gpu_palette(std::span<const std::uint8_t> rgba,Palette256& palette) {
    return remap_palette(rgba,palette,false);
}
bool Starfox2Compositor::remap_palette(std::span<const std::uint8_t> rgba,Palette256& palette,bool compact) {
    auto pixels=std::span{impl_->indexed.pixels()};
    if(!compact && (!impl_->bitmap_valid || rgba.size()!=pixels.size()*4))return false;
    // At scene changes the PPU can retire its model tilemap while the last
    // draw is still in flight. An opaque artwork mask hides every model, so
    // reading those models back cannot change the result.
    if(!impl_->bitmap_valid) {
        const auto mask=impl_->indexed.write_coverage();
        if(mask.size()!=pixels.size() || std::find(mask.begin(),mask.end(),0)!=mask.end())return false;
    }
    // Keep the complete BG range (including the model material banks) intact.
    // Only unused OBJ entries can hold distinct fixed-colour or half-blend inks.
    std::array<bool,256> used{};
    const auto width=impl_->indexed.stored_width(),step=impl_->ink_step;
    for(std::size_t row=0;row<pixels.size();row+=width*step)
        for(auto i=row;i<row+width;i+=step)used[pixels[i]]=true;
    auto result=palette;
    int spare=255;
    unsigned last=0;
    // The pause tint remaps almost every logical pixel. Cache the last
    // result for each source ink, rechecking RGB for HDMA/window changes.
    std::array<std::uint8_t,256> remapped{};
    std::size_t native_index=0;
    for(std::size_t row=0;row<pixels.size();row+=width*step)
    for(auto i=row;i<row+width;i+=step,++native_index) {
        const auto index=compact?native_index:i;
        const auto same=[&](const Rgba8& c) {
            return c.r==rgba[index*4] && c.g==rgba[index*4+1] && c.b==rgba[index*4+2];
        };
        if(same(result[pixels[i]])) continue;
        auto& cached=remapped[pixels[i]];
        if(same(result[cached]))last=cached;
        else if(!same(result[last])) {
            const auto match=std::find_if(result.begin(),result.end(),same);
            if(match!=result.end()) last=unsigned(match-result.begin());
            else {
                while(spare>=128 && used[spare]) --spare;
                if(spare<128) return false;
                last=unsigned(spare--);
                result[last]={rgba[index*4],rgba[index*4+1],rgba[index*4+2],255};
            }
            used[last]=true;
        }
        cached=std::uint8_t(last);
        for(unsigned k=0;k<step;++k)
            std::fill_n(pixels.data()+i+k*width,step,cached);
    }
    palette=result;
    return true;
}
}
