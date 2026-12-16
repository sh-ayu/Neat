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
  FNV-1a 64 of `minecraft:health` gives current and max. The map is checked first
  (values = keys x 0x80 bytes, each attribute's id equals its key); on failure no bar is drawn.
  The component size on arm64 is expected to be 0x58 and 0x50 is tried as a fallback.
  The parsing lives in `src/HealthReader.hpp`. Every registry and page pointer is checked
  before it is followed. While the size is unknown, a probe that could run past a page of
  0x50-byte slots is skipped, and a size is learned only when it gives a valid map and the
  other size was probed and failed (slot 10 at 0x58 is exactly slot 11 at 0x50, another mob).
- Threads: the player object is only read on the tick thread. The render hook reads the rotation
  component captured by the last tick, and only while that tick is under 250 ms old, so it never
  follows a player pointer left over from a world that was closed.
- Name tags: `Actor::getNameTag` returns a string built by the game (sret). It is copied and a heap
  buffer is released with libminecraftpe.so's `operator delete`, like the nearby-actor list.
- Occlusion: a ray from the camera to 85% and 50% of the mob's height is stepped every
  quarter block through `BlockSource::isSolidBlockingBlock`; the label is hidden when both
  are blocked (the Windows build uses the same two samples).
- Camera: `LevelRenderer::renderLevel` gives the camera position, the local player's rotation
  gives the direction, `getFov` gives the field of view (treated as vertical) and
  `getPerspective` value 2 flips to the front view.
- Drawing: in `MinecraftUIRenderContext` `Finish` of the first full-screen UI pass after each
  world frame, with the font captured from `drawText`. Same colours and scale rule as Windows.
- Labels: name tag (or player name) then `current/max`; `HP current/max` when the mob has no
  name. The Windows build shows the mob type name and armour; neither is available here yet.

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
- Still open: label strings this mod passes to `drawText` (`std::string&&`) are allocated by this
  library; if the game takes them over and its allocator is not malloc-based, long labels (over 22
  bytes) would be freed by the wrong allocator. `stop()` waits for hooks in flight, so it would
  hang if a mod disable ever ran from inside one of the hooked calls. Neither seen; no device test.
