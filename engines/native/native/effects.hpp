#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <cstdlib>
#include <vector>

inline std::vector<short> read_cue_pcm(const std::filesystem::path &path){
    if(path.empty())return {};
    constexpr size_t samples_per_block=960*2;
    std::ifstream input(path,std::ios::binary|std::ios::ate);
    const std::streamoff bytes=input.tellg();
    if(bytes<=0||bytes>48000*2*2*2||bytes%(2*sizeof(short))!=0)return {};
    size_t sample_count=static_cast<size_t>(bytes)/sizeof(short);
    std::vector<short> samples((sample_count+samples_per_block-1)/samples_per_block*samples_per_block);
    if(!input.seekg(0).read(reinterpret_cast<char *>(samples.data()),bytes))return {};
    return samples;
}

inline std::string rgb_indicator_frame(const std::array<int,9> &values){
    std::ostringstream command;
    command<<"F";
    for(int value:values)command<<' '<<value;
    command<<'\n';
    return command.str();
}

template<std::size_t Zones,int Duration> inline std::vector<std::string> warm_animation_frames(std::istream &input,bool speaking){
    std::string line;
    if(!std::getline(input,line)||line!="loop")return {};
    std::vector<std::string> frames;
    while(std::getline(input,line)){
        if(frames.size()==128)return {};
        std::istringstream frame(line);
        std::array<unsigned int,Zones> pixels{};
        for(auto &pixel:pixels){
            std::string rgb;
            if(!(frame>>rgb)||rgb.size()!=6)return {};
            auto end=rgb.data()+rgb.size();
            auto parsed=std::from_chars(rgb.data(),end,pixel,16);
            if(parsed.ec!=std::errc{}||parsed.ptr!=end)return {};
        }
        int duration=0;
        if(!(frame>>duration)||duration!=Duration||(frame>>line))return {};
        std::ostringstream command;
        command<<(Zones==6?"P":"F");
        for(unsigned int pixel:pixels){
            int green=(pixel>>8)&255,blue=pixel&255;
            int light=std::max({static_cast<int>(pixel>>16),green,blue});
            int red=(light*(speaking?70:45)+50)/100;
            int green_percent=(speaking?12:29)+std::max(0,green-blue)*(speaking?60:38)/255;
            command<<' '<<red<<' '<<(red*green_percent+50)/100<<" 0";
        }
        command<<'\n';
        frames.push_back(command.str());
    }
    return frames;
}

inline std::vector<std::string> mini1_animation_frames(std::istream &input,bool speaking){
    return warm_animation_frames<6,20>(input,speaking);
}
inline std::vector<std::string> lite1_animation_frames(std::istream &input,bool speaking){
    return warm_animation_frames<3,40>(input,speaking);
}

inline std::array<int,9> rainbow_frame(double seconds){
    constexpr double pi=3.141592653589793;
    double peak=136+24*std::sin(pi*seconds),phase=std::fmod(seconds,6.0)/6.0;
    std::array<int,9> result{};
    for(int zone=0;zone<3;++zone){
        double hue=std::fmod(phase+zone/3.0,1.0)*6;
        int sector=static_cast<int>(hue);double x=1-std::abs(std::fmod(hue,2.0)-1);
        const double colors[6][3]={{1,x,0},{x,1,0},{0,1,x},{0,x,1},{x,0,1},{1,0,x}};
        for(int color=0;color<3;++color)result[zone*3+color]=std::lround(colors[sector%6][color]*peak);
    }return result;
}
inline bool valid_indicator_style(const std::string &style){
    for(const char *name:{"rainbow","red","blue","green","purple","white","off",
            "pulse-red","pulse-blue","pulse-green","pulse-purple","pulse-white"})
        if(style==name)return true;
    return false;
}
inline std::string indicator_environment_style(){
    const char *value=std::getenv("ALISA_LED_STYLE");
    return value&&valid_indicator_style(value)?value:"rainbow";
}
inline std::string indicator_frame(bool speaking,double seconds,const std::string &style=indicator_environment_style()){
    auto values=speaking?rainbow_frame(seconds):std::array<int,9>{};
    if(speaking&&style!="rainbow"){
        values={};std::string name(style);bool pulse=name.rfind("pulse-",0)==0;
        if(pulse)name=name.substr(6);
        int color[3]{};
        if(name=="red")color[0]=160;else if(name=="green")color[1]=160;
        else if(name=="blue")color[2]=160;else if(name=="purple")color[0]=color[2]=120;
        else if(name=="white")color[0]=color[1]=color[2]=100;
        if(name!="off")for(int zone=0;zone<3;++zone)for(int k=0;k<3;++k)
            values[zone*3+k]=std::lround(color[k]*(pulse?0.75+0.25*std::sin(3.141592653589793*seconds):1.0));
    }
    return rgb_indicator_frame(values);
}
inline void mode_cue_block(bool opening,int block,short *samples){
    constexpr double pi=3.141592653589793;
    double hz=(block<5)==opening?587:880;
    for(int i=0;i<960;++i){
        double t=(block%5*960+i)/48000.0;
        double envelope=std::clamp(std::min(t/.008,(.1-t)/.015),0.0,1.0);
        short value=static_cast<short>(2600*envelope*std::sin(2*pi*hz*t));
        samples[i*2]=samples[i*2+1]=value;
    }
}
inline bool voice_failure_feedback(const std::string &reason,bool normal_hangup){
    return !normal_hangup&&!reason.empty()&&reason!="call_cancelled"&&reason!="https_transport_42";
}
inline void error_cue_block(int block,short *samples){
    constexpr double pi=3.141592653589793;
    double hz=block<6?440:294;
    for(int i=0;i<960;++i){
        double t=(block%6*960+i)/48000.0;
        double envelope=std::clamp(std::min(t/.008,(.12-t)/.02),0.0,1.0);
        short value=static_cast<short>(2200*envelope*std::sin(2*pi*hz*t));
        samples[i*2]=samples[i*2+1]=value;
    }
}
