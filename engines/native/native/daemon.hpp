#pragma once
#include "voice_call.hpp"
#include "settings.hpp"
#include "children.hpp"
#include "split_wake.hpp"
#include "http_server.hpp"
#include <cmath>
#include <csignal>

inline std::string safe_error(const std::exception &exc){
    std::string value=exc.what();
    if(value.size()>80||value.find_first_not_of("abcdefghijklmnopqrstuvwxyz_0123456789")!=std::string::npos)return "native_client_failed";
    return value;
}

class VoiceDaemon {
    fs::path state,base;station_wake::StationProfile profile;Settings settings;bool test_mode;
    int chat_idle_seconds=0;
    std::unique_ptr<StationAgent> agent;
    std::unique_ptr<station_wake::SplitWake> split_wake;
    bool stock_idle=false,stock_interrupted=false,awaiting_voice_ready=false;
    static constexpr const char *wake_indicator_frame="F 154 154 0 154 154 0 154 154 0\n";
    std::string error_indicator_frame="F 154 0 0 154 0 0 154 0 0\n";
    std::string split_wake_word;
    std::vector<std::string> listening_frames,thinking_frames,speaking_frames;
    int animation_frame_ms=20;
    std::shared_ptr<VoiceCall> call;
    std::shared_ptr<Child> indicator;
    std::mutex mutex;std::condition_variable changed;
    std::deque<json> requests;std::thread worker,heartbeat;
    std::atomic<bool> ending{false};std::string phase="idle",error;
    std::string led_style=indicator_environment_style();
    std::atomic<bool> preparing_cancel{false};unsigned long generation=0;
    std::string external_failure;unsigned long external_failure_generation=0;
    json last_stats=json::object();unsigned int calls=0;
    bool can_open_split()const{
        return split_wake&&split_wake->ready()&&(!agent||agent->connected())&&stock_idle&&profile.microphone_enabled();
    }
    void yield_to_stock_locked(){
        if(phase=="idle"&&requests.empty()&&!indicator)return;
        stock_interrupted=true;
        preparing_cancel=true;
        ++generation;
        requests.clear();
        if(agent)agent->idle();
        if(call)call->stop();
        if(indicator&&indicator->pid>0)kill(indicator->pid,SIGUSR1);
        if(phase!="idle")phase="stopping";
        changed.notify_all();
    }
    void stock_event(station_wake::NativeEvent event){
        std::lock_guard<std::mutex> lock(mutex);
        stock_idle=event.state_changed&&event.state==station_wake::StockState::idle&&!event.activation;
        if(!stock_idle)yield_to_stock_locked();
    }
    void close_cue(){
        if(test_mode||stopping||ending)return;
        try{
            const char *device=split_wake?std::getenv("ALISA_PCM_DEVICE"):nullptr;
            PcmOutput pcm(device&&*device?device:"default");
            const auto cue_pcm=read_cue_pcm(base/"close-cue.pcm");
            const int blocks=cue_pcm.empty()?10:static_cast<int>(cue_pcm.size()/1920);
            for(int block=0;block<blocks;++block){
                if(split_wake&&(preparing_cancel||stopping||ending))return;
                if(!cue_pcm.empty()){
                    pcm.write(cue_pcm.data()+block*1920,960);
                    continue;
                }
                short samples[960*2];
                mode_cue_block(false,block,samples);pcm.write(samples,960);
            }
            if(!split_wake||!preparing_cancel)pcm.drain();
        }catch(const std::exception &){}
    }
    bool feedback_owner_locked(unsigned long call_generation)const{
        return call_generation==generation&&!stopping&&!ending&&
            !stock_interrupted&&requests.empty()&&
            (!split_wake||(stock_idle&&profile.microphone_enabled()));
    }
    bool feedback_current_locked(unsigned long call_generation)const{
        return !preparing_cancel&&feedback_owner_locked(call_generation);
    }
    void error_feedback(unsigned long call_generation,const std::shared_ptr<Child> &light){
        {
            std::lock_guard<std::mutex> lock(mutex);
            if(!light||!feedback_current_locked(call_generation))return;
            phase="error";awaiting_voice_ready=false;
            light->send(error_indicator_frame);
        }
        const auto deadline=Clock::now()+std::chrono::seconds(2);
        auto current=[&]{std::lock_guard<std::mutex> lock(mutex);return feedback_current_locked(call_generation);};
        try{
            const char *device=std::getenv("ALISA_PCM_DEVICE");
            PcmOutput pcm(device&&*device?device:"default");
            for(int block=0;block<12;++block){
                if(!current())return;
                short samples[960*2];error_cue_block(block,samples);pcm.write(samples,960);
            }
            if(!current())return;
            pcm.drain();
        }catch(const std::exception &){}
        std::unique_lock<std::mutex> lock(mutex);
        while(Clock::now()<deadline&&feedback_current_locked(call_generation))
            changed.wait_for(lock,std::chrono::milliseconds(20));
    }
    void run_calls(){
        while(!ending&&!stopping){
            json request;
            {
                std::unique_lock<std::mutex> lock(mutex);
                changed.wait_for(lock,std::chrono::seconds(1),[&]{return !requests.empty()||ending||stopping;});
                if(ending||stopping)break;if(requests.empty())continue;
                request=std::move(requests.front());requests.pop_front();
                phase="connecting";error.clear();last_stats=json::object();preparing_cancel=false;stock_interrupted=false;external_failure.clear();
            }
            std::string action=request.value("action",std::string());
            if(action=="close")continue;
            std::thread indicator_reader;
            std::shared_ptr<Child> light;
            std::shared_ptr<VoiceCall> active;
            bool ended_normally=false;
            bool normal_hangup=false;
            std::string failure_reason;
            const auto call_generation=request.value("_generation",0UL);
            const char *pcm_device=std::getenv("ALISA_PCM_DEVICE");
            const char *device=test_mode?"null":(pcm_device&&*pcm_device?pcm_device:"default");
            const bool local_wake=!split_wake_word.empty()&&request.value("wake",false);
            try{
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    if(call_generation!=generation||preparing_cancel||stopping||ending||
                       (split_wake&&!can_open_split()))throw std::runtime_error("call_cancelled");
                    if(agent&&!agent->request_acquire())throw std::runtime_error("native_focus_not_ready");
                }
                if(agent&&!agent->wait_acquire(&preparing_cancel))
                    throw std::runtime_error(preparing_cancel?"call_cancelled":"native_focus_not_ready");
                auto still_current=[&]{std::lock_guard<std::mutex> lock(mutex);
                    return call_generation==generation&&!preparing_cancel&&!stopping&&!ending;};
                if(!still_current())throw std::runtime_error("call_cancelled");
                if(!test_mode){
                    light=std::make_shared<Child>();light->start({"sh",(base/"indicator.sh").string()},{});
                    int readfd=fcntl(light->output,F_DUPFD_CLOEXEC,3);
                    indicator_reader=std::thread([readfd]{char b[128];while(read(readfd,b,sizeof(b))>0){}close(readfd);});
                    std::lock_guard<std::mutex> lock(mutex);
                    if(stock_interrupted&&light->pid>0)kill(light->pid,SIGUSR1);
                    else{
                        indicator=light;
                        if(local_wake&&call_generation==generation&&can_open_split()&&!stopping&&!ending){
                            awaiting_voice_ready=true;
                            indicator->send(wake_indicator_frame);
                        }
                    }
                }
                if(!still_current())throw std::runtime_error("call_cancelled");
                auto entry=settings.select(action,request.value("chat_id",std::string()),local_wake?chat_idle_seconds:0);
                auto auth=ensure_web_auth(state/"web-session.json",&preparing_cancel);
                if(!still_current())throw std::runtime_error("call_cancelled");
                std::string account=auth.contains("account_id")&&auth["account_id"].is_string()?auth["account_id"].get<std::string>():"";
                if(!entry.value("account_id",std::string()).empty()&&entry["account_id"]!=account)throw std::runtime_error("chat_account_mismatch");
                CallOptions options;
                options.voice=settings.view().value("voice",std::string("cove"));
                options.device=device;
                if(!test_mode)options.microphone=(runtime_directory/"microphone.sock").string();
                if(split_wake)options.microphone_enabled=[this]{return profile.microphone_enabled();};
                options.local_wake=local_wake;
                if(local_wake)options.wake_cue_pcm=base/"mini1-wake-cue.pcm";
                options.conversation_id=entry.value("conversation_id",std::string());
                options.parent_message_id=entry.value("parent_message_id",std::string());
                if(!local_wake)options.voice_session_id=entry.value("voice_session_id",std::string());
                std::string id=entry["id"].get<std::string>();
                options.connected=[this,call_generation,id]{
                    std::lock_guard<std::mutex> lock(mutex);
                    if(call_generation!=generation||preparing_cancel||stopping||ending)return;
                    awaiting_voice_ready=false;
                    settings.begin_voice(id);
                    phase="active";
                };
                options.update=[this,id,account](const json &values){settings.update(id,values,account);};
                active=std::make_shared<VoiceCall>(options);
                {std::lock_guard<std::mutex> lock(mutex);
                    if(call_generation!=generation||preparing_cancel||(split_wake&&!can_open_split()))throw std::runtime_error("call_cancelled");
                    call=active;phase="connecting";error.clear();++calls;}
                json result=active->run(auth);
                normal_hangup=result.value("normal_hangup",false);
                ended_normally=normal_hangup&&result.value("success",false);
                if(!normal_hangup&&!result.value("success",false))
                    failure_reason=result.value("error",std::string("voice_connection_failed"));
                {std::lock_guard<std::mutex> lock(mutex);last_stats=result;last_stats.erase("identity");
                    if(result.contains("error")&&!stock_interrupted)error=result["error"].get<std::string>();}
            }catch(const std::exception &exc){
                std::string reason=safe_error(exc);
                failure_reason=reason;
                json diagnostic=json::object();
                if(active){active->stop();diagnostic=active->stats();
                    normal_hangup=diagnostic.value("normal_hangup",false);
                    diagnostic["success"]=false;diagnostic["error"]=reason;}
                std::lock_guard<std::mutex> lock(mutex);
                last_stats=std::move(diagnostic);
                if(!stock_interrupted&&reason!="call_cancelled"&&reason!="https_transport_42")error=reason;
            }
            // Close an early-failed PeerConnection before returning the device
            // to Alice; no callbacks from this call should outlive cleanup.
            if(active)active->stop();
            bool failed_call=false;
            {
                std::lock_guard<std::mutex> lock(mutex);call.reset();awaiting_voice_ready=false;phase="stopping";
                if(external_failure_generation==call_generation&&!external_failure.empty()&&!normal_hangup&&
                   feedback_owner_locked(call_generation)){
                    failure_reason=external_failure;error=failure_reason;preparing_cancel=false;
                }
                external_failure.clear();
                failed_call=voice_failure_feedback(failure_reason,normal_hangup)&&feedback_current_locked(call_generation);
                if(failed_call&&error.empty())error=failure_reason;
            }
            active.reset();
            if(!test_mode&&failed_call)
                error_feedback(call_generation,light);
            {
                std::lock_guard<std::mutex> lock(mutex);indicator.reset();
                if(light&&!stock_interrupted)light->send("0\n");
            }
            if(light)light->finish();
            if(indicator_reader.joinable())indicator_reader.join();
            if(agent)agent->idle();
            bool cue=false;
            {
                std::lock_guard<std::mutex> lock(mutex);
                cue=!failed_call&&requests.empty()&&(!split_wake||(ended_normally&&stock_idle&&!stock_interrupted));
                phase=split_wake&&cue?"stopping":"idle";
            }
            if(cue)close_cue();
            if(split_wake&&cue){
                std::lock_guard<std::mutex> lock(mutex);
                phase="idle";
            }
            try{settings.end_voice();}
            catch(const std::exception &exception){
                std::lock_guard<std::mutex> lock(mutex);error=safe_error(exception);
            }
        }
        if(agent)agent->idle();
    }
public:
    VoiceDaemon(fs::path directory,bool synthetic):state(std::move(directory)),base(state.parent_path()),
        profile(station_wake::StationProfile::load(base/"station-model")),
        settings(state/"settings.json",profile.supports_split_wake()?"juniper":"cove"),test_mode(synthetic){
        if(const char *value=std::getenv("ALISA_CHAT_IDLE_SECONDS")){
            const char *end=value+std::strlen(value);
            auto parsed=std::from_chars(value,end,chat_idle_seconds);
            if(parsed.ec!=std::errc{}||parsed.ptr!=end||chat_idle_seconds<0)
                throw std::runtime_error("invalid_chat_idle_seconds");
        }
        if(!test_mode){
            fs::create_directories(runtime_directory);fs::permissions(runtime_directory,fs::perms::owner_all);
            fs::copy_file(base/"focus-0.wav",runtime_directory/"focus-0.wav",fs::copy_options::overwrite_existing);
            split_wake_word=profile.wake_word(base);
            if(!split_wake_word.empty()){
                auto load_patterns=[this](auto parse,int duration){
                    animation_frame_ms=duration;
                    const fs::path patterns="/system/vendor/quasar/ledpatterns";
                    std::ifstream listening(patterns/"alice_pro_listening.led");
                    std::ifstream thinking(patterns/"alice_pro_thinking.led");
                    std::ifstream speaking(patterns/"alice_pro_speaking.led");
                    listening_frames=parse(listening,false);
                    thinking_frames=parse(thinking,false);
                    speaking_frames=parse(speaking,true);
                };
                if(profile.is_mini1()){
                    error_indicator_frame="P 154 0 0 154 0 0 154 0 0 154 0 0 154 0 0 154 0 0\n";
                    load_patterns(mini1_animation_frames,20);
                }
                else load_patterns(lite1_animation_frames,40);
                std::vector<std::string> detector_command;
                if(split_wake_word=="jarvis"){
                    detector_command={(base/"bin/mini1-jarvis-detector").string(),
                                      (base/"jarvis-model/en-us").string(),
                                      (base/"jarvis-model/jarvis.dict").string(),
                                      (base/"jarvis-model/jarvis.kws").string()};
                }else detector_command={(base/"bin/alisa-standalone").string(),"split-wake-detector"};
                split_wake=std::make_unique<station_wake::SplitWake>(detector_command,
                    [this](station_wake::NativeEvent event){stock_event(event);},
                    [this]{submit({{"action","open"},{"wake",true}});},
                    [this]{std::lock_guard<std::mutex> lock(mutex);yield_to_stock_locked();});
            }
            if(!split_wake||profile.requires_native_focus())agent=std::make_unique<StationAgent>(base,[this](const json &event){
                auto name=event.value("event",std::string());
                if(!split_wake){
                    if(name=="command")submit({{"action",event.value("action",std::string())}});
                    if(name=="wake"){
                        std::shared_ptr<VoiceCall> active;{std::lock_guard<std::mutex> lock(mutex);active=call;}
                        if(active)active->interrupt();
                    }
                }
                if(name=="agent_exit"||name=="heartbeat_timeout"||name=="focus_error"){
                    std::lock_guard<std::mutex> lock(mutex);if(call)call->stop();error="station_agent_unavailable";
                    preparing_cancel=true;ending=true;stopping=true;changed.notify_all();
                }
            },static_cast<bool>(split_wake));
        }
        worker=std::thread([this]{run_calls();});
        heartbeat=std::thread([this]{
            auto animation_since=Clock::time_point{};
            const std::vector<std::string> *previous_animation=nullptr;
            while(!ending&&!stopping){
                const std::vector<std::string> *animation=nullptr;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    bool speaking=call&&call->speaking();
                    if(agent)agent->output_active(speaking||phase=="error");
                    if(indicator&&!stock_interrupted){
                        auto now=Clock::now();
                        if(phase=="active"&&call&&call->opened_by_local_wake()&&
                           !awaiting_voice_ready&&led_style!="off"){
                            auto &frames=speaking?speaking_frames:(call->thinking()?thinking_frames:listening_frames);
                            if(!frames.empty())animation=&frames;
                        }
                        if(phase=="error")indicator->send(error_indicator_frame);
                        else if(awaiting_voice_ready)indicator->send(wake_indicator_frame);
                        else if(animation){
                            if(animation!=previous_animation)animation_since=now;
                            auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(now-animation_since).count();
                            indicator->send((*animation)[(ms/animation_frame_ms)%animation->size()]);
                        }
                        else indicator->send(indicator_frame(speaking,std::chrono::duration<double>(now.time_since_epoch()).count(),led_style));
                    }
                    if(split_wake&&(!animation||!previous_animation))
                        split_wake->arm(phase=="idle"&&requests.empty()&&stock_idle);
                }
                previous_animation=animation;
                std::this_thread::sleep_for(std::chrono::milliseconds(animation?animation_frame_ms:125));
            }
        });
    }
    json status(){
        json info;std::shared_ptr<VoiceCall> active;
        {std::lock_guard<std::mutex> lock(mutex);info={{"phase",phase},{"error",error},{"calls",calls},{"last_call",last_stats},{"led_style",led_style}};active=call;}
        if(active)info["audio"]=active->stats();
        info["rss_kib"]=rss_kib();info["pid"]=getpid();info["test_mode"]=test_mode;
        const bool native_ready=agent&&agent->connected();
        info["agent_connected"]=test_mode||(split_wake?split_wake->ready()&&(!agent||native_ready):native_ready);
        info["station_model"]=profile.name();
        info["chat_idle_seconds"]=chat_idle_seconds;
        if(split_wake){
            std::lock_guard<std::mutex> lock(mutex);
            info["wake_word"]=split_wake_word;
            info["stock_idle"]=stock_idle;
            info["wake_armed"]=can_open_split()&&phase=="idle"&&requests.empty();
        }
        if(agent){
            std::lock_guard<std::mutex> lock(agent->metadata_mutex);info["native"]=json::object();
            for(const char *key:{"mode","focus_ready","native_state","commands","recognition_starts","wake_blocks","wire_format"})
                if(agent->metadata.contains(key))info["native"][key]=agent->metadata[key];
        }
        info["login_saved"]=fs::exists(state/"web-session.json");
        auto preferences=settings.view();
        for(auto &chat:preferences["chats"]){chat.erase("conversation_id");chat.erase("parent_message_id");chat.erase("voice_session_id");chat.erase("account_id");}
        info["settings"]=preferences;return info;
    }
    json submit(const json &request){
        const std::string action=request.value("action",std::string());
        if(action=="check"){
            std::shared_ptr<VoiceCall> active;
            {std::lock_guard<std::mutex> lock(mutex);if(phase!="active"||!call)throw std::runtime_error("voice_not_connected");active=call;}
            active->check();return {{"ok",true},{"synthetic_input",true}};
        }
        if(action=="voice"){settings.voice(request.value("voice",std::string()));return {{"ok",true}};}
        if(action=="led"){
            auto style=request.value("style",std::string());
            if(!valid_indicator_style(style))throw std::runtime_error("invalid_led_style");
            std::lock_guard<std::mutex> lock(mutex);led_style=style;
            return {{"ok",true},{"led_style",led_style}};
        }
        if(action=="rename"){settings.rename(request.value("chat_id",std::string()),request.value("title",std::string()));return {{"ok",true}};}
        if(action=="vpn-failed"){
            std::lock_guard<std::mutex> lock(mutex);
            if((phase!="connecting"&&phase!="active")||preparing_cancel||
               !feedback_owner_locked(generation))return {{"ok",true},{"ignored",true}};
            external_failure="vpn_unavailable";external_failure_generation=generation;
            preparing_cancel=true;if(call)call->stop();changed.notify_all();
            return {{"ok",true}};
        }
        if(action!="open"&&action!="new"&&action!="close"&&action!="previous"&&action!="select")throw std::runtime_error("unknown_action");
        std::lock_guard<std::mutex> lock(mutex);
        if(action=="open"&&(phase=="connecting"||phase=="active"))return {{"ok",true},{"already_open",true}};
        if(split_wake&&action!="close"&&(phase=="stopping"||!can_open_split()))
            return {{"ok",false},{"error","station_wake_not_ready"}};
        if(request.value("wake",false)&&(phase!="idle"||!requests.empty()))
            return {{"ok",true},{"already_open",true}};
        if(action=="select"&&request.value("chat_id",std::string()).empty())throw std::runtime_error("missing_chat");
        if(call)call->stop();
        preparing_cancel=true;++generation;
        requests.clear();
        if(action=="close"){
            if(agent)agent->idle();phase=call?"stopping":"idle";
        }else {
            if(split_wake)split_wake->arm(false);
            error.clear();json queued=request;queued["_generation"]=generation;requests.push_back(std::move(queued));
        }
        changed.notify_all();return {{"ok",true},{"queued",true}};
    }
    void serve(){
        ControlServer server(18080,state,[this]{return status();},[this](const json &request){return submit(request);});
        server.run();
    }
    ~VoiceDaemon(){
        ending=true;preparing_cancel=true;changed.notify_all();
        {std::lock_guard<std::mutex> lock(mutex);if(call)call->stop();}
        if(worker.joinable())worker.join();if(heartbeat.joinable())heartbeat.join();split_wake.reset();agent.reset();
    }
};
