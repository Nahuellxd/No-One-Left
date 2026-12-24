// Recreated fixture from observed phase records; not the lost original regression.
#include "core/bag_phase_sample.h"
#include <iostream>
#include <vector>
using namespace coop;
int main() {
    BagPhaseShot shot;
    struct Row { BagShotRow kind; BagShotSample sample; BagShotEnd end; unsigned seen; };
    std::vector<Row> rows;
    auto sink=[&](BagShotRow k,const BagShotSample& s,BagShotEnd e,unsigned seen){
        rows.push_back({k,s,e,seen});
    };
    const auto zero=BagG1::Returned(0);
    shot.Arm();
    shot.Observe({763328,zero,{}},false,{},sink);
    shot.Observe({763375,zero,BagG1::Returned(0xa02bef1bd87c99f0ULL)},true,BagGraphPhase::Opening,sink);
    shot.Observe({764843,zero,BagG1::Returned(0xefa56fbec7d56a2cULL)},true,BagGraphPhase::Loop,sink);
    shot.Observe({774421,zero,BagG1::Returned(0x87818a2f9e95e5d5ULL)},false,BagGraphPhase::Closing,sink);
    if (rows.size()!=5 || rows[0].sample.base || rows[4].seen!=15 ||
        rows[4].end!=BagShotEnd::CycleEnded) return 1;
    for (int i=0;i<4;++i) {
        if (rows[i].sample.g1.kind!=BagG1::ZeroUncertain || rows[i].sample.g1.id!=0) return 2;
    }
    if (rows[1].sample.base->id!=0xa02bef1bd87c99f0ULL ||
        rows[2].sample.base->id!=0xefa56fbec7d56a2cULL ||
        rows[3].sample.base->id!=0x87818a2f9e95e5d5ULL) return 3;
    std::cout<<"PASS Historia fixture: 4 phase rows, 3 states, no observed gesture ID\n";
}
