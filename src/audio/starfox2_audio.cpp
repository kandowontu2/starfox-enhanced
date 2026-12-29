#include "starfox/audio/starfox2_audio.hpp"

#include <spc.h>
#include <array>
#include <algorithm>
#include <stdexcept>
#include <string>

namespace starfox::audio {
namespace {
constexpr int frame_clocks = spc_clock_rate / 20;
constexpr int frame_samples = spc_sample_rate / 20 * 2;
// Wdc65816's opt-in source raster has 228 bus clocks per line, 262 lines
// per frame and 60 frames per second. This is deliberately shared with the
// adapter's logical raster rather than assuming a 20 Hz transfer boundary.
constexpr std::uint64_t cpu_clock_rate = 228U * 262U * 60U;
constexpr std::size_t aram_offset = 0x100;
void check(const char* operation, spc_err_t error) {
    if (error) throw std::runtime_error(std::string(operation) + ": " + error);
}
}

struct Starfox2Audio::Impl {
    enum class Upload { address_low, address_high, flag, token, data };
    SNES_SPC* core{spc_new()};
    SPC_Filter* filter{spc_filter_new()};
    std::array<std::uint8_t,65536> ram{};
    std::array<std::uint8_t,4> ports{0xaa,0xbb,0,0};
    std::array<std::int16_t,frame_samples> samples{};
    std::vector<std::int16_t> pending;
    Upload upload{Upload::address_low};
    bool uploading{true}, loaded{}, transfer{}, acknowledge{};
    std::uint16_t destination{},entry{};
    bool program_upload{};
    int clock{};
    unsigned silence_phase{};
    std::uint64_t cpu_cycle{}, clock_fraction{};

    Impl() {
        if (!core || !filter) {
            if (core) spc_delete(core);
            if (filter) spc_filter_delete(filter);
            throw std::runtime_error("Could not allocate SF2 SPC700");
        }
        ram.fill(0xff);
        spc_filter_clear(filter);
    }
    ~Impl() { spc_filter_delete(filter); spc_delete(core); }

    void flush_clock() {
        if (!loaded || clock == 0) return;
        spc_end_frame(core,clock);
        const auto count = spc_sample_count(core);
        if (count < 0 || count > static_cast<int>(samples.size()) || (count & 1))
            throw std::runtime_error("Invalid SF2 SPC output length");
        spc_filter_run(filter,samples.data(),count);
        pending.insert(pending.end(),samples.begin(),samples.begin()+count);
        clock = 0;
        samples.fill(0);
        spc_set_output(core,samples.data(),samples.size());
    }

    void advance(std::uint64_t clocks) {
        if (!loaded) {
            const auto total = clocks + silence_phase;
            pending.insert(pending.end(),(total / spc_clocks_per_sample) * 2,0);
            silence_phase = static_cast<unsigned>(total % spc_clocks_per_sample);
            return;
        }
        while (clocks) {
            const auto step = std::min<std::uint64_t>(clocks,frame_clocks-clock);
            clock += static_cast<int>(step);
            clocks -= step;
            if (clock == frame_clocks) flush_clock();
        }
    }

    void synchronize(std::uint64_t cycle) {
        if (cycle < cpu_cycle)
            throw std::runtime_error("SF2 audio source clock moved backwards");
        const auto delta = cycle-cpu_cycle;
        // Split whole seconds from the fraction so a long source session
        // cannot overflow the rational clock conversion.
        const auto fraction = (delta % cpu_clock_rate) * spc_clock_rate + clock_fraction;
        advance((delta / cpu_clock_rate) * spc_clock_rate + fraction / cpu_clock_rate);
        clock_fraction = fraction % cpu_clock_rate;
        cpu_cycle = cycle;
    }

    std::vector<std::int16_t> drain() {
        flush_clock();
        std::vector<std::int16_t> result;
        result.swap(pending);
        return result;
    }

    void begin_upload() {
        if (loaded) {
            flush_clock();
            std::array<std::uint8_t,spc_file_size> state{};
            spc_init_header(state.data());
            spc_save_spc(core,state.data());
            std::copy_n(state.begin()+aram_offset,ram.size(),ram.begin());
        }
        ports = {0xaa,0xbb,0,0};
        uploading = true;
        loaded = false;
        acknowledge = false;
        program_upload = false;
        upload = Upload::address_low;
    }

    void start_driver() {
        // Score entry and the final encounter both request $0800 after
        // uploading data above the resident $0400 program. Preserve its
        // entry unless the transfer installed a replacement driver.
        if(destination==0x0800 && entry==0x0400 && !program_upload)destination=entry;
        entry=destination;
        std::array<std::uint8_t,spc_file_size> state{};
        spc_init_header(state.data());
        state[0x25] = static_cast<std::uint8_t>(destination);
        state[0x26] = static_cast<std::uint8_t>(destination >> 8);
        state[0x2a] = 0x02;
        state[0x2b] = 0xef;
        std::copy(ram.begin(),ram.end(),state.begin()+aram_offset);
        std::fill_n(state.begin()+aram_offset+0xf0,16,0);
        state[0x10100+0x6c] = 0xe0;
        check("SF2 SPC load",spc_load_spc(core,state.data(),state.size()));
        loaded = true;
        uploading = false;
        acknowledge = true;
        clock = 0;
        samples.fill(0);
        spc_filter_clear(filter);
        spc_set_output(core,samples.data(),samples.size());
    }

    std::uint8_t read(std::uint8_t port) {
        if (uploading) return ports[port];
        // The IPL acknowledges the execute token before the new driver owns
        // its output ports. Subsequent readiness polls run the actual driver.
        if (acknowledge && port == 0) {
            acknowledge = false;
            return ports[0];
        }
        if (!loaded) return 0;
        return static_cast<std::uint8_t>(spc_read_port(core,clock,port));
    }

    void write(std::uint8_t port, std::uint8_t value) {
        if (!uploading && port == 0 && value == 0x0f) {
            begin_upload();
            return;
        }
        if (!uploading) {
            spc_write_port(core,clock,port,value);
            return;
        }
        ports[port] = value;
        switch (upload) {
        case Upload::address_low:
            if (port == 2) { destination = value; upload = Upload::address_high; }
            break;
        case Upload::address_high:
            if (port == 3) { destination |= std::uint16_t(value) << 8; upload = Upload::flag; }
            else if (port == 2) destination = value;
            break;
        case Upload::flag:
            if (port == 1) { transfer = value != 0; upload = Upload::token; }
            else if (port == 2) { destination = value; upload = Upload::address_high; }
            break;
        case Upload::token:
            if (port == 0) {
                if (transfer) {
                    program_upload |= destination>=0x0400 && destination<=0x0800;
                    upload = Upload::data;
                }
                else start_driver();
            }
            break;
        case Upload::data:
            if (port == 1) ram[destination++] = value;
            else if (port == 2) { destination = value; upload = Upload::address_high; }
            break;
        }
    }

    static std::uint8_t bus_read(void* context,std::uint8_t port) {
        return static_cast<Impl*>(context)->read(port);
    }
    static void bus_write(void* context,std::uint8_t port,std::uint8_t value) {
        static_cast<Impl*>(context)->write(port,value);
    }
    static void bus_synchronize(void* context,std::uint64_t cycle) {
        static_cast<Impl*>(context)->synchronize(cycle);
    }
};

Starfox2Audio::Starfox2Audio() : impl_(std::make_unique<Impl>()) {}
Starfox2Audio::~Starfox2Audio() = default;
simulation::Wdc65816ApuBus Starfox2Audio::bus() noexcept {
    return {impl_.get(),Impl::bus_read,Impl::bus_write,Impl::bus_synchronize};
}
bool Starfox2Audio::driver_loaded() const noexcept { return impl_->loaded; }
std::vector<std::int16_t> Starfox2Audio::finish_at_cpu_cycle(std::uint64_t cycle) {
    impl_->synchronize(cycle);
    return impl_->drain();
}
std::vector<std::int16_t> Starfox2Audio::finish_frame() {
    impl_->advance(frame_clocks);
    return impl_->drain();
}
} // namespace starfox::audio
