#pragma once

// Project-owned subset of integer operations needed by the ares GSU core.
// This file does not import the nall framework.
#include <cstdint>
#include <string>

#define NALL_NOINLINE
namespace ares {
using u32 = std::uint32_t;
using s32 = std::int32_t;
using i8 = std::int8_t;
using i16 = std::int16_t;
using string = std::string;
struct serializer;

template<unsigned Bits> struct Natural {
    static constexpr u32 mask = UINT32_MAX >> (32-Bits);
    u32 value{};
    Natural() = default;
    template<class T> Natural(const T& input) : value(static_cast<u32>(input)&mask) {}
    operator u32() const { return value; }
    template<class T> Natural& operator=(const T& input) { value = static_cast<u32>(input)&mask; return *this; }
    Natural& operator|=(u32 input) { return *this = value|input; }
    Natural& operator&=(u32 input) { return *this = value&input; }
    Natural& operator^=(u32 input) { return *this = value^input; }
    Natural& operator+=(u32 input) { return *this = value+input; }
    Natural& operator-=(u32 input) { return *this = value-input; }
    Natural& operator<<=(u32 input) { return *this = value<<input; }
    Natural& operator>>=(u32 input) { return *this = value>>input; }
    Natural& operator++() { return *this += 1; }
    Natural& operator--() { return *this -= 1; }
    u32 operator++(int) { const auto old=value; ++*this; return old; }
    u32 operator--(int) { const auto old=value; --*this; return old; }
};
using n4 = Natural<4>;
using n8 = Natural<8>;
using n16 = Natural<16>;
using n24 = Natural<24>;
using n32 = Natural<32>;

template<unsigned Width,unsigned Bit> struct BitField {
    Natural<Width>* data;
    operator u32() const { return (data->value>>Bit)&1; }
    BitField& operator=(u32 value) {
        *data = (data->value&~(1U<<Bit)) | (u32(value != 0)<<Bit);
        return *this;
    }
    BitField& operator=(const BitField& other) { return *this = u32(other); }
};
template<unsigned Width,unsigned Low,unsigned High> struct BitRange {
    Natural<Width>* data;
    static constexpr u32 mask = (1U<<(High-Low+1))-1;
    operator u32() const { return (data->value>>Low)&mask; }
};

struct IntegerRange {
    struct Iterator {
        u32 value;
        u32 operator*() const { return value; }
        Iterator& operator++() { ++value; return *this; }
        bool operator!=(const Iterator& other) const { return value != other.value; }
    };
    u32 count;
    Iterator begin() const { return {0}; }
    Iterator end() const { return {count}; }
};
inline IntegerRange range(u32 count) { return {count}; }
} // namespace ares
