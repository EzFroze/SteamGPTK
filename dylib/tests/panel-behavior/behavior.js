// What the panel renders, checked against both forms of the one payload.
'use strict';
const { panel, walk, details, runner, FORMS } = require('./harness');

const emit = process.argv[2];
if (!emit) { console.error('usage: behavior.js <emit>'); process.exit(2); }

let failed = 0;
for (const form of Object.keys(FORMS)) {
  const { render: P, written } = panel(emit, form);
  const t = runner(form);
  const nodes = opts => walk(P({ details: details(opts) }));
  const toggles = ns => ns.filter(x => x.type === 'Toggle').map(x => x.props.label);
  const sections = ns => ns.filter(x => x.type === 'Section').map(x => x.props.label.split(' ')[0]);
  const last = () => (written.length ? written[written.length - 1].opts : '');

  t.ok(P({ details: details('', { vecPlatforms: ['osx'], strCompatToolName: '' }) }) === null,
       'a mac build with nothing pinned renders no panel');
  t.ok(P({ details: details('', { unAppID: 3420702832, vecPlatforms: ['osx'],
                                  strCompatToolName: '' }) }) !== null,
       'a shortcut renders the panel before a tool name reaches the page');

  let r = nodes('');
  t.ok(toggles(r).length === 7 && sections(r).length === 5, 'automatic shows seven toggles in five sections');
  t.ok(r.filter(x => x.type === 'Dropdown').length === 3, 'three dropdowns');
  t.ok(!('label' in r.find(x => x.type === 'Dropdown').props), 'the backend dropdown carries no label column');

  r = nodes('CX_GRAPHICS_BACKEND=dxmt');
  t.ok(toggles(r).filter(l => l === 'DLSS').length === 1 && sections(r).includes('MetalFX') && sections(r).includes('DXMT'),
       'dxmt keeps one DLSS and keeps MetalFX and DXMT sections');
  r = nodes('CX_GRAPHICS_BACKEND=d3dmetal');
  t.ok(toggles(r).filter(l => l === 'DLSS').length === 1 && !sections(r).includes('MetalFX') && !sections(r).includes('DXMT'),
       'd3dmetal keeps one DLSS and hides MetalFX and DXMT sections');
  // Both flags are labeled DLSS, so a backend showing its own and its neighbor's
  // would put the same word on two rows.
  for (const b of ['', 'd3dmetal', 'dxmt', 'dxvk', 'wined3d']) {
    const ls = toggles(nodes(b ? 'CX_GRAPHICS_BACKEND=' + b : ''));
    t.ok(ls.filter(l => l === 'DLSS').length === (b === 'dxvk' || b === 'wined3d' ? 0 : 1),
         `${b || 'automatic'} shows DLSS at most once (${ls.join(',')})`);
  }
  // The row that writes the flag the chosen backend actually reads.
  const dlss = (b, key) => {
    written.length = 0;
    nodes('CX_GRAPHICS_BACKEND=' + b).find(x => x.props.label === 'DLSS').props.onChange(true);
    t.ok(last().includes(key + '=1'), `${b} DLSS writes ${key} (${last()})`);
  };
  dlss('d3dmetal', 'D3DM_ENABLE_METALFX');
  dlss('dxmt', 'DXMT_ENABLE_NVEXT');
  t.ok(nodes('CX_GRAPHICS_BACKEND=dxmt DXMT_ENABLE_NVEXT=1')
         .find(x => x.props.label === 'DLSS').props.checked === true,
       'the dxmt DLSS toggle reads as on from its argument');

  t.ok(nodes('CX_GRAPHICS_BACKEND=dxmt').find(x => x.type === 'Dropdown').props.selectedOption === 'dxmt',
       'the backend dropdown reflects the current value');
  t.ok(nodes('MTL_HUD_ENABLED=1').find(x => x.props.label === 'Metal HUD').props.checked === true,
       'a toggle reads as on from its argument');

  nodes('CX_GRAPHICS_BACKEND=dxmt').filter(x => x.type === 'Dropdown')[1].props.onChange({ data: '2.0' });
  t.ok(last().includes('metalSpatialUpscaleFactor=2.0'), 'the upscaler writes its factor');

  nodes('CX_GRAPHICS_BACKEND=dxmt').filter(x => x.type === 'Dropdown')[2].props.onChange({ data: '60' });
  t.ok(last().includes('preferredMaxFrameRate=60'), 'the frame rate limiter writes its FPS');

  nodes('CX_GRAPHICS_BACKEND=dxmt DXMT_CONFIG="d3d11.metalSpatialUpscaleFactor=2.0"').filter(x => x.type === 'Dropdown')[2].props.onChange({ data: '120' });
  t.ok(last().includes('metalSpatialUpscaleFactor=2.0') && last().includes('preferredMaxFrameRate=120'),
       'the frame rate limiter preserves upscale factor');

  nodes('CX_GRAPHICS_BACKEND=dxmt DXMT_CONFIG="d3d11.metalSpatialUpscaleFactor=2.0;d3d11.preferredMaxFrameRate=60"').filter(x => x.type === 'Dropdown')[2].props.onChange({ data: '' });
  t.ok(last().includes('metalSpatialUpscaleFactor=2.0') && !last().includes('preferredMaxFrameRate'),
       'turning off frame rate limiter keeps upscale factor');

  nodes('CX_GRAPHICS_BACKEND=dxmt DXMT_METALFX_SPATIAL_SWAPCHAIN=1 DXMT_CONFIG="d3d11.metalSpatialUpscaleFactor=2.0;d3d11.preferredMaxFrameRate=60"').filter(x => x.type === 'Dropdown')[1].props.onChange({ data: '' });
  t.ok(!last().includes('metalSpatialUpscaleFactor') && last().includes('preferredMaxFrameRate=60'),
       'turning off upscaler keeps frame rate limit');

  const fpsOptions = nodes('CX_GRAPHICS_BACKEND=dxmt').filter(x => x.type === 'Dropdown')[2]
    .props.rgOptions.map(o => o.data);
  t.ok(fpsOptions.join(',') === ',30,40,60,120,144', `the fps options are available (${fpsOptions.join(',')})`);

  // The section names the factor, so a label promising a resolution to go and set in
  // the game is the wording this replaced.
  const upscaler = nodes('CX_GRAPHICS_BACKEND=dxmt').find(x => x.type === 'Section' &&
    x.props.label.indexOf('MetalFX') === 0);
  t.ok(/Samples from the resolution the game is set to/.test(upscaler.props.label),
       'the upscaler section says where it samples from');
  const factors = nodes('CX_GRAPHICS_BACKEND=dxmt').filter(x => x.type === 'Dropdown')[1]
    .props.rgOptions.map(o => o.label);
  t.ok(factors.join(',') === 'Off,1.5x,1.72x,2x,3x', `the factors name themselves (${factors.join(',')})`);

  // The value is the name wine gives the library, which is lower case, and the label is
  // the name in a list of four the reader picks from.
  const backends = nodes('').find(x => x.type === 'Dropdown').props.rgOptions;
  t.ok(backends.map(o => o.label).join(',') === 'Automatic,D3DMetal,DXMT,DXVK,WineD3D',
       `the backends name themselves (${backends.map(o => o.label).join(',')})`);
  t.ok(backends.map(o => o.data).join(',') === ',d3dmetal,dxmt,dxvk,wined3d',
       'the backend values stay as the tool reads them');

  const root = P({ details: details('') });
  t.ok(root.props.className === 'MSCXPanel', 'the panel root carries its own class');
  const classes = nodes('').filter(x => x.type === 'Toggle').map(x => x.props.className);
  t.ok(classes.length === 7 && classes.every(c => c === 'MSCXRow'), 'every checkbox carries the row class');
  const dpi = o => nodes(o).find(x => x.props.label === "Don't Scale Windows DPI (Fixes games that only offer low resolutions when High Resolution is on)");
  t.ok(dpi('').props.checked === false && dpi('STEAMGPTK_RETINA_DPI=0').props.checked === true && dpi('NOTPROTON_RETINA_DPI=0').props.checked === true,
       'the DPI row reads the opt-out including legacy prefix');
  written.length = 0;
  dpi('').props.onChange(true);
  t.ok(last().trim() === 'env STEAMGPTK_RETINA_DPI=0 %command%', `the DPI row writes the opt-out (${last()})`);
  written.length = 0;
  dpi('env STEAMGPTK_RETINA_DPI=0 WINEMSYNC=1 %command%').props.onChange(false);
  t.ok(last().trim() === 'env WINEMSYNC=1 %command%', `turning the DPI row off removes it (${last()})`);
  const gm = o => nodes(o).find(x => x.props.label === 'Disable macOS Game Mode');
  const order = sections(nodes(''));
  t.ok(order.indexOf('Miscellaneous') === order.indexOf('Launch') - 1,
       `Miscellaneous sits right before Launch (${order})`);
  t.ok(gm('').props.checked === false && gm('STEAMGPTK_GAME_MODE=0').props.checked === true && gm('NOTPROTON_GAME_MODE=0').props.checked === true,
       'the Game Mode row reads the opt-out including legacy prefix');
  written.length = 0;
  gm('').props.onChange(true);
  t.ok(last().trim() === 'env STEAMGPTK_GAME_MODE=0 %command%', `the Game Mode row writes the opt-out (${last()})`);
  written.length = 0;
  gm('env STEAMGPTK_GAME_MODE=0 WINEMSYNC=1 %command%').props.onChange(false);
  t.ok(last().trim() === 'env WINEMSYNC=1 %command%', `turning the Game Mode row off removes it (${last()})`);
  const css = nodes('').filter(x => x.type === 'style');
  t.ok(css.length === 1 && css[0].props.children.includes('.MSCXPanel .MSCXRow{'),
       'the panel carries one stylesheet defining the row rule');

  failed += t.failed;
}
{
  const { render, written } = panel(emit, 'beta');
  const t = runner('beta');
  const renderApp = (opts = '') => walk(render({ details: details(opts) }));
  const nodes = renderApp();
  const backend = nodes.find(n => n.props['aria-label'] === 'Graphics backend');
  t.ok(backend?.type === 'select' && backend.props.value === '', 'the first render includes the backend selector');
  backend.props.onChange({ target: { value: 'dxmt' } });
  t.ok(written.at(-1)?.opts.includes('CX_GRAPHICS_BACKEND=dxmt'), 'choosing a backend updates launch options');
  const hud = nodes.find(n => n.type === 'label' && n.props.children.includes('Metal HUD'));
  hud.props.children[0].props.onChange({ target: { checked: true } });
  t.ok(written.at(-1)?.opts.includes('MTL_HUD_ENABLED=1'), 'the checkbox sends its checked value');
  t.ok(nodes.some(n => n.type === 'button' && n.props.children === 'Browse...'), 'the executable picker is present');
  t.ok(render({ details: details('', { vecPlatforms: ['osx'], strCompatToolName: '' }) }) === null,
       'the default native macOS route has no Wine controls');
  failed += t.failed;
}
console.log(failed ? `\n${failed} failure(s)` : '\nall panel shapes pass');
process.exit(failed ? 1 : 0);
