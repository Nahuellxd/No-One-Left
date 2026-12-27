// One Dina at a time (2026-12-26, asked for by the user). The story has its own Dina, and scripts wait for her, so she stays in
// the level; while we play she is not shown and the partner is. When the story needs her (a cutscene, or she plays a scripted
// move such as the help up at the freeway, 16:49:21) she is shown and the partner is not, and afterwards the partner goes on
// from where she ended. Off unless asked for. Game-free, unit-tested (tests/storyswap_test.cpp).
#pragma once
#include <cstdint>

namespace coop {

class StorySwap {
public:
    enum class Show : uint8_t { Both, Partner, Story };
    unsigned beginMs = 150, endMs = 1200;
    // on: asked for; partner, story: they are in the level; scene: a cutscene; helps: the story moves her, near us.
    // True when what is to be shown changed.
    bool Update(uint64_t now, bool on, bool partner, bool story, bool scene, bool helps) {
        const Show was = show_;
        if (!on || !partner || !story) { show_ = Show::Both; busyAt_ = quietAt_ = 0; helped_ = false; return was != show_; }
        const bool busy = scene || helps;
        if (busy) { quietAt_ = 0; if (!busyAt_) busyAt_ = now; } else { busyAt_ = 0; if (!quietAt_) quietAt_ = now; }
        if (scene || (busyAt_ && now - busyAt_ >= beginMs)) show_ = Show::Story;
        else if (show_ != Show::Story || (quietAt_ && now - quietAt_ >= endMs)) show_ = Show::Partner;   // a gap between two moves is not the end
        if (show_ == Show::Story) helped_ |= helps;
        ended_ = was == Show::Story && show_ == Show::Partner && helped_;
        if (show_ == Show::Partner) helped_ = false;
        return was != show_;
    }
    // Does her scripted move call for her? It begins with us in one too; once begun, her part goes on while we are near. By
    // herself it does not: log feac64d3, she took up her waiting pose again on the wall after the help was over, and each time
    // we passed below the clone went away.
    bool Helps(bool scripted, bool ours, float metres) const { return scripted && (ours || (show_ == Show::Story && metres < 8.f)); }
    Show Now() const { return show_; }
    bool Ended() const { return ended_; }   // with the last Update: a move of hers is over, the partner goes on from there
private:
    Show show_ = Show::Both; uint64_t busyAt_ = 0, quietAt_ = 0; bool helped_ = false, ended_ = false;
};

} // namespace coop
