/**
 * Pure simulation logic for the 30-second 5-degree tunnel vision experience.
 * Phase 1 (0-15s): 5-degree peephole only (no SenseField audio cues).
 * Phase 2 (15-30s): identical 5-degree peephole + SenseField stereo direction cues.
 */

export type TunnelSector = 'nw' | 'n' | 'ne' | 'w' | 'e' | 'sw' | 's' | 'se';
export type TunnelPhase = 'idle' | 'vision_only' | 'with_sensefield' | 'finished';

export interface TunnelThreat {
  id: number;
  sector: TunnelSector;
  x: number;
  y: number;
  vx: number;
  vy: number;
  announced: boolean;
  resolved: 'active' | 'countered' | 'missed';
}

export interface TunnelState {
  phase: TunnelPhase;
  elapsedMs: number;
  peepX: number;
  peepY: number;
  peepRadius: number;
  threats: TunnelThreat[];
  nextThreatId: number;
  nextSpawnMs: number;
  visionOnlyHits: number;
  visionOnlyMisses: number;
  assistedHits: number;
  assistedMisses: number;
  lastCueSector: TunnelSector | null;
}

export const TUNNEL_WIDTH = 640;
export const TUNNEL_HEIGHT = 360;
export const PHASE_DURATION_MS = 15_000;
export const TOTAL_DURATION_MS = PHASE_DURATION_MS * 2;
export const PEEP_RADIUS_PX = 42; // Narrow ~5-degree visual aperture on desktop/mobile canvas

const SECTOR_VECTORS: Record<TunnelSector, { dx: number; dy: number; pan: number; freq: number }> = {
  nw: { dx: -0.707, dy: -0.707, pan: -0.72, freq: 640 },
  n: { dx: 0, dy: -1, pan: 0, freq: 740 },
  ne: { dx: 0.707, dy: -0.707, pan: 0.72, freq: 640 },
  w: { dx: -1, dy: 0, pan: -1, freq: 520 },
  e: { dx: 1, dy: 0, pan: 1, freq: 520 },
  sw: { dx: -0.707, dy: 0.707, pan: -0.72, freq: 400 },
  s: { dx: 0, dy: 1, pan: 0, freq: 340 },
  se: { dx: 0.707, dy: 0.707, pan: 0.72, freq: 400 },
};

const SPAWN_SEQUENCE: TunnelSector[] = ['nw', 'e', 'sw', 'ne', 'w', 'se', 'n', 'e', 'nw', 's', 'ne', 'w'];

export function sectorVector(sector: TunnelSector) {
  return SECTOR_VECTORS[sector];
}

export function createTunnelState(): TunnelState {
  return {
    phase: 'idle',
    elapsedMs: 0,
    peepX: TUNNEL_WIDTH / 2,
    peepY: TUNNEL_HEIGHT / 2,
    peepRadius: PEEP_RADIUS_PX,
    threats: [],
    nextThreatId: 1,
    nextSpawnMs: 700,
    visionOnlyHits: 0,
    visionOnlyMisses: 0,
    assistedHits: 0,
    assistedMisses: 0,
    lastCueSector: null,
  };
}

export function startTunnelSession(state: TunnelState): void {
  Object.assign(state, createTunnelState(), { phase: 'vision_only' as TunnelPhase });
}

export function spawnThreat(state: TunnelState, sector?: TunnelSector): TunnelThreat {
  const chosen = sector ?? SPAWN_SEQUENCE[(state.nextThreatId - 1) % SPAWN_SEQUENCE.length];
  const vec = SECTOR_VECTORS[chosen];
  const cx = TUNNEL_WIDTH / 2;
  const cy = TUNNEL_HEIGHT / 2;
  const radius = Math.min(TUNNEL_WIDTH, TUNNEL_HEIGHT) * 0.48;
  const speed = 44; // pixels per second (~3.6s approach window)
  const threat: TunnelThreat = {
    id: state.nextThreatId++,
    sector: chosen,
    x: cx + vec.dx * radius,
    y: cy + vec.dy * radius,
    vx: -vec.dx * speed,
    vy: -vec.dy * speed,
    announced: false,
    resolved: 'active',
  };
  state.threats.push(threat);
  return threat;
}

export interface TunnelStepEvents {
  phaseChangedTo?: TunnelPhase;
  cueSector?: TunnelSector;
  missedCount: number;
}

export function stepTunnelState(state: TunnelState, dtMs: number): TunnelStepEvents {
  const events: TunnelStepEvents = { missedCount: 0 };
  if (state.phase === 'idle' || state.phase === 'finished') return events;
  const dt = Math.max(0, Math.min(dtMs, 250));
  state.elapsedMs += dt;

  if (state.phase === 'vision_only' && state.elapsedMs >= PHASE_DURATION_MS) {
    state.phase = 'with_sensefield';
    state.threats = [];
    state.nextSpawnMs = state.elapsedMs + 600;
    state.lastCueSector = null;
    events.phaseChangedTo = 'with_sensefield';
  } else if (state.phase === 'with_sensefield' && state.elapsedMs >= TOTAL_DURATION_MS) {
    state.phase = 'finished';
    state.threats = [];
    events.phaseChangedTo = 'finished';
    return events;
  }

  if (state.elapsedMs >= state.nextSpawnMs) {
    const activeCount = state.threats.filter((t) => t.resolved === 'active').length;
    if (activeCount < 2) {
      const created = spawnThreat(state);
      if (state.phase === 'with_sensefield') {
        created.announced = true;
        state.lastCueSector = created.sector;
        events.cueSector = created.sector;
      }
    }
    state.nextSpawnMs = state.elapsedMs + 2800;
  }

  const cx = TUNNEL_WIDTH / 2;
  const cy = TUNNEL_HEIGHT / 2;
  const sec = dt / 1000;
  for (const threat of state.threats) {
    if (threat.resolved !== 'active') continue;
    threat.x += threat.vx * sec;
    threat.y += threat.vy * sec;
    const dist = Math.hypot(threat.x - cx, threat.y - cy);
    if (dist <= 22) {
      threat.resolved = 'missed';
      events.missedCount++;
      if (state.phase === 'vision_only') state.visionOnlyMisses++;
      else state.assistedMisses++;
    }
  }
  state.threats = state.threats.filter((t) => t.resolved === 'active');
  return events;
}

/** Counter the nearest active threat matching the chosen sector (or inside peephole). */
export function respondToSector(state: TunnelState, sector: TunnelSector): boolean {
  if (state.phase !== 'vision_only' && state.phase !== 'with_sensefield') return false;
  const target = state.threats.find((t) => t.resolved === 'active' && t.sector === sector);
  if (!target) return false;
  target.resolved = 'countered';
  if (state.phase === 'vision_only') state.visionOnlyHits++;
  else state.assistedHits++;
  state.threats = state.threats.filter((t) => t.resolved === 'active');
  return true;
}

export function respondAtPoint(state: TunnelState, x: number, y: number): TunnelSector | null {
  if (state.phase !== 'vision_only' && state.phase !== 'with_sensefield') return null;
  for (const t of state.threats) {
    if (t.resolved !== 'active') continue;
    const insidePeep = Math.hypot(t.x - state.peepX, t.y - state.peepY) <= state.peepRadius + 16;
    const clickedNear = Math.hypot(t.x - x, t.y - y) <= 34;
    if ((insidePeep || state.phase === 'with_sensefield') && clickedNear) {
      t.resolved = 'countered';
      if (state.phase === 'vision_only') state.visionOnlyHits++;
      else state.assistedHits++;
      state.threats = state.threats.filter((item) => item.resolved === 'active');
      return t.sector;
    }
  }
  return null;
}
