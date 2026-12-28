// Run with Node. An optional game root enables a read-only check of the deployed loader.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { EventEmitter } = require('node:events');
const { test } = require('node:test');

const game = 'madeinabyssbinarystarfallingintodarkness';
const source = fs.readFileSync(path.join(__dirname, '../extras/vortex/index.js'), 'utf8');
const root = process.argv[2];
const staging = path.join(__dirname, 'temp', 'vortex');
const mod = 'Mods/AbyssMultiplayer/';
const emotes = 'Content/Paks/~mods/AbyssMultiplayerEmotes_P.pak';
const files = ['dlls/main.dll', 'dlls/steam_api64.dll', 'enabled.txt', 'LICENSE'].map(f => mod + f);

function fixture(overrides = {}) {
  const attributes = { abyssMultiplayer: true, source: 'nexus', modId: 1, ...overrides };
  const mods = { active: { attributes }, other: { attributes: { source: 'nexus' } } };
  const state = { persistent: { mods: { [game]: mods }, nexus: { userInfo: {} } } };
  const profile = { gameId: game, modState: { active: { enabled: true }, other: { enabled: true } } };
  const checks = [], writes = [], events = new EventEmitter();
  const selectors = { activeProfile: () => profile, discoveryByGame: () => ({ path: root }) };
  const module = {};
  const api = {
    getState: () => state, events,
    onStateChange: (keys, fn) => events.on(keys.join('/'), fn),
    emitAndAwait: async (...args) => { checks.push(args); },
  };
  const context = {
    api, once: cb => { context.start = cb; },
    registerInstaller: (_, __, supports, install) => Object.assign(context, { supports, install }),
  };
  vm.runInNewContext(source, {
    module, process: { env: { LOCALAPPDATA: 'local' } },
    require: name => name === 'vortex-api' ? { selectors } : name === 'fs'
      ? { promises: { readFile: file => fs.promises.readFile(
        file === path.join(staging, 'Setup', 'MemberVariableLayout.ini')
          ? path.join(__dirname, '../extras/MemberVariableLayout.ini') : file), mkdir: async () => {},
        writeFile: async (file, value) => writes.push([file, value]) } } : require(name),
  });
  module.exports.default(context);
  return { ...context, attributes, profile, state, checks, writes, events };
}

test('Ask the manager about the enabled Nexus installation once and cache only a version', async () => {
  const f = fixture();
  f.start();
  f.events.emit('did-deploy');
  assert.equal(f.checks.length, 1);
  assert.equal(f.checks[0][0], 'check-mods-version');
  assert.equal(f.checks[0][1], game);
  assert.deepEqual(Object.keys(f.checks[0][2]), ['active']);
  assert.equal(f.checks[0][3], 'silent');
  for (const newestVersion of ['1.2.0-beta', 'bad', 'v1.2.3', '1.2.3', '1.2.4']) {
    f.attributes.newestVersion = newestVersion;
    f.events.emit('persistent/mods/' + game);
  }
  await new Promise(resolve => setImmediate(resolve));
  const dest = path.join('local', 'AbyssMultiplayer', 'vortex.version');
  assert.deepEqual(f.writes, [[dest, '1.2.3'], [dest, '1.2.4']]);
});

test('Skip unrelated profiles, other installers, disabled files and repeated checks', () => {
  for (const change of [
    f => { f.profile.gameId = 'other'; },
    f => { f.profile.modState.active.enabled = false; },
    f => { f.attributes.source = 'manual'; },
    f => { delete f.attributes.abyssMultiplayer; },
    f => { delete f.state.persistent.nexus; },
    f => { f.attributes.lastUpdateTime = Date.now(); },
  ]) {
    const f = fixture();
    change(f);
    f.start();
    assert.equal(f.checks.length, 0);
  }
});

test('Mark both archive layouts for Vortex and keep the existing loader checks', { skip: !root }, async () => {
  const f = fixture();
  assert.equal((await f.supports(files, game)).supported, true);
  for (const archive of [files, [...files, emotes], [...files, emotes, 'Setup/MemberVariableLayout.ini']]) {
    const { instructions } = await f.install(archive, staging, game);
    const markers = instructions.filter(i => i.destination?.endsWith('enabled.txt'));
    assert.equal(markers.length, 1);
    assert.equal(markers[0].type, 'generatefile');
    assert.equal(markers[0].data, 'Vortex');
    assert.ok(instructions.some(i => i.key === 'abyssMultiplayer' && i.value));
    assert.ok(instructions.some(i => i.source === mod + 'LICENSE'));
    assert.equal(instructions.some(i => i.source === emotes &&
      i.destination === path.join('MadeInAbyss-BSFD', emotes)), archive.includes(emotes));
  }
  await assert.rejects(f.install([...files, 'extra.dll'], '', game));
});
