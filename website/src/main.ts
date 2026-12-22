import './style.css';
import { createIcons, ArrowRight, ArrowDown, ArrowUp, ArrowLeftRight, MoveUpRight, Pause, Play, Menu, X, ScanEye, VolumeX, Volume2, AudioLines, Speech, Vibrate, Headphones, Radio, Navigation, Mic, Smartphone, SlidersHorizontal, Hand, Download, Info, Circle, Diamond, Triangle, Flower2, Square, Copy, MessageCircle, ChevronDown, Languages, Plus } from 'lucide';
import gsap from 'gsap';
import { ScrollTrigger } from 'gsap/ScrollTrigger';
import { createVoiceDraft, type VoiceKind } from './feedback';
import { initLanguage, getLanguage, t, directionCue, type DirectionKey, type MessageKey } from './i18n';
import { loadRelease, RELEASE_PAGE, type Release } from './release';
import {
  TUNNEL_HEIGHT,
  TUNNEL_WIDTH,
  TOTAL_DURATION_MS,
  createTunnelState,
  respondAtPoint,
  respondToSector,
  sectorVector,
  startTunnelSession,
  stepTunnelState,
  type TunnelSector,
} from './tunnel';

const icons = { ArrowRight, ArrowDown, ArrowUp, ArrowLeftRight, MoveUpRight, Pause, Play, Menu, X, ScanEye, VolumeX, Volume2, AudioLines, Speech, Vibrate, Headphones, Radio, Navigation, Mic, Smartphone, SlidersHorizontal, Hand, Download, Info, Circle, Diamond, Triangle, Flower2, Square, Copy, MessageCircle, ChevronDown, Languages, Plus };
const renderIcons = () => createIcons({ icons, attrs: { 'aria-hidden': 'true' } });
// Every visit starts with motion enabled; manual pause applies to this page.
let motionPaused = false;

// Preview symbols are Lucide icons, like every other interface icon.
const board = document.querySelector('.match-board')!;
const cellIcons = ['circle', 'diamond', 'triangle', 'flower-2', 'square'];
for (let i = 0; i < 49; i++) {
  const cell = document.createElement('span');
  cell.className = `match-cell${i === 17 || i === 18 ? ' highlight' : ''}`;
  cell.innerHTML = `<i data-lucide="${cellIcons[(i * 7 + Math.floor(i / 7)) % cellIcons.length]}"></i>`;
  board.append(cell);
}
const wave = document.querySelector('.assistant-wave')!;
for (let i = 0; i < 27; i++) {
  const bar = document.createElement('span');
  bar.style.setProperty('--bar-height', `${5 + Math.sin(i * 1.7) ** 2 * 23}px`);
  bar.style.setProperty('--bar-delay', `${-i * 0.1}s`);
  wave.append(bar);
}
renderIcons();

// Navigation stays native, including fragment links and keyboard operation.
const menuButton = document.querySelector<HTMLButtonElement>('.menu-button')!;
const mobileNavigation = document.querySelector<HTMLElement>('.mobile-nav')!;
function setMenu(open: boolean) {
  mobileNavigation.hidden = !open;
  menuButton.setAttribute('aria-expanded', String(open));
  menuButton.setAttribute('aria-label', t(open ? 'closeMenu' : 'openMenu'));
  menuButton.innerHTML = `<i data-lucide="${open ? 'x' : 'menu'}"></i>`;
  renderIcons();
}
menuButton.addEventListener('click', () => setMenu(mobileNavigation.hidden));
mobileNavigation.querySelectorAll('a').forEach((link) => link.addEventListener('click', () => setMenu(false)));
document.addEventListener('keydown', (event) => {
  if (event.key === 'Escape' && !mobileNavigation.hidden) { setMenu(false); menuButton.focus(); }
});
document.addEventListener('click', (event) => {
  // The clicked SVG is replaced when the menu opens; use the original event path.
  if (!mobileNavigation.hidden && !event.composedPath().includes(document.querySelector('.site-header')!)) setMenu(false);
});
window.matchMedia('(min-width: 1101px)').addEventListener('change', (event) => { if (event.matches) setMenu(false); });

// Visitors review and publish in GitHub; the static site never claims to send a message itself.
const voiceForm = document.querySelector<HTMLFormElement>('#voices-form')!;
const voiceKind = document.querySelector<HTMLSelectElement>('#voice-kind')!;
const voiceGame = document.querySelector<HTMLInputElement>('#voice-game')!;
const voiceMessage = document.querySelector<HTMLTextAreaElement>('#voice-message')!;
const voiceStatus = document.querySelector<HTMLElement>('#voice-status')!;
const draftLink = document.querySelector<HTMLAnchorElement>('#voice-draft-link')!;
let voiceStatusKey: MessageKey | null = null;
function updateVoiceLabel() {
  const gameRequest = voiceKind.value === 'game';
  voiceGame.required = gameRequest;
  const label = document.querySelector('#voice-game-label')!;
  label.textContent = `${t('gameLabel')} `;
  const requirement = document.createElement('span');
  requirement.textContent = t(gameRequest ? 'required' : 'optional');
  label.append(requirement);
}
voiceKind.addEventListener('change', updateVoiceLabel);
function prepareVoice() {
  if (!voiceForm.reportValidity()) return null;
  try {
    const draft = createVoiceDraft(voiceKind.value as VoiceKind, voiceGame.value, voiceMessage.value, getLanguage());
    draftLink.href = draft.url;
    draftLink.hidden = false;
    return draft;
  } catch (error) {
    voiceStatusKey = null;
    voiceStatus.textContent = (error as Error).message;
    return null;
  }
}
voiceForm.addEventListener('submit', (event) => {
  event.preventDefault();
  const draft = prepareVoice();
  if (!draft) return;
  window.open(draft.url, '_blank', 'noopener,noreferrer');
  voiceStatusKey = 'draftReady';
  voiceStatus.textContent = t(voiceStatusKey);
});
document.querySelector('#copy-voice')!.addEventListener('click', async () => {
  const draft = prepareVoice();
  if (!draft) return;
  try {
    await navigator.clipboard.writeText(draft.text);
    voiceStatusKey = 'draftCopied';
    voiceStatus.textContent = t(voiceStatusKey);
  } catch {
    voiceStatusKey = 'copyBlocked';
    voiceStatus.textContent = t(voiceStatusKey);
  }
});

// Audio requires explicit opt-in. One short cue plays at a time.
type Direction = { pan: number; angle: number; frequency: number };
const directions: Record<DirectionKey, Direction> = {
  nw: { pan: -0.72, angle: -135, frequency: 640 },
  n: { pan: 0, angle: -90, frequency: 740 },
  ne: { pan: 0.72, angle: -45, frequency: 640 },
  w: { pan: -1, angle: -180, frequency: 520 },
  e: { pan: 1, angle: 0, frequency: 520 },
  sw: { pan: -0.72, angle: 135, frequency: 400 },
  s: { pan: 0, angle: 90, frequency: 340 },
  se: { pan: 0.72, angle: 45, frequency: 400 },
};
const audioToggle = document.querySelector<HTMLButtonElement>('#audio-toggle')!;
const audioLabel = document.querySelector('#audio-toggle-label')!;
const audioNote = document.querySelector('#audio-note')!;
const feedback = document.querySelector('#direction-feedback')!;
const radar = document.querySelector<HTMLElement>('.radar')!;
const radarPath = document.querySelector<HTMLElement>('.radar-path')!;
let audio: AudioContext | null = null;
let soundEnabled = false;
let oscillator: OscillatorNode | null = null;
let speechTimer: ReturnType<typeof setTimeout> | null = null;
let cueToken = 0;
let selectedDirection: DirectionKey | null = null;

function stopCue() {
  cueToken++;
  if (speechTimer) { clearTimeout(speechTimer); speechTimer = null; }
  if (oscillator) { try { oscillator.stop(); } catch { /* It may already be stopped. */ } oscillator = null; }
  if ('speechSynthesis' in window) speechSynthesis.cancel();
}
async function playCue(key: DirectionKey) {
  if (!audio || !soundEnabled) return;
  const direction = directions[key];
  stopCue();
  const token = cueToken;
  await audio.resume();
  if (!soundEnabled || token !== cueToken) return;
  const osc = audio.createOscillator();
  const gain = audio.createGain();
  const panner = audio.createStereoPanner();
  osc.type = 'sine';
  osc.frequency.setValueAtTime(direction.frequency, audio.currentTime);
  osc.frequency.exponentialRampToValueAtTime(direction.frequency * 0.78, audio.currentTime + 0.28);
  panner.pan.value = direction.pan;
  gain.gain.setValueAtTime(0, audio.currentTime);
  gain.gain.linearRampToValueAtTime(0.14, audio.currentTime + 0.035);
  gain.gain.exponentialRampToValueAtTime(0.001, audio.currentTime + 0.32);
  osc.connect(gain).connect(panner).connect(audio.destination);
  oscillator = osc;
  osc.start();
  osc.stop(audio.currentTime + 0.36);
  osc.onended = () => { osc.disconnect(); gain.disconnect(); panner.disconnect(); if (oscillator === osc) oscillator = null; };
  if ('speechSynthesis' in window) {
    speechTimer = setTimeout(() => {
      if (!soundEnabled || token !== cueToken) return;
      const utterance = new SpeechSynthesisUtterance(directionCue(key));
      utterance.lang = getLanguage() === 'en' ? 'en-US' : 'zh-CN';
      utterance.volume = 0.65;
      utterance.rate = 1.1;
      const voice = speechSynthesis.getVoices().find((candidate) => candidate.lang.startsWith(getLanguage()));
      if (voice) utterance.voice = voice;
      speechSynthesis.speak(utterance);
    }, 420);
  }
}
function updateAudioUI() {
  audioToggle.setAttribute('aria-pressed', String(soundEnabled));
  audioLabel.textContent = t(soundEnabled ? 'audioOn' : 'audioOff');
  audioToggle.querySelector('.audio-icon')!.innerHTML = `<i data-lucide="${soundEnabled ? 'volume-2' : 'volume-x'}"></i>`;
  audioNote.textContent = t(soundEnabled ? 'audioHintOn' : 'audioHintOff');
  renderIcons();
}
// Keep the real recording clear of the separate synthetic sound experiment.
const gameplayVideo = document.querySelector<HTMLVideoElement>('#gameplay-video')!;
gameplayVideo.addEventListener('play', () => {
  soundEnabled = false;
  stopCue();
  updateAudioUI();
});
audioToggle.addEventListener('click', async () => {
  if (soundEnabled) { soundEnabled = false; stopCue(); updateAudioUI(); return; }
  gameplayVideo.pause();
  try {
    audio ??= new AudioContext();
    await audio.resume();
    soundEnabled = true;
    updateAudioUI();
    if (selectedDirection) await playCue(selectedDirection);
  } catch {
    soundEnabled = false;
    audioNote.textContent = t('audioError');
  }
});
document.querySelectorAll<HTMLButtonElement>('.direction-point').forEach((point) => {
  point.addEventListener('click', () => {
    const key = point.dataset.direction as DirectionKey;
    const direction = directions[key];
    selectedDirection = key;
    document.querySelectorAll('.direction-point').forEach((node) => node.setAttribute('aria-pressed', String(node === point)));
    radar.classList.add('has-signal');
    radarPath.style.transform = `rotate(${direction.angle}deg)`;
    feedback.textContent = directionCue(key);
    document.querySelector('#radar-status')!.textContent = t('radarActive');
    if (soundEnabled) void playCue(key).catch(() => { audioNote.textContent = t('audioLimited'); });
  });
});
document.addEventListener('visibilitychange', () => { if (document.hidden) stopCue(); });
const labVisibility = new IntersectionObserver(([entry]) => { if (!entry.isIntersecting) stopCue(); }, { threshold: 0 });
labVisibility.observe(document.querySelector('#lab')!);

// 30-second 5-degree tunnel vision interactive experience
const tunnelCanvas = document.querySelector<HTMLCanvasElement>('#tunnel-canvas');
const tunnelStartBtn = document.querySelector<HTMLButtonElement>('#tunnel-start');
const tunnelStartLabel = document.querySelector<HTMLElement>('#tunnel-start-label');
const tunnelStatus = document.querySelector<HTMLElement>('#tunnel-status');
const tunnelPhaseBadge = document.querySelector<HTMLElement>('#tunnel-phase-badge');
const tunnelTimer = document.querySelector<HTMLElement>('#tunnel-timer');
const tunnelScoreVision = document.querySelector<HTMLElement>('#tunnel-score-vision');
const tunnelScoreAssisted = document.querySelector<HTMLElement>('#tunnel-score-assisted');
const tunnelConclusion = document.querySelector<HTMLElement>('#tunnel-conclusion');
const tunnelState = createTunnelState();
let tunnelRaf = 0;
let tunnelLastFrame = 0;

function playTunnelTone(sector: TunnelSector) {
  try {
    audio ??= new AudioContext();
    void audio.resume();
    const vec = sectorVector(sector);
    const osc = audio.createOscillator();
    const gain = audio.createGain();
    const panner = audio.createStereoPanner();
    osc.type = 'triangle';
    osc.frequency.setValueAtTime(vec.freq, audio.currentTime);
    osc.frequency.exponentialRampToValueAtTime(vec.freq * 0.82, audio.currentTime + 0.22);
    panner.pan.value = vec.pan;
    gain.gain.setValueAtTime(0, audio.currentTime);
    gain.gain.linearRampToValueAtTime(0.16, audio.currentTime + 0.02);
    gain.gain.exponentialRampToValueAtTime(0.001, audio.currentTime + 0.26);
    osc.connect(gain).connect(panner).connect(audio.destination);
    osc.start();
    osc.stop(audio.currentTime + 0.28);
    if ('speechSynthesis' in window) {
      speechSynthesis.cancel();
      const utterance = new SpeechSynthesisUtterance(directionCue(sector));
      utterance.lang = getLanguage() === 'en' ? 'en-US' : 'zh-CN';
      utterance.rate = 1.2;
      utterance.volume = 0.7;
      speechSynthesis.speak(utterance);
    }
  } catch { /* Visual edge cue remains active if audio is unavailable. */ }
}

function drawTunnelCanvas() {
  if (!tunnelCanvas) return;
  const ctx = tunnelCanvas.getContext('2d');
  if (!ctx) return;
  ctx.fillStyle = '#152a31';
  ctx.fillRect(0, 0, TUNNEL_WIDTH, TUNNEL_HEIGHT);

  // Subtle radar rings inside the battlefield
  const cx = TUNNEL_WIDTH / 2;
  const cy = TUNNEL_HEIGHT / 2;
  ctx.strokeStyle = 'rgba(231, 242, 242, 0.14)';
  ctx.lineWidth = 1;
  for (const r of [60, 120, 170]) {
    ctx.beginPath();
    ctx.arc(cx, cy, r, 0, Math.PI * 2);
    ctx.stroke();
  }
  // Center player mark
  ctx.fillStyle = '#236874';
  ctx.beginPath();
  ctx.arc(cx, cy, 14, 0, Math.PI * 2);
  ctx.fill();
  ctx.strokeStyle = '#fbf7f1';
  ctx.lineWidth = 2;
  ctx.stroke();

  // Draw active threats
  for (const threat of tunnelState.threats) {
    ctx.fillStyle = '#e05344';
    ctx.beginPath();
    ctx.arc(threat.x, threat.y, 12, 0, Math.PI * 2);
    ctx.fill();
    ctx.strokeStyle = '#ffd54f';
    ctx.lineWidth = 2;
    ctx.stroke();
  }

  // Mask everything outside the narrow 5-degree circular peephole during active simulation
  if (tunnelState.phase === 'vision_only' || tunnelState.phase === 'with_sensefield') {
    ctx.save();
    ctx.fillStyle = 'rgba(8, 17, 20, 0.96)';
    ctx.beginPath();
    ctx.rect(0, 0, TUNNEL_WIDTH, TUNNEL_HEIGHT);
    ctx.arc(tunnelState.peepX, tunnelState.peepY, tunnelState.peepRadius, 0, Math.PI * 2, true);
    ctx.fill('evenodd');
    ctx.strokeStyle = 'rgba(240, 198, 178, 0.75)';
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.arc(tunnelState.peepX, tunnelState.peepY, tunnelState.peepRadius, 0, Math.PI * 2);
    ctx.stroke();
    ctx.restore();

    // During SenseField half, render an accessible edge direction indicator around the peephole
    if (tunnelState.phase === 'with_sensefield' && tunnelState.lastCueSector) {
      const vec = sectorVector(tunnelState.lastCueSector);
      const ax = tunnelState.peepX + vec.dx * (tunnelState.peepRadius + 16);
      const ay = tunnelState.peepY + vec.dy * (tunnelState.peepRadius + 16);
      ctx.fillStyle = '#f0c6b2';
      ctx.beginPath();
      ctx.arc(ax, ay, 8, 0, Math.PI * 2);
      ctx.fill();
    }
  }
}

function syncTunnelHUD() {
  if (!tunnelTimer || !tunnelScoreVision || !tunnelScoreAssisted || !tunnelPhaseBadge || !tunnelStatus || !tunnelConclusion) return;
  const remainSec = Math.max(0, Math.ceil((TOTAL_DURATION_MS - tunnelState.elapsedMs) / 1000));
  tunnelTimer.textContent = `00:${String(remainSec).padStart(2, '0')}`;
  tunnelScoreVision.textContent = `${tunnelState.visionOnlyHits} / ${tunnelState.visionOnlyHits + tunnelState.visionOnlyMisses}`;
  tunnelScoreAssisted.textContent = `${tunnelState.assistedHits} / ${tunnelState.assistedHits + tunnelState.assistedMisses}`;
  if (tunnelState.phase === 'vision_only') {
    tunnelPhaseBadge.textContent = t('tunnelPhaseVision');
    tunnelStatus.textContent = t('tunnelStatusVision');
    tunnelConclusion.hidden = true;
  } else if (tunnelState.phase === 'with_sensefield') {
    tunnelPhaseBadge.textContent = t('tunnelPhaseAssisted');
    tunnelStatus.textContent = t('tunnelStatusAssisted');
    tunnelConclusion.hidden = true;
  } else if (tunnelState.phase === 'finished') {
    tunnelPhaseBadge.textContent = t('tunnelPhaseDone');
    tunnelStatus.textContent = t('tunnelStatusDone');
    tunnelConclusion.hidden = false;
    if (tunnelStartLabel) tunnelStartLabel.textContent = t('tunnelRestart');
  }
}

function runTunnelLoop(now: number) {
  if (tunnelState.phase !== 'vision_only' && tunnelState.phase !== 'with_sensefield') {
    tunnelRaf = 0;
    drawTunnelCanvas();
    syncTunnelHUD();
    return;
  }
  const dt = tunnelLastFrame ? now - tunnelLastFrame : 16;
  tunnelLastFrame = now;
  const events = stepTunnelState(tunnelState, dt);
  if (events.cueSector) playTunnelTone(events.cueSector);
  drawTunnelCanvas();
  syncTunnelHUD();
  tunnelRaf = requestAnimationFrame(runTunnelLoop);
}

if (tunnelStartBtn && tunnelCanvas) {
  drawTunnelCanvas();
  tunnelStartBtn.addEventListener('click', () => {
    gameplayVideo.pause();
    stopCue();
    startTunnelSession(tunnelState);
    tunnelLastFrame = 0;
    if (tunnelStartLabel) tunnelStartLabel.textContent = t('tunnelRestart');
    syncTunnelHUD();
    if (!tunnelRaf) tunnelRaf = requestAnimationFrame(runTunnelLoop);
  });
  tunnelCanvas.addEventListener('pointermove', (ev) => {
    const rect = tunnelCanvas.getBoundingClientRect();
    tunnelState.peepX = ((ev.clientX - rect.left) / rect.width) * TUNNEL_WIDTH;
    tunnelState.peepY = ((ev.clientY - rect.top) / rect.height) * TUNNEL_HEIGHT;
    if (!tunnelRaf) drawTunnelCanvas();
  });
  tunnelCanvas.addEventListener('pointerdown', (ev) => {
    const rect = tunnelCanvas.getBoundingClientRect();
    const x = ((ev.clientX - rect.left) / rect.width) * TUNNEL_WIDTH;
    const y = ((ev.clientY - rect.top) / rect.height) * TUNNEL_HEIGHT;
    tunnelState.peepX = x;
    tunnelState.peepY = y;
    respondAtPoint(tunnelState, x, y);
    drawTunnelCanvas();
    syncTunnelHUD();
  });
  document.querySelectorAll<HTMLButtonElement>('.tunnel-dir').forEach((btn) => {
    btn.addEventListener('click', () => {
      const sector = btn.dataset.sector as TunnelSector;
      respondToSector(tunnelState, sector);
      drawTunnelCanvas();
      syncTunnelHUD();
    });
  });
}

// Prefer native scroll physics; animations accompany, never hijack, scrolling.
gsap.registerPlugin(ScrollTrigger);
const motionButton = document.querySelector<HTMLButtonElement>('.motion-button')!;
let revealAnimations: gsap.core.Tween[] = [];
let heroAnimation: gsap.core.Timeline | null = null;
function updateMotionUI() {
  document.body.classList.toggle('motion-paused', motionPaused);
  document.body.classList.toggle('motion-enabled', !motionPaused);
  motionButton.setAttribute('aria-pressed', String(motionPaused));
  motionButton.setAttribute('aria-label', t(motionPaused ? 'playMotion' : 'pauseMotion'));
  motionButton.title = t(motionPaused ? 'playMotion' : 'pauseMotion');
  motionButton.innerHTML = `<i data-lucide="${motionPaused ? 'play' : 'pause'}"></i>`;
  renderIcons();
}
function setupReveals() {
  if (motionPaused) return;
  revealAnimations = [...document.querySelectorAll<HTMLElement>('.reveal')].map((element) => gsap.fromTo(element, { y: 28, opacity: 0 }, {
    y: 0, opacity: 1, duration: 0.85, ease: 'power3.out',
    scrollTrigger: { trigger: element, start: 'top 92%', once: true },
  }));
  heroAnimation = gsap.timeline({ defaults: { ease: 'power3.out' } })
    .from('.hero-line', { y: 38, opacity: 0, duration: 1, stagger: 0.13 }, 0.1)
    .from('.hero-kicker', { y: 16, opacity: 0, duration: 0.85 }, 0.3)
    .from('.hero-description, .hero-links, .hero-release', { y: 15, opacity: 0, duration: 0.8, stagger: 0.1 }, 0.5);
}
function stopAnimations() {
  revealAnimations.forEach((tween) => { tween.scrollTrigger?.kill(); tween.kill(); });
  revealAnimations = [];
  heroAnimation?.progress(1).kill();
  gsap.set('.reveal, .hero-line, .hero-kicker, .hero-description, .hero-links, .hero-release', { clearProps: 'transform,opacity' });
}
updateMotionUI();
setupReveals();
motionButton.addEventListener('click', () => {
  motionPaused = !motionPaused;
  if (motionPaused) stopAnimations();
  updateMotionUI();
});

let ticking = false;
const progress = document.querySelector<HTMLElement>('.scroll-progress')!;
function updateProgress() {
  const distance = document.documentElement.scrollHeight - window.innerHeight;
  progress.style.transform = `scaleX(${distance > 0 ? window.scrollY / distance : 0})`;
  ticking = false;
}
window.addEventListener('scroll', () => { if (!ticking) { ticking = true; requestAnimationFrame(updateProgress); } }, { passive: true });
updateProgress();

document.querySelectorAll<HTMLDetailsElement>('.faq-item').forEach((item) => {
  item.addEventListener('toggle', () => { ScrollTrigger.refresh(); updateProgress(); });
});

document.querySelectorAll<HTMLElement>('.magnetic').forEach((button) => {
  button.addEventListener('pointermove', (event) => {
    if (motionPaused || event.pointerType !== 'mouse') return;
    const bounds = button.getBoundingClientRect();
    gsap.to(button, { x: (event.clientX - bounds.left - bounds.width / 2) * 0.1, y: (event.clientY - bounds.top - bounds.height / 2) * 0.15, duration: 0.5, ease: 'power3.out' });
  });
  button.addEventListener('pointerleave', () => gsap.to(button, { x: 0, y: 0, duration: motionPaused ? 0 : 0.7, ease: 'elastic.out(1, 0.5)' }));
});

// Read the authoritative CDN on every visit; never ship a separate release snapshot.
let release: Release | null = null;
let releaseFailed = false;
let releaseRequest: Promise<void> | null = null;
function renderRelease() {
  const versionText = release ? t('releaseVersion', { version: release.version_name }) : t(releaseFailed ? 'releaseError' : 'releaseLoading');
  document.querySelectorAll('[data-release-version]').forEach((node) => { node.textContent = versionText; });
  document.querySelectorAll<HTMLAnchorElement>('[data-download]').forEach((link) => {
    link.href = release?.apk_url ?? RELEASE_PAGE;
  });
  document.querySelector('[data-release-size]')!.textContent = release ? t('releaseSize', { size: (release.apk_bytes / 1_000_000).toFixed(1) }) : (getLanguage() === 'en' ? 'Free and open source' : '免费开源');
  document.querySelector('#release-notes-title')!.textContent = t('releaseNotes');
  const notes = document.querySelector<HTMLElement>('#release-notes-content')!;
  notes.lang = release ? 'zh-CN' : document.documentElement.lang;
  const lines = release ? release.release_notes.split('\n').filter((line) => line.trim()) : [versionText];
  notes.replaceChildren(...lines.map((line) => { const paragraph = document.createElement('p'); paragraph.textContent = line; return paragraph; }));
  const schema = document.querySelector<HTMLScriptElement>('#software-data')!;
  const value = JSON.parse(schema.textContent!);
  if (release) {
    value.softwareVersion = release.version_name;
    value.downloadUrl = release.apk_url;
  } else {
    delete value.softwareVersion;
    delete value.downloadUrl;
  }
  schema.textContent = JSON.stringify(value);
}
function refreshRelease(): Promise<void> {
  if (releaseRequest) return releaseRequest;
  releaseRequest = (async () => {
    try {
      release = await loadRelease();
      releaseFailed = false;
    } catch {
      release = null;
      releaseFailed = true;
    }
    renderRelease();
    ScrollTrigger.refresh();
    updateProgress();
  })().finally(() => { releaseRequest = null; });
  return releaseRequest;
}
initLanguage(() => {
  stopCue();
  setMenu(!mobileNavigation.hidden);
  updateMotionUI();
  updateAudioUI();
  updateVoiceLabel();
  feedback.textContent = selectedDirection ? directionCue(selectedDirection) : t('directionHint');
  document.querySelector('#radar-status')!.textContent = t(selectedDirection ? 'radarActive' : 'radarWaiting');
  if (voiceStatusKey) voiceStatus.textContent = t(voiceStatusKey);
  else voiceStatus.textContent = '';
  renderRelease();
  ScrollTrigger.refresh();
  updateProgress();
});
void refreshRelease();
setInterval(() => { if (!document.hidden) void refreshRelease(); }, 5 * 60_000);
document.addEventListener('visibilitychange', () => { if (!document.hidden) void refreshRelease(); });
window.addEventListener('pageshow', (event: PageTransitionEvent) => { if (event.persisted) void refreshRelease(); });

// The renderer is a separate chunk. Essential content works even if it fails.
void import('./field').then(({ mountField }) => {
  const dispose = mountField(document.querySelector<HTMLCanvasElement>('#field-canvas')!, () => motionPaused);
  window.addEventListener('pagehide', (event: PageTransitionEvent) => {
    stopCue();
    if (event.persisted) void audio?.suspend();
    else { dispose?.(); void audio?.close(); }
  });
}).catch(() => { /* Keep the static perception lens visible. */ });

window.addEventListener('load', () => { ScrollTrigger.refresh(); updateProgress(); });
