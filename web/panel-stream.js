import { api } from './api.js';
import { copyTextToClipboard } from './clipboard-data.js';
import { t } from './i18n.js';
import { canSwapCtrlCmd } from './input.js';
import {
  BITRATE_OPTIONS,
  ENCODER_PRESETS,
  FPS_LIMITS,
  defaultAutoBitrateMbps,
  encoderLabel,
  presetLabel,
  profileDescKey,
  profileLabelKey,
} from './stream-profiles.js';

export function formatNetworkPath(path) {
  if (!path) return '';
  if (path === 'direct') return 'Direct';
  if (path === 'peer-relay') return 'Peer relay';
  if (path.startsWith('relay:')) {
    const region = path.slice(6).trim();
    return region ? 'DERP (' + region + ')' : 'DERP';
  }
  return '';
}

export function el(tag, text, css) {
  const n = document.createElement(tag);
  if (text) n.textContent = text;
  if (css) n.className = css;
  return n;
}

export function segmentedField(parent, label, choices, selected, onChange, { stacked = false, grid = false } = {}) {
  const row = el('div', null, stacked ? 'field field-stack' : 'field');
  const labelId = 'seg-' + Math.random().toString(36).slice(2, 9);
  const labelEl = el('span', label);
  labelEl.id = labelId;
  const group = el('div', null, grid ? 'segmented segmented-grid' : 'segmented');
  group.setAttribute('role', 'group');
  group.setAttribute('aria-labelledby', labelId);
  const buttons = [];
  const sync = (activeValue) => {
    for (const [idx, [value]] of choices.entries()) {
      if (buttons[idx]) buttons[idx].setAttribute('aria-pressed', String(value === activeValue));
    }
  };
  for (const [value, title] of choices) {
    const button = el('button', title);
    button.type = 'button';
    button.dataset.value = String(value);
    button.setAttribute('aria-pressed', String(value === selected));
    button.onclick = () => {
      sync(value);
      onChange(value);
    };
    buttons.push(button);
    group.append(button);
  }
  row.append(labelEl, group);
  parent.append(row);
  return { row, buttons, sync };
}

function selectField(parent, id, label, options, selected, onChange) {
  const row = el('div', null, 'field selectField');
  const labelEl = el('label', label);
  labelEl.htmlFor = id;
  const select = document.createElement('select');
  select.id = id;
  select.name = id;
  for (const [value, title] of options) {
    const opt = document.createElement('option');
    opt.value = String(value);
    opt.textContent = title;
    opt.selected = String(value) === String(selected);
    select.append(opt);
  }
  select.onchange = () => onChange(select.value);
  row.append(labelEl, select);
  parent.append(row);
  return { row, select };
}

export function renderStreamPanel({
  panel,
  content,
  touchViewer,
  input,
  getHost,
  getDisplay,
  getPrefs,
  getSwapCtrlCmd,
  setSwapCtrlCmd,
  getCurrent,
  save,
  hostRefreshTier,
  setDataSaver,
  onProfileChange,
  onAdvancedChange,
  onResetAdvanced,
  onCodecChange,
  refreshHud,
  subscribeRtcStats,
  copyQuality,
  getLatestRtcStats,
  closePanel,
}) {
  const prefs = getPrefs();
  const host = getHost();
  const display = getDisplay?.();
  const activeProfile = prefs.profile || (prefs.dataSaver ? 'saver' : 'auto');
  const supportsProfiles = Boolean(host?.supportsStreamProfiles);

  const modeChoices = supportsProfiles
    ? [
        ['auto', t('panel.auto')],
        ['gaming', t('panel.gaming')],
        ['quality', t('panel.quality')],
        ['saver', t('panel.dataSaver')],
      ]
    : [
        ['auto', t('panel.auto')],
        ['saver', t('panel.dataSaver')],
      ];

  const modeControl = segmentedField(
    content,
    t('panel.streamMode'),
    modeChoices,
    supportsProfiles ? activeProfile : (prefs.dataSaver ? 'saver' : 'auto'),
    (value) => {
      if (supportsProfiles && onProfileChange) onProfileChange(value);
      else setDataSaver(value === 'saver');
      syncModeDesc(value);
      syncBitrateAutoLabel(value);
    },
    { stacked: supportsProfiles, grid: supportsProfiles },
  );

  const modeDesc = el('p', supportsProfiles ? t(profileDescKey(activeProfile)) : t('panel.streamModeDesc'), 'sub modeDesc');
  modeDesc.setAttribute('role', 'status');
  content.append(modeDesc);

  const syncModeDesc = (profile) => {
    if (supportsProfiles) modeDesc.textContent = t(profileDescKey(profile));
  };

  let bitrateSelect = null;
  const syncBitrateAutoLabel = (profile) => {
    const firstOpt = bitrateSelect?.options?.[0];
    if (firstOpt) firstOpt.textContent = `Auto (${defaultAutoBitrateMbps(profile)} Mbps)`;
  };

  const syncModeUi = (profile) => {
    modeControl.sync(supportsProfiles ? profile : (profile === 'saver' ? 'saver' : 'auto'));
    syncModeDesc(profile);
    syncBitrateAutoLabel(profile);
  };
  const syncDataSaverUi = (isSaver) => syncModeUi(isSaver ? 'saver' : 'auto');

  segmentedField(
    content,
    t('panel.statsHud'),
    [
      ['off', t('panel.off')],
      ['on', t('panel.on')],
    ],
    prefs.hud ? 'on' : 'off',
    (v) => {
      const currentPrefs = getPrefs();
      if (!currentPrefs) return;
      currentPrefs.hud = v === 'on';
      save();
      refreshHud();
    },
  );
  if (host?.platform === 'windows') {
    const cadBtn = el('button', t('panel.sendCad'), 'panelActionBtn');
    cadBtn.type = 'button';
    cadBtn.onclick = () => {
      input?.sendSas?.();
      closePanel();
    };
    content.append(cadBtn);
  }

  const details = el('details');
  const summary = el('summary', t('panel.advanced'));
  details.append(summary);

  const advSection = el('div', null, 'advancedSection');
  const advSyncFns = [];

  const hostCodecs = Array.isArray(host?.codecs) ? host.codecs : [];
  if (hostCodecs.length > 1 && onCodecChange) {
    const codecCtrl = segmentedField(
      advSection,
      t('panel.codec'),
      [['auto', 'Auto'], ...hostCodecs.map((c) => [c, c === 'H265' ? 'H.265' : c === 'H264' ? 'H.264' : c])],
      prefs.codec || 'auto',
      (value) => onCodecChange(value),
    );
    advSyncFns.push((p) => codecCtrl.sync(p.codec || 'auto'));
  }

  const hostEncoders = Array.isArray(host?.encoders) ? host.encoders : [];
  if (supportsProfiles && hostEncoders.length > 1 && onAdvancedChange) {
    const encChoices = [['auto', 'Auto'], ...hostEncoders.map((id) => [id, encoderLabel(id)])];
    const encCtrl = segmentedField(
      advSection,
      t('panel.encoder'),
      encChoices,
      prefs.encoder || 'auto',
      (value) => onAdvancedChange({ encoder: value }),
      { stacked: encChoices.length > 3, grid: encChoices.length > 3 },
    );
    advSyncFns.push((p) => encCtrl.sync(p.encoder || 'auto'));
  }

  if (supportsProfiles && onAdvancedChange) {
    const presetCtrl = selectField(
      advSection,
      'tr-encoder-preset',
      t('panel.encoderPreset'),
      ENCODER_PRESETS.map((id) => [id, presetLabel(id)]),
      prefs.encoderPreset || 'auto',
      (value) => onAdvancedChange({ encoderPreset: value }),
    );
    advSyncFns.push((p) => { presetCtrl.select.value = p.encoderPreset || 'auto'; });
  }

  if (onAdvancedChange) {
    const maxTier = Math.max(60, Number(hostRefreshTier?.()) || 60);
    const fpsChoices = [
      ['auto', 'Auto'],
      ...FPS_LIMITS.filter((f) => f <= maxTier).map((f) => [String(f), String(f)]),
    ];
    const fpsCtrl = segmentedField(
      advSection,
      t('panel.fpsCap'),
      fpsChoices,
      prefs.fpsLimit != null ? String(prefs.fpsLimit) : 'auto',
      (value) => onAdvancedChange({ fpsLimit: value === 'auto' ? null : Number(value) }),
    );
    advSyncFns.push((p) => fpsCtrl.sync(p.fpsLimit != null ? String(p.fpsLimit) : 'auto'));

    const maxHostMbps = Number(host?.maxBitrateMbps) || 50;
    const bitrateChoices = [
      ['auto', `Auto (${defaultAutoBitrateMbps(activeProfile)} Mbps)`],
      ...BITRATE_OPTIONS.filter((m) => m <= maxHostMbps).map((m) => [String(m), `${m} Mbps`]),
    ];
    const brCtrl = selectField(
      advSection,
      'tr-max-bitrate',
      t('panel.maxBitrate'),
      bitrateChoices,
      prefs.maxBitrateMbps != null ? String(prefs.maxBitrateMbps) : 'auto',
      (value) => onAdvancedChange({ maxBitrateMbps: value === 'auto' ? null : Number(value) }),
    );
    bitrateSelect = brCtrl.select;
    advSyncFns.push((p) => {
      brCtrl.select.value = p.maxBitrateMbps != null ? String(p.maxBitrateMbps) : 'auto';
      syncBitrateAutoLabel(p.profile || (p.dataSaver ? 'saver' : 'auto'));
    });

    const bufferCtrl = segmentedField(
      advSection,
      t('panel.latencyBuffer'),
      [
        ['auto', t('panel.bufferAuto')],
        ['min', t('panel.bufferMin')],
        ['smooth', t('panel.bufferSmooth')],
      ],
      prefs.jitterBuffer || 'auto',
      (value) => onAdvancedChange({ jitterBuffer: value }),
    );
    advSyncFns.push((p) => bufferCtrl.sync(p.jitterBuffer || 'auto'));

    if (display?.hdr === true && hostCodecs.includes('H265')) {
      const hdrCtrl = segmentedField(
        advSection,
        t('panel.hdr'),
        [
          ['auto', 'Auto'],
          ['off', t('panel.off')],
        ],
        prefs.hdrMode || 'auto',
        (value) => onAdvancedChange({ hdrMode: value }),
      );
      advSyncFns.push((p) => hdrCtrl.sync(p.hdrMode || 'auto'));
    }
  }

  if (canSwapCtrlCmd(host?.platform, touchViewer)) {
    segmentedField(advSection, t('panel.swapCtrlCmd'), [['off', t('panel.off')], ['on', t('panel.on')]],
      getSwapCtrlCmd?.() ? 'on' : 'off', (v) => setSwapCtrlCmd?.(v === 'on'));
  }

  const actionsRow = el('div', null, 'advancedActions');
  const refreshBtn = el('button', t('panel.refreshImage'), 'panelActionBtn');
  refreshBtn.type = 'button';
  let refreshTimer = null;
  refreshBtn.onclick = () => {
    const session = getCurrent();
    if (!session?.sendRaw?.('request-keyframe')) return;
    refreshBtn.textContent = t('panel.refreshed');
    clearTimeout(refreshTimer);
    refreshTimer = setTimeout(() => {
      refreshTimer = null;
      if (refreshBtn.isConnected) refreshBtn.textContent = t('panel.refreshImage');
    }, 1500);
  };
  actionsRow.append(refreshBtn);

  if (onResetAdvanced) {
    const resetBtn = el('button', t('panel.resetAdvanced'), 'panelActionBtn');
    resetBtn.type = 'button';
    resetBtn.onclick = () => {
      onResetAdvanced();
      const updated = getPrefs();
      if (updated) {
        for (const fn of advSyncFns) fn(updated);
      }
    };
    actionsRow.append(resetBtn);
  }
  advSection.append(actionsRow);
  details.append(advSection);

  details.append(el('div', null, 'panelDivider'));

  const readings = el('dl', null, 'readings');
  function reading(label) {
    const value = el('dd', 'Waiting for media…');
    readings.append(el('dt', label), value);
    return value;
  }
  const sender = reading('Host Encoder');
  const receiver = reading('Browser Decoder');
  const network = reading('Connection');
  const relayFixRow = el('dd', null, 'relay-fix-row');
  relayFixRow.hidden = true;
  const relayFixBtn = el('button', t('panel.relayFixAction'), 'relay-fix-btn');
  relayFixBtn.type = 'button';
  let relayCopyTimer = null;
  let stopStats = null;
  let previousSession, previousSender, previousReceiver, samplingSender;
  let lastNetworkPath = '';
  let lastRttText = '';
  let lastMbpsText = '';

  relayFixBtn.onclick = async () => {
    const path = formatNetworkPath(lastNetworkPath) || 'DERP';
    const detail = lastRttText ? ' (' + lastRttText + ')' : '';
    const hostName = getHost().name || 'this host';
    const prompt = t('panel.relayFixPrompt', { path, detail, host: hostName });
    await copyTextToClipboard(prompt);
    relayFixBtn.textContent = t('panel.relayFixCopied');
    clearTimeout(relayCopyTimer);
    relayCopyTimer = setTimeout(() => {
      relayCopyTimer = null;
      relayFixBtn.textContent = t('panel.relayFixAction');
    }, 1800);
  };
  relayFixRow.append(relayFixBtn);
  readings.append(relayFixRow);
  const qualityCopy = el('button', t('ai.copy'), 'panelActionBtn');
  qualityCopy.type = 'button';
  let qualityCopyTimer;
  qualityCopy.onclick = async () => {
    const session = getCurrent();
    if (session?.pc.connectionState !== 'connected') return;
    const ok = await copyQuality(session);
    if (ok && qualityCopy.isConnected) {
      qualityCopy.textContent = t('ai.copied');
      clearTimeout(qualityCopyTimer);
      qualityCopyTimer = setTimeout(() => { qualityCopy.textContent = t('ai.copy'); }, 2000);
    }
  };
  details.append(readings, qualityCopy);
  content.append(details);

  const join = (...values) => values.filter(Boolean).join(' · ');
  const renderNetwork = () => {
    network.textContent = join(formatNetworkPath(lastNetworkPath), lastRttText, lastMbpsText) || 'Waiting for network…';
    relayFixRow.hidden = !lastNetworkPath.startsWith('relay:');
  };
  const isVisible = (session) =>
    document.visibilityState === 'visible' &&
    session === getCurrent() &&
    panel.open &&
    details.open &&
    details.isConnected;

  function mediaReadout(record, implementation, efficient, timeKey, frameKey, previous) {
    const count = record[frameKey] - (previous?.[frameKey] ?? 0);
    const seconds = record[timeKey] - (previous?.[timeKey] ?? 0);
    return join(
      record[implementation],
      record[efficient] === true && 'HW',
      record.frameWidth && record.frameHeight && record.frameWidth + ' × ' + record.frameHeight,
      Number.isFinite(record.framesPerSecond) && Math.round(record.framesPerSecond) + ' fps',
      count > 0 && seconds >= 0 && `${((seconds * 1000) / count).toFixed(1)} ms/f`,
    );
  }
  async function readSender(session) {
    if (samplingSender || !session?.id || session.pc.connectionState !== 'connected' || !isVisible(session)) return;
    samplingSender = true;
    try {
      const record = await api('/api/sessions/' + encodeURIComponent(session.id) + '/stats');
      if (!isVisible(session)) return;
      const capTag = record.capture === 'dmabuf' ? 'DMA-BUF' : (record.capture === 'shm' ? 'SHM' : '');
      const profTag = record.profile && record.profile !== 'auto' ? t(profileLabelKey(record.profile)) : '';
      sender.textContent =
        join(
          mediaReadout(
            record,
            'encoderImplementation',
            'powerEfficientEncoder',
            'totalEncodeTime',
            'framesEncoded',
            previousSender,
          ),
          capTag,
          profTag,
        ) || 'Waiting for encoder…';
      lastNetworkPath = record.networkPath || '';
      renderNetwork();
      previousSender = record;
    } catch (error) {
      if (isVisible(session)) sender.textContent = error?.message || String(error);
    } finally {
      samplingSender = false;
    }
  }
  function applyReceiverReport(session, report) {
    if (session !== getCurrent() || !panel.open || !details.isConnected || !report) return;
    const inbound = [...report.values()].find(
      (r) => r.type === 'inbound-rtp' && r.kind === 'video',
    );
    if (!inbound) return;
    const codec = report.get(inbound.codecId)?.mimeType?.split('/')[1];
    if (!details.open) return;
    const pair = report.get(report.get(inbound.transportId)?.selectedCandidatePairId);
    const dt = previousReceiver ? (inbound.timestamp - previousReceiver.timestamp) / 1000 : 0;
    const bits = (inbound.bytesReceived - previousReceiver?.bytesReceived) * 8;
    receiver.textContent = join(
      codec,
      mediaReadout(
        inbound,
        'decoderImplementation',
        'powerEfficientDecoder',
        'totalDecodeTime',
        'framesDecoded',
        previousReceiver,
      ),
      Number.isFinite(inbound.framesDropped) && `dropped ${inbound.framesDropped}`,
    );
    lastRttText = Number.isFinite(pair?.currentRoundTripTime)
      ? `${Math.round(pair.currentRoundTripTime * 1000)} ms RTT`
      : '';
    lastMbpsText = dt > 0 && bits >= 0 ? (bits / 1e6 / dt).toFixed(1) + ' Mbps' : '';
    renderNetwork();
    previousReceiver = inbound;
  }
  const resetSessionStats = (session) => {
    if (session === previousSession) return;
    previousSession = session;
    previousReceiver = previousSender = null;
    lastNetworkPath = lastRttText = lastMbpsText = '';
  };
  const onStatsTick = (session, report, error) => {
    if (!session?.id || !isVisible(session)) return;
    resetSessionStats(session);
    if (error) receiver.textContent = error?.message || String(error);
    else if (report) applyReceiverReport(session, report);
    void readSender(session);
  };
  details.ontoggle = () => {
    stopStats?.();
    stopStats = null;
    if (!details.open) return;
    const session = getCurrent();
    if (session?.id && isVisible(session)) {
      resetSessionStats(session);
      const cached = getLatestRtcStats?.(session);
      if (cached) applyReceiverReport(session, cached);
      void readSender(session);
    }
    if (subscribeRtcStats) {
      stopStats = subscribeRtcStats(onStatsTick);
    }
  };
  const current = getCurrent();
  if (current) {
    const cached = getLatestRtcStats?.(current);
    if (cached) applyReceiverReport(current, cached);
    else current.pc.getStats().then((report) => applyReceiverReport(current, report)).catch((error) => {
      if (current === getCurrent() && panel.open && details.isConnected) receiver.textContent = error.message;
    });
  }

  return {
    syncModeUi,
    syncDataSaverUi,
    dispose() {
      stopStats?.();
      stopStats = null;
      clearTimeout(qualityCopyTimer);
      clearTimeout(relayCopyTimer);
      clearTimeout(refreshTimer);
      relayCopyTimer = null;
      refreshTimer = null;
    },
  };
}
