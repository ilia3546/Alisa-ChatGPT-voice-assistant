#pragma once
#include <fstream>
#include <string>

namespace station_wake {
inline bool mini1_microphone_enabled(){
    std::ifstream gpio("/sys/class/gpio/gpio414/value");
    std::string value;
    return std::getline(gpio,value)&&value=="1";
}
}
