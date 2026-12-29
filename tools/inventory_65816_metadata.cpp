// Export the pinned core's exact native instruction metadata; no CPU runs.
// Example (from repository root):
//   c++ -std=c++20 -I /path/to/retro-cpu tools/inventory_65816_metadata.cpp
//       -o build/validation/active/inventory_65816_metadata.exe
// Redirect its stdout to build/validation/active/inventory_65816_metadata.json.
#if defined(__GNUC__) && !defined(__FUNCSIG__)
#define __FUNCSIG__ __PRETTY_FUNCTION__
#endif
#include "cpu/65816/cpu_65c816.h"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace metadata {
#include "cpu/65816/cpu_65c816_instructions.inl"
struct Entry { unsigned length; const char* mnemonic; const char* format; };
template<unsigned Width> struct Mode {
    using A=std::conditional_t<(Width&0x20U)!=0,std::uint8_t,std::uint16_t>;
    using XY=std::conditional_t<(Width&0x10U)!=0,std::uint8_t,std::uint16_t>;
    inline static constexpr Entry entries[256]{
#define OP_A A
#define OP_XY XY
#define OP(...) {__VA_ARGS__::kBytes,__VA_ARGS__::kMnemonic,__VA_ARGS__::kParamFormat},
#include "cpu/65816/cpu_65c816_ops_native.inl"
#undef OP
#undef OP_XY
#undef OP_A
    };
};
void string(const char* value) {
    std::putchar('"');
    for(;*value;++value) {
        if(*value=='"' || *value=='\\')std::putchar('\\');
        if(static_cast<unsigned char>(*value)<32U)std::printf("\\u%04x",unsigned(*value));
        else std::putchar(*value);
    }
    std::putchar('"');
}
template<unsigned Width> void mode() {
    std::printf("\"%02x\":[",Width);
    unsigned index=0;
    for(const auto& entry:Mode<Width>::entries) {
        if(index++)std::putchar(',');
        std::printf("[%u,",entry.length);string(entry.mnemonic);
        std::putchar(',');string(entry.format);std::putchar(']');
    }
    std::putchar(']');
}
}
int main() {
    std::printf("{\"schema\":1,\"producer\":\"pinned RetroCPU kBytes/kMnemonic/kParamFormat\",\"modes\":{");
    metadata::mode<0x00>();std::putchar(',');metadata::mode<0x10>();std::putchar(',');
    metadata::mode<0x20>();std::putchar(',');metadata::mode<0x30>();
    std::puts("}}");
}
