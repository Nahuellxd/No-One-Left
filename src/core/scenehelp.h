// The partner plays the story Dina's part of a help up (2026-12-26, asked for by the user: it happens once, so it has to be the
// same time). The story's Dina gets her animations from the game and stays, unseen, because the script waits for her; each is
// given to the partner too. She is shown in the other's place only once she really plays it where the other does; if she does
// not, or stops, the story's Dina is shown again and the rest of the scene is left to her. Game-free (tests/scenehelp_test.cpp).
#pragma once
#include <cstdint>

namespace coop {

class SceneHelp {
public:
    enum class Do : uint8_t { None, ShowPartner, ShowStory, Over };
    unsigned beginMs = 1200, lostMs = 500, waitMs = 2500;
    void Sent(uint64_t now) { if (failed_) return; if (!on_) { on_ = true; shown_ = false; goodAt_ = 0; } sentAt_ = now; }
    // plays: she is in the scene's animation; near: beside the story's Dina; scene: the story still has its turn;
    // moves: the story's Dina is still in her scripted move.
    Do Update(uint64_t now, bool plays, bool near_, bool scene, bool moves = true) {
        if (!on_) { if (!scene) failed_ = false; return Do::None; }
        if (!scene && now - sentAt_ > waitMs) { on_ = shown_ = false; return Do::Over; }
        // Both have done their part: that is the end, not a failure. She stays the one shown and stands still until the turn is
        // over (log feac64d3: the story's Dina was shown for 0.8 s and the clone thrown back to where it had begun).
        if (shown_ && !moves) { goodAt_ = now; if (scene) return Do::None; on_ = shown_ = false; return Do::Over; }
        if (plays && near_) { goodAt_ = now; if (!shown_ && scene) { shown_ = true; return Do::ShowPartner; } return Do::None; }
        const uint64_t since = shown_ ? goodAt_ : sentAt_;
        if (now - since <= (shown_ ? lostMs : beginMs)) return Do::None;
        on_ = shown_ = false; failed_ = true;
        return Do::ShowStory;
    }
    void Reset() { on_ = shown_ = failed_ = false; }
    bool Holds() const { return on_; }      // the scene has her: she is not steered
    bool Shown() const { return shown_; }
    bool Failed() const { return failed_; } // not again in this scene
private:
    bool on_ = false, shown_ = false, failed_ = false; uint64_t sentAt_ = 0, goodAt_ = 0;
};

} // namespace coop
