#include "starfox/simulation/starfox2_screen.hpp"
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value) { if (!value) throw std::runtime_error("SF2 screen mapping mismatch"); }
}
int main() {
    using namespace starfox::simulation;
    try {
        Starfox2Screen screen{224,192,176,2,3,2,3,0x400,0x800,672,0x1000};
        auto tiles = starfox2_screen_tilemap(screen);
        require(tiles.size() == 1024 && tiles[0] == 0x12a0);
        require(tiles[3*32+2] == 0x400 && tiles[3*32+3] == 0x418);
        require(tiles[24*32+29] == 0x400+21+27*24);
        require(tiles[25*32+2] == 0x12a0);
        screen.glasses = true;
        tiles = starfox2_screen_tilemap(screen);
        require(tiles.size() == 2048 && tiles[0] == 0x1540);
        require(tiles[1024+3*32+2] == 672+0x800);
        screen = {224,96,80,2,1,2,14,0x400,0x800,336,0x1000,true,false,false};
        tiles = starfox2_screen_tilemap(screen);
        require(tiles.size() == 1024 && tiles[1*32+2] == 0x400);
        require(tiles[14*32+2] == 336+0x800 && tiles[11*32+2] == 0x12a0);
        screen.no_border = true;
        require(starfox2_screen_tilemap(screen)[0] == 0xffff);
        screen.y2 = 5;
        bool rejected = false;
        try { (void)starfox2_screen_tilemap(screen); } catch (const std::runtime_error&) { rejected = true; }
        require(rejected);
        std::cout << "SF2 mono, glasses and split-screen tilemaps passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
