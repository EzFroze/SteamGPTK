#!/usr/bin/env python3
"""Run the real launch helpers against temporary prefixes; no Steam or Wine is started."""
import os
import plistlib
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

SOURCE = Path(sys.argv.pop(1) if len(sys.argv) > 1 else 'dylib/feats/compat_run.sh').read_text()


class LaunchFixes(unittest.TestCase):
    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix='steamgptk-launch-check-')
        self.addCleanup(self.work.cleanup)
        self.root = Path(self.work.name)
        self.pfx = self.root / 'pfx'
        (self.pfx / 'drive_c/windows/system32').mkdir(parents=True)
        (self.root / 'runner/share/wine').mkdir(parents=True)
        self.inf = self.root / 'runner/share/wine/wine.inf'
        self.inf.write_text('Wine fixture')
        (self.pfx / '.update-timestamp').write_text(str(int(self.inf.stat().st_mtime)) + '\n')
        self.env = dict(os.environ, WINEPREFIX=str(self.pfx), CX_ROOT=str(self.root / 'runner'),
                        STEAM_COMPAT_DATA_PATH=str(self.root), log=str(self.root / 'log'))

    def run_helpers(self, names, body, **env):
        functions = []
        for name in names:
            pattern = r'\(\) \(\n.*?^\)\n' if name in ['install_bundle', 'install_game_runner'] else r'\(\) \{\n.*?^\}\n'
            match = re.search(r'^' + re.escape(name) + pattern, SOURCE, re.M | re.S)
            self.assertIsNotNone(match, 'missing launch helper: ' + name)
            functions.append(match.group())
        result = subprocess.run(['/bin/sh', '-ec', '\n'.join(functions) + '\n' + body],
                                env=dict(self.env, **env), text=True, capture_output=True)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout.strip()

    def test_custom_game_outside_install_folder_still_uses_game_launcher(self):
        for verb, target, expected in [('waitforexitandrun', '/mods/game.exe', 'yes'),
                                        ('run', '/mods/game.exe', 'no'),
                                        ('waitforexitandrun', '/redist/setup.exe', 'no'),
                                        ('waitforexitandrun', '/games/hl2.exe', 'yes')]:
            with self.subTest(verb=verb, target=target):
                got = self.run_helpers(['is_foreground_target'],
                    'if is_foreground_target; then echo yes; else echo no; fi',
                    verb=verb, target=target, STEAM_COMPAT_INSTALL_PATH='/games',
                    STEAMGPTK_CUSTOM_EXECUTABLE='/mods/game.exe')
                self.assertEqual(got, expected)

    def test_sharded_appinfo_with_and_without_an_obsolete_classic_cache(self):
        cache = self.root / 'appcache'
        (cache / 'appinfo').mkdir(parents=True)
        helper = self.root / 'read-metadata'
        helper.write_text('#!/bin/sh\n[ -d "$1" ] && echo "name=Game $2"\n')
        helper.chmod(0o755)
        for old_cache in [False, True]:
            if old_cache:
                (cache / 'appinfo.vdf').touch()
            meta = self.run_helpers(['read_app_metadata'], 'read_app_metadata',
                client_root=str(self.root), appinfo_tool=str(helper), app_id='220')
            self.assertEqual(meta, 'name=Game 220')

    def test_unreadable_client_icon_falls_back_in_the_same_launch(self):
        client = self.root / 'client'
        art = client / 'appcache/librarycache/220'
        art.mkdir(parents=True)
        (art / 'library_capsule.jpg').write_text('capsule art')
        loader = self.root / 'launcher'
        loader.mkdir()
        (loader / 'clienticon-abc.ico').write_text('bad ico')
        resources = loader / 'Resources'
        resources.mkdir()
        support = self.root / 'Library/Application Support/steamgptk'
        support.mkdir(parents=True)
        maker = support / 'iconmaker'
        maker.write_text('#!/bin/sh\ncase "$1" in *.ico) exit 1;; esac\n/bin/cp "$1" "$2"\n')
        maker.chmod(0o755)
        self.run_helpers(['resolve_icon'], 'resolve_icon', HOME=str(self.root),
            client_root=str(client), loader_root=str(loader), loader_res=str(resources),
            app_id='220', target='', meta_clienticon='abc', meta_icon='')
        self.assertTrue((resources / 'game.icns').exists(), 'no fallback game icon was produced')
        self.assertEqual((resources / 'game.icns').read_text(), 'capsule art')
        self.assertFalse((loader / 'clienticon-abc.ico').exists())

    def test_native_visual_cpp_only_and_manual_override_order(self):
        windows = self.pfx / 'drive_c/windows/system32'
        (windows / 'msvcp140.dll').write_bytes(b'X' * 64 + b'Wine builtin DLL')
        (windows / 'vcruntime140.dll').write_bytes(b'X' * 64 + b'Microsoft runtime')
        got = self.run_helpers(['native_vc_runtime'], 'native_vc_runtime')
        self.assertEqual(got, 'vcruntime140=n,b;')
        got = self.run_helpers(['native_vc_runtime'],
                               'printf "%s%s" "$(native_vc_runtime)" "$WINEDLLOVERRIDES"',
                               WINEDLLOVERRIDES='vcruntime140=b')
        self.assertEqual(got, 'vcruntime140=n,b;vcruntime140=b')

    def test_non_steam_shortcut_ids(self):
        for value, expected in [('220', 'no'), ('0', 'no'), ('123x', 'no'),
                                ('9223372036888330240', 'yes'), ('18446744069448138752', 'yes'),
                                ('18446744073709551615', 'no'), ('00033554432', 'yes')]:
            with self.subTest(value=value):
                got = self.run_helpers(['shortcut_game_id'],
                    'if shortcut_game_id "$VALUE"; then echo yes; else echo no; fi', VALUE=value)
                self.assertEqual(got, expected)

    def test_retina_dpi_is_not_doubled_on_every_launch(self):
        for previous, dpi, enabled, retina_dpi, expected in [
            ('n', '00000060', '1', '', '"LogPixels"=dword:000000c0'),
            ('y', '000000c0', '1', '', ''),
            ('y', '000000c0', '0', '', '"LogPixels"=dword:00000060'),
            ('n', '00000060', '1', '0', ''),
            ('y', '000000c0', '1', '0', '"LogPixels"=dword:00000060'),
            ('y', '00000060', '1', '0', ''),
            ('y', '00000090', '1', '0', ''),
            ('y', '000000c0', '0', '0', '"LogPixels"=dword:00000060'),
        ]:
            with self.subTest(previous=previous, dpi=dpi, enabled=enabled, retina_dpi=retina_dpi):
                (self.pfx / 'user.reg').write_text(
                    '[Software\\\\Wine\\\\Mac Driver]\n"RetinaMode"="' + previous + '"\n'
                    '[Control Panel\\\\Desktop]\n"LogPixels"=dword:' + dpi + '\n')
                got = self.run_helpers(['plan_logpixels'], 'plan_logpixels; printf "%s" "$dpi_value"',
                                       STEAMGPTK_RETINA=enabled, STEAMGPTK_RETINA_DPI=retina_dpi)
                self.assertEqual(got, expected)

    def test_registry_import_skips_only_matching_current_prefix(self):
        (self.pfx / 'system.reg').write_text('[Software\\\\Test]\n"Value"="ready"\n')
        (self.pfx / 'user.reg').write_text('[Software\\\\Wine\\\\Mac Driver]\n"RetinaMode"="y"\n')
        settings = self.root / 'settings.reg'
        settings.write_text('Windows Registry Editor Version 5.00\r\n'
                            '[HKEY_LOCAL_MACHINE\\Software\\Test]\r\n"Value"="ready"\r\n'
                            '[HKEY_CURRENT_USER\\Software\\Wine\\Mac Driver]\r\n"RetinaMode"="y"\r\n')
        def applied():
            return self.run_helpers(['prefix_up_to_date', 'settings_already_applied'],
                'if settings_already_applied; then echo yes; else echo no; fi', settings_file=str(settings))
        self.assertEqual(applied(), 'yes')
        (self.pfx / 'system.reg').write_text('[Software\\\\Test]\n"Value"="changed"\n')
        self.assertEqual(applied(), 'no')
        (self.pfx / 'system.reg').write_text('[Software\\\\Test]\n"Value"="ready"\n')
        (self.pfx / '.update-timestamp').write_text('1\n')
        self.assertEqual(applied(), 'no')

    def test_preparation_lock_is_shared_with_app_and_not_leaked(self):
        names = ['claim_prefix', 'without_lock_fds']
        marker = self.root / 'should-not-start'
        got = self.run_helpers(names, '''
claim_prefix
if /usr/bin/lockf -s -t 0 "$STEAM_COMPAT_DATA_PATH/.steamgptk-prefix.lock" touch "$MARKER" 2>/dev/null; then
  echo unexpected; exit 1
fi
without_lock_fds /bin/sh -c '/bin/sleep 1 >/dev/null 2>&1 &'
exec 9>&-
/usr/bin/lockf -s -t 0 "$STEAM_COMPAT_DATA_PATH/.steamgptk-prefix.lock" /usr/bin/true
echo released
''', MARKER=str(marker))
        self.assertEqual(got, 'released')
        self.assertFalse(marker.exists())

    def test_preparation_creates_first_launch_compatdata_directory(self):
        fresh = self.root / 'new-library/steamapps/compatdata/220'
        self.run_helpers(['claim_prefix'], 'claim_prefix', STEAM_COMPAT_DATA_PATH=str(fresh))
        self.assertTrue((fresh / '.steamgptk-prefix.lock').is_file())

    def test_refused_prefix_releases_lock_before_rebuild_prompt(self):
        dll = self.pfx / 'drive_c/windows/system32/ntdll.dll'
        pe = bytearray(128)
        pe[60:64] = (64).to_bytes(4, 'little')
        pe[64:70] = b'PE\x00\x00\x4c\x01'
        dll.write_bytes(pe)
        bin_dir = self.root / 'bin'
        bin_dir.mkdir()
        prompt = bin_dir / 'osascript'
        prompt.write_text('''#!/bin/sh
cat >/dev/null
/usr/bin/lockf -s -t 0 "$STEAM_COMPAT_DATA_PATH/.steamgptk-prefix.lock" touch "$REBUILD_ALLOWED"
''')
        prompt.chmod(0o755)
        marker = self.root / 'rebuild-allowed'
        self.run_helpers(['claim_prefix', 'without_lock_fds', 'prefix_machine', 'tool_name', 'refuse_foreign_prefix'], '''
if (claim_prefix; refuse_foreign_prefix); then exit 1; fi
test -f "$REBUILD_ALLOWED"
''', wine_unix='/runner/lib/wine/x86_64-unix', verb='waitforexitandrun',
                         PATH=str(bin_dir) + ':' + self.env['PATH'], REBUILD_ALLOWED=str(marker))
        self.assertTrue(marker.exists())

    def test_registry_import_preserves_helper_video_settings(self):
        calls = self.root / 'calls'
        imported = self.root / 'imported.reg'
        wine = self.root / 'wine'
        wine.write_text(r'''#!/bin/sh
printf '%s\n' "$*" >> "$CALLS"
cp "$WINEPREFIX/drive_c/${3#C:\\}" "$IMPORTED"
''')
        wine.chmod(0o755)
        server = self.root / 'wineserver'
        server.write_text('#!/bin/sh\nprintf "server %s\\n" "$*" >> "$CALLS"\n')
        server.chmod(0o755)
        names = ['without_lock_fds', 'plan_logpixels', 'video_lines', 'prefix_up_to_date',
                 'settings_already_applied', 'import_prefix_settings']
        self.run_helpers(names, 'import_prefix_settings', verb='run', STEAMGPTK_RETINA='1',
                         WINELOADER=str(wine), WINESERVER=str(server), CALLS=str(calls), IMPORTED=str(imported))
        self.assertEqual(calls.read_text().splitlines()[0].split()[:2], ['reg', 'import'])
        data = imported.read_bytes()
        self.assertIn(b'"ShowCrashDialog"=dword:00000000\r\n', data)
        self.assertIn(b'[HKEY_LOCAL_MACHINE\\Software\\Classes\\steam]', data)
        self.assertNotIn(b'RetinaMode', data)
        self.assertNotIn(b'LogPixels', data)
        self.assertFalse(list((self.pfx / 'drive_c').glob('steamgptk-settings.*')))

    def bundle_fixture(self):
        launcher = self.root / 'launchers/220'
        work = launcher / '.build.test'
        stage = work / 'new/Game.app'
        (stage / 'Contents').mkdir(parents=True)
        (stage / 'Contents/Info.plist').write_text('fixture plist')
        return dict(loader_root=str(launcher), loader_work=str(work), loader_stage=str(stage),
                    loader_app=str(launcher / 'Game.app'), np_support='/nonexistent')

    def test_unchanged_launcher_keeps_inode_and_registration_timestamp(self):
        env = self.bundle_fixture()
        shutil.copytree(env['loader_stage'], env['loader_app'])
        app = Path(env['loader_app'])
        before = app.stat().st_ino, (app / 'Contents/Info.plist').stat().st_mtime_ns
        self.run_helpers(['bundle_listing', 'bundle_matches', 'install_bundle'], 'install_bundle', **env)
        self.assertEqual((app.stat().st_ino, (app / 'Contents/Info.plist').stat().st_mtime_ns), before)
        self.assertFalse(Path(env['loader_work']).exists())

    def test_failed_launcher_install_rolls_back_existing_bundle(self):
        env = self.bundle_fixture()
        app = Path(env['loader_app'])
        (app / 'Contents').mkdir(parents=True)
        (app / 'Contents/Info.plist').write_text('old plist')
        self.run_helpers(['bundle_listing', 'bundle_matches', 'install_bundle'], '''
mv() { [ "$1" != "$loader_stage" ] || return 1; command mv "$@"; }
if install_bundle; then echo 'unexpected success'; exit 1; fi
''', **env)
        self.assertEqual((app / 'Contents/Info.plist').read_text(), 'old plist')
        self.assertFalse(list(app.parent.glob('.backup.*')))


    def game_runner_fixture(self):
        env = self.bundle_fixture()
        root = self.root / 'runner'
        unix = root / 'lib/wine/x86_64-unix'
        unix.mkdir(parents=True)
        (root / 'lib/wine/i386-windows').mkdir()
        (root / 'lib/wine/i386-windows/lsteamclient.dll').write_text('patched32')
        (unix / 'wine').write_text('#!/bin/sh\nprintf loader\n')
        (unix / 'wine').chmod(0o755)
        (unix / 'ntdll.so').write_text('ntdll')
        (unix / 'lsteamclient.so').write_text('bridge1')
        (root / 'Frameworks/renderer').mkdir(parents=True)
        (root / 'Frameworks/renderer/d9vk').write_text('renderer')
        stage = Path(env['loader_stage'])
        (stage / 'Contents/Resources/en.lproj').mkdir(parents=True)
        (stage / 'Contents/Resources/en.lproj/InfoPlist.strings').write_text('Half-Life 2')
        runner = Path(env['loader_root']) / 'runner'
        env.update(wine_unix=str(unix), game_runner=str(runner),
                   game_app=str(runner / 'lib/wine/x86_64-unix/wine.app'),
                   loader_contents=str(stage / 'Contents'), loader_res=str(stage / 'Contents/Resources'))
        return env

    def install_game(self, env, body='install_game_runner'):
        return self.run_helpers(['bundle_listing', 'bundle_matches', 'runner_stamp', 'install_game_runner'], body, **env)

    def test_game_app_metadata_and_explicit_legacy_routes(self):
        env = self.game_runner_fixture()
        start = SOURCE.index('\ngame_runner=""\n')
        end = SOURCE.index('\nPLIST\n', start) + len('\nPLIST\n')
        setup = SOURCE[start:end]
        for manual, mode, expected in [('', '1', 'wine'), ('/Custom DLLs', '1', 'launcher'), ('', '0', 'launcher')]:
            with self.subTest(manual=manual, mode=mode):
                self.run_helpers([], setup, **env, user_dllpath=manual, STEAMGPTK_GAME_MODE=mode,
                                 app_id='220', game_name='Half-Life 2', game_name_xml='Half-Life 2')
                info = plistlib.loads((Path(env['loader_contents']) / 'Info.plist').read_bytes())
                self.assertEqual(info['CFBundleExecutable'], expected)
                self.assertEqual(info['CFBundleIdentifier'], 'com.steamgptk.launcher.220')
                self.assertEqual(info['LSApplicationCategoryType'], 'public.app-category.games')
                self.assertTrue(info['UIDesignRequiresCompatibility'])
                if expected == 'wine':
                    self.assertTrue(info['LSUIElement'])
                    self.assertTrue(info['LSHasLocalizedDisplayName'])
                    self.assertIn('Half-Life 2', (Path(env['loader_res']) / 'en.lproj/InfoPlist.strings').read_text())

    def test_game_mode_preference_turns_off_and_restores(self):
        gm = self.root / 'gm'
        app = gm / 'Game.app'
        app.mkdir(parents=True)
        calls = gm / 'calls'
        def run_gm(mode, broken=False):
            script = '''
np_game_mode() { [ ! -f "$BROKEN" ] || return 1; echo "$2 ${1##*/}" >> "$CALLS"; }
apply_game_mode_preference
'''
            self.run_helpers(['apply_game_mode_preference'], script,
                             loader_root=str(gm), loader_app=str(app),
                             STEAMGPTK_GAME_MODE=mode, CALLS=str(calls),
                             BROKEN=str(gm / 'broken'))
        run_gm('0')
        self.assertEqual(calls.read_text().splitlines(), ['off Game.app'])
        self.assertEqual((gm / '.game-mode-off').read_text().strip(), str(app))
        run_gm('1')
        self.assertEqual(calls.read_text().splitlines(), ['off Game.app', 'on Game.app'])
        self.assertFalse((gm / '.game-mode-off').exists())
        run_gm('1')
        self.assertEqual(calls.read_text().splitlines(), ['off Game.app', 'on Game.app'])
        (gm / 'broken').touch()
        run_gm('0')
        self.assertFalse((gm / '.game-mode-off').exists())
        (gm / 'broken').unlink()
        run_gm('0')
        (gm / 'broken').touch()
        run_gm('1')
        self.assertEqual((gm / '.game-mode-off').read_text().strip(), str(app))
        (gm / 'broken').unlink()
        run_gm('1')
        self.assertFalse((gm / '.game-mode-off').exists())

    def test_free_wine_game_app_layout_and_cache_reuse(self):
        env = self.game_runner_fixture()
        self.install_game(env)
        app = Path(env['game_app'])
        wine = app / 'Contents/MacOS/wine'
        self.assertEqual((app / 'Contents/MacOS/ntdll.so').resolve().read_text(), 'ntdll')
        self.assertEqual((Path(env['game_runner']) / 'Frameworks/renderer/d9vk').read_text(), 'renderer')
        bridge = Path(env['game_runner']) / 'lib/wine/i386-windows/lsteamclient.dll'
        self.assertEqual(bridge.read_text(), 'patched32')
        before = wine.stat().st_ino, (app / 'Contents/Info.plist').stat().st_mtime_ns
        # staging metadata is regenerated on every launch, including cache hits.
        Path(env['loader_contents']).mkdir(parents=True)
        (Path(env['loader_contents']) / 'Info.plist').write_text('fixture plist')
        Path(env['loader_res']).mkdir()
        (Path(env['loader_res']) / 'en.lproj').mkdir()
        (Path(env['loader_res']) / 'en.lproj/InfoPlist.strings').write_text('Half-Life 2')
        self.install_game(env)
        self.assertEqual((wine.stat().st_ino, (app / 'Contents/Info.plist').stat().st_mtime_ns), before)

    def test_game_runner_refreshes_after_bridge_repair(self):
        env = self.game_runner_fixture()
        self.install_game(env)
        bridge = Path(env['wine_unix']) / 'lsteamclient.so'
        bridge.write_text('bridge2')
        Path(env['loader_contents']).mkdir(parents=True)
        (Path(env['loader_contents']) / 'Info.plist').write_text('fixture plist')
        Path(env['loader_res']).mkdir()
        self.install_game(env)
        self.assertEqual((Path(env['game_runner']) / 'lib/wine/x86_64-unix/lsteamclient.so').read_text(), 'bridge2')
        self.assertFalse(list(Path(env['loader_root']).glob('.runner-backup.*')))

    def test_failed_game_runner_replacement_preserves_previous_runner(self):
        env = self.game_runner_fixture()
        previous = Path(env['game_runner'])
        previous.mkdir()
        (previous / 'keep').write_text('old runner')
        self.install_game(env, '''
mv() { [ "$1" != "$loader_work/runner" ] || return 1; command mv "$@"; }
if install_game_runner; then exit 1; fi
''')
        self.assertEqual((previous / 'keep').read_text(), 'old runner')
        self.assertFalse(list(previous.parent.glob('.runner-backup.*')))

    def test_direct_launch_preserves_renderer_cwd_arguments_and_releases_locks(self):
        env = self.game_runner_fixture()
        app = Path(env['game_app'])
        binary = app / 'Contents/MacOS/wine'
        binary.parent.mkdir(parents=True)
        binary.write_text('''#!/bin/sh
/usr/bin/lockf -s -t 0 "$TEST_LOCK" /usr/bin/true || exit 9
printf '%s\\n' "$@" "$WINELOADER" "$WINEDLLPATH" "$DXVK_CONFIG" "$WINEDLLPATH_D9VK" "$VK_ICD_FILENAMES" "$PWD" > "$CAPTURE"
''')
        binary.chmod(0o755)
        capture = self.root / 'capture'
        lock = self.root / 'lock'
        # A shell executable is used as the Wine boundary; no live Wine/game runs.
        self.run_helpers(['launch_game_runner'], '''
exec 9>> "$TEST_LOCK"
/usr/bin/lockf -s -t 0 9
launch_game_runner 'game with spaces.exe' '--flag=one two'
''', **env, prefix_steam=str(self.pfx / 'drive_c/Program Files (x86)/Steam'),
                         shim_exe='steam.exe', game_cwd=str(self.root), TEST_LOCK=str(lock),
                         CAPTURE=str(capture), DXVK_CONFIG='d3d9.presentInterval = 0',
                         WINEDLLPATH_D9VK='/Manual Renderer/wine', VK_ICD_FILENAMES='/Manual Driver/icd.json')
        self.assertEqual(capture.read_text().splitlines(), ['steam.exe', 'game with spaces.exe', '--flag=one two',
            str(binary), str(self.pfx / 'drive_c/Program Files (x86)/Steam'), 'd3d9.presentInterval = 0',
            '/Manual Renderer/wine', '/Manual Driver/icd.json', str(self.root)])


if __name__ == '__main__':
    unittest.main()
