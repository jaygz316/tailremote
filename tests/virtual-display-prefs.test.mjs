import test from 'node:test';
import assert from 'node:assert/strict';
import {
  VIRTUAL_DISPLAY_PREF_KEY,
  canAutoCreateVirtualDisplay,
  disableVirtualDisplayAutoConnect,
  extractVirtualDisplaySpec,
  isValidVirtualDimensions,
  isVirtualDisplayId,
  readVirtualDisplayPref,
  resolveVirtualDisplayCreateBody,
  saveVirtualDisplayPref,
  shouldAutoCreateVirtualDisplay,
  shouldMatchViewerForVirtualDisplay,
} from '../web/virtual-display-prefs.js';

function makeMemoryStorage() {
  const map = new Map();
  return {
    map,
    read: (k) => (map.has(k) ? map.get(k) : null),
    write: (k, v) => map.set(k, v),
  };
}

test('isVirtualDisplayId matches known virtual display identifiers', () => {
  assert.equal(isVirtualDisplayId('VIRTUAL-1'), true);
  assert.equal(isVirtualDisplayId('TAILREMOTE'), true);
  assert.equal(isVirtualDisplayId('virtual'), true);
  assert.equal(isVirtualDisplayId('VIRTUAL'), true);
  assert.equal(isVirtualDisplayId('DP-1'), false);
  assert.equal(isVirtualDisplayId(''), false);
  assert.equal(isVirtualDisplayId(null), false);
});

test('saveVirtualDisplayPref and readVirtualDisplayPref round-trip and normalize', () => {
  const store = makeMemoryStorage();
  assert.equal(readVirtualDisplayPref(store.read), null);

  const saved = saveVirtualDisplayPref(
    { enabled: true, matchViewer: false, displayId: 'VIRTUAL-1', width: 1104.4, height: 959.6, hiDPI: true },
    store,
  );
  assert.deepEqual(saved, {
    enabled: true,
    matchViewer: false,
    displayId: 'VIRTUAL-1',
    width: 1104,
    height: 960,
    hiDPI: true,
  });
  assert.deepEqual(readVirtualDisplayPref(store.read), saved);

  store.write(VIRTUAL_DISPLAY_PREF_KEY, '{not valid json');
  assert.equal(readVirtualDisplayPref(store.read), null);

  store.write(VIRTUAL_DISPLAY_PREF_KEY, JSON.stringify([1, 2, 3]));
  assert.equal(readVirtualDisplayPref(store.read), null);

  store.write(VIRTUAL_DISPLAY_PREF_KEY, JSON.stringify({ enabled: 1, displayId: '' }));
  assert.deepEqual(readVirtualDisplayPref(store.read), {
    enabled: true,
    matchViewer: true,
    displayId: null,
    width: null,
    height: null,
    hiDPI: false,
  });
});

test('extractVirtualDisplaySpec handles Linux/macOS 1x/2x and Windows pixel dimensions', () => {
  assert.deepEqual(
    extractVirtualDisplaySpec({ width: 1920, height: 1080, pixelWidth: 1920, pixelHeight: 1080 }, 'linux'),
    { width: 1920, height: 1080, hiDPI: false },
  );
  assert.deepEqual(
    extractVirtualDisplaySpec({ width: 1104, height: 960, pixelWidth: 2208, pixelHeight: 1920 }, 'linux'),
    { width: 1104, height: 960, hiDPI: true },
  );
  assert.deepEqual(
    extractVirtualDisplaySpec({ width: 1280, height: 800, pixelWidth: 2560, pixelHeight: 1600 }, 'macos'),
    { width: 1280, height: 800, hiDPI: true },
  );
  assert.deepEqual(
    extractVirtualDisplaySpec({ width: 1280, height: 720, pixelWidth: 2560, pixelHeight: 1440 }, 'windows'),
    { width: 2560, height: 1440, hiDPI: false },
  );
  assert.equal(extractVirtualDisplaySpec({ width: 320, height: 240 }, 'linux'), null);
  assert.equal(extractVirtualDisplaySpec({ width: 5000, height: 2800, pixelWidth: 10000, pixelHeight: 5600 }, 'linux'), null);
  assert.equal(extractVirtualDisplaySpec(null, 'linux'), null);
});

test('disableVirtualDisplayAutoConnect preserves saved geometry while disabling enabled flag', () => {
  const store = makeMemoryStorage();
  assert.equal(disableVirtualDisplayAutoConnect(store), null);

  saveVirtualDisplayPref(
    { enabled: true, matchViewer: false, displayId: 'VIRTUAL-1', width: 1280, height: 800, hiDPI: true },
    store,
  );
  const disabled = disableVirtualDisplayAutoConnect(store);
  assert.deepEqual(disabled, {
    enabled: false,
    matchViewer: false,
    displayId: 'VIRTUAL-1',
    width: 1280,
    height: 800,
    hiDPI: true,
  });
  assert.deepEqual(readVirtualDisplayPref(store.read), disabled);
});

test('shouldAutoCreateVirtualDisplay enforces host capability, route, and lastDisplayId guards', () => {
  const linuxHost = { platform: 'linux', virtualDisplays: true };
  const enabledPref = { enabled: true, matchViewer: false, displayId: 'VIRTUAL-1', width: 1104, height: 960, hiDPI: true };
  const disabledPref = { ...enabledPref, enabled: false };

  // Root / with enabled pref + matching or missing lastDisplayId
  assert.equal(
    shouldAutoCreateVirtualDisplay({ host: linuxHost, routeID: null, lastDisplayId: 'VIRTUAL-1', savedPref: enabledPref }),
    true,
  );
  assert.equal(
    shouldAutoCreateVirtualDisplay({ host: linuxHost, routeID: null, lastDisplayId: null, savedPref: enabledPref }),
    true,
  );
  // Root / with physical lastDisplayId (e.g. scripted override)
  assert.equal(
    shouldAutoCreateVirtualDisplay({ host: linuxHost, routeID: null, lastDisplayId: 'DP-1', savedPref: enabledPref }),
    false,
  );
  // Root / with enabled: false
  assert.equal(
    shouldAutoCreateVirtualDisplay({ host: linuxHost, routeID: null, lastDisplayId: 'VIRTUAL-1', savedPref: disabledPref }),
    false,
  );
  // Explicit /display/VIRTUAL-1 vs explicit /display/DP-1
  assert.equal(
    shouldAutoCreateVirtualDisplay({ host: linuxHost, routeID: 'VIRTUAL-1', lastDisplayId: null, savedPref: null }),
    true,
  );
  assert.equal(
    shouldAutoCreateVirtualDisplay({ host: linuxHost, routeID: 'DP-1', lastDisplayId: 'VIRTUAL-1', savedPref: enabledPref }),
    false,
  );
  // Custom saved virtual displayId on route
  assert.equal(
    shouldAutoCreateVirtualDisplay({
      host: linuxHost,
      routeID: 'HEADLESS-2',
      lastDisplayId: null,
      savedPref: { ...enabledPref, displayId: 'HEADLESS-2' },
    }),
    true,
  );
  // Host without virtual display support
  assert.equal(
    shouldAutoCreateVirtualDisplay({
      host: { platform: 'linux', virtualDisplays: false },
      routeID: 'VIRTUAL-1',
      lastDisplayId: 'VIRTUAL-1',
      savedPref: enabledPref,
    }),
    false,
  );
  // Windows missing/disabled driver guards
  assert.equal(
    canAutoCreateVirtualDisplay({ platform: 'windows', virtualDisplays: true, virtualDisplayDriverInstalled: false }),
    false,
  );
  assert.equal(
    canAutoCreateVirtualDisplay({ platform: 'windows', virtualDisplays: true, virtualDisplayDriverDisabled: true }),
    false,
  );
  assert.equal(
    canAutoCreateVirtualDisplay({
      platform: 'windows',
      virtualDisplays: true,
      virtualDisplayDriverInstalled: true,
      virtualDisplayDriverDisabled: false,
    }),
    true,
  );
});

test('resolveVirtualDisplayCreateBody and shouldMatchViewerForVirtualDisplay handle presets and fallbacks', () => {
  const matchTarget = (platform, opts) => ({ platform, opts, width: 1512, height: 982, hiDPI: true });

  assert.deepEqual(
    resolveVirtualDisplayCreateBody(null, 'linux', matchTarget),
    { platform: 'linux', opts: { virtual: true }, width: 1512, height: 982, hiDPI: true },
  );
  assert.deepEqual(
    resolveVirtualDisplayCreateBody(
      { enabled: true, matchViewer: true, width: 1104, height: 960, hiDPI: true },
      'linux',
      matchTarget,
    ),
    { platform: 'linux', opts: { virtual: true }, width: 1512, height: 982, hiDPI: true },
  );
  assert.deepEqual(
    resolveVirtualDisplayCreateBody(
      { enabled: true, matchViewer: false, width: 1104, height: 960, hiDPI: true },
      'linux',
      matchTarget,
    ),
    { width: 1104, height: 960, hiDPI: true },
  );
  assert.deepEqual(
    resolveVirtualDisplayCreateBody(
      { enabled: true, matchViewer: false, width: 2560, height: 1440, hiDPI: true },
      'windows',
      matchTarget,
    ),
    { width: 2560, height: 1440, hiDPI: false },
  );
  // Out-of-bounds falls back to matchTargetFn
  assert.equal(isValidVirtualDimensions({ width: 5000, height: 2800, hiDPI: true }, 'linux'), false);
  assert.equal(isValidVirtualDimensions({ width: 5000, height: 2800, hiDPI: true }, 'windows'), true);
  assert.deepEqual(
    resolveVirtualDisplayCreateBody(
      { enabled: true, matchViewer: false, width: 5000, height: 2800, hiDPI: true },
      'linux',
      matchTarget,
    ),
    { platform: 'linux', opts: { virtual: true }, width: 1512, height: 982, hiDPI: true },
  );

  assert.equal(shouldMatchViewerForVirtualDisplay(null), true);
  assert.equal(shouldMatchViewerForVirtualDisplay({ matchViewer: true }), true);
  assert.equal(shouldMatchViewerForVirtualDisplay({ matchViewer: false }), false);
});
