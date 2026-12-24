#include "core/throwid.h"
#include <cassert>
#include <vector>
int main(){
    using namespace coop;
    ThrowIdWindow w;
    w.Begin(5);
    assert(w.Drain([](auto,auto){assert(false);})==0); // aim/cancel alone cannot synthesize a launch
    w.Push({ThrowIdKind::Release,0,100,42,0,1});
    w.Push({ThrowIdKind::Launch,-1,101,12,25,42});
    w.Push({ThrowIdKind::Launch,0,2800,12,45,56});
    std::vector<ThrowIdRecord> out;
    assert(w.Drain([&](auto row,auto key){assert(key==5);out.push_back(row);})==3);
    assert(out[0].kind==ThrowIdKind::Release&&out[0].seq==1);
    assert(out[1].kind==ThrowIdKind::Launch&&out[1].context==-1);
    assert(ThrowIdToken(out[0].self,5)==ThrowIdToken(out[1].result,5));
    assert(ThrowIdToken(out[1].result,5)!=ThrowIdToken(out[2].result,5));
    assert(ThrowIdToken(0,5)==0);
    assert(w.Drain([](auto,auto){assert(false);})==0);
    for(size_t i=0;i<ThrowIdWindow::kCap;++i) w.Push({});
    assert(w.Dropped()==3);
    w.Begin(9);
    assert(w.Dropped()==0);
    assert(w.Drain([](auto,auto){assert(false);})==0);
}
