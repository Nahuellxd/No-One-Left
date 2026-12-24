#pragma once
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace coop {
struct FlightXYZ { float x=0,y=0,z=0; };
struct FlightWire {
    uint64_t section=0;     // world/task fingerprint; local object identifiers never go on the wire
    uint32_t launch=0;      // monotonic per running mod; zero reserved
    uint16_t sample=0;      // zero = emission, then live samples
    uint16_t age=0;         // elapsed on sender, not a synchronized clock
    FlightXYZ start{}, p{};
    bool Valid() const {
        const auto valid=[](FlightXYZ v) {
            const auto f=[](float x){return std::isfinite(x)&&std::abs(x)<=1e6f;};
            return f(v.x)&&f(v.y)&&f(v.z);
        };
        if (!section || !launch || sample>128 || age>=2500 || !valid(start) || !valid(p)) return false;
        if (!sample) return !age && start.x==p.x && start.y==p.y && start.z==p.z;
        return true;
    }
};
inline uint64_t FlightSection(std::string_view world,std::string_view task) {
    if (world.empty() || world=="world-game-start" || task.empty()) return 0;
    uint64_t h=0xcbf29ce484222325ULL;
    const auto add=[&](std::string_view s){
        for (unsigned char c:s) {
            if (c>='A' && c<='Z') c+=('a'-'A');
            h=(h^c)*0x100000001b3ULL;
        }
    };
    add(world);h=(h^0xffu)*0x100000001b3ULL;add(task);
    return h;
}
class FlightInbox {
    std::optional<FlightWire> last_;
public:
    void Reset() {last_.reset();}
    bool Push(const FlightWire& s,uint64_t section) {
        if (!s.Valid()||s.section!=section) return false;
        if (last_) {
            const uint32_t delta=s.launch-last_->launch;
            if (delta>=0x80000000u || (!delta && (s.sample<=last_->sample || s.age<last_->age ||
                s.section!=last_->section || s.start.x!=last_->start.x || s.start.y!=last_->start.y || s.start.z!=last_->start.z))) return false;
        }
        last_=s;return true;
    }
};
} // namespace coop
