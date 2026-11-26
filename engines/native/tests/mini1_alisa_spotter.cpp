#include "../native/mini1_alisa_spotter.hpp"
#include <iostream>

int main(){
    try{
        station_wake::AlisaSpotter spotter;
        std::array<std::int16_t,320> silence{};
        for(unsigned count=0;count<100;++count)
            if(spotter.feed(silence))throw std::runtime_error("alisa_spotter_false_silence_wake");
        std::cout<<"alisa_spotter_ready frames="<<spotter.frames()<<" events="<<spotter.events()<<'\n';
    }catch(const std::exception &error){
        std::cerr<<error.what()<<'\n';return 1;
    }
}
