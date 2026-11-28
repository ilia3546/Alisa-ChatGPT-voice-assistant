#include "effects.hpp"
#include <cassert>
#include <chrono>
#include <iostream>

int main(){
    auto folder=std::filesystem::temp_directory_path()/
        ("alisa-cue-pcm-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directory(folder);
    auto path=folder/"cue.pcm";
    auto write=[&](const std::vector<short> &samples){
        std::ofstream output(path,std::ios::binary);
        output.write(reinterpret_cast<const char *>(samples.data()),samples.size()*sizeof(short));
    };
    assert(read_cue_pcm({}).empty());
    assert(read_cue_pcm(path).empty());
    write({});assert(read_cue_pcm(path).empty());
    for(int bytes:{1,2,3,5,6,7}){
        {std::ofstream output(path,std::ios::binary);output<<std::string(bytes,'x');}
        assert(read_cue_pcm(path).empty());
    }
    write({123,-456});
    auto rounded=read_cue_pcm(path);
    assert(rounded.size()==1920&&rounded[0]==123&&rounded[1]==-456);
    assert(std::all_of(rounded.begin()+2,rounded.end(),[](short value){return value==0;}));
    std::vector<short> block(1920,321);
    write(block);assert(read_cue_pcm(path)==block);
    block.insert(block.end(),{789,-987});write(block);
    rounded=read_cue_pcm(path);
    assert(rounded.size()==3840&&std::equal(block.begin(),block.end(),rounded.begin()));
    assert(std::all_of(rounded.begin()+block.size(),rounded.end(),[](short value){return value==0;}));
    std::vector<short> maximum(48000*2*2,432);
    write(maximum);assert(read_cue_pcm(path)==maximum);
    maximum.insert(maximum.end(),{1,2});write(maximum);assert(read_cue_pcm(path).empty());
    std::filesystem::remove_all(folder);
    std::cout<<"PCM cue loading, alignment, two-second limit and zero padding: passed\n";
}
