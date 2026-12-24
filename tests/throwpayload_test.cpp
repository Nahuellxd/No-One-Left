#include "core/throwcontact.h"
#include <atomic>
#include <cassert>
#include <limits>
#include <set>
#include <thread>
#include <vector>

int main() {
    using namespace coop;
    constexpr uint64_t sid=0x9152e3761ddc65a5ULL;
    constexpr uint32_t where=0x1c930c2;
    constexpr uintptr_t payload=0x20000, frame=0x30000, node=0x40000, proc=0x50000;
    constexpr TrackLease lease{node,proc,7,123};
    constexpr ContactKey key{node,7};
    static_assert(InspectContactPayload(where,sid));
    static_assert(!InspectContactPayload(where+1,sid));
    static_assert(!InspectContactPayload(0x1c931ba,sid));
    static_assert(InspectContactPayload(0x1c931ba,0x118de5aa8a51b44eULL));
    struct Wire { uint64_t value; uint32_t pad,tag; };
    Wire wire{frame,0,18};
    TrackPoint loc{4.f,-3.f,2.f};
    unsigned frameReads=0;
    auto read=[&](uintptr_t arg,void* out,size_t n) {
        if (arg==payload && n==16) { std::memcpy(out,&wire,n); return true; }
        if (arg!=frame+48 || n!=12) return false;
        ++frameReads; std::memcpy(out,&loc,n); return true;
    };
    const auto actual=ReadPayloadArg(payload,read);
    assert(actual.state==PayloadArg::FrameRead && actual.frame.x==4 && frameReads==1);
    wire.tag=17;
    assert(ReadPayloadArg(payload,read).state==PayloadArg::Descriptor && frameReads==1);
    assert(ReadPayloadArg(0,read).state==PayloadArg::Missing);
    assert(ReadPayloadArg(payload+1,read).state==PayloadArg::Unreadable);
    wire.tag=18; loc.z=std::numeric_limits<float>::quiet_NaN();
    assert(ReadPayloadArg(payload,read).state==PayloadArg::FrameInvalid && frameReads==2);
    wire.value=std::numeric_limits<uint64_t>::max()-1;
    assert(ReadPayloadArg(payload,read).state==PayloadArg::FrameUnreadable && frameReads==2);
    wire.value=frame; loc.z=2;
    ContactWindow payloadJournal;
    assert(payloadJournal.Arm(lease,200));
    payloadJournal.Observe(201,where+1,sid,key,{},read,{payload,0,0,0});
    payloadJournal.Observe(202,where,sid,key,{},read,{payload,0,0,0});
    unsigned seen=0;
    payloadJournal.Drain([&](const ContactRecord& row) {
        ++seen;
        if (seen==1) assert(!row.inspect);
        else assert(row.inspect && row.args[0].state==PayloadArg::FrameRead &&
            row.args[1].state==PayloadArg::Missing);
    });
    assert(seen==2 && frameReads==3);

    ContactWindow journal;
    assert(journal.Arm(lease,100));
    auto unreadable=[](uintptr_t,void*,size_t) {return false;};
    constexpr unsigned threads=6,each=32;
    std::atomic<unsigned> finished{0};
    std::vector<std::thread> writers;
    for (unsigned t=0;t<threads;++t)
        writers.emplace_back([&] {
            for (unsigned i=0;i<each;++i) journal.Observe(101,where,sid,key,{},unreadable);
            ++finished;
        });
    std::set<unsigned> ids;
    auto drain=[&]() { journal.Drain([&](const ContactRecord& row) {
        assert(row.role==1 && row.id==7 && row.sid==sid && row.sinceEmit==1 && row.inspect);
        assert(ids.insert(row.number).second);
    }); };
    while (finished.load()!=threads) { drain(); std::this_thread::yield(); }
    for (auto& t:writers) t.join();
    drain(); drain();
    assert(ids.size()==threads*each && journal.Reserved()==ContactWindow::kCapacity && !journal.Dropped());
    journal.Observe(102,where,sid,key,{},unreadable);
    assert(journal.Dropped()==1);
    journal.Reset(); drain();
    assert(!journal.Reserved() && !journal.Dropped() && !journal.Until());
}
