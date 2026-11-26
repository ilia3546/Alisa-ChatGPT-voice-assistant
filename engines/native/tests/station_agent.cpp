#include "children.hpp"
#include <algorithm>
#include <cassert>
#include <future>
#include <iostream>

int main(int argc,char **argv){
    if(argc>1&&std::string(argv[1])=="--version"){
        std::cout<<"{\"event\":\"ready\",\"focus_ready\":0}\n"<<std::flush;
        std::string command;
        while(std::getline(std::cin,command)){
            std::ofstream trace(std::getenv("ALISA_TEST_AGENT_TRACE"),std::ios::app);trace<<command<<'\n';trace.close();
            if(command=="STOP")return 0;
            if(command=="PING"||command=="IDLE")
                std::cout<<"{\"event\":\"status\",\"focus_ready\":0}\n"<<std::flush;
        }
        return 0;
    }
    char directory[]="/tmp/alisa-focus-wait-XXXXXX";assert(mkdtemp(directory));
    const fs::path base=directory,trace=base/"commands";
    setenv("ALISA_AGENT_DONOR",fs::absolute(argv[0]).c_str(),1);
    setenv("ALISA_TEST_AGENT_TRACE",trace.c_str(),1);
    unsetenv("ALISA_DISABLE_NATIVE_FOCUS");
    {
        StationAgent agent(base,[](const json &){});
        auto deadline=Clock::now()+std::chrono::seconds(2);
        while(!agent.connected()&&Clock::now()<deadline)std::this_thread::sleep_for(std::chrono::milliseconds(5));
        assert(agent.connected());
        assert(agent.request_acquire());
        auto waiting=std::async(std::launch::async,[&]{return agent.wait_acquire();});
        assert(waiting.wait_for(std::chrono::milliseconds(50))==std::future_status::timeout);
        auto yielded=Clock::now();agent.idle();
        assert(!waiting.get());
        assert(Clock::now()-yielded<std::chrono::milliseconds(500));
        std::atomic<bool> cancelled{true};
        assert(!agent.wait_acquire(&cancelled));
    }
    std::ifstream recorded(trace);std::string line;std::vector<std::string> mode;
    while(std::getline(recorded,line))if(line=="CHAT"||line=="IDLE")mode.push_back(line);
    assert(mode.size()>=2&&mode[0]=="CHAT"&&mode[1]=="IDLE");
    assert(std::count(mode.begin(),mode.end(),"CHAT")==1);
    fs::remove_all(base);
    std::cout<<"native focus wait cancellation and CHAT/IDLE order: passed\n";
}
