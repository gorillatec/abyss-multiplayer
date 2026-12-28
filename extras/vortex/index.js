'use strict';
const path = require('path');
const fs = require('fs').promises;
const { createHash } = require('crypto');
const { selectors } = require('vortex-api');

const game = 'madeinabyssbinarystarfallingintodarkness';
const bin = path.join('MadeInAbyss-BSFD', 'Binaries', 'Win64');
const mod = 'Mods/AbyssMultiplayer/';
const emotes = 'Content/Paks/~mods/AbyssMultiplayerEmotes_P.pak';
const layout = 'MemberVariableLayout.ini';
const required = ['dlls/main.dll', 'dlls/steam_api64.dll', 'enabled.txt'].map(f => mod + f);
const loader = '3843d81a8280096b0de3c750eebf15507e374c250dc551cbf07e7be7acc1e2ba';
const proxy = '21fafb3e49958e2b16721d57d5c1af3efcaaae6d91a430bb6124a67e80f5fb42';
const manifest = '23a33531f7db7e0c425420af053f3e2beb3ea70bef06d6b3addebe5e6c108d57';
const hash = data => createHash('sha256').update(data).digest('hex');
const normalize = name => name.replace(/\\/g, '/');
const error = 'Install, enable and deploy the official UE4SS_v4.0.0.zip from https://github.com/UE4SS-RE/RE-UE4SS/releases/tag/v4.0.0 before installing Abyss Multiplayer.';

async function read(file) {
  try { return await fs.readFile(file); }
  catch (e) { if (e.code !== 'ENOENT') throw e; }
}

function validLayout(data) {
  const sections = data.toString().split(/^\s*\[([^\]]+)\].*$/gm);
  const index = sections.indexOf('UClass');
  if (index < 0 || index !== sections.lastIndexOf('UClass')) return false;
  const lines = sections[index + 1].split(/\r?\n/).map(s => s.split(';')[0].trim());
  return Object.entries({ClassConfigName: 0x144, ClassDefaultObject: 0x178, Interfaces: 0x238})
    .every(([name, value]) => {
      const rows = lines.map(s => s.split(/\s*=\s*/)).filter(([k]) => k === name);
      return rows.length === 1 && Number(rows[0][1]) === value;
    });
}

// Ask Vortex to check only this installed mod. The game reads a version number,
// never a Vortex database, profile, account ID or API key.
function watchUpdates(api) {
  if (!process.env.LOCALAPPDATA) return;
  const dir = path.join(process.env.LOCALAPPDATA, 'AbyssMultiplayer');
  const cache = path.join(dir, 'vortex.version');
  let last, checked = false, write = Promise.resolve();
  function refresh() {
    const state = api.getState();
    const profile = selectors.activeProfile(state);
    if (profile?.gameId !== game) return;
    const mods = state.persistent.mods?.[game] || {};
    const id = Object.keys(mods).find(k => profile.modState?.[k]?.enabled &&
      mods[k].attributes?.abyssMultiplayer && mods[k].attributes.source === 'nexus');
    if (!id) return;
    const { newestVersion, lastUpdateTime, modId } = mods[id].attributes;
    const version = String(newestVersion || '').replace(/^v/, '');
    if (version !== last && /^\d{1,6}\.\d{1,6}\.\d{1,6}$/.test(version)) {
      last = version;
      write = write.then(async () => {
        await fs.mkdir(dir, { recursive: true });
        await fs.writeFile(cache, version);
      }).catch(() => { last = undefined; });
    }
    if (checked || !modId || !state.persistent.nexus?.userInfo || state.session?.base?.networkConnected === false ||
        Date.now() - (lastUpdateTime || 0) < 3600000) return;
    checked = true;
    api.emitAndAwait('check-mods-version', game, { [id]: mods[id] }, 'silent').catch(() => {});
  }
  api.onStateChange(['persistent', 'mods', game], refresh);
  api.events.on('gamemode-activated', refresh);
  api.events.on('did-deploy', refresh);
  refresh();
}

function main(context) {
  context.once(() => watchUpdates(context.api));
  context.registerInstaller('abyss-multiplayer', 1, async (files, id) => ({
    supported: id === game && files.some(f => [required[0], 'ue4ss/UE4SS.dll'].includes(normalize(f))),
    requiredFiles: [],
  }), async (files, temp, id) => {
    const root = selectors.discoveryByGame(context.api.getState(), id)?.path;
    if (!root) throw new Error('Discover Made in Abyss in Vortex first.');
    const entries = files.filter(f => !normalize(f).endsWith('/'));
    const names = entries.map(normalize);
    if (names.some(n => /[:\0]|(^|\/)\.{0,2}(\/|$)/.test(n)) || new Set(names).size !== names.length)
      throw new Error('Invalid archive paths.');
    const source = n => entries[names.indexOf(n)];
    const copy = (n, dest) => ({ type: 'copy', source: source(n), destination: path.join(bin, dest) });
    const deployed = n => read(path.join(root, bin, n));
    const flat = await deployed('UE4SS.dll');
    const nested = await deployed('ue4ss/UE4SS.dll');
    const startup = await deployed('dwmapi.dll');
    if (names.includes('ue4ss/UE4SS.dll')) {
      if (flat || (startup && hash(startup) !== proxy) || (nested && hash(nested) !== loader))
        throw new Error('Resolve the existing UE4SS or dwmapi.dll installation before deploying UE4SS 4.0.0.');
      let data = '';
      for (const n of [...names].sort())
        data += n + ':' + hash(await fs.readFile(path.join(temp, source(n)))) + '\n';
      if (hash(data) !== manifest) throw new Error(error);
      return { instructions: names.map(n => copy(n, n)) };
    }
    if (!!flat === !!nested || hash(flat || nested) !== loader || !startup || hash(startup) !== proxy)
      throw new Error(error + ' Use exactly one loader and the matching dwmapi.dll.');
    const folder = nested ? 'ue4ss/' : '';
    const settings = await deployed(folder + 'UE4SS-settings.ini');
    if (!settings || /^\s*(?:[+-]?ModsFolderPaths?|ModsTxtPath)\s*=[ \t]*[^;\s]/mi.test(settings.toString()))
      throw new Error('Use the default UE4SS mod directories or install manually.');
    const license = mod + "LICENSE";
    const ini = 'Setup/' + layout;
    if (!required.every(n => names.includes(n)) || names.some(n => ![...required, ini, license, emotes].includes(n)))
      throw new Error('Expected the Abyss Multiplayer release ZIP.');
    // UE4SS checks for presence only. Mark imports from either archive as managed.
    const instructions = required.filter(n => n !== mod + 'enabled.txt').map(n => copy(n, folder + n));
    instructions.push({ type: 'generatefile', destination: path.join(bin, folder, mod, 'enabled.txt'), data: 'Vortex' });
    instructions.push({ type: 'attribute', key: 'abyssMultiplayer', value: true });
    if (names.includes(emotes)) instructions.push({
      type: 'copy', source: source(emotes), destination: path.join('MadeInAbyss-BSFD', emotes),
    });
    if (names.includes(license)) instructions.push(copy(license, folder + license));
    const existing = await deployed(folder + layout);
    const bundled = names.includes(ini) && await fs.readFile(path.join(temp, source(ini)));
    if (!validLayout(existing || bundled || ''))
      throw new Error('Merge the three [UClass] entries from the release into MemberVariableLayout.ini beside UE4SS.dll.');
    if (!existing || (bundled && existing.equals(bundled))) instructions.push(copy(ini, folder + layout));
    return { instructions };
  });
  return true;
}
module.exports = { default: main };
