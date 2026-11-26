#pragma once
#include "children.hpp"
#include "mini1_alisa_spotter.hpp"
#include "mini1_mic.hpp"
#include "station_profile.hpp"
#include "station_wake_ipc.hpp"
#include <array>
#include <cstdio>

namespace station_wake {
inline int run_alisa_detector(){
    const auto profile=StationProfile::load("/data/opt/alisa-standalone/station-model");
    if(!profile.supports_split_wake())return 1;
    int flags=fcntl(STDIN_FILENO,F_GETFL);
    if(flags<0||fcntl(STDIN_FILENO,F_SETFL,flags|O_NONBLOCK)<0)return 1;
    Reader audio(Stream::audio);
    std::unique_ptr<AlisaSpotter> detector=std::make_unique<AlisaSpotter>();
    std::array<std::int16_t,320> frame{};
    std::size_t used=0;
    bool armed=false,ready=false,feeding=false;
    auto last_pcm=Clock::now();
    while(!stopping){
        char controls[64];
        auto count=read(STDIN_FILENO,controls,sizeof(controls));
        if(count==0)return 0;
        if(count<0&&errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=EINTR)return 1;
        for(ssize_t i=0;i<count;++i){
            if(controls[i]=='D')armed=false;
            if(controls[i]=='A')armed=true;
        }
        bool allowed=armed&&profile.microphone_enabled();
        if(!allowed&&feeding){
            detector.reset();
            used=0;
            feeding=false;
        }
        Envelope packet;
        auto result=audio.read(packet,120);
        if(result==ReadStatus::disconnected||Clock::now()-last_pcm>std::chrono::seconds(3))return 1;
        if(result!=ReadStatus::message)continue;
        decode_audio(packet,[&](Bytes pcm){
            if(pcm.empty())return;
            last_pcm=Clock::now();
            if(!ready){std::puts("ready");std::fflush(stdout);ready=true;}
            if(!allowed||!profile.microphone_enabled())return;
            if(!detector)detector=std::make_unique<AlisaSpotter>();
            feeding=true;
            while(!pcm.empty()&&armed){
                auto length=std::min(sizeof(frame)-used,pcm.size());
                std::memcpy(reinterpret_cast<char *>(frame.data())+used,pcm.data(),length);
                used+=length;
                pcm.remove_prefix(length);
                if(used!=sizeof(frame))continue;
                used=0;
                if(detector->feed(frame)&&profile.microphone_enabled()){
                    armed=false;
                    detector.reset();
                    feeding=false;
                    std::puts("detected");std::fflush(stdout);
                }
            }
        });
    }
    return 0;
}

class SplitWake {
    Child detector;
    std::mutex detector_mutex;
    std::vector<std::string> detector_command;
    std::thread stock_reader,detector_reader;
    std::atomic<bool> ending{false};
    std::atomic<bool> have_stock{false},have_detector{false};
    std::function<void(NativeEvent)> stock;
    std::function<void()> detected,failed;

    void watch_stock(){
        while(!ending&&!stopping){
            try{
                Reader connection(Stream::state);
                while(!ending&&!stopping){
                    Envelope packet;
                    auto result=connection.read(packet,200);
                    if(result==ReadStatus::disconnected)break;
                    if(result!=ReadStatus::message)continue;
                    auto event=decode_native(packet);
                    if(event.state_changed)have_stock=event.state!=StockState::unknown;
                    if(event.state_changed||event.activation)stock(event);
                }
            }catch(const std::exception &){}
            if(ending||stopping)break;
            have_stock=false;
            stock({StockState::unknown,true,false});
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        }
    }
    void watch_detector(){
        while(!ending&&!stopping){
            int fd=-1;
            try{
                std::lock_guard<std::mutex> lock(detector_mutex);
                if(ending||stopping)break;
                detector.start(detector_command,{});
                fd=fcntl(detector.output,F_DUPFD_CLOEXEC,3);
            }catch(const std::exception &){}
            if(fd>=0){
                FILE *stream=fdopen(fd,"r");
                if(stream){
                    char line[32];
                    while(!ending&&fgets(line,sizeof(line),stream)){
                        if(std::strcmp(line,"ready\n")==0)have_detector=true;
                        if(std::strcmp(line,"detected\n")==0&&!ending)detected();
                    }
                    fclose(stream);
                }else close(fd);
            }
            have_detector=false;
            if(!ending&&!stopping)failed();
            {
                std::lock_guard<std::mutex> lock(detector_mutex);
                detector.finish();
            }
            if(!ending&&!stopping)std::this_thread::sleep_for(std::chrono::milliseconds(400));
        }
    }
public:
    SplitWake(const std::vector<std::string> &command,std::function<void(NativeEvent)> stock_event,
              std::function<void()> wake_event,std::function<void()> unavailable):
        detector_command(command),stock(std::move(stock_event)),detected(std::move(wake_event)),failed(std::move(unavailable)){
        try{
            detector_reader=std::thread([this]{watch_detector();});
            stock_reader=std::thread([this]{watch_stock();});
        }catch(...){
            ending=true;
            {std::lock_guard<std::mutex> lock(detector_mutex);detector.finish();}
            if(detector_reader.joinable())detector_reader.join();
            throw;
        }
    }
    bool ready()const{return have_stock&&have_detector;}
    void arm(bool value){
        std::lock_guard<std::mutex> lock(detector_mutex);
        detector.send(value?"A":"D");
    }
    ~SplitWake(){
        ending=true;
        {std::lock_guard<std::mutex> lock(detector_mutex);detector.finish();}
        if(detector_reader.joinable())detector_reader.join();
        if(stock_reader.joinable())stock_reader.join();
    }
};
}
