🌐 **English** · [Español](CHANGELOG.es.md)

# Changelog

Versions of this fork, based on [Awperati/tlou2-coop](https://github.com/Awperati/tlou2-coop). "Confirmed" means seen in a real
game between two PCs. [Back to the README](../README.md)

## 8.63 (27 Dec 2026)
Everything from 8.2 to 8.63, published together. Tested in the real game by one person with a stand-in Dina; **not confirmed between
two PCs yet**. Both players need this version.

**New**
- **Downed and revive (8.31–8.35, 8.63).** A deadly blow knocks you down instead of killing you while your partner is standing. They hold `E` (or `Y`) for 5 seconds to pick you up; you have 30 seconds, less each time. Own animations. Big falls still kill.
- **Drawers and lockers (8.42–8.62).** Your partner is seen opening them, and they stay open for you with their contents.
- **Picking things up (8.41–8.43).** Seen on the other PC, with the game's own animation. Nobody loses items.
- **Glass (8.36–8.40).** Windows and showcases break on both sides, with sound.
- **Ladders, fences and ropes (8.13–8.15, 8.27–8.30).** The partner climbs them instead of teleporting.
- **Exact animation copy (8.20–8.28).** The partner plays the same animation, blended in and out.
- **Testing alone (8.2 onwards).** A stand-in Dina, a long test, and a simulated bad connection. See [Testing alone](SOLO.md).
- **One single Dina (8.16–8.22).** The partner takes the story Dina's place, also when boosting. Solo test only for now.

**Fixed**
- Freezing or closing when loading a save (8.45–8.48).
- Melee blows that never reached the enemy (8.5–8.9).
- The stealth-kill prompt over the enemy your partner is holding (8.7–8.8).
- Your camera locking while your partner fights (8.10).
- Doors the partner opens (8.13).
- Ellie's arm moving when Dina opened a container (8.61).
- In 8.63: a death by the game's own hand is no longer half undone; if an enemy is holding you when you fall, you keep the keys to break free.

**Not seen yet**
- Being downed in a real fight. A clicker's bite may still kill outright.

## 8.1 (24 Dec 2026)
- Grab: it starts only once, and a victim already held is not moved. In 8 a game function broke off there, and the game closed later.
- The partner's maximum health is read correctly. The error could prevent bandaging and burns.
- Dodges are copied as dodges.
- If one of the game's internal checks closes it, the log records which one.
- Not confirmed yet.

## 8 (24 Dec 2026)
- Blows travel with their victim. Grabbing from behind, holding an enemy and stealth kills.
- Bodies fall where they fell on the other PC. Visible bandaging.
- Confirmed: the grab and shooting while holding. The partner's game closed afterwards.

## 7.2 (23 Dec 2026)
- The mod remembers the IP and the name. The partner appears sooner (confirmed).

## 5 (23 Dec 2026)
- Sprinting, doors on both PCs and bodies that stay. Fixes a crash when opening a door.

## 4 (23 Dec 2026)
- Movement with no visible teleporting, and shots that follow the same line on both PCs.

## 3 (23 Dec 2026)
- Same enemies, positions, damage and deaths on both PCs.

## 1 and 2 (23 Dec 2026)
- First package for two PCs. Confirmed: backpack, switching weapons, aiming, shooting and throwables.
