export const STREAM_PROFILES = ['auto', 'gaming', 'quality', 'saver'];
export const ENCODER_BACKENDS = ['auto', 'nvenc', 'vaapi', 'sw'];
export const ENCODER_PRESETS = ['auto', 'p1', 'p2', 'p3', 'p4', 'p5', 'p6', 'p7'];
export const JITTER_MODES = ['auto', 'min', 'smooth'];
export const HDR_MODES = ['auto', 'off'];
export const FPS_LIMITS = [30, 60, 90, 120];
export const BITRATE_OPTIONS = [10, 25, 50, 80, 100, 150, 200, 250, 350, 500];

const ENCODER_LABELS = {
  auto: 'Auto',
  nvenc: 'NVENC',
  vaapi: 'VA-API',
  sw: 'Software',
};

const PRESET_LABELS = {
  auto: 'Auto (from Mode)',
  p1: 'P1 · Ultra-fast',
  p2: 'P2 · Very fast',
  p3: 'P3 · Fast',
  p4: 'P4 · Balanced',
  p5: 'P5 · High quality',
  p6: 'P6 · Higher quality',
  p7: 'P7 · Best quality',
};

const PROFILE_LABEL_KEYS = {
  auto: 'panel.auto',
  gaming: 'panel.gaming',
  quality: 'panel.quality',
  saver: 'panel.dataSaver',
};

const PROFILE_DESC_KEYS = {
  auto: 'panel.profileAutoDesc',
  gaming: 'panel.profileGamingDesc',
  quality: 'panel.profileQualityDesc',
  saver: 'panel.profileSaverDesc',
};

export function encoderLabel(id) {
  return ENCODER_LABELS[id] || id;
}

export function presetLabel(id) {
  return PRESET_LABELS[id] || id;
}

export function profileLabelKey(profile) {
  return PROFILE_LABEL_KEYS[profile] || 'panel.auto';
}

export function profileDescKey(profile) {
  return PROFILE_DESC_KEYS[profile] || 'panel.profileAutoDesc';
}

export function defaultAutoBitrateMbps(profile) {
  if (profile === 'saver') return 3;
  if (profile === 'quality') return 250;
  if (profile === 'gaming') return 150;
  return 100;
}

export function normalizeStreamPrefs(saved = {}, defaults = {}, host = null, debugCodec = null) {
  const src = saved && typeof saved === 'object' ? saved : {};
  const prefs = Object.fromEntries(
    Object.entries(defaults).map(([key, value]) => [key, src[key] ?? value]),
  );

  if (STREAM_PROFILES.includes(src.profile)) {
    prefs.profile = src.profile;
  } else if (src.dataSaver === undefined) {
    const oldBitrate = String(src.maxBitrate ?? '');
    const legacySaver = oldBitrate === '1' || oldBitrate === '6' || (typeof src.fps === 'number' && src.fps <= 30);
    prefs.profile = legacySaver ? 'saver' : 'auto';
  } else {
    prefs.profile = src.dataSaver ? 'saver' : 'auto';
  }
  prefs.dataSaver = prefs.profile === 'saver';

  const hostCodecs = Array.isArray(host?.codecs) ? host.codecs : [];
  prefs.codec = debugCodec ?? (['auto', 'AV1', 'H265', 'H264'].includes(src.codec) ? src.codec : 'auto');
  if (prefs.codec !== 'auto' && hostCodecs.length > 0 && !hostCodecs.includes(prefs.codec)) {
    prefs.codec = 'auto';
  }

  const hostEncoders = Array.isArray(host?.encoders) ? host.encoders : [];
  prefs.encoder = ENCODER_BACKENDS.includes(src.encoder) ? src.encoder : 'auto';
  if (prefs.encoder !== 'auto' && hostEncoders.length > 0 && !hostEncoders.includes(prefs.encoder)) {
    prefs.encoder = 'auto';
  }

  prefs.encoderPreset = ENCODER_PRESETS.includes(src.encoderPreset) ? src.encoderPreset : 'auto';
  prefs.fpsLimit = FPS_LIMITS.includes(src.fpsLimit) ? src.fpsLimit : null;

  const maxHostMbps = Number(host?.maxBitrateMbps) || 500;
  if (typeof src.maxBitrateMbps === 'number' && Number.isFinite(src.maxBitrateMbps) && src.maxBitrateMbps >= 1) {
    prefs.maxBitrateMbps = Math.min(maxHostMbps, Math.round(src.maxBitrateMbps));
  } else {
    prefs.maxBitrateMbps = null;
  }

  prefs.jitterBuffer = JITTER_MODES.includes(src.jitterBuffer) ? src.jitterBuffer : 'auto';
  prefs.hdrMode = HDR_MODES.includes(src.hdrMode) ? src.hdrMode : 'auto';
  return prefs;
}

export function resolveEffectiveJitterMode(prefs) {
  const mode = prefs?.jitterBuffer || 'auto';
  if (mode === 'min' || mode === 'smooth') return mode;
  return prefs?.profile === 'gaming' ? 'min' : 'auto';
}

export function resolveStreamPayload(prefs, { host = null, hostRefreshTier = 60, viewerHz = 60 } = {}) {
  const profile = STREAM_PROFILES.includes(prefs?.profile)
    ? prefs.profile
    : (prefs?.dataSaver ? 'saver' : 'auto');
  const dataSaver = profile === 'saver';
  const baseFps = dataSaver ? 30 : Math.max(60, Math.min(hostRefreshTier, viewerHz));
  const rawFpsLimit = FPS_LIMITS.includes(prefs?.fpsLimit) ? prefs.fpsLimit : null;
  const fpsLimit = (profile === 'gaming' && rawFpsLimit !== null && rawFpsLimit < 60) ? null : rawFpsLimit;
  const fps = fpsLimit !== null
    ? (profile === 'gaming' ? Math.max(60, Math.min(hostRefreshTier, fpsLimit)) : Math.min(hostRefreshTier, fpsLimit))
    : baseFps;
  const explicitMbps = typeof prefs?.maxBitrateMbps === 'number' && Number.isFinite(prefs.maxBitrateMbps)
    ? prefs.maxBitrateMbps
    : null;

  if (host?.supportsStreamProfiles) {
    const encoder = ENCODER_BACKENDS.includes(prefs?.encoder) ? prefs.encoder : 'auto';
    const encoderPreset = ENCODER_PRESETS.includes(prefs?.encoderPreset) ? prefs.encoderPreset : 'auto';
    const jitter = prefs?.jitterBuffer || 'auto';
    const lowLatency = jitter === 'min' ? true : (jitter === 'smooth' ? false : profile === 'gaming');
    const maxBitrateMbps = explicitMbps !== null
      ? explicitMbps
      : (dataSaver ? 3 : (profile === 'quality' ? 250 : (profile === 'gaming' ? 150 : null)));
    return {
      fps,
      dataSaver,
      profile,
      encoder,
      encoderPreset,
      lowLatency,
      updateBitrate: true,
      maxBitrateMbps,
    };
  }

  return {
    fps,
    ...(host?.supportsQualityMode
      ? (explicitMbps !== null
        ? { dataSaver, updateBitrate: true, maxBitrateMbps: explicitMbps }
        : { dataSaver })
      : { updateBitrate: true, maxBitrateMbps: explicitMbps !== null ? explicitMbps : (dataSaver ? 3 : null) }),
  };
}

export function needsReconnectForChange(prevPrefs, nextPrefs, hdrDidChange = false) {
  if (hdrDidChange) return true;
  if (!prevPrefs || !nextPrefs) return false;
  return (
    prevPrefs.codec !== nextPrefs.codec ||
    prevPrefs.encoder !== nextPrefs.encoder ||
    prevPrefs.hdrMode !== nextPrefs.hdrMode
  );
}
