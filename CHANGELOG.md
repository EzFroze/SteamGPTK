# SteamGPTK 0.2.6 — 2026-12-28

- Eliminate the Steam Client Beta post-logon compatibility race by binding `CCompatManager` vtable slot 0, and add macOS depot fallback detection for native macOS games that misreport only Windows in `oslist`.
- Fix RTTI class lookup for Steam binaries with packed type names or non-unique RTTI flags, suppress the brief top-bar UI flash at Steam startup, and quote the Dobby source path in `Makefile`.
- Fix transparent Wine window title bars on macOS 26/27 SDK via `UIDesignRequiresCompatibility`.
- Guard Metal overlay class hooking with a lock against multithreaded hook races, and block `GCMouseInput` raw mouse movement while Steam Overlay is active.
- Add **Quit All Running Applications** and **Game Controllers (`joy.cpl`)** to Prefixes, and refuse opening Wine tools in an uninitialized prefix before its first Steam launch.
- Add **Don't Scale Windows DPI** (`STEAMGPTK_RETINA_DPI=0`, undoing earlier 2x `LogPixels` doubling), **DXMT Frame Rate Limit**, and **Disable macOS Game Mode** (`STEAMGPTK_GAME_MODE=0`) controls to Steam's Compatibility page.

# SteamGPTK 0.2.5 — 2026-11-28

- Read game metadata from the sharded Steam beta cache and show SteamGPTK controls in the 1795048523 Compatibility page. The first tool lookup registers SteamGPTK and refreshes the selector. The beta can still skip its compatibility pass if it reads the enabled flag immediately after login, before the first tool lookup.
- Rebuilding the Wine prefix of a non-Steam shortcut preserves installed programs and their missing vendor registry keys in both Windows registry views.
- During a native macOS game launch, retain the Steam overlay libraries supplied by the client. The Wine launcher continues to set up its own overlay.

# SteamGPTK 0.2.4 — 2026-11-03

- Choose another `.exe` / `.bat` and working directory from Steam's Compatibility page; remove the choice to restore the default launch.
- Preserve quoted paths, custom executable wrappers and game arguments when changing graphics controls; keep legacy option migration.
- Decode usable ICO entries even if another entry is unsupported, and fall back to Steam artwork immediately after a corrupt client icon.
- Block game keyboard, mouse and scroll input while Steam Overlay is active; restore input on close through the rebuilt Unix Steam bridge.
- Launch the free Wine engine from a per-game app bundle for macOS Game Mode eligibility, with transactional APFS clone refresh and legacy-launcher fallback.
- Keep Wine/GPTK, the automatic HL2 profile, manual overrides, cloud paths and shader caches.

# SteamGPTK 0.2.3 — 2026-10-29

- Selectively port launch, Steam integration and Metal overlay fixes from NotProton through `a479c84`, preserving the free Wine/GPTK runtime and automatic HL2 profile.
- Batch prefix registry settings and skip unchanged settings; reuse unchanged launcher bundles and avoid redundant LaunchServices registration.
- Correct Retina DPI transitions and prefer installed Microsoft VC++ runtime DLLs without overriding explicit user choices.
- Correct Steam IDs for non-Steam shortcuts and install helpers, prevent unwanted Steam focus activation, and release temporary Steam paths with the right allocator.
- Fix Metal overlay pipeline and encoder ownership across completion, discard and repeated rebuilds.
- Preserve arbitrary bytes and CRLF in steam.cfg, bound downloads, distinguish disk errors, verify Steam copies across volumes and protect prefix operations with shared locks.
- Handle first launch without a compatdata directory and release the parent's lock before a terminal rebuild prompt.
- Keep the fixed 32-bit bridge, Steam Cloud path layout, saves and shader cache locations unchanged.

# SteamGPTK 0.2.2 — 2026-10-16

- Add the automatic Half-Life 2 profile (AppID 220): D9VK / KosmicKrisp, D3D9 VSync off, AVX advertisement off and the verified 32-bit Steam bridge.
- Preserve explicit profile overrides and pass either Vulkan driver variable to the Wine app loader.
- Recreate profiles during Install / Repair; keep original Valve files separate from the bridge selected for HL2.
- Validate and install the pinned i386 bridge, detect a missing or damaged runtime copy, and repair bridge corruption even when file sizes match.
- Cover automatic launch settings, user overrides, opt-out, unprofiled games and repeated setup followed by Valve installation with regression tests.

# SteamGPTK 0.2.1 — 2026-10-16

- Identify actual Wine game processes instead of matching renderer paths in launcher arguments.
- Let closed game sessions finish while other launcher scripts remain, preventing those scripts from keeping one another alive and consuming CPU.
- Use the same game-process selection for session lifetime and window activation.
- Cover Windows executable paths, Wine helpers, wrapper exclusion and session completion with regression checks.

# SteamGPTK 0.2.0 — 2026-10-15

- Enable D9VK automatically for DirectX 8/9, including 32-bit games.
- Correct relocated Vulkan driver manifests during installation and repair.
- Respect an explicit WineD3D selection.
- Rename the app, Swift target, native module, logs and build artifacts to SteamGPTK.
- Preserve existing runtime/GPTK, backups, game profiles and Steam tool selections during upgrade.
- Retain upstream attribution and component licenses.

# SteamGPTK changes

## 0.1.2 — 2026-10-15

- Fix startup crashes in downloaded apps: resources are resolved inside the app instead of the GitHub runner's SwiftPM build directory.
- Check resource loading for both native SwiftPM and Swift Build bundle layouts.
- Gate releases on a headless resource check after relocation and ZIP extraction. This does not open windows or inspect/change an installed Steam runtime.

## 0.1.1 — 2026-10-15

- Fix release verification for annotated Git tags checked out by GitHub Actions.
- First downloadable app release; the 0.1.0 tag passed build/tests but was not published because release verification stopped.

## 0.1.0 — 2026-10-15

Based on standalone SteamGPTK commit `5b8d18683b619b66390be8cbcffc1fbf47e45971`.

- Use Sikarugir Wine 11 without a commercial CrossOver installation or license.
- Import GPTK 4 from a user-selected Apple DMG; include no Apple renderer in source or app archives.
- Detect Wine, Rosetta, imported D3DMetal and the 64-bit Steam bridge correctly in the app.
- Install and repair the runtime/integration while preserving imported GPTK and game prefixes.
- Apply the Wine detour from a hash-checked patch recipe instead of bundling a manually prepared Wine DLL.
- Unify Wine account profiles with `steamuser` for Steam Cloud paths; preserve backups and refuse conflicting save merges.
- Match current native Steam JavaScript bundles and retain the working Wine 11 overlay implementation.
- Preserve explicit AVX settings and map Steam's graphics choices to the free runtime.
- Keep native macOS game launches native unless the user selects a compatibility tool.
- Provide reproducible build/test scripts, installation guides and fork-specific build/release workflows.
- Disable upstream application updates in this fork and retain GPL/third-party notices.
- Publish versioned app archives and SHA-256 checksums from GitHub Actions after build, test and lint checks.

Compatibility is experimental. Local validation covered 372 Swift tests, including a disposable full Wine installation, GPTK 4.0 beta 3 import, repair and prefix creation. GitHub Actions results are reported separately after publication.
