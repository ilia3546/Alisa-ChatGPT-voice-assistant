#include "settings.hpp"
#include <cassert>
#include <iostream>

int main(){
    char directory[]="/tmp/alisa-settings-test-XXXXXX";
    assert(mkdtemp(directory));
    const fs::path file=fs::path(directory)/"settings.json";
    std::int64_t now=1000;
    auto clock=[&]{return now;};
    std::string first,second;
    {
        Settings settings(file,"juniper",clock);
        assert(settings.view()["voice"]=="juniper");
        auto chat=settings.select("open",{},300);first=chat["id"];
        settings.update(first,{{"conversation_id","confirmed-chat"},{"parent_message_id","parent"}},"account");
        settings.begin_voice(first);
        now=2000;
        assert(settings.select("open",{},300)["id"]==first);
        settings.end_voice();
        now=2299;
        assert(settings.select("open",{},300)["id"]==first);
        now=2300;
        auto next=settings.select("open",{},300);second=next["id"];
        assert(second!=first&&settings.view()["chats"].size()==2);
        assert(settings.view()["voice"]=="juniper");
        now=9000;
        assert(settings.select("open",{},300)["id"]==second);
        assert(settings.view()["chats"].size()==2);
        settings.select("select",first);
        assert(settings.select("open",{},0)["id"]==first);
    }
    {
        Settings restarted(file,"cove",clock);
        assert(restarted.view()["voice"]=="juniper");
        assert(restarted.select("open",{},300)["id"]!=first);
        assert(restarted.view()["chats"][0]["conversation_id"]=="confirmed-chat");
        assert(restarted.view()["chats"][0]["account_id"]=="account");
        restarted.select("select",first);
        auto doc=read_json(file);doc["chats"][0].erase("last_voice_end");write_json(file,doc);
    }
    {
        Settings legacy(file,"cove",clock);
        assert(legacy.select("open",{},300)["id"]==first);
        now+=299;
        assert(legacy.select("open",{},300)["id"]==first);
        ++now;
        assert(legacy.select("open",{},300)["id"]!=first);
    }
    {
        const auto crash_file=fs::path(directory)/"crash/settings.json";
        std::string id;
        {
            Settings before(crash_file,"juniper",clock);
            id=before.select("open")["id"];
            before.update(id,{{"conversation_id","resumed"}},"account");
            before.begin_voice(id);before.end_voice();now+=299;
            assert(before.select("open",{},300)["id"]==id);
            before.begin_voice(id);
        }
        now+=600;
        Settings recovered(crash_file,"cove",clock);
        assert(recovered.select("open",{},300)["id"]==id);
        now+=299;assert(recovered.select("open",{},300)["id"]==id);
        ++now;assert(recovered.select("open",{},300)["id"]!=id);
    }
    {
        const auto full_file=fs::path(directory)/"full/settings.json";
        Settings full(full_file,"juniper",clock);
        std::string current,previous;
        for(int index=0;index<64;++index){
            auto entry=full.select("new");previous=current;current=entry["id"];
            full.update(current,{{"conversation_id","confirmed-"+std::to_string(index)}},"account");
        }
        bool limited=false;
        try{full.select("new");}catch(const std::runtime_error &){limited=true;}
        assert(limited);
        for(int index=0;index<4;++index){
            full.begin_voice(current);full.end_voice();now+=300;
            auto next=full.select("open",{},300);
            assert(next["id"]!=current&&full.view()["chats"].size()==64);
            assert(full.view()["previous"]==current);
            previous=current;current=next["id"];
            full.update(current,{{"conversation_id","rotation-"+std::to_string(index)}},"account");
        }
        unsigned archived=0;
        for(const auto &entry:fs::directory_iterator(full_file.parent_path()/"chat-archive")){
            auto metadata=read_json(entry.path());
            assert(metadata["account_id"]=="account"&&metadata["confirmed"]==true);
            assert(metadata["id"]!=current&&metadata["id"]!=previous);++archived;
        }
        assert(archived==4);
    }
    fs::remove_all(directory);
    std::cout<<"chat idle boundary, active call, retry, history and restart: passed\n";
}
