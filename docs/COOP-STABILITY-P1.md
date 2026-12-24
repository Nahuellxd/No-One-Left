# Stability P1 (experimental)

Base: supplied TLOU-COOP-main.zip, no wire-format changes.

- Incoming positions: reject non-finite/out-of-range coordinates and transforms within 5 m of origin when the previous world spot was over 50 m from origin. Keep action data and last accepted position; do not report rejected positions to transition gate or puppet.
- PartnerFar: ignore inconsistent near-origin samples on either side; require 1500 ms of sustained distance before hiding. Existing explicit section mismatch remains immediate; existing near hysteresis remains.
- No changes to traversal, look loading, weapons, throw hooks or configuration.
- Diagnostic: `worldspot: rejected peer ...` (rate limited).
- Added 14 checks to TestWorldSpotGuard. The same test body passed under Linux g++ C++20; Windows runtime and complete Windows test suite not run.

Limitations: heuristic may reject legitimate abrupt teleports near world origin; it does not recover a true world transform from animation space. The clone's own broken transform and mesh-loading behavior are not fixed by this patch. Verify real section changes and teleports, especially near origin. If regression, revert the five modified source/test files.

Test both PCs with same build, existing settings, first idle/move then climb/jump, then separate/rejoin and reload checkpoint. Compare both logs, including `worldspot`, `clone: partner is`, `clonedrive: broken spot`, `clonetraversal`.
