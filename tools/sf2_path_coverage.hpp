#pragma once

#include "starfox/simulation/starfox2_session.hpp"
#include <bitset>
#include <ostream>
#include <set>

// Record command fetches rather than estimating enemy encounters from the
// visible object list. A path can start and finish in a single source slice.
// Python resolves exact entry points using the linked assembly inventory.
namespace sf2_path_coverage {
struct Coverage {
    std::bitset<65536> path_commands;
    std::set<std::uint32_t> map_commands;
    starfox::simulation::Starfox2CommandObserver observer() {
        return {this,
            [](void* self,std::uint16_t pc){static_cast<Coverage*>(self)->path_commands.set(pc);},
            [](void* self,std::uint32_t pc){static_cast<Coverage*>(self)->map_commands.insert(pc);}};
    }
    void json(std::ostream& out) const {
        out<<"{\"map_commands\":[";
        bool comma=false;
        for(auto address:map_commands) {
            if(comma)out<<',';
            out<<address;comma=true;
        }
        out<<"],\"path_commands\":[";
        comma=false;
        for(unsigned i=0;i<path_commands.size();++i)if(path_commands.test(i)) {
            if(comma)out<<',';
            out<<i;comma=true;
        }
        out<<"]}";
    }
};
}
