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
`tests/ProjectionTest.cpp` is a host test of the camera math (`g++ -std=c++20 -I src tests/ProjectionTest.cpp`).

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
