#pragma once
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace station_wake {
class StationProfile {
    enum class Model { unknown, mini1, lite1 };
    Model model=Model::unknown;
public:
    explicit StationProfile(const std::string &name){
        if(name=="mini1")model=Model::mini1;
        else if(name=="lite1")model=Model::lite1;
    }
    static StationProfile load(const std::filesystem::path &file){
        std::ifstream input(file);std::string name;
        if(std::getline(input,name))return StationProfile(name);
        const char *legacy=std::getenv("ALISA_MINI1");
        return StationProfile(legacy&&std::string(legacy)=="1"?"mini1":"");
    }
    const char *name()const{
        switch(model){case Model::mini1:return "mini1";case Model::lite1:return "lite1";default:return "unknown";}
    }
    bool is_mini1()const{return model==Model::mini1;}
    bool requires_native_focus()const{return model==Model::lite1;}
    bool supports_split_wake()const{return model!=Model::unknown;}
    template<class ReadGpio> bool microphone_enabled(ReadGpio read_gpio)const{
        switch(model){
            case Model::mini1:return read_gpio()=="1";
            case Model::lite1:return true;
            default:return false;
        }
    }
    bool microphone_enabled()const{
        return microphone_enabled([]{
            std::ifstream input("/sys/class/gpio/gpio414/value");std::string value;
            return std::getline(input,value)?value:std::string();
        });
    }
    std::string wake_word(const std::filesystem::path &base)const{
        if(!supports_split_wake())return {};
        const char *configured=std::getenv("ALISA_WAKE_WORD");
        const char *legacy=std::getenv("ALISA_MINI1_WAKE_WORD");
        if(std::filesystem::is_regular_file(base/"alisa-wake-enabled")||
           (configured&&std::string(configured)=="alisa")||
           (legacy&&std::string(legacy)=="alisa"))return "alisa";
        if(is_mini1()&&std::filesystem::is_regular_file(base/"jarvis-enabled"))return "jarvis";
        return {};
    }
};
}
