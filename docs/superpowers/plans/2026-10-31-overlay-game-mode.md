# Overlay input and Game Mode implementation plan

Spec: ../specs/2026-10-31-overlay-game-mode.md
Base: c59dcb83a2179da896c58e0c79f83c73cafc14da
Execution: inline, authorized by the user's explicit implementation request.

Global constraints: local branch only, keep SteamGPTK/Wine/GPTK/HL2 and all manual override precedence; no installed-app mutation or game/browser control.

1. Overlay input and packaged bridge
   - Port the native input regression test, observe RED, then port the input gate and callback relay.
   - Add a free Unix bridge build using pinned Wine headers/Proton sources and the free Wine ntdll; keep PE bridge bytes unchanged.
   - Verify native input/relay tests, bridge architecture and packaging. No source-only fix.
2. Per-game Wine app launch
   - Add behavior tests for free Wine layouts, cache reuse/invalidation, rollback and environment/arguments; observe RED.
   - Adapt upstream Game Mode cloning and direct execution with a legacy explicit-WINEDLLPATH path.
   - Preserve renderer environment, shim injection, prefix FD release and HL2/cloud/cache semantics. Test and document cache cleanup.
3. Validation and local delivery
   - Run Swift tests, native/shell integration suite, build the complete app and verify relocated resources and signature.
   - Obtain one fresh-context whole-branch code review; fix Important/Critical issues with regression tests, then re-run affected/full checks.
   - Commit code/docs, build a clean-source artifact, retain branch locally and give the user app path/manual verification steps.

Interfaces: task 1's Unix bridge export/callback drives the overlay shim; task 2 must inject that shim in both launch routes. Task 2's clone cache must invalidate after task 1 updates ntdll/bridge files. Task 3 must package the rebuilt bridge, not the seed ZIP's old binary.
