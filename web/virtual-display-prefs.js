import { readStorage, writeStorage } from './api.js';

export const VIRTUAL_DISPLAY_PREF_KEY = 'tailremote.virtualDisplay';

export function isVirtualDisplayId(id) {
  if (typeof id !== 'string' || !id) return false;
  return id === 'VIRTUAL-1' || id === 'TAILREMOTE' || id.toLowerCase() === 'virtual';
}

export function isValidVirtualDimensions(spec, platform) {
  if (!spec || typeof spec !== 'object') return false;
  const width = spec.width;
  const height = spec.height;
  if (!Number.isInteger(width) || !Number.isInteger(height)) return false;
  const hiDPI = platform === 'windows' ? false : Boolean(spec.hiDPI);
  const maxDim = hiDPI ? 4096 : 8192;
  return width >= 640 && height >= 480 && width <= maxDim && height <= maxDim;
}

export function extractVirtualDisplaySpec(display, platform) {
  if (!display || typeof display !== 'object') return null;
  let spec;
  if (platform === 'windows') {
    const rawW = Number(display.pixelWidth || display.width);
    const rawH = Number(display.pixelHeight || display.height);
    if (!Number.isFinite(rawW) || !Number.isFinite(rawH)) return null;
    spec = {
      width: Math.round(rawW),
      height: Math.round(rawH),
      hiDPI: false,
    };
  } else {
    const rawW = Number(display.width);
    const rawH = Number(display.height);
    if (!Number.isFinite(rawW) || !Number.isFinite(rawH)) return null;
    const rawPW = Number(display.pixelWidth);
    spec = {
      width: Math.round(rawW),
      height: Math.round(rawH),
      hiDPI: Boolean(rawPW > 0 && rawW > 0 && rawPW / rawW >= 1.5),
    };
  }
  return isValidVirtualDimensions(spec, platform) ? spec : null;
}

function normalizePref(raw) {
  if (!raw || typeof raw !== 'object' || Array.isArray(raw)) return null;
  return {
    enabled: Boolean(raw.enabled),
    matchViewer: raw.matchViewer !== false,
    displayId: typeof raw.displayId === 'string' && raw.displayId ? raw.displayId : null,
    width: typeof raw.width === 'number' && Number.isFinite(raw.width) ? Math.round(raw.width) : null,
    height: typeof raw.height === 'number' && Number.isFinite(raw.height) ? Math.round(raw.height) : null,
    hiDPI: Boolean(raw.hiDPI),
  };
}

export function readVirtualDisplayPref(read = (k) => readStorage('localStorage', k)) {
  let text;
  try {
    text = read(VIRTUAL_DISPLAY_PREF_KEY);
  } catch {
    return null;
  }
  if (!text || typeof text !== 'string') return null;
  try {
    return normalizePref(JSON.parse(text));
  } catch {
    return null;
  }
}

export function saveVirtualDisplayPref(
  patch,
  {
    read = (k) => readStorage('localStorage', k),
    write = (k, v) => writeStorage('localStorage', k, v),
  } = {},
) {
  const existing = readVirtualDisplayPref(read) || {
    enabled: true,
    matchViewer: true,
    displayId: null,
    width: null,
    height: null,
    hiDPI: false,
  };
  const next = normalizePref({ ...existing, ...(patch && typeof patch === 'object' ? patch : {}) });
  write(VIRTUAL_DISPLAY_PREF_KEY, JSON.stringify(next));
  return next;
}

export function disableVirtualDisplayAutoConnect({
  read = (k) => readStorage('localStorage', k),
  write = (k, v) => writeStorage('localStorage', k, v),
} = {}) {
  const existing = readVirtualDisplayPref(read);
  if (!existing) return null;
  return saveVirtualDisplayPref({ ...existing, enabled: false }, { read, write });
}

export function canAutoCreateVirtualDisplay(host) {
  if (!host || host.virtualDisplays === false) return false;
  if (
    host.platform === 'windows' &&
    (host.virtualDisplayDriverInstalled === false || host.virtualDisplayDriverDisabled === true)
  ) {
    return false;
  }
  return true;
}

export function shouldAutoCreateVirtualDisplay({ host, routeID, lastDisplayId, savedPref }) {
  if (!canAutoCreateVirtualDisplay(host)) return false;
  if (routeID) {
    return isVirtualDisplayId(routeID) || Boolean(savedPref?.displayId && savedPref.displayId === routeID);
  }
  if (savedPref?.enabled !== true) return false;
  return !lastDisplayId || isVirtualDisplayId(lastDisplayId) || lastDisplayId === savedPref.displayId;
}

export function resolveVirtualDisplayCreateBody(savedPref, platform, matchTargetFn) {
  if (savedPref && savedPref.matchViewer === false && isValidVirtualDimensions(savedPref, platform)) {
    return {
      width: savedPref.width,
      height: savedPref.height,
      hiDPI: platform === 'windows' ? false : Boolean(savedPref.hiDPI),
    };
  }
  return matchTargetFn(platform, { virtual: true });
}

export function shouldMatchViewerForVirtualDisplay(savedPref) {
  return savedPref ? savedPref.matchViewer !== false : true;
}
