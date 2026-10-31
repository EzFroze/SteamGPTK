# SteamGPTK overlay input and Game Mode

User approved a selective port to a separate local branch, preserving Wine/GPTK and the HL2 profile. Keep SteamGPTK naming. Do not push, publish, install over /Applications, or operate game/browser UI.

Port upstream 9470a2a (overlay input), 8c2a9b3 (Game Mode), and relevant 4dfe576 loader compatibility. The overlay must receive Steam activation callbacks from the actual packaged Unix bridge, block keyboard/mouse only while active, and restore input on close. Preserve the pinned PE bridges and their HL2 32-bit patch.

Default launches use a per-game Wine app with game metadata and a private runtime clone, so macOS can attribute the actual Wine process to a game. Retain the legacy wrapper for explicit WINEDLLPATH. Preserve manual renderer overrides, Wine/GPTK library paths, prefix locks and process detection, cloud paths, caches and hl2-v1. Rebuild cached clones after runner or bridge updates. Failed staging must preserve an existing clone. No promise of improved FPS or active OS Game Mode until user testing.

Deliver a local branch, regression tests, a packaged signed development app with a source receipt, and concise manual test steps. Free builds must continue to avoid CrossOver and Apple binaries; build dependencies must be pinned.
