#pragma once
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <vector>
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace station_wake {
using Bytes=std::string_view;
constexpr std::size_t max_frame_bytes=10*1024*1024;

struct Field {
    unsigned number=0,type=0;
    std::uint64_t integer=0;
    Bytes bytes;
};

inline std::uint64_t varint(Bytes &input){
    std::uint64_t value=0;
    for(unsigned shift=0;shift<70;shift+=7){
        if(input.empty())throw std::runtime_error("station_ipc_invalid_varint");
        unsigned byte=static_cast<unsigned char>(input.front());input.remove_prefix(1);
        if(shift==63&&byte>1)throw std::runtime_error("station_ipc_invalid_varint");
        value|=std::uint64_t(byte&127)<<shift;
        if(!(byte&128))return value;
    }
    throw std::runtime_error("station_ipc_invalid_varint");
}

template<class Visit> void fields(Bytes input,Visit visit){
    while(!input.empty()){
        auto tag=varint(input);
        if(!(tag>>3)||(tag>>3)>0x1fffffff)throw std::runtime_error("station_ipc_invalid_field");
        Field field;field.number=static_cast<unsigned>(tag>>3);field.type=tag&7;
        std::size_t length=0;
        switch(field.type){
            case 0:field.integer=varint(input);break;
            case 1:length=8;break;
            case 2:{auto count=varint(input);
                if(count>input.size())throw std::runtime_error("station_ipc_invalid_length");
                length=static_cast<std::size_t>(count);break;}
            case 5:length=4;break;
            default:throw std::runtime_error("station_ipc_invalid_wire_type");
        }
        if(length>input.size())throw std::runtime_error("station_ipc_invalid_length");
        field.bytes=input.substr(0,length);input.remove_prefix(length);visit(field);
    }
}

inline void require(const Field &field,unsigned type,bool &seen){
    if(seen||field.type!=type)throw std::runtime_error("station_ipc_duplicate_or_type");
    seen=true;
}

struct Envelope {std::uint64_t kind=0;Bytes payload;};

inline Envelope decode_envelope(Bytes body){
    Envelope envelope;bool kind=false,payload=false;
    fields(body,[&](const Field &field){
        if(field.number==252){require(field,2,payload);envelope.payload=field.bytes;}
        if(field.number==253){require(field,0,kind);envelope.kind=field.integer;}
    });
    if(!kind||!payload)throw std::runtime_error("station_ipc_missing_envelope");
    return envelope;
}

enum class StockState {unknown,idle,listening,speaking,busy,shazam,none};
struct NativeEvent {StockState state=StockState::unknown;bool state_changed=false,activation=false;};

inline StockState decode_state(Bytes data){
    StockState state=StockState::unknown;bool seen=false;
    fields(data,[&](const Field &field){
        if(field.number!=1)return;
        require(field,0,seen);
        switch(field.integer){
            case 0:state=StockState::idle;break;
            case 1:state=StockState::listening;break;
            case 2:state=StockState::speaking;break;
            case 3:state=StockState::busy;break;
            case 5:state=StockState::shazam;break;
            case 6:state=StockState::none;break;
        }
    });
    return state;
}

inline NativeEvent decode_native(const Envelope &envelope){
    if(envelope.kind==3)return {decode_state(envelope.payload),true,false};
    if(envelope.kind!=210)return {};
    Bytes capability,alice,activation;bool have_capability=false,have_alice=false,have_activation=false;
    fields(envelope.payload,[&](const Field &field){
        switch(field.number){
            case 7:require(field,2,have_capability);capability=field.bytes;break;
            case 18:require(field,2,have_alice);alice=field.bytes;break;
            case 15:require(field,2,have_activation);activation=field.bytes;break;
        }
    });
    bool is_alice=capability=="AliceCapability";
    if(!is_alice&&capability!="ActivationSpotterCapability")return {};
    if((is_alice&&!have_alice)||(!is_alice&&!have_activation))
        throw std::runtime_error("station_ipc_missing_listener");
    Bytes state;std::uint64_t method=0;bool have_method=false,have_state=false,have_phrase=false;
    fields(is_alice?alice:activation,[&](const Field &field){
        if(field.number==1){require(field,0,have_method);method=field.integer;}
        if(is_alice&&field.number==2){require(field,2,have_state);state=field.bytes;}
        if(!is_alice&&field.number==3)require(field,2,have_phrase);
    });
    if(!have_method)throw std::runtime_error("station_ipc_missing_method");
    if(!is_alice)return {StockState::unknown,false,method==2};
    if(method!=0)return {};
    if(!have_state)throw std::runtime_error("station_ipc_missing_state");
    return {decode_state(state),true,false};
}

// The callback's view is valid only until the next Reader::read call.
template<class Consume> void decode_audio(const Envelope &envelope,Consume consume){
    if(envelope.kind!=158)return;
    fields(envelope.payload,[&](const Field &field){
        if(field.number!=1)return;
        bool channel=false;require(field,2,channel);
        Bytes name,pcm;std::uint64_t rate=0,format=0;
        bool have_name=false,have_pcm=false,have_rate=false,have_format=false;
        fields(field.bytes,[&](const Field &part){
            switch(part.number){
                case 2:require(part,2,have_name);name=part.bytes;break;
                case 3:require(part,2,have_pcm);pcm=part.bytes;break;
                case 7:require(part,0,have_rate);rate=part.integer;break;
                case 8:require(part,0,have_format);format=part.integer;break;
            }
        });
        if(!have_name)throw std::runtime_error("station_ipc_missing_channel");
        if(name!="vqe_0")return;
        if(!have_pcm||!have_rate||!have_format||rate!=16000||format!=1||pcm.size()%2)
            throw std::runtime_error("station_ipc_invalid_audio_format");
        consume(pcm);
    });
}

enum class Stream {audio,state};
enum class ReadStatus {message,timeout,disconnected};

class Reader {
    using Clock=std::chrono::steady_clock;
    int socket_fd=-1;
    std::array<char,4> header{};
    std::vector<char> body;
    std::size_t header_used=0,body_used=0;
    bool delivered=false,disconnected=false;

    bool wait(short events,Clock::time_point deadline){
        for(;;){
            auto left=std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
            if(left<=0)return false;
            pollfd descriptor{socket_fd,events,0};
            int result=poll(&descriptor,1,static_cast<int>(left));
            if(result<0&&errno==EINTR)continue;
            if(result<0||(descriptor.revents&POLLNVAL))throw std::runtime_error("station_ipc_poll_failed");
            return result>0;
        }
    }
    void subscribe(Clock::time_point deadline){
        static constexpr unsigned char request[]={9,0,0,0,0xe2,0x0f,2,0x0a,0,0xe8,0x0f,0x9f,1};
        std::size_t sent=0;
        while(sent<sizeof(request)){
            if(!wait(POLLOUT,deadline))throw std::runtime_error("station_ipc_subscribe_timeout");
            int flags=0;
#ifdef MSG_NOSIGNAL
            flags=MSG_NOSIGNAL;
#endif
            auto count=send(socket_fd,request+sent,sizeof(request)-sent,flags);
            if(count<0&&(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK))continue;
            if(count<=0)throw std::runtime_error("station_ipc_subscribe_failed");
            sent+=static_cast<std::size_t>(count);
        }
    }
public:
    explicit Reader(Stream stream){
        socket_fd=socket(AF_INET,SOCK_STREAM,0);
        if(socket_fd<0)throw std::runtime_error("station_ipc_socket_failed");
        try{
            if(fcntl(socket_fd,F_SETFD,FD_CLOEXEC)<0||fcntl(socket_fd,F_SETFL,O_NONBLOCK)<0)
                throw std::runtime_error("station_ipc_socket_flags_failed");
#ifdef SO_NOSIGPIPE
            int no_sigpipe=1;
            if(setsockopt(socket_fd,SOL_SOCKET,SO_NOSIGPIPE,&no_sigpipe,sizeof(no_sigpipe))<0)
                throw std::runtime_error("station_ipc_socket_flags_failed");
#endif
            sockaddr_in address{};address.sin_family=AF_INET;address.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
            address.sin_port=htons(stream==Stream::audio?9850:9875);
            auto deadline=Clock::now()+std::chrono::seconds(3);
            if(connect(socket_fd,reinterpret_cast<sockaddr *>(&address),sizeof(address))<0){
                if(errno!=EINPROGRESS||!wait(POLLOUT,deadline))throw std::runtime_error("station_ipc_connect_failed");
                int error=0;socklen_t length=sizeof(error);
                if(getsockopt(socket_fd,SOL_SOCKET,SO_ERROR,&error,&length)<0||error)
                    throw std::runtime_error("station_ipc_connect_failed");
            }
            if(stream==Stream::audio)subscribe(deadline);
        }catch(...){close(socket_fd);socket_fd=-1;throw;}
    }
    Reader(const Reader &)=delete;
    Reader &operator=(const Reader &)=delete;
    ~Reader(){if(socket_fd>=0)close(socket_fd);}

    // Timeouts retain partial frames. Disconnection stays terminal for this reader.
    ReadStatus read(Envelope &envelope,int timeout_ms=200){
        if(timeout_ms<1||timeout_ms>3000)throw std::runtime_error("station_ipc_invalid_timeout");
        if(disconnected)return ReadStatus::disconnected;
        if(delivered){header_used=body_used=0;body.clear();delivered=false;}
        auto deadline=Clock::now()+std::chrono::milliseconds(timeout_ms);
        for(;;){
            if(header_used==header.size()&&body.empty()){
                std::uint32_t length=0;
                for(unsigned index=0;index<4;++index)
                    length|=std::uint32_t(static_cast<unsigned char>(header[index]))<<(8*index);
                if(!length||length>max_frame_bytes)throw std::runtime_error("station_ipc_frame_limit");
                body.resize(length);
            }
            if(!body.empty()&&body_used==body.size()){
                envelope=decode_envelope(Bytes(body.data(),body.size()));delivered=true;
                return ReadStatus::message;
            }
            if(!wait(POLLIN,deadline))return ReadStatus::timeout;
            char *target=header_used<header.size()?header.data()+header_used:body.data()+body_used;
            std::size_t left=header_used<header.size()?header.size()-header_used:body.size()-body_used;
            auto count=recv(socket_fd,target,left,0);
            if(count<0&&(errno==EINTR||errno==EAGAIN||errno==EWOULDBLOCK))continue;
            if(count<=0){disconnected=true;return ReadStatus::disconnected;}
            if(header_used<header.size())header_used+=static_cast<std::size_t>(count);
            else body_used+=static_cast<std::size_t>(count);
        }
    }
};
}
