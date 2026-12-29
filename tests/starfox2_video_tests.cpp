#include "starfox/assets/rom.hpp"
#include "starfox/simulation/wdc65816.hpp"
#include "starfox/render/background_renderer.hpp"
#include "starfox/render/starfox2_frame.hpp"
#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value,const char* message) {if(!value) throw std::runtime_error(message);}
void word(starfox::simulation::SnesPpuState& p,unsigned address,unsigned value) {
    p.vram[(address*2)&65535]=static_cast<std::uint8_t>(value);
    p.vram[(address*2+1)&65535]=static_cast<std::uint8_t>(value>>8);
}
}
int main() {
    using namespace starfox;
    try {
        assets::RomImage rom{std::vector<std::uint8_t>(0x8000)};
        {
            std::vector<std::uint8_t> bytes(2U*1024U*1024U);
            bytes[0x4fa11]=0xfc;
            constexpr std::array<std::uint8_t,4> routine{0xa9,0x34,0x12,0x6b};
            std::copy(routine.begin(),routine.end(),bytes.begin()+0x8000);
            assets::RomImage linear_rom{std::move(bytes)};
            simulation::Wdc65816 mapped{linear_rom};
            mapped.set_superfx_execution(true);
            require(mapped.read8(0x44fa11)==0xfc && mapped.read8(0xc4fa11)==0xfc,
                "SF2 flat-ROM path bank or high mirror was missing");
            simulation::Wdc65816Registers registers;
            mapped.call_long(0x408000,registers);
            require(registers.a==0x1234,"Flat-ROM executable bank was rejected or misaddressed");
            bool rejected=false;
            try{(void)mapped.save_state();}catch(const std::runtime_error&){rejected=true;}
            require(rejected,"Incomplete GSU save state was accepted");
        }
        simulation::Wdc65816 cpu{rom};
        cpu.set_video_sync_polling(true);
        {
            // The mission briefing installs its portrait/text tilemap one
            // vertical column at a time with VMAIN=$81.
            simulation::Wdc65816 ports{rom};
            ports.set_video_sync_polling(true);
            ports.write8(0x2115,0x81);ports.write16(0x2116,0x4a99);
            ports.write16(0x2118,0x2109);ports.write16(0x2118,0x210a);
            require(ports.ppu_state().vram[0x9532]==9
                && ports.ppu_state().vram[0x9533]==0x21
                && ports.ppu_state().vram[0x9572]==10
                && ports.ppu_state().vram[0x9573]==0x21,
                "VMAIN vertical tilemap increment was ignored");
            ports.write8(0x2115,0x02);ports.write16(0x2116,0x7fff);
            ports.write8(0x2118,0x56);ports.write8(0x2118,0x78);
            require(ports.ppu_state().vram[0xfffe]==0x56
                && ports.ppu_state().vram[0x00fe]==0x78,
                "VMAIN low-port 128-word increment or VRAM wrap failed");
            constexpr std::array<unsigned,3> logical{0x12a3,0x1352,0x1576};
            constexpr std::array<unsigned,3> mapped{0x121d,0x1295,0x17b2};
            for(unsigned mode=1;mode<=3;++mode) {
                ports.write8(0x2115,static_cast<std::uint8_t>(0x80|(mode<<2)));
                ports.write16(0x2116,static_cast<std::uint16_t>(logical[mode-1]));
                ports.write16(0x2118,static_cast<std::uint16_t>(0xa000|mode));
                require(ports.ppu_state().vram[mapped[mode-1]*2]==mode
                    && ports.ppu_state().vram[mapped[mode-1]*2+1]==0xa0,
                    "VMAIN address remapping failed");
            }
            ports.write8(0x2115,0x81);ports.write16(0x2116,0x4a99);
            (void)ports.read8(0x213a); // Hardware read buffer needs a dummy read.
            require(ports.read8(0x2139)==9 && ports.read8(0x213a)==0x21
                && ports.read8(0x2139)==10 && ports.read8(0x213a)==0x21,
                "Buffered VRAM reads did not respect VMAIN high-port stride");
            ports.write8(0x2115,0);ports.write16(0x2116,0x4a99);
            (void)ports.read8(0x2139);
            require(ports.read8(0x213a)==0x21 && ports.read8(0x2139)==9,
                "Buffered VRAM low-port read/increment failed");
            simulation::Wdc65816 legacy{rom};
            legacy.write8(0x2115,0x85);legacy.write16(0x2116,0x12a3);
            legacy.write16(0x2118,0x1234);legacy.write16(0x2118,0x5678);
            require(legacy.ppu_state().vram[0x2546]==0x34
                && legacy.ppu_state().vram[0x2548]==0x78,
                "Source VMAIN behavior leaked into Original/EX");
        }
        cpu.write8(0x210d,0x55);
        constexpr std::array<std::uint8_t,7> raster_wait{0xa2,0,0x80,0xca,0xd0,0xfd,0x6b};
        cpu.write_bytes(0x7e8000,raster_wait);
        const auto video=[&] {
            simulation::Wdc65816Registers registers;
            cpu.call_long(0x7e8000,registers,200'000);
            cpu.refresh_source_video();
        };
        // Mode 3 writes H,H,V,V. A non-repeat record writes once and holds
        // for three lines; a repeat record consumes fresh values each line.
        constexpr std::array<std::uint8_t,15> direct{3,0,3,128,0,
            0x82,8,3,129,0,16,3,130,0,0};
        cpu.write_bytes(0x7e4000,direct);
        cpu.write8(0x4320,3);cpu.write8(0x4321,0x0d);
        cpu.write16(0x4322,0x4000);cpu.write8(0x4324,0x7e);
        cpu.write8(0x420c,4);
        video();
        const auto& p=cpu.ppu_state();
        const auto raster_cycle=cpu.source_cpu_cycles();
        (void)cpu.read8(0x2137);
        const unsigned horizontal_low=cpu.read8(0x213c),horizontal_high=cpu.read8(0x213c);
        const unsigned vertical_low=cpu.read8(0x213d),vertical_high=cpu.read8(0x213d);
        const auto horizontal=horizontal_low|(horizontal_high<<8U);
        const auto vertical=vertical_low|(vertical_high<<8U);
        require(horizontal==(raster_cycle%228U)*3U/2U
            && vertical==(raster_cycle/228U)%262U,
            "Source raster counter latch returned the Original DMA shortcut");
        const auto target_line=static_cast<std::uint8_t>((vertical+5U)%224U);
        const std::array<std::uint8_t,20> wait_line{0x08,0xe2,0x20,
            0xad,0x37,0x21,0xad,0x3d,0x21,0xeb,0xad,0x3d,0x21,0xeb,
            0xc9,target_line,0xd0,0xf1,0x28,0x6b};
        cpu.write_bytes(0x7e8100,wait_line);
        simulation::Wdc65816Registers wait_registers;
        cpu.call_long(0x7e8100,wait_registers,100'000);
        require(cpu.source_cpu_cycles()-raster_cycle>=4U*228U,
            "Source scanline wait returned before the raster reached its target");
        require(p.source_scroll_enabled,"Source raster was not captured");
        for(unsigned y=0;y<3;++y) {
            require(p.source_scroll[0][y]==768 && p.source_scroll[1][y]==128,
                "Direct HDMA hold record failed");
        }
        require(p.source_scroll[0][3]==776 && p.source_scroll[1][3]==129
            && p.source_scroll[0][4]==784 && p.source_scroll[1][4]==130
            && p.source_scroll[0][223]==784,"Direct HDMA repeat/end failed");
        // Mode 2 indirect data uses DASB rather than the table bank.
        constexpr std::array<std::uint8_t,4> indirect{0x82,0,0x50,0};
        constexpr std::array<std::uint8_t,4> values{24,1,32,1};
        cpu.write_bytes(0x7e4000,indirect);cpu.write_bytes(0x7f5000,values);
        cpu.write8(0x4320,0x42);cpu.write8(0x4327,0x7f);
        video();
        require(p.source_scroll[0][0]==280 && p.source_scroll[0][1]==288
            && p.source_scroll[0][223]==288,"Indirect HDMA bank/repeat failed");
        // Menu loops without TRANSFER_L must still yield to the host.
        constexpr std::array<std::uint8_t,3> waiting{0xea,0x80,0xfd};
        cpu.write_bytes(0x7e8000,waiting);
        cpu.set_source_slice_cycles(100);
        simulation::Wdc65816Registers registers;
        auto cycles=cpu.source_cpu_cycles();
        auto result=cpu.begin_long_task(0x7e8000,registers,{},1000);
        require(!result.returned && cpu.source_cpu_cycles()-cycles>=100
            && result.instructions<1000,"Source cycle slice did not yield");
        cycles=cpu.source_cpu_cycles();
        result=cpu.resume_task(registers,{},1000);
        require(!result.returned && cpu.source_cpu_cycles()-cycles>=100,
            "Source cycle slice could not resume");

        simulation::SnesPpuState tiles;
        tiles.background_mode=1;tiles.main_screen=3;
        tiles.bg1_screen_base=0x1000;tiles.bg2_screen_base=0x1400;
        tiles.bg1_character_base=0;tiles.bg2_character_base=0;
        for(unsigned row=0;row<8;++row) {tiles.vram[row*2]=255;tiles.vram[32+row*2+1]=255;}
        word(tiles,0x1000,0);word(tiles,0x1001,1);
        tiles.source_scroll_enabled=true;tiles.source_scroll[0][1]=8;
        render::Framebuffer frame{256,224};
        render::BackgroundRenderer{}.draw_bg1(tiles,frame,render::TilePriorityPass::all,0,false);
        require(frame.get(0,0)==1 && frame.get(0,1)==2,
            "Shared BG1 ignored per-scanline source scroll");
        tiles.source_scroll_enabled=false;
        word(tiles,0x1400,0x2001);
        render::draw_starfox2_frame(tiles,frame);
        require(frame.get(0,0)==2,"High BG2 was hidden by low BG1");
        word(tiles,0x1000,0x2000);
        render::draw_starfox2_frame(tiles,frame);
        require(frame.get(0,0)==1,"High BG1 priority was lost");
        {
            simulation::SnesPpuState offsets;
            offsets.background_mode=2;offsets.main_screen=3;
            offsets.bg1_screen_base=0x1000;offsets.bg2_screen_base=0x1400;
            offsets.bg3_screen_base=0x1800;offsets.bg2_screen_size=offsets.bg3_screen_size=0;
            offsets.bg1_character_base=offsets.bg2_character_base=0;
            offsets.source_scroll_enabled=true;
            for(unsigned row=0;row<8;++row) {
                offsets.vram[row*2]=255;
                offsets.vram[32+row*2+1]=255;
            }
            for(unsigned x=0;x<32;++x) {
                word(offsets,0x1000+32+x,1);word(offsets,0x1400+32+x,1);
                word(offsets,0x1800+32+x,0x2007);
            }
            render::BackgroundRenderer backgrounds;
            frame.clear();backgrounds.draw_bg1(offsets,frame,render::TilePriorityPass::all,0,false);
            require(frame.get(0,0)==1 && frame.get(7,0)==1 && frame.get(8,0)==2,
                "Source Mode 2 BG1 vertical offsets or unaffected first tile failed");
            frame.clear();backgrounds.draw_bg2(offsets,0,0,frame,render::TilePriorityPass::all,0,false);
            require(frame.get(8,0)==1,"BG1 offset enable leaked into BG2");
            for(unsigned x=0;x<32;++x)word(offsets,0x1800+32+x,0x4007);
            frame.clear();backgrounds.draw_bg2(offsets,0,0,frame,render::TilePriorityPass::all,0,false);
            require(frame.get(0,0)==1 && frame.get(8,0)==2,
                "Source Mode 2 BG2 vertical offset enable failed");
            // HDMA selects a different BG3 table row without moving the
            // displayed plane. A horizontal offset retains its fine scroll.
            offsets.source_scroll[5][1]=8;
            for(unsigned x=0;x<32;++x)word(offsets,0x1800+64+x,0x2007);
            frame.clear();backgrounds.draw_bg1(offsets,frame,render::TilePriorityPass::all,0,false);
            require(frame.get(8,0)==1 && frame.get(8,1)==2,
                "Source Mode 2 ignored per-scanline BG3 table selection");
            offsets.source_scroll[5][1]=0;
            word(offsets,0x1800,0x2008);word(offsets,0x1002,1);
            offsets.source_scroll[0][0]=2;
            frame.clear();backgrounds.draw_bg1(offsets,frame,render::TilePriorityPass::all,0,false);
            require(frame.get(5,0)==1 && frame.get(6,0)==2,
                "Source Mode 2 horizontal offsets lost the fine-scroll first tile");
            offsets.source_scroll[0][0]=0;
            word(offsets,0x1800,0);
            for(unsigned x=0;x<32;++x)word(offsets,0x1800+32+x,0x2007);
            render::Framebuffer wide{398,224};
            backgrounds.draw_bg1(offsets,wide,render::TilePriorityPass::all,71,true);
            require(wide.get(0,0)==2 && wide.get(71,0)==2 && wide.get(79,0)==2
                && wide.get(397,0)==2,
                "Expanded source Mode 2 scenery exposed the hidden first-tile strip");
        }
        std::cout<<"SF2 direct/indirect HDMA, source scroll and layer priority passed\n";
    } catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
}
