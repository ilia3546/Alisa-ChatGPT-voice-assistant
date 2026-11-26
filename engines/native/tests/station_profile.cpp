#include "station_profile.hpp"
#include <cassert>
#include <iostream>
#include <unistd.h>

int main(){
    using station_wake::StationProfile;
    int reads=0;
    auto absent=[&]{++reads;return std::string();};
    StationProfile mini1("mini1"),lite1("lite1"),unknown("lite2");
    assert(mini1.supports_split_wake()&&mini1.is_mini1());
    assert(!mini1.microphone_enabled(absent)&&reads==1);
    assert(mini1.microphone_enabled([]{return std::string("1");}));
    for(auto value:{"0","","unknown"})
        assert(!mini1.microphone_enabled([&]{return std::string(value);}));
    reads=0;
    assert(lite1.supports_split_wake()&&!lite1.is_mini1());
    assert(lite1.requires_native_focus()&&!mini1.requires_native_focus());
    assert(lite1.microphone_enabled(absent)&&reads==0);
    assert(!unknown.supports_split_wake());
    assert(!unknown.microphone_enabled(absent)&&reads==0);
    char directory[]="/tmp/alisa-profile-test-XXXXXX";assert(mkdtemp(directory));
    const std::filesystem::path base=directory;
    std::ofstream(base/"alisa-wake-enabled")<<"enabled\n";
    for(const auto &name:{"mini1","lite1","unknown"}){
        std::ofstream(base/"station-model")<<name<<'\n';
        auto profile=StationProfile::load(base/"station-model");
        assert(profile.wake_word(base)==(std::string(name)=="unknown"?"":"alisa"));
    }
    std::filesystem::remove(base/"alisa-wake-enabled");
    std::ofstream(base/"jarvis-enabled")<<"enabled\n";
    assert(lite1.wake_word(base).empty()&&mini1.wake_word(base)=="jarvis");
    std::filesystem::remove_all(base);
    std::cout<<"station microphone policy: passed\n";
}
