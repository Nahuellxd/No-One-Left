#include "core/session.h"
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <thread>
#include <vector>

using namespace coop;
int main(int argc,char** argv) {
    const uint64_t section=FlightSection("World-Test","Room-A");
    assert(section==FlightSection("world-test","room-a") && section!=FlightSection("world-test","room-b"));
    assert(!FlightSection("","room") && !FlightSection("world-game-start","room") && !FlightSection("world-test",""));
    const FlightWire start{section,7,0,0,{1,2,3},{1,2,3}};
    const FlightWire a{section,7,2,45,{1,2,3},{2,4,6}};
    assert(start.Valid() && a.Valid());
    Writer raw;
    Write(raw,a);
    assert(raw.data().size()==40);
    for (size_t n=0;n<raw.data().size();++n) {
        Reader in(raw.data().data(),n); FlightWire out; assert(!Read(in,out));
    }
    Reader in(raw.data().data(),raw.data().size());
    FlightWire out;
    assert(Read(in,out) && out.launch==7 && out.sample==2 && out.p.z==6);
    auto extra=raw.data(); extra.push_back(0);
    Reader surplus(extra.data(),extra.size());assert(!Read(surplus,out));
    auto bad=a; bad.p.x=std::numeric_limits<float>::quiet_NaN();
    Writer nan;Write(nan,bad);Reader malformed(nan.data().data(),nan.data().size());assert(!Read(malformed,out));
    bad=a;bad.age=2500;assert(!bad.Valid());
    bad=a;bad.p.z=1e7f;assert(!bad.Valid());
    bad=start;bad.p.x=4;assert(!bad.Valid());
    FlightInbox box;
    assert(!box.Push(a,1) && box.Push(a,section) && !box.Push(start,section) && !box.Push(a,section));
    auto b=a;b.sample=3;b.age=60;b.start.z=4;assert(!box.Push(b,section));
    b.start.z=3;assert(box.Push(b,section));
    box.Reset();b.launch=0xffffffff;assert(box.Push(b,section));b.launch=1;assert(box.Push(b,section));
    if (argc==2 && std::string_view(argv[1])=="wire") {
        std::cout << "PASS bounded wire and inbox\n";return 0;
    }

    Session host,client;
    std::vector<FlightWire> hostRx,clientRx;
    FlightInbox hr,cr;
    unsigned ordinary=0;
    Session::Callbacks hc,cc;
    hc.onFlightSample=[&](uint8_t slot,const FlightWire& s){assert(slot==1);if(hr.Push(s,section))hostRx.push_back(s);};
    std::vector<std::vector<uint8_t>> hostPose,clientPose;
    hc.onPose=[&](uint8_t slot,const std::vector<uint8_t>& p){assert(slot==1);hostPose.push_back(p);};
    cc.onPose=[&](uint8_t slot,const std::vector<uint8_t>& p){assert(slot==0);clientPose.push_back(p);};
    cc.onFlightSample=[&](uint8_t slot,const FlightWire& s){assert(slot==0);if(cr.Push(s,section))clientRx.push_back(s);};
    cc.onPlayerState=[&](uint8_t slot,const PlayerState& s){assert(slot==0 && s.tick==1);++ordinary;};
    host.setCallbacks(hc);client.setCallbacks(cc);
    bool listening=false;uint16_t port=49321;
    for (;port<49341;++port) if (host.StartHost("flightsync-test",port,2,false)) {listening=true;break;}
    if (!listening) { std::cerr << "Loopback bind unavailable\n";return 2; }
    assert(client.StartClient("127.0.0.1",port,Hello{}));
    const auto pump=[&](int times){
        for (int i=0;i<times;++i) {host.Poll();client.Poll();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
    };
    for (int i=0;!client.connected() && i<900;++i) pump(1);
    assert(client.connected() && host.peerCount()==1);
    PlayerState state;state.tick=1;host.SendPlayerState(state);
    // Pretend the earliest sample was lost: the later packet still carries emission.
    host.SendFlightSample(a);host.SendFlightSample(a);host.SendFlightSample(start);
    const std::vector<uint8_t> pose(1168,0x5A), small{1,2,3}; host.SendPose(pose); client.SendPose(small); client.SendPose({});   // a pose at its longest, and one back
    client.SendFlightSample(start);client.SendFlightSample(a);
    bad=a;bad.launch=0;client.SendFlightSample(bad);
    pump(100);
    assert(ordinary==1 && clientRx.size()==1 && hostRx.size()==2);
    assert(clientPose.size()==1 && clientPose[0]==pose && hostPose.size()==1 && hostPose[0]==small);
    assert(clientRx.front().start.x==1 && clientRx.front().p.x==2 && hostRx.back().sample==2);
    std::cout << "PASS loopback host/client both directions; late, duplicate, missed and rejected samples; regular PlayerState\n";
}
