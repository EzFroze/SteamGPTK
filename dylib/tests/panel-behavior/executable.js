// Exercise the injected UI and execute its actual launch options through /bin/sh.
'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const { spawnSync } = require('child_process');
const { panel, walk, details, runner, FORMS } = require('./harness');
const quote = v => "'" + v.replace(/'/g, "'\\''") + "'";

async function main() {
  const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), 'steamgptk-picker-')));
  let failed = 0;
  try {
    const compat = path.join(root, 'compat');
    fs.writeFileSync(compat, '#!/bin/sh\nprintf "%s\\0" "$PWD" "$STEAMGPTK_CUSTOM_EXECUTABLE" "$MTL_HUD_ENABLED" "$@"\n');
    const gameDir = path.join(root, "Игра's %command% $(literal) `file` \"test\"");
    const otherDir = path.join(root, 'other directory');
    fs.mkdirSync(gameDir); fs.mkdirSync(otherDir);
    const exe = path.join(gameDir, 'mod.bat');
    fs.writeFileSync(exe, 'fixture');
    for (const form of Object.keys(FORMS)) {
      const t = runner(form);
      const { render, written, requests } = panel(process.argv[2], form, [exe, otherDir, undefined]);
      const last = () => written.at(-1)?.opts || '';
      const nodes = (opts, over = {}) => walk(render({ details: details(opts, over) }));
      const section = ns => ns.find(n => n.type === 'Section' && n.props.label === 'Launch Executable');
      const fields = ns => walk(section(ns)).filter(n => n.type === 'Field');
      const button = (field, name) => walk(field).find(n => n.type === 'Button' && n.props.children === name);
      let ns = nodes('-novid');
      t.ok(!!section(ns), 'offers executable selection for SteamGPTK');
      if (!section(ns)) { failed += t.failed; continue; }
      const original = 'MTL_HUD_ENABLED=0 %command% -novid "an argument"';
      ns = nodes(original, { strInstallFolder: gameDir });
      await button(fields(ns)[0], 'Browse...').props.onClick();
      let options = last();
      t.ok(requests[0].strInitialFile === gameDir && requests[0].rgFilters[0].rFilePatterns.join(',') === '*.exe,*.bat',
        'picker starts in game directory and accepts exe/bat');
      t.ok(fields(nodes(options))[0].props.description === exe, 'selected path survives UI round trip');
      const execute = (opts, verb = 'waitforexitandrun') => {
        const command = ['/bin/sh', compat, verb, '/original/game.exe', 'keep this argument'].map(quote).join(' ');
        const result = spawnSync('/bin/sh', ['-c', opts.replace(/%command%/gi, command)],
          { encoding: 'utf8', cwd: root, env: { ...process.env, MTL_HUD_ENABLED: '' } });
        t.ok(result.status === 0, 'launch options execute successfully: ' + result.stderr);
        return result.stdout.split('\0').slice(0, -1);
      };
      let got = execute(options);
      t.ok(JSON.stringify(got) === JSON.stringify([gameDir, exe, '0', 'waitforexitandrun', exe,
        'keep this argument', '-novid', 'an argument']), 'only game target changes; quotes, Unicode, percent and arguments survive');
      got = execute(options, 'run');
      t.ok(got[0] === root && got[1] === '' && got[4] === '/original/game.exe', 'installation helper keeps target and cwd');
      ns = nodes(options);
      ns.find(n => n.type === 'Toggle' && n.props.label === 'Metal HUD').props.onChange(true);
      options = last(); got = execute(options);
      t.ok(got[0] === gameDir && got[2] === '1' && got[4] === exe, 'graphics controls preserve selected program and working directory');
      await button(fields(nodes(options))[1], 'Browse...').props.onClick();
      options = last(); got = execute(options);
      t.ok(got[0] === otherDir, 'custom working directory is applied');
      button(fields(nodes(options))[1], 'Reset').props.onClick();
      options = last(); t.ok(execute(options)[0] === gameDir, 'reset restores executable directory');
      await button(fields(nodes(options))[0], 'Browse...').props.onClick();
      t.ok(last() === options, 'cancel leaves launch options unchanged');
      button(fields(nodes(options))[0], 'Remove').props.onClick();
      options = last(); got = execute(options);
      t.ok(got[0] === root && got[4] === '/original/game.exe' && !options.includes('sh -c'), 'remove restores original launch');
      t.ok(!section(nodes('', { strCompatToolName: 'another-tool' })), 'another compatibility tool gets no new picker');
      t.ok(render({ details: details('', { vecPlatforms: ['osx'], strCompatToolName: '' }) }) === null, 'native Mac game remains native');
      // Changing a setting must not split a quoted value or rewrite game argument bytes.
      const tail = ' -novid  "two spaces" --setting=MTL_HUD_ENABLED=8';
      ns = nodes('DXVK_CONFIG="d3d9.presentInterval = 0" %command%' + tail);
      ns.find(n => n.type === 'Toggle' && n.props.label === 'Metal HUD').props.onChange(true);
      t.ok(last().includes('DXVK_CONFIG="d3d9.presentInterval = 0"') && last().endsWith(tail), 'unrelated quoted configuration and argument bytes survive');
      for (const prefix of ['exec ', 'command ']) {
        ns = nodes(prefix + '%command% -novid');
        ns.find(n => n.type === 'Toggle' && n.props.label === 'Metal HUD').props.onChange(true);
        got = execute(last());
        t.ok(got[2] === '1' && got[4] === '/original/game.exe', 'graphics change preserves shell builtin ' + prefix.trim());
      }
      const legacy = panel(process.argv[2], form, [exe]);
      let legacyNodes = walk(legacy.render({ details: details('MTL_HUD_ENABLED=1 DXVK_HUD=compiler -novid') }));
      await button(fields(legacyNodes)[0], 'Browse...').props.onClick();
      let legacyOptions = legacy.written.at(-1).opts;
      legacyNodes = walk(legacy.render({ details: details(legacyOptions) }));
      const legacyHud = legacyNodes.find(n => n.type === 'Toggle' && n.props.label === 'Metal HUD');
      t.ok(legacyHud.props.checked === true, 'legacy flags stay visible after choosing an executable');
      legacyHud.props.onChange(false);
      legacyOptions = legacy.written.at(-1).opts;
      t.ok(!legacyOptions.includes('MTL_HUD_ENABLED=1') && legacyOptions.includes('DXVK_HUD=compiler'),
        'turning a legacy flag off removes it without losing another setting');
      failed += t.failed;
    }
  } finally { fs.rmSync(root, { recursive: true, force: true }); }
  console.log(failed ? `${failed} executable picker failures` : 'both executable picker shapes pass');
  process.exitCode = failed ? 1 : 0;
}
main().catch(e => { console.error(e); process.exitCode = 1; });
