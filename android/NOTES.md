# Neat for Android (LeviLauncher, Minecraft Bedrock 1.26.70, arm64-v8a)

Run the build from the repository’s `android/` directory on `android-port`. Packaging reads `../assets/icon.png` and `../LICENSE` from the same checkout.

## Overlap check (2026-12-15)

- BedrockTools (QYCottage, MIT): Third Person Nametag, Hitbox, TNT Timer; no mob health bar.
- "Entity Tag" on CurseForge is a behaviour/resource add-on that shows name and health when
  aiming; not a native LeviLauncher mod. Not confirmed to be the "EntityTag" the task meant.
- The LeviMC catalog index was not checked from this session.
- No Android native mob health bar mod was found, so the port went ahead.

## How it works

- `NormalTick` (local player tick) collects up to 64 nearby mobs with
  `Actor::fetchNearbyActorsSorted(extent, Mob)`, skips the player, invisible actors and
  non-mob categories (players only when `showPlayers` is true), reads health from the
  entity's `AttributesComponent`, and stores at most 24 labels.
- Health: `AttributesComponent` is looked up in the entity registry (component id =
  FNV-1a 32 of the type name, as BedrockTools does). The attribute whose name hash is
  `HashedString::computeHash` (multiply-then-XOR FNV-1, 0 for empty) of `minecraft:health` gives
  current and max. On arm64 `AttributeInstance` is polymorphic (vptr at 0), so it is 0x88 bytes
  with `mAttribute` at 0x8, `mCurrentMaxValue` at 0x78 and `mCurrentValue` at 0x7C. The map is
  checked first (values = keys x 0x88 bytes, each attribute's id equals its key); on failure no
  bar is drawn. The component size on arm64 is expected to be 0x58 and 0x50 is tried as a
  fallback. Host tests spell out the offsets and hash independently so a wrong implementation
  constant fails the test. The parsing lives in `src/HealthReader.hpp`. Every registry and page
  pointer is checked before it is followed, and node/page counts are capped. While the size is
  unknown, a probe that could run past a page of 0x50-byte slots is skipped, and a size is learned
  only when it gives a valid map and the other size was probed and failed (slot 10 at 0x58 is
  exactly slot 11 at 0x50, another mob).
- Threads: the player object and its rotation component are only touched on the tick thread.
  Only the pitch/yaw floats are copied under the lock; the render hook reads those copied values,
  and only while the last tick is under 250 ms old, so it never follows a player pointer.
- Name tags: `Actor::getNameTag` returns a string built by the game (sret). Size and pointer are
  validated before copying, and a heap buffer is released with libminecraftpe.so's
  `operator delete`, like the nearby-actor list.
- Occlusion: a ray from the camera to 85% and 50% of the mob's height is stepped every half
  block (capped at 128 steps) through `BlockSource::isSolidBlockingBlock`; the label is hidden
  when both are blocked (the Windows build uses the same two samples). At most 64 actor entries
  are examined per tick, and the actor list length is capped.
- Camera: `LevelRenderer::renderLevel` gives the camera position, the local player's rotation
  gives the direction, `getFov(float, bool enableVariableFOV)` gives the field of view (treated
  as vertical; `getLineLength` returns int) and `getPerspective` value 2 flips to the front view.
- Drawing: in `MinecraftUIRenderContext` `Finish` of the first full-screen UI pass after each
  world frame, with the font captured from `drawText`. Same colours and scale rule as Windows.
  Text alignment is passed as a 32-bit `ui::TextAlignment`.
- Labels: name tag (or player name) then `current/max`; `HP current/max` when the mob has no
  name. Labels are capped to 22 bytes so they stay inside libc++'s small-string buffer; the
  temporary passed to `drawText(std::string&&)` therefore carries no heap buffer allocated by
  this library's statically linked libc++ (cross-allocator free no longer applies). The Windows
  build shows the mob type name and armour; neither is available here yet.

## Configuration

`<mod config dir>/enable-1.26.70.txt` is created with `off`; write `on` to enable. The file name
carries the game version so a new version starts disabled, and the manifest only lists
`1.26.70.x`. Every signature must resolve to exactly one address, or nothing is hooked.

`<mod config dir>/config.json`: `maxDistance` (4 to 48, default 24), `showPlayers` (default false).

## Build

```
xmake f -P . -p android -a arm64-v8a -m release --ndk=%LOCALAPPDATA%\Android\Sdk\ndk\28.2.13676358 --ndk_sdkver=28 --ndk_stdcxx=c++_shared
xmake -P .
```

`after_build` writes `build/android/arm64-v8a/release/Neat.mcmod` and runs
`scripts/verify.py` (ELF64 AArch64, 16 KiB PT_LOAD alignment, NEEDED libraries, manifest).
Host tests (`tests/ProjectionTest.cpp`, `tests/HealthReaderTest.cpp`) build when the platform is not
Android. Afterwards configure Android again with the command above before building the mod.

```
xmake f -P . -p windows -a x64 -m release -o build/host -y
xmake test -P .
```

## Build record

- 2026-12-15: `xmake f ... --confirm=no` then `xmake build -r -v` with NDK r28c (28.2.13676358),
  cached packages preloader @default and fmt 12.2.1. Build ok. `verify.py`: ARM64 shared object,
  4 PT_LOAD aligned to 16 KiB, NEEDED liblog, libdl, libpreloader, libm, libc. libNeat.so
  323,800 bytes, Neat.mcmod 276,054 bytes (manifest, libNeat.so, icon.png, LICENSE,
  THIRD_PARTY_NOTICES.md). Host `ProjectionTest` passed (g++ 13, Linux). No device test.
- xmake links libc++ statically here (`-static-libstdc++`) despite `set_runtimes("c++_shared")`,
  so `std::string` values returned by the game (name tags) are freed by this library's copy of
  libc++. Both use malloc underneath, but check this on the device.

## Not verified yet

- Nothing has run on a device. Signatures and offsets come from BedrockTools only.
- AttributesComponent size on arm64, the attribute layout, and `getPerspective` value 2.
- Whether `getFov` returns the vertical field of view in all cases (BedrockTools assumes so).
- Interaction with BedrockTools' freelook, which changes the camera without the player rotation.
- No HUD screen detection: labels are drawn only after a new world frame, so screens that stop world
  rendering hide them, but menus drawn over a live world (chat, pause) may still show them.
- Armour stands and NPCs may show bars, since the mob category is the only filter.
- preloader-android licence.

## Local verification (2026-12-16)

The ARM64 package was rebuilt from this worktree and checked on the host. Device testing and deployment require explicit user approval.

## Crash hardening (2026-12-16, no device)

- Fixed: stride probing read up to 0x58 x 127 bytes into a page that may hold 0x50-byte slots
  (past its end from slot 116), and could learn 0x58 from slot 10, 20, ... of a 0x50 page.
- Fixed: registry bucket, node and page pointers were followed when merely non-null.
- Fixed: the render hook read the rotation through the last ticked player pointer, which is left
  dangling after leaving a world until the next world ticks.
- Fixed: name tags returned by the game were freed by this library's statically linked libc++;
  name truncation could split a UTF-8 character.
- Checks: `xmake test -P .` with MSVC 14.50 (/W4, no warnings): HealthReaderTest 42 checks and
  ProjectionTest passed. NDK r28c `xmake build -P . -r -v`: no warnings, `verify.py` passed.
- Still open: nothing has run on a device yet. `pl::memory::hook` detours are left installed after
  disable/unload on purpose (preloader's `unhook` rewrites the prologue without suspending threads,
  and LeviLauncher keeps loaded libraries mapped); callbacks pass through while `active` is false.
  Disabling from inside one of this mod's own hooks clears `active` and returns without waiting.

## Review fixes (2026-12-16, no device)

- Fixed: `AttributeInstance` layout lacked the arm64 vptr (now 0x88 / attribute 0x8 / max 0x78 /
  current 0x7C); tests use independent literal offsets.
- Fixed: health attribute name hash used FNV-1a instead of `HashedString` FNV-1; now
  `0xB1A77EE7B920668E`, pinned by static_assert and test.
- Fixed: `getLineLength` return type is `int`; `getFov` third argument is `bool`, not a world flag;
  text alignment is 32-bit.
- Fixed: rotation is copied to floats on the tick thread instead of sharing a player pointer with
  the render thread; hook installation sets `active` only after all hooks succeed; no unhook race.
- Fixed: name-tag and player-name strings are validated before copy; label strings are capped to
  22 bytes (SSO) so `drawText` never receives a heap buffer owned by this library.
- Fixed: node/page count caps and integer pointer comparisons; strict actor-entry bound; half-block
  occlusion steps; minimum displayed HP of 1; strict number parsing for config.
- Checks: host MSVC `/W4` HealthReaderTest 42 checks and ProjectionTest passed; NDK r28c release
  build (no warnings), `verify.py` passed: 4 PT_LOAD 16 KiB aligned, NEEDED liblog/libdl/
  libpreloader/libm/libc, manifest 1.26.70.x. The link command uses `-static-libstdc++ -lc++abi`
  even though `set_runtimes("c++_shared")` is configured. No device test.
- Known limitation (low): `sanitizeLabel` replaces control characters and truncates on UTF-8
  boundaries, but leaves malformed UTF-8 bytes and `§` formatting codes as supplied by the server.
  `-fvisibility=hidden` was not added because `PLGetModRegistration` must stay visible to preloader.

## 1.26.71.1 arm64 — render camera synchronization
After renderLevel, copy the view and projection stack tops from the world camera
(LevelRendererPlayer + 0x708, stacks +0 and +0x90). The local ARM64 build uses
64 matrices per deque block, map begin/end at +8/+16, start/count at +32/+40.
Check the camera access, projection lookup and stack-top instructions at module
offsets 0xadb9fb0, 0x119a770c and 0x119a4c74 before first use. Failed reads,
invalid transforms or a different build retain the tick interpolation path.
The first accepted frame logs "World camera matrices accepted". Verify that
message and rapid turns in a local world before releasing. No game pointers
from the matrix stacks survive the render callback.

If the live matrix stacks are unavailable after renderLevel, use the embedded
inverse view at world camera +0xd8 (ARM64 1.26.71.1). Verify the camera and
matrix-store instructions at 0xadb9fb0, 0x119a75dc, 0x119a75f8 and 0x119a75fc
during signature resolution. Validate the three axes before using them with
the frame FOV. Log each camera source once. Invalid data retains tick interpolation.
