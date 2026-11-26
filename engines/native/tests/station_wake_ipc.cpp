#include "station_wake_ipc.hpp"
#include <cassert>
#include <iostream>
#include <string>
#include <thread>

using namespace station_wake;

std::string number(std::uint64_t value){
    std::string result;
    do{unsigned byte=value&127;value>>=7;result+=static_cast<char>(byte|(value?128:0));}while(value);
    return result;
}
std::string integer(unsigned field,std::uint64_t value){return number(field*8)+number(value);}
std::string bytes(unsigned field,const std::string &value){return number(field*8+2)+number(value.size())+value;}
std::string envelope(unsigned kind,const std::string &payload){return bytes(252,payload)+integer(253,kind);}

template<class Run> void rejected(Run run){
    bool failed=false;try{run();}catch(const std::runtime_error &){failed=true;}assert(failed);
}

void tests(){
    auto message=envelope(3,integer(1,0));
    auto event=decode_native(decode_envelope(message));
    assert(event.state_changed&&event.state==StockState::idle&&!event.activation);
    for(unsigned state:{1,2,3,5,6,9}){
        message=envelope(3,integer(1,state));event=decode_native(decode_envelope(message));
        assert(event.state_changed&&event.state!=StockState::idle);
    }
    message=envelope(3,"");assert(decode_native(decode_envelope(message)).state==StockState::unknown);
    message=envelope(210,bytes(7,"AliceCapability")+bytes(18,integer(1,0)+bytes(2,integer(1,2))));
    event=decode_native(decode_envelope(message));assert(event.state_changed&&event.state==StockState::speaking);
    message=envelope(210,bytes(7,"ActivationSpotterCapability")+bytes(15,integer(1,2)+bytes(3,"do not expose")));
    event=decode_native(decode_envelope(message));assert(event.activation&&!event.state_changed);
    message=envelope(210,bytes(7,"OtherCapability"));
    event=decode_native(decode_envelope(message));assert(!event.activation&&!event.state_changed);
    message=envelope(210,bytes(7,"AudioFilePlayerCapability")+bytes(17,integer(1,1)));
    event=decode_native(decode_envelope(message));assert(!event.activation&&!event.state_changed);

    auto audio=[&](const std::string &name,unsigned rate,unsigned format,const std::string &pcm){
        return envelope(158,bytes(1,bytes(2,name)+bytes(3,pcm)+integer(7,rate)+integer(8,format)));
    };
    unsigned calls=0;std::size_t size=0;
    auto consume=[&](Bytes pcm){++calls;size+=pcm.size();};
    message=audio("vqe_0",16000,1,std::string(640,'\0'));decode_audio(decode_envelope(message),consume);
    assert(calls==1&&size==640);
    message=audio("raw_mic",48000,7,std::string(3,'x'));decode_audio(decode_envelope(message),consume);
    assert(calls==1);
    for(auto bad: {audio("vqe_0",48000,1,"xx"),audio("vqe_0",16000,2,"xx"),audio("vqe_0",16000,1,"x")})
        rejected([&]{decode_audio(decode_envelope(bad),consume);});
    rejected([&]{decode_envelope(integer(253,3));});
    rejected([&]{decode_envelope(bytes(252,"")+integer(253,3)+integer(253,3));});
    rejected([&]{decode_envelope(bytes(253,"bad")+bytes(252,""));});
    rejected([&]{decode_envelope(std::string(11,static_cast<char>(255)));});
    rejected([&]{decode_envelope(std::string("\xe2\x0f\x7f",3));});
    rejected([&]{decode_envelope(std::string("\x00",1));});
    message=envelope(210,bytes(7,"AliceCapability")+bytes(18,integer(1,0)));
    rejected([&]{decode_native(decode_envelope(message));});
    message=envelope(3,integer(1,0)+integer(1,1));
    rejected([&]{decode_native(decode_envelope(message));});
    message=envelope(158,bytes(1,bytes(2,"vqe_0")+bytes(2,"vqe_0")));
    rejected([&]{decode_audio(decode_envelope(message),consume);});
    assert(calls==1);
    std::cout<<"station IPC parsing and selected audio format: passed\n";
}

int probe(){
    Reader state(Stream::state),audio(Stream::audio);
    std::size_t pcm_bytes=0,audio_packets=0,state_changes=0,activations=0;
    StockState last=StockState::unknown;
    auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(5);
    while(std::chrono::steady_clock::now()<deadline){
        Envelope message;
        auto result=state.read(message,20);
        if(result==ReadStatus::disconnected)throw std::runtime_error("station_state_disconnected");
        if(result==ReadStatus::message){
            auto event=decode_native(message);activations+=event.activation;
            if(event.state_changed){++state_changes;last=event.state;}
        }
        result=audio.read(message,100);
        if(result==ReadStatus::disconnected)throw std::runtime_error("station_audio_disconnected");
        if(result==ReadStatus::message)decode_audio(message,[&](Bytes pcm){++audio_packets;pcm_bytes+=pcm.size();});
    }
    std::cout<<"state_changes="<<state_changes<<" state="<<static_cast<int>(last)
             <<" activations="<<activations<<" audio_packets="<<audio_packets<<" pcm_bytes="<<pcm_bytes<<"\n";
    return pcm_bytes&&state_changes?0:1;
}

void transport_test(){
    int server=socket(AF_INET,SOCK_STREAM,0);assert(server>=0);
    int reuse=1;assert(setsockopt(server,SOL_SOCKET,SO_REUSEADDR,&reuse,sizeof(reuse))==0);
    sockaddr_in address{};address.sin_family=AF_INET;
    address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);address.sin_port=htons(9850);
    assert(bind(server,reinterpret_cast<sockaddr *>(&address),sizeof(address))==0);
    assert(listen(server,1)==0);
    std::thread peer([&]{
        int fd=accept(server,nullptr,nullptr);assert(fd>=0);
        std::array<unsigned char,13> request{};std::size_t received=0;
        while(received<request.size()){
            auto count=recv(fd,request.data()+received,request.size()-received,0);
            assert(count>0);received+=static_cast<std::size_t>(count);
        }
        const std::array<unsigned char,13> expected{9,0,0,0,0xe2,0x0f,2,0x0a,0,0xe8,0x0f,0x9f,1};
        assert(request==expected);
        std::string body=envelope(3,integer(1,0)),frame;
        for(unsigned index=0;index<4;++index)frame+=static_cast<char>((body.size()>>(index*8))&255);
        frame+=body;
        assert(send(fd,frame.data(),2,0)==2);
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
        assert(send(fd,frame.data()+2,frame.size()-2,0)==static_cast<ssize_t>(frame.size()-2));
        close(fd);
    });
    Reader reader(Stream::audio);Envelope message;
    assert(reader.read(message,10)==ReadStatus::timeout);
    assert(reader.read(message,500)==ReadStatus::message);
    assert(decode_native(message).state==StockState::idle);
    assert(reader.read(message,100)==ReadStatus::disconnected);
    assert(reader.read(message,100)==ReadStatus::disconnected);
    peer.join();close(server);
    std::cout<<"station IPC subscription, partial frame timeout and disconnect: passed\n";
}

int main(int argc,char **argv){
    try{
        if(argc==2&&std::string_view(argv[1])=="--probe")return probe();
        if(argc==2&&std::string_view(argv[1])=="--transport-test"){transport_test();return 0;}
        if(argc!=1)return 2;
        tests();return 0;
    }catch(const std::exception &error){std::cerr<<error.what()<<"\n";return 1;}
}
