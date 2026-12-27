// Everything that touches TLOU2's memory lives here.
// Addresses come from config/offsets.ini as byte patterns + field offsets,
// so new reverse-engineering results drop in without a rebuild.
// Each feature reports whether it is mapped; unmapped features are no-ops.
#pragma once
#include "mod/glass.h"
#include "core/reach.h"
#include "core/throwcue.h"
#include "core/throwdiag.h"
#include "core/quickthrow.h"
#include "core/gesturesync.h"
#include "core/healwatch.h"
#include "core/config.h"
#include "core/protocol.h"
#include "core/glide.h"
#include "core/sprintfollow.h"
#include "core/doorsync.h"
#include "core/movefollow.h"
#include "core/storyswap.h"
#include "core/scenehelp.h"
#include "core/viewstuck.h"
#include <unordered_set>
#include "core/enemydeath.h"
#include "core/enemy_report_outbox.h"
#include "core/clonedrive.h"
#include "core/clonecontext.h"
#include "core/clonestart.h"
#include "core/enemyscene.h"
#include "core/storydina.h"
#include "core/combatsync.h"
#include "core/npccombat.h"
#include "core/baggraph.h"
#include "core/bag_phase_sample.h"
#include "core/bagmotion.h"
#include "core/bagreceiver.h"
#include "core/traversal.h"
#include "core/combat.h"
#include "core/weaponsync.h"
#include <atomic>
#include <map>
#include <memory>
#include "core/lookguard.h"
#include "core/wishhold.h"
#include "core/meleepair.h"
#include "core/solopartner.h"
#include "core/healreplay.h"
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace coop {

struct BridgeFeatures {
    bool localPlayer = false;   // read the player's position/yaw/health
    bool teleport = false;      // write the player's position
    bool puppet = false;        // drive the companion NPC as a remote player
    bool worldPack = false;     // know which chapter is loaded
    bool objective = false;     // know the current objective / transition
    bool combat = false;        // know when enemies are engaged
};

unsigned LoadMode();       // how the last one was asked for: 4 a save from the pause menu, 10 to the main menu
unsigned LoadRequests();   // loads the game has begun since we are here
class GameBridge {
public:
    bool Init(const Ini& offsets);
    void Shutdown();   // undo code patches; call before the DLL unloads

    // Companion (M3). Both run on a game fiber and log what they find.
    void QueueBuddyReport();
    void QueueStoryDina(std::optional<Vec3> host, bool correct);
    std::optional<Vec3> TakeStoryDina();
    std::mutex storyMu_;
    std::optional<Vec3> storySample_;
    uint64_t storyAt_ = 0;
    std::atomic<uint64_t> storyQuietAfter_{0};
    StoryDrift storyDrift_;
    std::atomic<bool> storyActive_{false};
    void QueueBuddyTeleport(const Vec3& pos, float yaw);

    // Levels (M4): poll LevelMgr's loaded-level list and log loads/unloads.
    void PollLevels();
    void DumpLevels();        // detail for working out the Level layout
    // Story tasks: GameTaskGraphMgr (global, rva-relative) -> graphs -> active subnode.
    void DumpTasks();
    void PollTasks();
    // Cinematic (IGC) playing, from CinematicMgr as the cinematic-playing? native reads it.
    bool InCinematic();
    void PollCinematic();
    bool rawCinematic();
    // M5 research: log the dev-menu spawn-character list (DC data) and its gate.
    void QueueSpawnListDump();
    // Spawners in loaded levels (Level+256 -> {+8 EntitySpawner**, +16 count}); filter by text.
    void DumpSpawners(const std::string& filter);
    // Research: call a script native at <rva> with args on a game fiber and log its result.
    // Args: "sid:<name>" (FNV-1a symbol), numbers (0x.. or decimal). Build-pinned.
    void QueueNativeCall(const std::string& line);
    // Research: describe a process pointer; with here=true teleport it beside the player.
    void QueueProcess(uintptr_t proc, bool here, float metres = 2.f);
    // The process a spawner spawned: spawner+96 handle {node, id@+104}; process = *(node+8).
    void QueueSpawned(const std::string& spawner, bool here, float metres = 2.f);
    // Which NPC the network puppet drives: the story buddy (empty) or a spawner's NPC.
    void SetPuppetSpawner(const std::string& spawner) { puppetSpawner_ = spawner; }
    // Give the companion her AI back (partner left, session ended, mod unloading).
    void ReleasePuppet();
    // Self mode: stand this far ahead of the hidden player (out of the camera's NPC fade).
    void SetSelfOffset(float metres) { selfOffset_ = metres; }
    // Character+0x9BC: when set, the camera's near-NPC fade skips that character
    // (gate at the top of rva 0x1CE32A0). Lets the companion stand on the player's spot.
    void SetNoCameraFade(bool on) { noFade_ = on; noFadeLogged_ = false; }
    std::atomic<bool> noFade_{true};
    bool noFadeLogged_ = false, colliderOff_ = false, playerIgnoring_ = false, navIgnoreLogged_ = false;
    unsigned long long lastIgnoreAt_ = 0;
    uintptr_t noFadeOn_ = 0;
    // npc-move-to (native rva 0x63F0E0): walk/run an NPC (by name) to a point beside the player.
    void QueueMoveTo(const std::string& npcName, float metres, int motion, int goal = 0, bool inScript = true);
    // Which Npc* a script NPC argument resolves to (arg reader rva 0x3FF7D0).
    void QueueResolveNpcArg(const std::string& name);
    // Log the state-script context seen inside a script native call.
    void QueueScriptContextReport();
    // Research: list process pointers stored inside the player (children, attachments).
    void QueuePlayerLinks();
    // Hide/show the player's body, weapons and every prop object (hair, hood, backpack).
    void QueuePlayerVisible(bool visible, bool quiet = false);
    int WalkSubtreeSetVisible(uintptr_t root, bool visible, bool quiet = false);
    std::vector<uint32_t> playerAttachIds_;
    std::unordered_map<uint32_t, int> attachOwner_;   // attachable id -> 0 Dina, 1 player, 2 clone
    uint64_t hideSig_ = 0;
    std::atomic<int> stance_{0};          // 0 stand, 1 crouch, 2 prone
    std::atomic<bool> aiming_{false}, stanceQueued_{false};
    int lastDemeanor_ = -1;
    Vec3 moveRefPos_; unsigned long long moveRefAt_ = 0; bool movingNow_ = false, lastRemoteMoving_ = false;
    // standdem <n>: demeanor for a standing partner (-1 = uneasy where the level is tense). Default 0:
    // uneasy (1) made her flick between crouch and stand every second in the tunnels (recorded 06:49).
    int standDemeanor_ = 0;
    unsigned long long lastDemeanorAt_ = 0, stopSince_ = 0, lastDemOverrideLog_ = 0;
    uint32_t lastDemOverrides_ = 0;
    Vec3 stopTarget_;
    bool parked_ = false;
    // Shots (2026-10-17): this PC's trigger, counted for PlayerState, and the other PC's
    // shots replayed by its stand-in NPC (the buddy on the host, the host body on the partner).
    void PollFiring();
    void MirrorShots(const std::string& npc, uint64_t target, int n);
    // The other player's weapon on the stand-in NPC (core/npccombat.h): draws a gun or the melee weapon, reloads.
    void MirrorNpcCombat(const std::string& npc, uint8_t slot, const CombatWire& w);
    std::map<uint8_t, NpcCombatMirror> npcCombat_;
    ShotCounter shotCounter_;
    std::atomic<bool> firing_{false}, firingQueued_{false};
    std::atomic<float> aimYaw_{0}, aimPitch_{0};   // our aim direction (PollFiring)
    std::atomic<uint64_t> ownWeapon_{0};            // our weapon in hand, or the aimed throwable (PollFiring)
    uint32_t lastThrowsLogged_ = 0;
    std::atomic<float> cloneAimYaw_{0}, cloneAimPitch_{0};   // the other player's, for the clone
    bool cloneAimOverride_ = true;   // [clone] AimOverride: point the clone's camera with the aim override
    bool cloneAimSet_ = false;
    float cloneAimYawSign_ = 1.f, cloneAimPitchSign_ = -1.f;   // [clone] AimYawSign / AimPitchSign
    int cloneAimOrder_ = 0;          // [clone] AimOrder: 0 = override(pitch, yaw), 1 = override(yaw, pitch)
    std::atomic<uint8_t> shots_{0};
    std::atomic<uint64_t> shotTarget_{0};
    std::map<uint8_t, uint8_t> lastShotsSeen_;   // per remote slot
    unsigned long long lastShotLog_ = 0, lastTargetLog_ = 0;
    // A mirrored shot that hits an enemy must not count twice: the shooter's own PC already
    // reports its hit. Health before the stand-in's shot, kept for kFireGuardMs.
    std::mutex fireGuardMu_;
    std::map<uint64_t, std::pair<unsigned long long, float>> fireGuard_;
    bool FireGuardHp(uint64_t sid, float* hp);
    void SetFireGuardHp(uint64_t sid, float hp);
    Vec3 selfPrevPos_, selfVel_;
    unsigned long long selfPrevAt_ = 0, lastSelfLog_ = 0;
    float selfLead_ = 1.8f;   // metres ahead of a moving player to aim (move-to arrival slowdown)
    void SetSelfLead(float s) { selfLead_ = s; }
    float selfNudge_ = 0.f;   // fraction of her error pulled per tick by writing Process+0x130; no effect in game (overwritten), off
    bool selfDir_ = true;
    float remoteScale_ = 0.f;   // remotescale <s>: fixed speed scale for the remote body (0 = auto)
    bool remoteCatch_ = false, catchUp_ = false;   // remotecatch on|off: slowed run to close a walk lag (no gain, 07:36)
    bool remoteSnap_ = true;   // remotesnap on|off: snap her heading when she starts off facing away
    unsigned long long catchSince_ = 0;
    bool remoteDir_ = true;   // remote body: move-in-direction steering (off = move-to only)
    float selfDirLead_ = 1.5f;   // loop selftest 2026-10-14: 0.5 -> 1.6 m mean at a run, 2.0 -> 1.5 m
    bool dirActive_ = false, runGait_ = false;
    int lastGait_ = -1;
    float selfWalkSpeed_ = 1.4f, selfRunSpeed_ = 3.3f;   // her nominal pace per gait (m/s), see self log
    float selfSpeedGain_ = 1.0f;
    Vec3 lastDir_;   // heading of the last move-in-direction order
    int selfStyle_ = 1;   // 0: gait from her error, re-send every 300 ms; 1: gait from player speed + speed scale                          // m/s of pace change per metre ahead/behind
    float lastScale_ = 1.f; unsigned long long lastScaleAt_ = 0;
    Vec3 herPrevPos_, herVel_; unsigned long long herPrevAt_ = 0;     // steer with npc-move-in-direction while the player moves
    void SetSelfDir(bool on) { selfDir_ = on; }
    unsigned long long nudges_ = 0;
    void SetSelfNudge(float f) { selfNudge_ = f; }
    float selfOffset_ = 0.f;   // 0 = exact spot, needs noFade_
    unsigned long long lastAimAt_ = 0, lastFaceAt_ = 0;
    bool aimingNow_ = false;
    uint64_t lastWeaponUpAt_ = 0;   // aiming partner: npc-weapon-up is re-sent every second
    // Make every attachable in the world visible again (undo a bad hide).
    void QueueShowAllAttachables();
    void QueueAttachOwners();
    std::atomic<bool> cloneRespawnReq_{false};
    bool PartnerFar();        // reported spot > [clone] FarMetres from this PC's own player
    float cloneFarMetres_ = 150.f;
    PartnerDistanceGuard partnerDistance_;
    void StartCollisionTest();
    void QueueFacePartner();
    unsigned long long collTestUntil_ = 0, lastClosePosLog_ = 0;
    float collMin_ = 1e9f;
    void QueueKillClone();   // debug: kill-entity 'player-2' (clonerespawn)
    // Show every attachable within 2.5 m of the companion and her own meshes; log names.
    void QueueShowCompanion(bool visible = true, float radius = 2.5f, bool quiet = false);
    // load-level / is-level-loaded? on a package name (e.g. dina-player-skel), logged.
    void QueueLoadPackage(const std::string& name, bool load, bool log = true);
    // Want an actor package (WantLoadInfo type 2), as level-dependent actors are loaded.
    void QueueLoadActor(const std::string& name);
    void QueueUnwant(const std::string& name, int times = 1);
    // Hide the story companion (meshes off, no collision, AI kept) or show her again.
    void QueueCompanionHidden(bool hidden, bool keepAi = false);
    // Plot moments of the story companion (clone mode): in a scripted anim
    // (npc-is-in-scripted-anim?, rva 0x63C270) or inside an action pack such as a boost or a door
    // (npc-get-entered-ap-type, rva 0x636280; 0 = none). Polled into these.
    void QueuePlotState(const std::string& npc);
    std::atomic<bool> plotScripted_{false};
    std::atomic<uint64_t> plotAp_{0};
    std::atomic<bool> plotQueued_{false};
    void QueuePlayerToBuddy(unsigned index);   // teleport player <index> onto the story companion's spot
    void QueueVoxNames();
    void QueueTreeOf(const std::string& spawner, int moveToOff = 0);
    void QueueRehome(const std::string& spawner, const std::string& levelName);
    void QueueSpawnWithLook(const std::string& spawner, const std::string& look, bool nearPlayer = false);
    bool MoveSpawnerTo(const std::string& spawner, const Vec3& at);   // script context
    // Spawn a plain NPC wearing a player look, make it friendly and drive it as the remote body.
    void DropRemoteBody(const std::string& spawner = {});
    void QueueRemoteBody(const std::string& spawner, const std::string& look);
    // M6 enemy sync, keyed by spawner-name FNV ids. Host: QueueEnemySnapshot collects
    // health/death of every spawned "npc-" spawner; TakeEnemyOut hands it to the session.
    // Partner: ApplyEnemyStates follows the host and stages origin-bound client reports.
    // partner = true: the partner's own scan. Enemies alive here that the host never listed
    // are reported (kReportSpawned) so the host spawns them too.
    void QueueEnemySnapshot(bool partner = false, Session::DamageOrigin origin = {});
    std::vector<EnemyState> TakeEnemyOut(uint32_t& epoch);   // empty if the scene or the peers changed since the scan
    void ApplyEnemyStates(const std::vector<EnemyState>& v, uint32_t epoch, Session::DamageOrigin origin);
    void ApplyEnemyDamage(const EnemyDamage& d);
    // Host: where the partner's PC has the enemies it owns (core/enemyplace.h).
    void ApplyPartnerPlaces(const std::vector<EnemyState>& v, uint32_t epoch);
    std::vector<EnemyState> TakePlacesOut(uint32_t& epoch);   // partner: the same, to send
    bool enemyPlaces_ = true;                  // [sync] EnemyPositions
    // Attacks on enemies, from the attack hooks on whatever thread the game sends them.
    uint64_t OnEnemyAttack(uint64_t info, uint64_t target, const char* name, bool clone, bool posted, uint32_t kind, AttackPassFn pass);
    void OnCloneBurn(uint64_t player, uint64_t event, uint64_t info, CloneBurnPassFn pass);
    void FlushEnemyReports(Session& session) { damageOut_.Flush(session, enemyScene_.Now().scene); }
    // Which run of the enemies we are in (core/enemyscene.h). Session thread only.
    void NewEnemyScene(const char* why, bool settle);
    void NewEnemyPeers() { enemyScene_.NewEpoch(); }
    void ForgetHostEnemyEpoch() { hostEnemyEpoch_.Reset(); }

    bool InstallGlass(); void QueueGlass(std::vector<GlassSeen> seen, std::vector<GlassBreak> tries);   // core/glass.h
    std::vector<std::pair<GlassBreak, GlassDid>> TakeGlassTried(); std::vector<std::pair<GlassBreak, GlassDid>> glassTried_;    
    // The hand that takes something (core/reach.h): ours for the other PC, theirs on the clone.
    bool reachOn_ = true; std::atomic<int> useKey_{0}; std::vector<Reach> TakeReaches(); void QueueReach(const Reach& r);
    void WatchReach(unsigned long long now, uintptr_t p0, uint64_t state); void TickReach(unsigned long long now);
    // Drawers, cabinets, lockers.
    std::vector<Opened> TakeOpened(); void QueueOpened(const Opened& o, bool again = false); void WatchOpen(unsigned long long now, uintptr_t p0, uint64_t state); void TickOpen(unsigned long long now);
    std::atomic<unsigned long long> openHold_{0}; std::atomic<bool> openPlace_{false}; std::unordered_set<uint64_t> openedHere_; unsigned openLoads_ = 0;
    OpenWatch openWatch_; std::vector<Opened> openOut_, openIn_; Opened opening_; Vec3 openSpot_; float openYaw_ = 0; bool openAgain_ = false, openBody_ = false; int openStep_ = 0; unsigned long long openAt_ = 0, grabAt_ = 0; uint64_t openSeen_[3] = {};
    std::atomic<int> openAsk_{0};   // dina cajon: 1 asked; 2 done; 3 nothing near; 4 open already
    struct Parts { uint64_t thing = 0, clip = 0; Place last[9]; bool has[9] = {}; float path = 0, length = 0; bool hers = false, any = false; unsigned long long from = 0, rowAt = 0; ClipRun run; } parts_;
    ArmWatch arm_; ArmProbe armProbe_; std::atomic<uintptr_t> armWatchAt_[2]{}; std::atomic<int> armWatchWant_{0}; bool armSide_ = false; unsigned long long armWatchLater_ = 0; void WatchArm(int why); uint64_t openTail_ = 0; void TickOpenTail(unsigned long long now); void LookAtArm(unsigned long long now); void SayArm();
    RealOpen realOpen_; bool realOff_ = false, realNot_ = false; std::atomic<int> openDone_{0};   // 1 open for our player too, 2 only seen open
    bool SendTo(uintptr_t thing, uintptr_t as, uintptr_t sender, const Heard& h); void SayCalls(const char* when);
    bool RealOpenBegin(unsigned long long now, uintptr_t her); void RealOpenTick(unsigned long long now, uintptr_t her); void SayContainer(const char* when, uint64_t thing);
    std::string LoadState();   // for the log of a load that does not end
    void WatchParts(unsigned long long now, uint64_t thing, uint64_t clip, bool hers, float length); void TickParts(unsigned long long now);
    std::vector<std::pair<Opened, Place>> openKnown_; uint64_t openNear_ = 0; int herWay_ = 0; Lately openLately_; bool openSure_ = false, deathWatch_ = false;
    void HandOut(unsigned long long now, uintptr_t her, uint64_t gesture); void TickHand(unsigned long long now, uintptr_t her); int herReachTry_ = 0; const Hand* ownHand_ = nullptr;
    ReachWatch reachWatch_; std::vector<Reach> reachOut_, reachIn_; std::mutex reachMu_; std::atomic<uint64_t> ownReach_{0}; std::atomic<bool> copyGiven_{false};
    uint64_t reachThing_ = 0, reachSeen_[6] = {}, herReach_ = 0; bool reachThere_ = false; int reachRows_ = 0; unsigned long long herReachAt_ = 0; char reachLayers_[1024] = {};
    // Attack records from the attack hooks (core/combat.h): named on the game fiber and logged, alike ones merged.
    void QueueLogAttacks(std::vector<AttackRecord> recs, uint32_t droppedFromRing);
    void QueuePickupCheck(uint64_t sid, const std::string& name, bool despawn);
    std::mutex enemyMu_;
    std::vector<EnemyState> enemyOut_;
    std::vector<EnemyState> placesOut_; uint32_t placesEpoch_ = 0;   // with enemyMu_
    std::map<uintptr_t, uint64_t> enemyProcs_; // with fireGuardMu_: the game shortens long process names, the spawner's is whole
    std::map<uint64_t, float> ownDealt_;       // with fireGuardMu_: health our own hits took, until the next list
    uintptr_t enemyProcess(uint64_t sid);
    void startDeath(uint64_t sid, std::optional<Vec3> at = {});   // at: where it died on the other PC
    void stepDeaths();
    EnemyDeaths deaths_;                      // script context only, and so are the bodies looked at
    struct Body { uintptr_t proc = 0; uint32_t id = 0; unsigned long long at = 0; const char* whose = ""; Vec3 pos; };
    std::map<uint64_t, Body> deathProcs_;
    std::set<uint64_t> dying_;                // guarded by fireGuardMu_: dead on the other PC, a copied blow may finish it here
      // script context
    void bringEnemy(uint64_t sid, const EnemyState& e, const Vec3& me);
    void guardHp(uint64_t sid, float hp);      // keep this health while a copied hit may still land
    float takeOwnDealt(uint64_t sid);
    std::atomic<unsigned> hitLogs_{0};
    EnemyReportOutbox damageOut_;
    EnemyTicket enemyOutTicket_;               // with enemyMu_
    EnemySceneClock enemyScene_;
    HostEnemyEpoch hostEnemyEpoch_;            // partner, session thread
    EnemyTables enemies_;                      // game fiber
    std::atomic<bool> enemySnapBusy_{false};
    std::string PickBodySpawner();   // script context
    void QueueAutoBody(const std::string& look);   // keep a live remote body wearing `look`
    void RunPickBody();   // pickbody: dry run of PickBodySpawner
    std::set<std::string> badBodySpawners_;
    std::wstring bodyFile_;   // tlou2-coop\body.txt: spawner of the current body, kept across reloads
    bool bodyFileChecked_ = false;
    // Partner's PC: speaker names of the host's character ("player", "ellie"). Their lines
    // are remapped to the body that stands in for the host (dialog facts hook).
    std::vector<std::string> hostSpeakers_;
    void MapHostSpeech(const std::string& bodySpawner);
    bool autoBodyBusy_ = false;
    int autoBodyTries_ = 0;
    unsigned long long autoBodyAt_ = 0;
    void QueueNpcState(const std::string& name, int faction);   // npcstate <npc> [faction]
    bool companionHidden_ = false, companionLogged_ = false;
    // Make the local player wear a No Return look (e.g. dina-player): load its packages, poll the request.
    // Packages from looks.ini (tools/looks.py); empty = the built-in Dina table.
    void StartLookSwap(const std::string& look, const std::vector<std::string>& packages = {});
    void PollLookSwap();
    std::atomic<bool> deferSetup_{false};
    struct LookJob {
        std::atomic<bool> active{true}, queued{false}, resetQueued{false};
        LookGuard guard;
        std::string look;
        std::vector<std::string> packages;
    };
    std::shared_ptr<LookJob> lookJob_; // owned by worker, retained by queued callbacks
    void CancelLookSwap();
    std::atomic<uint64_t> peerPositionAt_{0};
    void QueueLookState();
    void QueueSpawnInfoReport();
    void QueueCharacterInfo(unsigned index);
    // Second player research (2026-10-17): SpawnPlayer (rva 0xDC1440) with a player index > 0,
    // the way spawn-player does it for index 0 but without killing the current player.
    CloneSlot ReadCloneSlot(unsigned index = 1);
    // Her last second, from the mod's thread: the game removed her and nothing said why (2026-12-22 19:23).
    void SampleClone(unsigned long long now, const CloneSlot& slot, bool present);
    struct CloneSample { unsigned long long at = 0; uintptr_t process = 0; uint32_t pid = 0; Vec3 pos{}, own{}; uint64_t state = 0, base = 0; };
    CloneSample cloneSamples_[32]; unsigned cloneSampleN_ = 0; bool cloneSampled_ = false;
    void QueueSpawnPlayer(unsigned index, const std::string& art, bool testDinaInit = false,
                          std::optional<CloneSlot> expected = std::nullopt);
    void QueuePlayerTable();
    // Engine joypad slots: component 1 + 0x520, 0x2570 bytes each (sub_141D95E60). Slot 2 =
    // player 0's pad, slot 3 = player 1's. padmirror copies 2 into 3 each tick (input test).
    uintptr_t JoypadSlot(int slot);
    void TickPadMirror();
    bool padMirror_ = false;
    // clonedrive on|off: the other player's stick drives player 1 (slot 3).
    // Weapon actions (core/weaponsync.h): the partner's weapon, own-throw count and state, from their PlayerState.
    void SetCloneWeapon(uint64_t weapon, uint32_t throws, uint64_t state, bool aimingThrowable);
    bool cloneWeaponActions_ = true;            // [clone] WeaponActions: aim, fire, throws, melee and weapon copied
    void SetCloneMove(float x, float z, uint64_t held = 0, const Vec3* pos = nullptr, float yaw = 0, bool moving = false, int stance = -1, float aimYaw = 0, float aimPitch = 0, uint8_t flags = 0, uint64_t state = 0, uint32_t clock = 0);
    std::atomic<bool> cloneAimingFlag_{false}, cloneFiringFlag_{false};
    // Stance sync ([clone] StanceSync): crouch is a toggle, so passing the B button through let the
    // clone's stance drift from the other PC's (crawling on one PC, crouching on the other, 12:06).
    // Instead B is pressed for her until her stance matches the other player's (0 stand, 1 crouch, 2 prone).
    bool cloneStanceSync_ = true;
    bool cloneCatchUpSprint_ = false;
    // [clone] Smooth (core/glide.h): her place follows the partner's every frame; a teleport only when that cannot work.
    bool cloneSmooth_ = true;
    PartnerTrack track_;                       // guarded by cloneMu_
    SnapRule snapRule_;
    std::optional<FramePlace> FrameOf(uintptr_t p) const;
    std::optional<Vec3> PlaceOf(uintptr_t p) const;
    static void AfterUpdate(uintptr_t player, int index);
    void OnAfterUpdate(uintptr_t player, int index);
    static void BeforeUpdate(uintptr_t player, int index);
    void GlideWrite(uintptr_t player, const FramePlace& frame, uint64_t now);
    PlaceProbe probe_;                         // which way of writing her place holds (drive tick only)
    std::atomic<uint8_t> glideWay_{PlaceProbe::None};
    std::atomic<uintptr_t> placeWatchAt_{0}; bool placeWatched_ = false;
    // Sprinting after a sprinting partner (core/sprintfollow.h) and opening the doors they open (core/doorsync.h).
    bool cloneSprint_ = true, cloneDoors_ = true;
    SprintFollow sprint_; SprintFollow::Way sprintWaySaid_ = SprintFollow::kWays; bool sprintProvenSaid_ = false, sprintRestSaid_ = false;
    float partnerSpeed_ = 0; std::atomic<bool> sprintQueued_{false};
    void QueueCloneSprint();
    MoveFollow move_;                          // guarded by cloneMu_
    std::atomic<uint64_t> partnerDoor_{0};     // the door the partner opens, by name
    DoorFollow door_;                          // guarded by cloneMu_
    std::atomic<int> doorAsk_{0}, ladderAsk_{0}; std::atomic<uint64_t> ownNear_{0}; std::atomic<unsigned long long> ownNearAt_{0}; bool ownDoor_ = false; int doorFaults_ = 0;   // the last four: script context
public:
    uint64_t OwnNear() const;   // what our player could use now
    void SetPartnerDoor(uint64_t state, uint64_t name) { if (state == kStateDoor) partnerDoor_ = name; }
    void WatchStoryPartner(unsigned long long now, uint64_t own);
    void TickStorySwap(unsigned long long now, uint64_t own);
    void TickSceneHelp(unsigned long long now, uintptr_t me, uintptr_t dina, uintptr_t clone, bool ours, bool cine, bool scripted);
    void ShowStoryDina(uintptr_t dina, bool visible, bool news);   // script context
    void AskDoor(uintptr_t p1, int way);
    void AskLadder(uintptr_t p1, int way);
    void WatchOwnDoor(unsigned long long now, uint64_t state);
    uint64_t ownDoorPrev_ = 0;
    std::mutex ownPlaceMu_; Vec3 ownPlace_; float ownPlaceYaw_ = 0; uint64_t ownPlaceAt_ = 0;
    GlideStep glide_; uint64_t glideAt_ = 0; float glideDt_ = 0; Vec3 glideFrom_, glideStep_;   // her update only
    std::atomic<unsigned long long> glideUntil_{0};
    std::atomic<float> glidePushed_{0}, glideKept_{0}, glideAsked_{0}; std::atomic<uint32_t> glideFrames_{0};
    float glideSum_ = 0, glideWorst_ = 0; unsigned glideCount_ = 0; unsigned long long glideLogAt_ = 0;
    bool cloneStandTurn_ = true;          // [clone] StandTurn: standing, turn her to where the other player looks
    bool cloneLookAnswer_ = false;        // [clone] LookAnswer: answer her aim queries with their camera look always
    unsigned long long lastFaceYawLog_ = 0, lastStandTurn_ = 0, lastStandTurnLog_ = 0;
    bool faceTrace_ = false; unsigned long long lastFaceTrace_ = 0, lastLookMoveAt_ = 0; float lastTraceLook_ = 0;   // facetrace on|off
    float cloneStandTurnStep_ = 0.f;      // [clone] StandTurnStep: rad per 80 ms step (0 = one snap, the owner-checked baseline)
    bool cloneStandTurnToBody_ = false;   // [clone] StandTurnTo = camera (default; owner 13:30: "relative to the actual screen on PC-B") | body
    bool standTurning_ = false;
    JumpDetector jumpDet_;
    JumpFromState jumpState_;              // jump from the own player's "Jump" state (speed is the fallback)
    TraversalCopy traversal_;
    WeaponPress weaponPress_;                   // throw (RT) and melee (X) presses for the clone
    WeaponEquip weaponEquip_;                   // her weapon follows the partner's (script-context task only)
    std::atomic<uint64_t> partnerWeapon_{0};
    uint64_t throwableHold_ = 0;                // the throwable the partner last aimed ...
    unsigned long long throwHoldUntil_ = 0;     // ... the clone keeps it in hand until then: the throw count reaches us after their weapon reverted
    std::atomic<bool> equipBusy_{false};
    unsigned long long equipAt_ = 0;
    void QueueCloneEquip();
    bool cloneTraversal_ = false;
    uint32_t lastCamFaults_ = 0;
    unsigned long long lastBadSpotLog_ = 0;   // SetCloneMove: a broken spot from the other PC (SpotSane)
    unsigned long long jumpGraceUntil_ = 0, airborneSince_ = 0;   // no drift snap while she jumps/falls (position is jump-frame)
    bool cloneCameraAnswer_ = false;       // [clone] CameraAnswer: answer player 1's camera locator (off until seen live)
    unsigned long long lastCamAnswerLog_ = 0;
    // While the partner aims, player 1's empty camera answers with one along their aim, so her pose has a slope to follow.
    // [clone] AimCamera, `aimcamera on|off`. Seen live in test 19 (one PC).
    bool cloneAimCamera_ = true;
    bool aimDiag_ = false;                 // `prueba`: log both poses and who asks for the aim
    int cameraLooks_ = 0;                  // CameraLooks of our own camera, 0 = not learned yet
    bool aimCameraOn_ = false, aimPoseQueued_ = false;
    unsigned long long aimPoseAt_ = 0, aimAskAt_ = 0;
    bool TickAimCamera(uintptr_t her, bool aiming, float yaw, float pitch);
    void MeasureAimPose(float yaw, float pitch);
    bool cloneKickJumpProbes_ = true;      // [clone] KickJumpProbes: run her jump probes each tick (only with Traversal on)
    bool kickProbeFailLogged_ = false;          // [clone] Traversal: copy jumps/climbs as button presses (off: 10-20 07:20 crash)
    YawLead yawLead_;                      // partner camera yaw, led by its turn rate (guarded by cloneMu_)
    float cloneFaceLead_ = 0.15f;          // [clone] FaceLead: seconds of lead on the standing-turn target              // receiver: partner state -> button presses on the clone
    std::atomic<uint64_t> ownState_{0};    // own player state, sampled on the game fiber (PollGestures)
    std::atomic<bool> ownJumpSeen_{false};
    uint64_t lastOwnState_ = 0;
    bool jumpSentPrev_ = false;
    unsigned lastJumpDbgDt_ = 0;
    unsigned long long jumpTraceUntil_ = 0;
    float lastStateY_ = 0, maxRise_ = 0; unsigned long long lastStateYAt_ = 0, lastRiseLog_ = 0;
    bool cloneJumpedPrev_ = false;
    unsigned long long cloneJumpUntil_ = 0;
    bool cloneAnimLog_ = false;           // animlog on|off: log anim state changes (jump research)
    uint64_t lastAnimState_[2] = {};
    std::string lastAnimLayers_[2];      // animlog: active anim layers per player (idle fidget research)
    float lastY_ = 0; unsigned long long lastYAt_ = 0, lastVyLog_ = 0;
    bool cloneFaceForce_ = false;         // [clone] FaceForce: desired facing through her movement controller (leak into player 0 was the unlocked race; 10-20 live: none)
    bool cloneFaceStored_ = false;        // FaceForce = stored: through her stored facing (sub_140C34C80), no force globals, no lock
    unsigned cloneStandTurnMs_ = 80;     // [clone] StandTurnMs: ms between steps (0 = every tick)
    unsigned long long lastCmdMoveAt_ = 0, localMoveAt_ = 0, herWalkAt_ = 0, stickOnAt_ = 0;
    bool cloneCatchUp_ = true;            // [clone] CatchUp: steer toward the other player's spot
    float cloneAimSign_ = 1.f;            // [clone] AimSign: right stick direction that turns her toward the target yaw
    unsigned long long lastAimLog_ = 0, lastErrLog_ = 0;
    std::atomic<int> cloneWantStance_{-1};
    unsigned long long stanceBUntil_ = 0, stanceNextAt_ = 0;
    Vec3 cloneTarget_; float cloneTargetYaw_ = 0; bool cloneTargetMoving_ = false, cloneHasTarget_ = false;
    unsigned long long cloneFixAt_ = 0, cloneStillSince_ = 0, cloneNotMovingAt_ = 0, lastStaleStickLog_ = 0, cloneStickOnAt_ = 0, lastStrafeLog_ = 0, lastAimTurnAt_ = 0, lastAimTurnLog_ = 0;
    bool cloneStrafeForce_ = false;   // the controller force spins her while she walks (see strafeWrite)
    unsigned long long strafeWriteUntil_ = 0;
    bool cloneStrafeWrite_ = true;    // [clone] StrafeWrite: write her rotation per frame while they strafe
      // force her facing while she walks when they strafe (toggle: strafeforce on|off)
    bool cloneAimHold_ = true;   // [clone] AimHold: while they aim and she stands, write her body yaw = their aim yaw each frame
    bool cloneAimTurn_ = false;  // [clone] AimTurn: ONE same-spot turn when they start aiming off-heading (stepping resets her aim state)
    bool aimPrevNow_ = false, aimTurnedThisAim_ = false;
    unsigned long long lastAimStickLog_ = 0;
    bool cloneAimStick_ = false;  // [clone] AimStick: right-stick turn to their aim yaw also with the aim override on
    float aimStickSign_ = 1.f;
    unsigned long long aimSignCheckAt_ = 0;
    float lastAimSignErr_ = 0.f;
    std::mutex cloneMu_;
    std::atomic<uint64_t> cloneHeld_{0};
    Vec3 plotEndPos_; float plotEndYaw_ = 0; std::atomic<bool> plotEndReady_{false};   // host: send the partner here
    void TickCloneDrive();
    void TickDinaMotion();
    std::atomic<bool> dinaMotion_{false};
    std::atomic<bool> cloneDrive_{false}, mirrorActive_{false}, resetReplay_{false};
    void ResetCloneSource();
    bool logPadBits_ = false;          // padbits on|off: log this PC's held-button mask when it changes
    uint64_t lastPadHeld_ = 0;
    uint64_t cloneButtonMask_ = 0;     // [clone] Buttons: which held bits reach the clone (0 = none yet)
    bool cloneWorldStick_ = true;    // write the wanted world stick before her update: her body faces where she walks (user 11:25: "faces normally"; the rotation write bugged her animation)
    std::atomic<bool> cloneDriveQueued_{false};
    std::atomic<float> cloneMoveX_{0}, cloneMoveZ_{0};
    std::atomic<unsigned long long> cloneMoveAt_{0};
    bool cloneFaceSync_ = false;          // [clone] FaceSync: face where the other player faces
    unsigned long long lastFaceLog_ = 0;
    bool cloneThetaFromMotion_ = true;
    ThetaCalibrator thetaCal_;   // [clone] ThetaFromMotion: calibrate the stick from her real motion
    float lastCmdX_ = 0, lastCmdZ_ = 0, motionCmdX_ = 0, motionCmdZ_ = 0, motionStickX_ = 0, motionStickY_ = 0;
    Vec3 motionRef_; unsigned long long motionRefAt_ = 0, lastThetaLog_ = 0;
    float cloneTheta_ = 3.14159265f, lastStickX_ = 0, lastStickY_ = 0, prevStickX_ = 0, prevStickY_ = 0;
    int steadyTicks_ = 0;
    unsigned long long lastCloneLog_ = 0;
    std::atomic<bool> padMirrorQueued_{false};
    void IssueStop(const std::string& name);
    void ActiveCount();
    uintptr_t PlayerProcess(unsigned index, CloneSlot* validated = nullptr);   // entry i of the player table, game fiber only
    bool PlayerSlotHeld(unsigned index);   // entry still holds a removed process: no spawn until a level load
    void QueuePlayerBeside(unsigned index, float metres);
    void QueuePlayerShow(unsigned index, bool visible = true);
    // Give player <index> a weapon with the game's give-player-weapon, run with GetPlayer() pointed at
    // that player. Empty name: the pistol in player 0's pistol slot (get-player-slotted-pistol).
    void QueueGiveWeapon(unsigned index, const std::string& name, int ammo);
    // Idle gestures (nose wipe etc.): get-currently-playing-gesture (rva 0x7BB0E0) on 'player' and
    // 'player-2', layers 0-2, logged on change; simple-gesture (rva 0x187B110) plays one.
    void PollGestures();
    void QueuePlayGesture(const std::string& who, uint64_t gestureId);
    void QueueGestureEvent(unsigned index, uint64_t gestureId, int layer, bool simple);   // event to the process itself
    void QueueGestureDirect(unsigned index, uint64_t gestureId);   // sub_141DDA660 on player+0x54F8
    bool gestureLog_ = false;
    bool cloneGestureSync_ = true;              // [clone] GestureSync: the partner's idle gestures play on the clone
    std::atomic<uint64_t> ownGesture_{0};       // this PC's player 0, gesture layer 1 (sent in PlayerState)
    std::atomic<uint64_t> partnerGesture_{0};   // the partner's, from their state
    GestureSync gestureSync_;                   // which partner gesture to start on the clone
    void SetCloneGesture(uint64_t g, bool healing = false) { partnerGesture_ = g; partnerHealing_ = healing; }
    void OnBagPeerState(uint64_t state, uint8_t stance) {
        if (bagWanted_) bagReceiver_.Push(state, stance, GetTickCount64Ms());
    }
    // Backpack on the clone (core/bagmotion.h). [clone] BagVisual, `bagvisual on|off`. Seen live in test 18
    // (one PC).
    void TickBag();
    // `prueba`: for 3 minutes, what our own bag and blows do next to hers (read only).
    void StartFieldCheck() { fieldUntil_ = GetTickCount64Ms() + 180000; fieldActive_ = true; }
    void FieldCheckBag(unsigned long long now, uintptr_t p0);
    // A second player's item and weapon buttons assert in the game unless her command groups are skipped (crash on
    // the first blow, 2026-12-22): without that guard she only gets the movement buttons and no weapon work.
    bool CloneGuarded();
    uint64_t bagSeen_[2] = {};
    unsigned long long bagTraceUntil_ = 0;
    void FieldCheckMelee(unsigned long long now, uintptr_t p0, const CombatReading& own);
    std::atomic<unsigned long long> fieldUntil_{0};
    std::atomic<bool> fieldActive_{false};
    unsigned long long meleeTraceUntil_ = 0;
    void SetBagVisual(bool on);
    bool BagBusy() const { return bagWanted_.load() || bagActive_.load() || fieldActive_.load(); }
    std::atomic<bool> bagWanted_{false}, bagActive_{false}, bagHolds_{false};
    std::atomic<bool> spawnPending_{false};   // QueueSpawnPlayer asked, not answered yet
    std::atomic<bool> bagQueued_{false};
    void EnableBagReceiver(bool on) { bagReceiver_.Enable(on); }
    void ResetBagReceiver() { bagReceiver_.Reset(); }
    uint64_t lastGesture_[2][3] = {};
    HealWatch heal_;                           // game fiber
    std::atomic<bool> ownHealing_{false}, partnerHealing_{false};
    bool healReadOff_ = false; int healRows_ = 0; float healProgress_ = -1;
    uint64_t healGesture_ = 0, healSeen_[4] = {}; char healLayers_[1024] = {};
    uint64_t WatchHealing(uintptr_t p0, uint64_t state);   // the gesture our player heals with, 0 = not healing
    BagGraphProbe bagGraph_;
    BagReceiver bagReceiver_;
    // Script context only. The playback holds a reference to the engine: declared after it.
    std::unique_ptr<BagMotionEngine> bagEngine_;
    std::unique_ptr<BagMotion> bagPlayback_;
    ClonePresence bagPresence_;
    std::atomic<bool> bagPhaseOnceRequested_{false};
    BagPhaseShot bagPhaseOnce_; // game-fiber only
    uintptr_t bagPhaseActor_ = 0;
    uintptr_t bagProcess_ = 0;
    uint64_t bagTraceAfter_ = 0, bagTraceState_ = 0, bagTraceBase_ = 0;
    char bagTraceLayers_[640] = {};
    std::atomic<bool> gesturePollQueued_{false};
    void QueueWeaponInfo(unsigned index);
    // Combat animations on the clone (core/combatsync.h, 2026-10-21). TickCombat runs every 33 ms in the script
    // context: it reads our player's weapon state for PlayerState.combat and replays the partner's on the clone
    // (weapon draws and holsters, clip, reloads with the game's natives; aim, shots, throws and melee as her pad's
    // LT / RT / X, which TickCloneDrive adds to her buttons).
    void TickCombat();
    void SetCloneCombat(const CombatWire& w, ThrowView view, const std::optional<Vec3>& from = {}) { std::lock_guard lk(combatMu_); if (from) { partnerFrom_ = *from; partnerFromAt_ = GetTickCount64Ms(); } partnerView_ = view; partnerCombat_ = w; partnerCombatAt_ = GetTickCount64Ms(); }
    ThrowView partnerView_;
    std::optional<ThrowView> ownRelease_, heldRelease_;
    std::optional<Vec3> ownThrowFrom_; Vec3 partnerFrom_; unsigned long long partnerFromAt_ = 0;   // where the aim ray starts
    int throwFromLogged_ = 0;
    unsigned long long releaseAt_ = 0;
    bool cloneCombat_ = true;               // [clone] Combat: replay the partner's combat on the clone
    bool combatLog_ = false;                // combatlog on|off: every change of both readings, not just events
    // [clone] CombatFire = auto | pad | engine, CombatAim = auto | write | pad (0 auto, 1, 2 as listed). Her pad's
    // actions read nothing while this PC's game is behind other windows, so auto fires through the engine
    // (player-fire-weapon-at-reticle) and writes her joypad aim bytes then, and uses her pad while it is in front.
    int combatFireMode_ = 0, combatAimMode_ = 0;
    std::mutex combatMu_;
    CombatWire ownCombat_, partnerCombat_;  // guarded by combatMu_
    unsigned long long partnerCombatAt_ = 0;
    CombatSender combatSender_;
    ThrowCue throwCue_;
    ThrowDiag throwDiag_;  // Script-context diagnostics only; never drives replay.
    std::atomic<bool> quickThrowEnabled_{false}, quickThrowSolo_{false};
    QuickThrowTrial quickThrow_;
    uint64_t quickReplayItem_ = 0, quickEchoItem_ = 0;
    unsigned long long quickPressAt_ = 0;
    void ResetQuickThrow() {
        quickThrow_.Reset();
        combatReplay_.CancelSoloThrow();
        quickReplayItem_ = quickEchoItem_ = quickPressAt_ = 0;
    }
    CombatReplay combatReplay_;
    std::atomic<bool> combatQueued_{false}, cloneCombatAim_{false};
    std::atomic<unsigned long long> cloneTriggerUntil_{0}, cloneMeleeUntil_{0};
    CombatReading lastOwnCombat_, lastCloneCombat_;
    // Whom a blow, a grab or a kill from behind is for (core/meleepair.h). Script context, but for the atomics and what
    // combatMu_ guards.
    void ReadOwnMelee(uintptr_t p0, CombatReading& own);
    uint64_t EnemyOf(uint64_t value);       // a process or an id that names a known enemy: its id
    int StartPair(uint64_t foe, uint64_t action);
    void WatchOwnView(unsigned long long now, uintptr_t me, uint64_t own);
    void FreeOwnView();                       // "soltar": asks the game to let go of our camera
    ViewStuck viewStuck_; std::atomic<bool> viewStuckNews_{false};
    static void HidePrompts();   // every frame
    void WatchBlowView(unsigned long long now, uintptr_t p0, bool on);
    void SayBlowView();
    struct BlowView { unsigned long long from = 0, until = 0; float yaw = 0, turned = 0, least = 99, most = 0; } blowView_[2];
    bool blowViewOn_ = false;
    std::atomic<unsigned long long> blowViewUntil_{0};
    void WatchPrompts();
    struct PromptHide { std::atomic<unsigned long long> until{0}; std::atomic<unsigned> asked{0}, frames{0}, on{0}; std::atomic<bool> off{false}; } promptHide_[2];   // 0 holding, 1 blows
    void HideBlowPrompt(unsigned long long now, uint64_t ownState, uintptr_t p0, uintptr_t p1);
    bool blowPromptHide_ = false;
    unsigned long long blowPromptNext_ = 0;
    std::atomic<uint64_t> cloneHitSid_{0}, cloneHitAt_{0};   // her last blow that touched an enemy here
    std::atomic<int> cloneHits_{0};
    std::atomic<uint64_t> partnerBlows_[3] = {};   // the last moves the partner made, newest first
    void TraceCloneBlow(uint64_t state, uint64_t action);
    uint64_t cloneBlowSeen_[4] = {};
    int cloneShots_ = 0;
    MeleePair::Do CloneBlow(unsigned long long now, uintptr_t p0, uintptr_t p1, uint64_t action, uint8_t seq);
    bool PlaceEnemy(uint64_t sid, const Vec3& at, float yaw);
    bool MeleeBusy(uint64_t sid) const { return sid && (pair_.Busy(sid) || sid == ownFoe_); }
    void TickHeal(unsigned long long now, uintptr_t p1, const CombatReading& her);
    void WatchBody(uint64_t sid, uintptr_t proc, const char* whose);
    MeleePair pair_; HoldRelease holdRelease_; HealReplay healReplay_;
    // What she does, for the solo partner (core/solopartner.h). Any thread.
    SoloClone ReadSoloClone();
    // Knocked down and picked up again (core/downed.h). The main loop orders, the game's own calls carry it out: the switches
    // that count for one frame in every frame, the rest from a script. The calls and what they take are those of Twelve Weeks.
    struct DownOrders { bool guard = false, down = false, helping = false, reach = false, standing = false, die = false, herGuard = false, herDown = false, herHelps = false; int health = 0; bool herDead = false; float done = 0, herDone = 0; };   // done: of the picking up, 0 .. 1
    void OrderDown(const DownOrders& o);
    float OwnHealth() const;                  // < 0: not known
    void DownFrame();                         // every frame
    void DownScript(const DownOrders& o);
    std::mutex downMu_; DownOrders downNow_; unsigned long long downAt_ = 0, downAsk_ = 0;
    std::atomic<float> downHp_{-1.f}; std::atomic<unsigned long long> downHpAt_{0}; std::atomic<bool> downQueued_{false};
    bool downWas_ = false, downHelpWas_ = false, downHerHelpWas_ = false, downGuardWas_ = false, downHerGuardWas_ = false, downHerWas_ = false;   // script context, and so are these
    unsigned long long downGuardAt_ = 0, downHerGuardAt_ = 0, downProneAt_ = 0, downHerProneAt_ = 0, downKillAt_ = 0, downSince_ = 0, downHerStand_ = 0, downStandUp_ = 0; bool downCrouched_ = false, downDying_ = false;
    bool ShowDown(unsigned index, uintptr_t me, uintptr_t other, bool down, bool helping, bool dead, float done, bool cared);   // our own animations (core/bodypose.h)
    struct DownShow { bool down = false, lay = false; unsigned long long upUntil = 0, at = 0, rowAt = 0; Vec3 pos; float speed = 0; } downShow_[2];
    // One Dina at a time (core/storyswap.h): asked for; whether hers is the story's turn; where she ended, once.
    std::atomic<bool> swapOn_{false};
    bool SwapScene() const { return swapShown_ == static_cast<int>(StorySwap::Show::Story); }
    std::optional<Vec3> TakeSwapEnd() { std::lock_guard lk(swapMu_); return std::exchange(swapEnd_, std::nullopt); }
    std::atomic<int> swapShown_{0};
    std::mutex swapMu_; std::optional<Vec3> swapEnd_;
    StorySwap swap_; uint32_t swapDina_ = 0, swapClone_ = 0;   // ids
    unsigned long long swapAt_ = 0, swapLookAt_ = 0, swapFixAt_ = 0;   // script context
    std::unordered_map<uint32_t, uint32_t> swapGear_;   // what of hers was hidden, by id, with the meshes it showed (game fiber)
    uint32_t swapBody_ = 0; uint32_t swapBodyOf_ = 0;   // the meshes her body showed (script context)
    std::atomic<bool> copyOn_{false};     // our pose goes to the other PC and theirs to the clone (mod/anim_copy.h)
    std::atomic<bool> copyLoop_{false};   // alone: the clone's own pose goes all that way and back to her
    std::atomic<bool> helpOn_{false}, helping_{false};   // the clone plays the story Dina's part of a help up / does so now
    SceneHelp help_; uint32_t helpClone_ = 0, helpDina_ = 0; unsigned long long helpHideAt_ = 0;   // script context
    SoloClone soloClone_; int meleeFaults_ = 0;   // the first with combatMu_, the other script context
    uint64_t ownFoe_ = 0; int foeRows_ = 0; uint64_t foeSeen_[4] = {};
    int pairFaults_ = 0; std::atomic<unsigned long long> quietBUntil_{0}; MeleePair::Do pairSaid_ = MeleePair::Do::Wait; uint8_t pairSaidSeq_ = 0;
    std::optional<MeleeFoe> ownMeleeFoe_, partnerFoe_;   // guarded by combatMu_
    std::atomic<uint64_t> partnerState_{0};
    std::atomic<bool> clonePaired_{false}, cloneHolding_{false}, cloneHealX_{false};
    std::atomic<unsigned long long> cloneHealUntil_{0};
    void SetCloneFoe(const std::optional<MeleeFoe>& f, uint64_t state) { partnerState_ = state; std::lock_guard lk(combatMu_); partnerFoe_ = f; }
    unsigned long long lastAmmoTopUp_ = 0, combatShotAskedAt_ = 0, combatReloadAskedAt_ = 0, combatDrawAskedAt_ = 0, combatThrowAskedAt_ = 0;
    uint64_t combatDrawAsked_ = 0;
    uint32_t cloneThrowsSeen_ = 0; unsigned long long combatThrowPressAt_ = 0;
    unsigned long long lastTriggerUntil_ = 0, lastMeleeUntil_ = 0, combatMeleeAskedAt_ = 0;
    int combatMeleeTook_ = -9; uint64_t combatMeleeName_ = 0;
    bool throwHooks_ = false;               // the throw hooks are in: own throws come from them (PlayerThrows)
    static unsigned long long GetTickCount64Ms();
    // combattest aim|fire|melee|draw|holster|reload|clip|grenade [n|id] [ms]: drive the clone's combat without the partner.
    void CombatTest(const std::string& kind, uint64_t arg, unsigned ms) {
        std::lock_guard lk(combatMu_);
        combatTestKind_ = kind; combatTestWeapon_ = arg; combatTestLeft_ = kind == "fire" || kind == "melee" ? static_cast<int>(arg ? arg : 1) : 1;
        combatTestNextAt_ = 0; combatTestUntil_ = GetTickCount64Ms() + ms;
    }
    std::string combatTestKind_; uint64_t combatTestWeapon_ = 0; int combatTestLeft_ = 0;
    unsigned long long combatTestUntil_ = 0, combatTestNextAt_ = 0;
    void QueueCloneBody(unsigned index);
    bool CloneUsesEllieSkeleton();
    bool CloneIsDina();
    bool CloneIsEllie();
    void QueueEllieRecovery();
    void QueuePlayerProps(unsigned index);
    int ShowPlayerProps(uintptr_t player, bool visible);
    std::vector<uint8_t> MeshEntries(unsigned index);
    uint32_t ReadMeshMask(unsigned index, int* count);
    void QueueApplyMeshMask(unsigned index, uint32_t mask, int count);
    std::atomic<uint32_t> remoteMask_{0}; std::atomic<int> remoteMaskCount_{-1};
    std::set<uint64_t> variantMeshIds_;   // set once at start (looks.ini), read on the game fiber after
    void SetVariantMeshIds(std::set<uint64_t> ids) { variantMeshIds_ = std::move(ids); }   // the other PC's own player
    void QueueCloneMeshPoll();
    std::atomic<int> meshTotal_{-1}, meshVisible_{-1};
    bool HasPlayer(unsigned index) { return PlayerProcess(index) != 0; }
    void QueuePlayerJoypad(unsigned index, int joypad);
    void QueuePlayerLook(unsigned index, const std::string& look);
    // Clone look: want the look's actor packages (QueueLoadActor) and report when all are loaded.
    void WantCloneLook(const std::vector<std::string>& packages);
    void HoldClonePackages();
    void HoldPackages(bool own, const std::vector<std::string>& packages);
    void TickHeldPackages(unsigned long long now);
    OwnLookHold ownHold_; bool ownHeld_ = false; std::vector<std::string> ownPkgs_;   // our own player's look (partner's PC); mod's thread
    OwnSpotGuard ownSpot_;
    std::optional<PlayerState> lastSelf_;
    unsigned long long lastZeroLog_ = 0;
    void WatchCloneSpawn();
    unsigned long long lastWishCheck_ = 0, lastRewish_ = 0;
    void QueueCloneLookCheck();
    std::vector<std::string> clonePkgs_;
    ClonePackages clonePackages_;
    std::atomic<bool> clonePkgsQueued_{false};
    // Names of the buddy's demeanors (Npc+7776 count, +7784 defs; def+0 char* name).
    void QueueDemeanorNames();
    // Player stance, sampled on a game fiber (player-is-crouched?/prone?/aiming? natives).
    void PollStance();   // process ids of the player's weapons/flashlight
    size_t LoadedLevelCount() const { return levels_.size(); }
    const BridgeFeatures& features() const { return f_; }

    std::optional<PlayerState> ReadLocalPlayer(uint32_t tick);
    bool TeleportLocalPlayer(const TeleportTo& t);
    // selfMode: s is the local player (self puppet); otherwise a remote player (any slot, incl. the host = 0).
    bool DrivePuppet(uint8_t slot, const PlayerState& s, bool selfMode = false);
    std::string CurrentWorldPack();
    std::string CurrentTask() const { return taskName_; }
    std::string CurrentChapterWorld() const { return chapterWorld_; }
    // Section sync (core/sections.h, owner 10-21). The two ids task-find / task-play-debug! take for the
    // current task, found on the sender by trying the ids the task natives report until task-find returns the
    // current task node. Script context; result in sectionFindA_/B_ for the task named in sectionIdsTask_.
    void QueueReadSectionIds();
    void QueueJumpToSection(uint64_t a, uint64_t b);   // task-play-debug!(a, b, 0): the task from its start
    std::atomic<uint64_t> sectionFindA_{0}, sectionFindB_{0};
    std::atomic<unsigned long long> taskChangeAt_{0};    // tick of the last 'task:' change (story section)
    std::atomic<unsigned long long> levelChangeAt_{0};   // tick of the last level package add/remove
    std::atomic<unsigned long long> ourLevelsAt_{0};     // tick of the last change made only of files we asked for (outfits)
    std::vector<std::string> ourLevels_;                 // those files' names; mod's thread
    bool LookSwapActive() const { return lookJob_ && lookJob_->active; }
    bool ClonePackagesHeld() const;
    unsigned long long lastDrive_ = 0; bool arriving_ = false;   // drive tick: she starts (or starts again) to follow
    std::atomic<bool> cloneApart_{false};   // the partner is in another section: don't drive or snap her there
    std::mutex sectionMu_;
    std::string sectionIdsTask_;
    // M7 actions. task-restart-from-continue (native 0x427500, no args) runs
    // GameRestartCheckpoint(0, 1), like the pause menu's Restart Checkpoint.
    // pause-game-clock 0x41A060 / unpause-game-clock 0x427B40 freeze gameplay time.
    void QueueRestartFromCheckpoint();
    void QueueGameClock(bool paused);
    // game-paused? (native 0xD3D240) without a script call, so it works while scripts are
    // stopped: clock component 1 +0xF8 time scale is 0, or byte [0x143603768]+99 is set.
    // std::nullopt if the fields can't be read.
    std::optional<bool> IsPaused() const;
    std::optional<Objective> CurrentObjective();
    bool InCombat();
    bool GameWindowFocused() const;

    // Player found but position offset unknown: call ~1/s while the player moves.
    // Scores float3 fields that change like a walking character and logs the best.
    bool needsDiscovery() const { return player_.root && (!offPos_ || discoverForced_); }
    void DiscoverTick();
    uintptr_t PlayerObject() const { return follow(player_); }

private:
    struct Chain { uintptr_t root = 0; std::vector<uint32_t> hops; };
    bool resolveChain(const Ini& ini, const char* section, Chain& out);
    uintptr_t follow(const Chain& c) const;
    uintptr_t resolveFunction(const Ini& ini, const char* key);
    bool engineTeleport(uintptr_t target, const Vec3& pos, float yaw, uint64_t eventId = 0);

    BridgeFeatures f_;
    Chain player_, companion_, worldName_, objective_, combat_;
    uint32_t offPos_ = 0, offYaw_ = 0, offRot_ = 0, offHealth_ = 0, offVel_ = 0;
    uintptr_t fnEventSend_ = 0, fnBindingDefault_ = 0, fnBoundFrameCtor_ = 0, fnGetAnyBuddy_ = 0;
    uintptr_t findBuddyOnFiber();
    uint64_t teleportEvent_ = 0, npcTeleportEvent_ = 0;
    uint32_t npcTeleportSlot_ = 0;
    float puppetMaxDistance_ = 40.f;
    std::string puppetSpawner_;
    float puppetTeleportDistance_ = 15.f;
    bool puppetAiOff_ = false;
    std::string puppetName_;
    std::string remoteBodySpawner_;   // NPC stand-in body (QueueRemoteBody); hidden by DropRemoteBody
    Vec3 lastMoveTarget_;
    Vec3 progressPos_;
    unsigned long long moveIssuedAt_ = 0, progressAt_ = 0;
    void SetNpcAi(const std::string& name, bool on);
    void IssueMoveTo(const std::string& name, const Vec3& pos, float yaw, int motion);
    void IssueMoveInDir(const std::string& name, const Vec3& dir, int motion);
    void SetSpeedScale(const std::string& name, float s);
    uintptr_t spawnedProcessOnFiber(const std::string& spawner);
    unsigned long long lastPuppet_ = 0, lastPuppetLog_ = 0;
    std::atomic<bool> puppetQueued_{false};
    bool engineTeleport_ = false, discoverForced_ = false;
    uint32_t offObjPos_ = 0, offObjRadius_ = 0, offObjTransition_ = 0;

    struct Snapshot { uintptr_t obj = 0; std::vector<uint8_t> self; std::vector<std::vector<uint8_t>> kids; std::vector<uintptr_t> kidPtrs; };
    Snapshot last_;
    std::map<uint64_t, int> scores_;   // key: (childIndex+1) << 32 | fieldOffset
    int discoverTicks_ = 0;

    uintptr_t componentTable_ = 0, taskMgr_ = 0, cinematicMgrPtr_ = 0, igcObjPtr_ = 0, igcArgPtr_ = 0;
    std::atomic<int> igcPlaying_{0};
    std::atomic<bool> igcQueued_{false};
    std::string cineRaw_;
    unsigned long long cineSeen_ = 0;
    std::atomic<bool> cinePlaying_{false};
    int cineState_ = -1;
    std::vector<uintptr_t> activeSubnodes_;
    std::string taskName_, chapterWorld_;
    Vec3 taskStartPos_;
    bool chapterChanged_ = false;
    std::vector<uint64_t> levels_;
    std::map<uint64_t, std::string> levelNames_;
    uintptr_t levelMgr() const;
    std::vector<std::pair<uint64_t, uintptr_t>> readLevels() const;
    std::string levelName(uint64_t sid, uintptr_t level);
};

} // namespace coop
