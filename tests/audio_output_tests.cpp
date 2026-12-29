#include "starfox/audio/output_processor.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using starfox::audio::OutputMode;
using starfox::audio::OutputOptions;
using starfox::audio::OutputProcessor;
using Samples=std::vector<std::int16_t>;
void require(bool condition,const char* message) {
    if(!condition)throw std::runtime_error(message);
}
Samples run(OutputProcessor& processor,std::span<const std::int16_t> input) {
    Samples output;processor.process(input,output);return output;
}
Samples input_noise(unsigned frames) {
    Samples input(frames*2U);std::uint32_t state=0x123f8971U;
    for(auto& value:input) {
        state^=state<<13U;state^=state>>17U;state^=state<<5U;
        value=std::int16_t(int(state&65535U)-32768);
    }
    return input;
}

void default_and_aliasing() {
    Samples input;input.reserve(131072);
    for(int value=-32768;value<=32767;++value) {
        input.push_back(std::int16_t(value));input.push_back(std::int16_t(-1-value));
    }
    OutputProcessor processor;
    require(run(processor,input)==input,"Default stereo changed a signed PCM value");
    Samples inplace=input;processor.process(inplace,inplace);
    require(inplace==input,"Default in-place output changed PCM");
    Samples partial{100,200,300,400,500,600,700,800};
    processor.process(std::span<const std::int16_t>(partial).subspan(2,4),partial);
    require(partial==Samples({300,400,500,600}),"Overlapping input was invalidated by output resizing");
}

void mono_width_gain_and_clipping() {
    const Samples input{1000,-500,-32768,32767,32767,32767,-32768,-32768,1,0,-1,0};
    OutputOptions options;options.mode=OutputMode::mono;options.stereo_width=150;
    OutputProcessor mono;mono.set_options(options);
    const auto output=run(mono,input);
    require(output.size()==input.size(),"Mono changed frame or channel count");
    for(std::size_t i=0;i<input.size();i+=2) {
        const auto average=std::int16_t((int(input[i])+int(input[i+1]))/2);
        require(output[i]==average && output[i+1]==average,"Mono is not the bounded L/R average");
    }
    OutputProcessor width;options={};options.stereo_width=150;width.set_options(options);
    require(run(width,Samples{20000,-20000,32767,-32768,12345,12345})
        ==Samples({30000,-30000,32767,-32768,12345,12345}),"Mid/side width or clipping changed");
    options.stereo_width=0;width.set_options(options);
    require(run(width,input)==output,"Zero width differs from mono averaging");
    options={};options.master_volume=25;width.set_options(options);
    require(run(width,Samples{20000,-20000,32767,-32768})==Samples({5000,-5000,8191,-8192}),
        "Master gain changed polarity or exceeded its percentage");
    options.master_volume=0;width.set_options(options);
    const auto muted=run(width,input);
    require(std::all_of(muted.begin(),muted.end(),[](auto value){return value==0;}),"Master mute leaked PCM");
    options.mode=static_cast<OutputMode>(255);options.master_volume=255;options.stereo_width=255;
    width.set_options(options);
    require(width.options().mode==OutputMode::stereo && width.options().master_volume==100
        && width.options().stereo_width==150,"Unsafe output options were not sanitized");
}

void surround_center_and_crossfeed() {
    OutputOptions options;options.mode=OutputMode::surround;
    Samples centered(1024);
    centered[0]=centered[1]=32767;centered[128]=centered[129]=-32768;
    OutputProcessor center;center.set_options(options);
    require(run(center,centered)==centered,"Headphone processing changed or inverted the centered signal");
    Samples left(1024),right(1024);left[0]=16000;right[1]=16000;
    OutputProcessor a,b;a.set_options(options);b.set_options(options);
    const auto l=run(a,left),r=run(b,right);
    require(l[0]==16000 && l[1]==0,"Headphone processing changed the direct impulse arrival");
    unsigned first_cross=512;bool positive_cross=false;
    for(unsigned frame=0;frame<512;++frame) {
        require(l[frame*2U]==r[frame*2U+1U] && l[frame*2U+1U]==r[frame*2U],
            "Left/right virtual speakers are not symmetric");
        if(l[frame*2U+1U]!=0) {
            first_cross=std::min(first_cross,frame);positive_cross|=l[frame*2U+1U]>0;
            require(std::abs(int(l[frame*2U+1U]))<3000,"Crossfeed exceeded its conservative level");
        }
    }
    require(first_cross==8 && positive_cross,"Opposite ear lacks the delayed same-polarity crossfeed");
    require(std::all_of(l.end()-128,l.end(),[](auto value){return value==0;}),"Headphone history left a silent-tail artifact");
    OutputProcessor faster(48000);faster.set_options(options);
    const auto high_rate=run(faster,left);unsigned high_cross=512;
    for(unsigned frame=0;frame<512;++frame)if(high_rate[frame*2U+1U]!=0){high_cross=frame;break;}
    require(high_cross==12,"Interaural delay did not follow sample rate");
}

void night_peak_and_release() {
    OutputOptions options;options.night_mode=true;
    OutputProcessor processor;processor.set_options(options);
    const auto peak=run(processor,Samples{30000,10000});
    require(peak==Samples({15750,5250}),"Night compression changed linked stereo balance or peak curve");
    Samples quiet(32000,1000);const auto recovery=run(processor,quiet);
    require(recovery[0]>500 && recovery[0]<1000 && recovery.back()>995 && recovery.back()<=1000,
        "Night gain did not release gradually toward unity");
    for(std::size_t i=2;i<recovery.size();i+=2)
        require(recovery[i]>=recovery[i-2],"Night release pumped under a constant quiet signal");
    options.mode=OutputMode::surround;options.stereo_width=150;processor.set_options(options);
    const auto loud=run(processor,input_noise(4096));
    require(std::all_of(loud.begin(),loud.end(),[](auto value){return std::abs(int(value))<=24000;}),
        "Night mode failed to bound widened stereo peaks");
    OutputProcessor extremes;extremes.set_options(options);
    const auto full_scale=run(extremes,Samples{32767,-32768,-32768,32767,32767,32767,-32768,-32768});
    require(std::all_of(full_scale.begin(),full_scale.end(),[](auto value){return std::abs(int(value))<=24000;}),
        "Night mode exceeded its ceiling on signed full-scale input");
    const auto silence=run(processor,Samples(32000));
    require(std::all_of(silence.end()-128,silence.end(),[](auto value){return value==0;}),
        "Night release generated a signal in a silent tail");
}

void surround_matrix_rear() {
    OutputOptions options;options.mode=OutputMode::surround;
    Samples impulse(1024);impulse[0]=12000;impulse[1]=-12000;
    OutputProcessor processor;processor.set_options(options);
    const auto rear=run(processor,impulse);
    require(rear[160]>500 && rear[161]>500,
        "Anti-phase matrix impulse lacks a delayed in-phase rear arrival");
    for(unsigned frame=0;frame<80;++frame)
        require(rear[frame*2U]+rear[frame*2U+1U]==0,"Matrix rear arrived before its configured delay");
    require(std::all_of(rear.end()-128,rear.end(),[](auto value){return value==0;}),
        "Matrix rear left an artifact in a silent tail");
    Samples tone(8192);
    for(unsigned frame=0;frame<4096;++frame) {
        const auto value=std::int16_t(12000.0*std::sin(2.0*3.14159265358979323846*250.0*frame/32000.0));
        tone[frame*2U]=value;tone[frame*2U+1U]=std::int16_t(-value);
    }
    processor.reset();const auto virtualized=run(processor,tone);
    double product=0.0,left_power=0.0,right_power=0.0;
    for(unsigned frame=512;frame<4096;++frame) {
        const double left=virtualized[frame*2U],right=virtualized[frame*2U+1U];
        product+=left*right;left_power+=left*left;right_power+=right*right;
    }
    require(product/std::sqrt(left_power*right_power)>0.3,
        "Steady anti-phase rear material remained an anti-correlated headphone image");
    OutputProcessor untouched;
    require(run(untouched,tone)==tone,"Default stereo automatically corrected authored phase");
}

void streaming_continuity_and_reset() {
    const auto input=input_noise(6000);
    for(auto mode:{OutputMode::stereo,OutputMode::mono,OutputMode::surround})for(bool night:{false,true}) {
        OutputOptions options;options.mode=mode;options.night_mode=night;options.stereo_width=137;options.master_volume=79;
        OutputProcessor whole,split;whole.configure(options,32000);split.configure(options,32000);
        const auto expected=run(whole,input);
        Samples actual,chunk;std::size_t position=0,step=0;
        constexpr std::array<std::size_t,6> chunks{1,7,41,512,19,113};
        while(position<input.size()) {
            const auto count=std::min(input.size()-position,chunks[step++%chunks.size()]*2U);
            split.configure(options,32000); // Repeating configuration must preserve history.
            split.process({},chunk);require(chunk.empty(),"An empty chunk generated samples");
            split.process(std::span<const std::int16_t>(input).subspan(position,count),chunk);
            require(chunk.size()==count,"Processing changed a chunk's frame count");
            actual.insert(actual.end(),chunk.begin(),chunk.end());position+=count;
        }
        require(actual==expected,"PCM depends on chunk boundaries");
        split.reset();OutputProcessor fresh;fresh.configure(options,32000);
        require(run(split,input)==run(fresh,input),"Reset retained a delay or compressor history");
        split.set_sample_rate(48000);OutputProcessor rate(48000);rate.set_options(options);
        require(split.sample_rate()==48000 && run(split,input)==run(rate,input),"Rate change retained stale DSP history");
        Samples inplace=input;OutputProcessor alias;alias.configure(options,32000);alias.process(inplace,inplace);
        require(inplace==expected,"Nondefault in-place PCM differs from separate output");
        split.set_options({});require(run(split,input)==input,"Returning to stereo defaults is not exact");
    }
    OutputProcessor invalid;Samples destination{12,34};bool rejected=false;
    try{invalid.process(std::array<std::int16_t,1>{5},destination);}catch(const std::invalid_argument&){rejected=true;}
    require(rejected && destination==Samples({12,34}),"Partial stereo frame changed destination before rejection");
    rejected=false;try{invalid.set_sample_rate(0);}catch(const std::invalid_argument&){rejected=true;}
    require(rejected && invalid.sample_rate()==32000,"Invalid sample rate changed the processor");
}
}

int main() try {
    default_and_aliasing();mono_width_gain_and_clipping();surround_center_and_crossfeed();
    surround_matrix_rear();night_peak_and_release();streaming_continuity_and_reset();
    std::cout<<"PCM output: exact stereo, mono, width, headphone crossfeed, night peaks and chunk continuity passed\n";
    return 0;
} catch(const std::exception& error) {
    std::cerr<<error.what()<<'\n';return 1;
}
