#pragma once
#include "common.hpp"
#include <algorithm>
#include <functional>
#include <set>

class Settings {
    fs::path file;mutable std::mutex mutex;json doc;
    std::string active_chat;
    std::function<std::int64_t()> now;
    void save(){write_json(file,doc);}
    json &find(const std::string &id){
        for(auto &chat:doc["chats"])if(chat.value("id",std::string())==id)return chat;
        throw std::runtime_error("chat_not_found");
    }
    void archive_oldest(const std::string &selected){
        auto &chats=doc["chats"];
        const auto previous=doc.value("previous",std::string());
        for(auto entry=chats.begin();entry!=chats.end();++entry){
            auto id=entry->value("id",std::string());
            if(id==selected||id==previous)continue;
            if(id.empty()||id.size()>128||id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")!=std::string::npos)
                id=random_id();
            const auto archive=file.parent_path()/"chat-archive";
            fs::create_directories(archive);fs::permissions(archive,fs::perms::owner_all);
            write_json(archive/(id+".json"),*entry);
            chats.erase(entry);return;
        }
        throw std::runtime_error("chat_limit");
    }
public:
    explicit Settings(fs::path path,const std::string &default_voice="cove",
                      std::function<std::int64_t()> clock=[] {
                          return std::chrono::duration_cast<std::chrono::seconds>(
                              std::chrono::system_clock::now().time_since_epoch()).count();
                      }):file(std::move(path)),now(std::move(clock)){
        if(fs::exists(file))doc=read_json(file);
        else {doc={{"version",1},{"voice",default_voice},{"selected",""},{"previous",""},{"chats",json::array()}};save();}
        if(doc.value("version",0)!=1||!doc["chats"].is_array()||doc["chats"].size()>64)throw std::runtime_error("invalid_settings");
    }
    json view()const{std::lock_guard<std::mutex> lock(mutex);return doc;}
    void voice(std::string value){
        static const std::set<std::string> allowed={"breeze","cove","ember","fathom","glimmer","juniper","maple","orbit","vale"};
        if(value=="arbor")value="fathom";if(value=="sol")value="glimmer";if(value=="spruce")value="orbit";
        if(!allowed.count(value))throw std::runtime_error("invalid_voice");
        std::lock_guard<std::mutex> lock(mutex);doc["voice"]=value;save();
    }
    json select(const std::string &action,const std::string &id={},int idle_seconds=0){
        std::lock_guard<std::mutex> lock(mutex);
        std::string selected=doc.value("selected",std::string()),target=selected;
        bool expired=false;
        if(action=="open"&&idle_seconds>0&&!selected.empty()&&active_chat.empty()){
            auto &entry=find(selected);
            if(entry.value("confirmed",false)&&!entry.value("conversation_id",std::string()).empty()){
                auto timestamp=entry.find("last_voice_end");
                const auto current=now();
                const auto ended=timestamp!=entry.end()&&timestamp->is_number_integer()?
                    timestamp->get<std::int64_t>():0;
                if(ended>0&&ended<=current)expired=current-ended>=idle_seconds;
                else if(current>0){entry["last_voice_end"]=current;save();}
            }
        }
        if(action=="new"||expired||(selected.empty()&&action=="open")){
            if(expired&&doc["chats"].size()>=64)archive_oldest(selected);
            if(doc["chats"].size()>=64)throw std::runtime_error("chat_limit");
            target=random_id();
            doc["chats"].push_back({{"id",target},{"title","Чат "+std::to_string(doc["chats"].size()+1)},
                {"conversation_id",""},{"parent_message_id",""},{"account_id",""},{"confirmed",false}});
        }else if(action=="previous"){
            target=doc.value("previous",std::string());if(target.empty())throw std::runtime_error("no_previous_chat");
        }else if(action=="select")target=id;
        auto entry=find(target);
        if(target!=selected){doc["previous"]=selected;doc["selected"]=target;save();}
        return entry;
    }
    void begin_voice(const std::string &id){
        std::lock_guard<std::mutex> lock(mutex);find(id).erase("last_voice_end");save();active_chat=id;
    }
    void end_voice(){
        std::lock_guard<std::mutex> lock(mutex);
        if(active_chat.empty())return;
        find(active_chat)["last_voice_end"]=now();save();active_chat.clear();
    }
    void update(const std::string &id,const json &values,const std::string &account){
        std::lock_guard<std::mutex> lock(mutex);auto &entry=find(id);bool modified=false;
        for(const char *key:{"conversation_id","parent_message_id","voice_session_id"}){
            if(values.contains(key)&&values[key].is_string()&&values[key].get<std::string>().size()<128&&entry[key]!=values[key]){
                entry[key]=values[key];modified=true;
            }
        }
        if(!entry.value("conversation_id",std::string()).empty()){
            entry["confirmed"]=true;entry["account_id"]=account;
        }
        if(modified)save();
    }
    void rename(const std::string &id,const std::string &name){
        if(name.empty()||name.size()>120||name.find_first_of("\r\n\t")!=std::string::npos)throw std::runtime_error("invalid_title");
        std::lock_guard<std::mutex> lock(mutex);find(id)["title"]=name;save();
    }
};
