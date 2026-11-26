#pragma once
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace station_wake {

class AlisaSpotter {
    static constexpr const char *model="/system/vendor/quasar/spotter_models/activation/alisa";
    void *iconv=nullptr,*tflite=nullptr,*library=nullptr,*configuration=nullptr,*detector=nullptr;
    void (*free_error)(void **)=nullptr;
    void *(*read_configuration)(const char *,void **)=nullptr;
    std::uint32_t (*sample_rate)(const void *,void **)=nullptr;
    void *(*create)(const void *,std::uint32_t,std::uint32_t,void **)=nullptr;
    void (*submit)(void *,const void *,std::size_t,void **)=nullptr;
    std::int32_t (*next_event)(void *,void **)=nullptr;
    std::int32_t (*phrase_id)(void *,void **)=nullptr;
    const char *(*phrase)(void *,void **)=nullptr;
    void (*destroy)(void *,void **)=nullptr;
    void (*free_configuration)(void *,void **)=nullptr;
    std::string directory;
    std::uint64_t frame_count=0,event_count=0;

    template<class T> T symbol(const char *name){
        void *address=dlsym(library,name);
        if(!address)throw std::runtime_error("alisa_spotter_symbol_missing");
        return reinterpret_cast<T>(address);
    }
    void checked(void *error,const char *operation){
        if(!error)return;
        free_error(&error);
        throw std::runtime_error(operation);
    }
    static void replace_flag(std::string &flags,const char *name){
        std::string original=std::string(name)+" true\n";
        auto position=flags.find(original);
        if(position==std::string::npos||(position&&flags[position-1]!='\n')||
           flags.find(original,position+original.size())!=std::string::npos)
            throw std::runtime_error("alisa_spotter_flags_unexpected");
        flags.replace(position,original.size(),std::string(name)+" false\n");
    }
    void prepare_model(){
        std::ifstream input(std::string(model)+"/flags.txt",std::ios::binary);
        if(!input)throw std::runtime_error("alisa_spotter_flags_unavailable");
        std::string flags;
        std::array<char,4096> chunk{};
        while(input){
            input.read(chunk.data(),chunk.size());
            flags.append(chunk.data(),static_cast<std::size_t>(input.gcount()));
            if(flags.size()>65536)throw std::runtime_error("alisa_spotter_flags_unexpected");
        }
        if(!input.eof())throw std::runtime_error("alisa_spotter_flags_unavailable");
        replace_flag(flags,"freq-filter-enabled");
        replace_flag(flags,"use-tts-blocker");
        char temporary[]="/tmp/alisa-local-model-XXXXXX";
        if(!mkdtemp(temporary))throw std::runtime_error("alisa_spotter_overlay_failed");
        directory=temporary;
        for(const char *name:{"acoustic_model.nnet","words.txt","lda.mat"}){
            std::string source=std::string(model)+"/"+name;
            struct stat metadata{};
            if(stat(source.c_str(),&metadata)||!S_ISREG(metadata.st_mode)||
               access(source.c_str(),R_OK)||symlink(source.c_str(),(directory+"/"+name).c_str()))
                throw std::runtime_error("alisa_spotter_overlay_failed");
        }
        int file=open((directory+"/flags.txt").c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
        if(file<0)throw std::runtime_error("alisa_spotter_overlay_failed");
        std::size_t offset=0;
        while(offset<flags.size()){
            ssize_t count=write(file,flags.data()+offset,flags.size()-offset);
            if(count<0&&errno==EINTR)continue;
            if(count<=0){close(file);throw std::runtime_error("alisa_spotter_overlay_failed");}
            offset+=static_cast<std::size_t>(count);
        }
        if(close(file))throw std::runtime_error("alisa_spotter_overlay_failed");
    }
    void cleanup() noexcept {
        void *error=nullptr;
        if(detector&&destroy){destroy(detector,&error);if(error&&free_error)free_error(&error);}
        detector=nullptr;error=nullptr;
        if(configuration&&free_configuration){free_configuration(configuration,&error);if(error&&free_error)free_error(&error);}
        configuration=nullptr;
        if(library)dlclose(library);
        if(tflite)dlclose(tflite);
        if(iconv)dlclose(iconv);
        library=tflite=iconv=nullptr;
        if(!directory.empty()){
            for(const char *name:{"flags.txt","acoustic_model.nnet","words.txt","lda.mat"})
                unlink((directory+"/"+name).c_str());
            rmdir(directory.c_str());directory.clear();
        }
    }
public:
    AlisaSpotter(){
        try{
            prepare_model();
            iconv=dlopen("/system/vendor/quasar/libs/libiconv.so",RTLD_NOW|RTLD_GLOBAL);
            tflite=dlopen("/system/vendor/quasar/libs/libtflite.so",RTLD_NOW|RTLD_GLOBAL);
            library=dlopen("/system/vendor/quasar/libs/libyandex_evil.so",RTLD_NOW|RTLD_LOCAL);
            if(!iconv||!tflite||!library)throw std::runtime_error("alisa_spotter_library_unavailable");
            free_error=symbol<decltype(free_error)>("spotter_error_free");
            read_configuration=symbol<decltype(read_configuration)>("spotter_conf_read");
            sample_rate=symbol<decltype(sample_rate)>("spotter_conf_native_sample_rate");
            create=symbol<decltype(create)>("spotter_create");
            submit=symbol<decltype(submit)>("spotter_submit_raw_data");
            next_event=symbol<decltype(next_event)>("spotter_get_next_event");
            phrase_id=symbol<decltype(phrase_id)>("spotter_get_current_phrase_id");
            phrase=symbol<decltype(phrase)>("spotter_get_current_phrase");
            destroy=symbol<decltype(destroy)>("spotter_destroy");
            free_configuration=symbol<decltype(free_configuration)>("spotter_conf_free");
            void *error=nullptr;
            configuration=read_configuration(directory.c_str(),&error);
            checked(error,"alisa_spotter_configuration_failed");
            if(!configuration)throw std::runtime_error("alisa_spotter_configuration_failed");
            error=nullptr;auto rate=sample_rate(configuration,&error);
            checked(error,"alisa_spotter_rate_failed");
            if(rate!=16000)throw std::runtime_error("alisa_spotter_rate_failed");
            error=nullptr;detector=create(configuration,rate,0,&error);
            checked(error,"alisa_spotter_create_failed");
            if(!detector)throw std::runtime_error("alisa_spotter_create_failed");
        }catch(...){cleanup();throw;}
    }
    AlisaSpotter(const AlisaSpotter &)=delete;
    AlisaSpotter &operator=(const AlisaSpotter &)=delete;
    ~AlisaSpotter(){cleanup();}

    bool feed(const void *pcm,std::size_t bytes){
        if(!pcm||bytes!=640)throw std::runtime_error("alisa_spotter_frame_invalid");
        void *error=nullptr;submit(detector,pcm,bytes,&error);
        checked(error,"alisa_spotter_submit_failed");++frame_count;
        bool confirmed=false;
        for(unsigned count=0;count<64;++count){
            error=nullptr;auto event=next_event(detector,&error);
            checked(error,"alisa_spotter_event_failed");
            if(!event)return confirmed;
            ++event_count;
            if(event!=2&&event!=5)continue;
            error=nullptr;auto id=phrase_id(detector,&error);
            checked(error,"alisa_spotter_phrase_failed");
            error=nullptr;const char *text=phrase(detector,&error);
            checked(error,"alisa_spotter_phrase_failed");
            if(id==1&&text&&!std::strcmp(text,"алиса"))confirmed=true;
        }
        throw std::runtime_error("alisa_spotter_event_overflow");
    }
    bool feed(const std::array<std::int16_t,320> &frame){return feed(frame.data(),frame.size()*sizeof(frame[0]));}
    std::uint64_t frames() const noexcept{return frame_count;}
    std::uint64_t events() const noexcept{return event_count;}
};

}
