import test from 'node:test';
import assert from 'node:assert/strict';
import { createJitterBufferController } from '../web/codec.js';
import {
  needsReconnectForChange,
  normalizeStreamPrefs,
  resolveEffectiveJitterMode,
  resolveStreamPayload,
} from '../web/stream-profiles.js';

const DEFAULTS = {
  profile: 'auto',
  dataSaver: false,
  encoder: 'auto',
  encoderPreset: 'auto',
  fpsLimit: null,
  maxBitrateMbps: null,
  jitterBuffer: 'auto',
  hdrMode: 'auto',
  audio: true,
  touch: 'mouse',
  view: 'fit',
  hud: false,
};

test('normalizeStreamPrefs migrates legacy dataSaver and validates fields', () => {
  const host = {
    codecs: ['AV1', 'H265', 'H264'],
    encoders: ['nvenc', 'sw'],
    maxBitrateMbps: 100,
  };
  const legacySaver = normalizeStreamPrefs({ dataSaver: true }, DEFAULTS, host);
  assert.equal(legacySaver.profile, 'saver');
  assert.equal(legacySaver.dataSaver, true);

  const legacyAuto = normalizeStreamPrefs({ dataSaver: false }, DEFAULTS, host);
  assert.equal(legacyAuto.profile, 'auto');
  assert.equal(legacyAuto.dataSaver, false);

  const oldBitrateSaver = normalizeStreamPrefs({ maxBitrate: '6' }, DEFAULTS, host);
  assert.equal(oldBitrateSaver.profile, 'saver');
  assert.equal(oldBitrateSaver.dataSaver, true);

  const clamped = normalizeStreamPrefs(
    {
      profile: 'gaming',
      codec: 'VP9',
      encoder: 'vaapi',
      encoderPreset: 'p9',
      fpsLimit: 75,
      maxBitrateMbps: 250,
      jitterBuffer: 'bogus',
      hdrMode: 'invalid',
    },
    DEFAULTS,
    host,
  );
  assert.equal(clamped.profile, 'gaming');
  assert.equal(clamped.dataSaver, false);
  assert.equal(clamped.codec, 'auto');
  assert.equal(clamped.encoder, 'auto');
  assert.equal(clamped.encoderPreset, 'auto');
  assert.equal(clamped.fpsLimit, null);
  assert.equal(clamped.maxBitrateMbps, 100);
  assert.equal(clamped.jitterBuffer, 'auto');
  assert.equal(clamped.hdrMode, 'auto');
});

test('resolveEffectiveJitterMode respects explicit overrides and gaming default', () => {
  assert.equal(resolveEffectiveJitterMode({ profile: 'auto', jitterBuffer: 'auto' }), 'auto');
  assert.equal(resolveEffectiveJitterMode({ profile: 'gaming', jitterBuffer: 'auto' }), 'min');
  assert.equal(resolveEffectiveJitterMode({ profile: 'gaming', jitterBuffer: 'smooth' }), 'smooth');
  assert.equal(resolveEffectiveJitterMode({ profile: 'quality', jitterBuffer: 'min' }), 'min');
});

test('resolveStreamPayload preserves legacy shape when supportsStreamProfiles is absent', () => {
  const autoLegacy = resolveStreamPayload(
    { ...DEFAULTS, profile: 'auto', dataSaver: false },
    { host: { supportsQualityMode: false }, hostRefreshTier: 120, viewerHz: 120 },
  );
  assert.deepEqual(autoLegacy, { fps: 120, updateBitrate: true, maxBitrateMbps: null });

  const saverLegacy = resolveStreamPayload(
    { ...DEFAULTS, profile: 'saver', dataSaver: true },
    { host: { supportsQualityMode: false }, hostRefreshTier: 120, viewerHz: 120 },
  );
  assert.deepEqual(saverLegacy, { fps: 30, updateBitrate: true, maxBitrateMbps: 3 });

  const qmodeLegacy = resolveStreamPayload(
    { ...DEFAULTS, profile: 'saver', dataSaver: true },
    { host: { supportsQualityMode: true }, hostRefreshTier: 60, viewerHz: 60 },
  );
  assert.deepEqual(qmodeLegacy, { fps: 30, dataSaver: true });
});

test('resolveStreamPayload emits full profile fields when supportsStreamProfiles is true', () => {
  const host = { supportsStreamProfiles: true, supportsQualityMode: true };
  const gaming = resolveStreamPayload(
    { ...DEFAULTS, profile: 'gaming', encoder: 'nvenc', encoderPreset: 'p2', fpsLimit: 60 },
    { host, hostRefreshTier: 120, viewerHz: 120 },
  );
  assert.deepEqual(gaming, {
    fps: 60,
    dataSaver: false,
    profile: 'gaming',
    encoder: 'nvenc',
    encoderPreset: 'p2',
    lowLatency: true,
    updateBitrate: true,
    maxBitrateMbps: null,
  });

  const gamingClamped = resolveStreamPayload(
    { ...DEFAULTS, profile: 'gaming', fpsLimit: 30 },
    { host, hostRefreshTier: 120, viewerHz: 60 },
  );
  assert.equal(gamingClamped.fps, 60);

  const quality = resolveStreamPayload(
    { ...DEFAULTS, profile: 'quality', jitterBuffer: 'smooth' },
    { host, hostRefreshTier: 60, viewerHz: 60 },
  );
  assert.equal(quality.profile, 'quality');
  assert.equal(quality.lowLatency, false);
  assert.equal(quality.maxBitrateMbps, 80);
});

test('needsReconnectForChange only reconnects for codec, encoder, hdrMode, or hdrChanged', () => {
  const base = { ...DEFAULTS };
  assert.equal(needsReconnectForChange(base, { ...base, profile: 'gaming', encoderPreset: 'p1', fpsLimit: 60, maxBitrateMbps: 25, jitterBuffer: 'min' }, false), false);
  assert.equal(needsReconnectForChange(base, { ...base, codec: 'AV1' }, false), true);
  assert.equal(needsReconnectForChange(base, { ...base, encoder: 'sw' }, false), true);
  assert.equal(needsReconnectForChange(base, { ...base, hdrMode: 'off' }, false), true);
  assert.equal(needsReconnectForChange(base, base, true), true);
});

test('createJitterBufferController applies min, smooth, and auto modes and supports refresh', async () => {
  let rttSec = 0.01;
  let mode = 'min';
  const receiver = { playoutDelayHint: undefined, jitterBufferTarget: undefined };
  const pc = {
    connectionState: 'connected',
    async getStats() {
      return new Map([
        ['t', { type: 'transport', selectedCandidatePairId: 'p' }],
        ['p', { type: 'candidate-pair', currentRoundTripTime: rttSec }],
      ]);
    },
  };
  const ctrl = createJitterBufferController(pc, () => true, { userAgent: 'Chrome/130' }, () => mode);
  ctrl.setReceiver(receiver);

  ctrl.refresh();
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(receiver.jitterBufferTarget, 10);
  assert.equal(receiver.playoutDelayHint, 0.01);

  rttSec = 0.06;
  ctrl.refresh();
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(receiver.jitterBufferTarget, 20);

  mode = 'smooth';
  rttSec = 0.02;
  ctrl.refresh();
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(receiver.jitterBufferTarget, 40);

  rttSec = 0.1;
  ctrl.refresh();
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(receiver.jitterBufferTarget, 80);

  mode = 'auto';
  rttSec = 0.025;
  ctrl.refresh();
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(receiver.jitterBufferTarget, 30);

  ctrl.stop();
});
