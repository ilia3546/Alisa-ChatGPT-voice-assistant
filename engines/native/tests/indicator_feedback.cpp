#include "effects.hpp"
#include <cassert>
#include <iostream>

int main(){
    std::istringstream mini("loop\n00ff80 6b0fff 6b0fff 000000 ff0000 ffffff 20\n");
    assert(mini1_animation_frames(mini,false)==std::vector<std::string>{
        "P 115 54 0 115 33 0 115 33 0 0 0 0 115 33 0 115 33 0\n"});
    std::istringstream listening("loop\n00ff80 6b0fff 6b0fff 40\n01fc81 6a0ffd 6a0ffd 40\n");
    auto listen=lite1_animation_frames(listening,false);
    assert(listen==std::vector<std::string>({
        "F 115 54 0 115 33 0 115 33 0\n",
        "F 113 53 0 114 33 0 114 33 0\n"}));
    std::istringstream thinking("loop\n2d066a 34077d 05010d 40\n");
    auto think=lite1_animation_frames(thinking,false);
    assert(think==std::vector<std::string>{"F 48 14 0 56 16 0 6 2 0\n"});
    assert(think.front()!=listen.front());
    std::istringstream speaking("loop\n00ff80 6b0fff 6b0fff 40\n");
    auto speak=lite1_animation_frames(speaking,true);
    assert(speak==std::vector<std::string>{"F 179 73 0 179 21 0 179 21 0\n"});
    assert(speak.front()!=listen.front());
    for(const char *invalid:{"loop\n00ff80 6b0fff 6b0fff 20\n", "loop\n00ff80 6b0fff 40\n",
            "loop\n00ff80 6b0fff 6b0fff ff0000 40\n", "loop\nxxxxxx 6b0fff 6b0fff 40\n"}){
        std::istringstream input(invalid);assert(lite1_animation_frames(input,false).empty());
    }
    for(const char *error:{"webrtc_connect_timeout","voice_connection_failed","https_transport_7",
            "voice_server_internal_error","browser_verification_required"}){
        assert(voice_failure_feedback(error,false));
        assert(!voice_failure_feedback(error,true));
    }
    for(const char *cancel:{"","call_cancelled","https_transport_42"})
        assert(!voice_failure_feedback(cancel,false));
    int crossings[2]{};short previous=0;
    for(int block=0;block<12;++block){
        short error[1920],closing[1920];error_cue_block(block,error);mode_cue_block(false,block,closing);
        bool different=false;
        for(int frame=0;frame<960;++frame){
            auto sample=error[frame*2];
            assert(sample==error[frame*2+1]&&std::abs(sample)<=2200);
            if(previous<=0&&sample>0)++crossings[block/6];
            previous=sample;different|=sample!=closing[frame*2];
        }
        assert(different);
    }
    assert(crossings[0]>crossings[1]&&crossings[1]>20);
    std::cout<<"Mini 1 frames, Lite 1 phases, failure classification and descending error cue: passed\n";
}
