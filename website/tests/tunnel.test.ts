import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  PHASE_DURATION_MS,
  TOTAL_DURATION_MS,
  createTunnelState,
  respondToSector,
  spawnThreat,
  startTunnelSession,
  stepTunnelState,
} from '../src/tunnel.ts';

test('tunnel vision simulation progresses cleanly from vision_only to with_sensefield to finished', () => {
  const state = createTunnelState();
  assert.equal(state.phase, 'idle');

  startTunnelSession(state);
  assert.equal(state.phase, 'vision_only');

  // Step through first phase without responding: threats reach center and count as misses.
  let emittedVisionCues = 0;
  for (let i = 0; i < PHASE_DURATION_MS / 200; i++) {
    const ev = stepTunnelState(state, 200);
    if (ev.cueSector) emittedVisionCues++;
  }
  assert.equal(emittedVisionCues, 0, 'phase 1 stays silent without SenseField');
  assert.equal(state.phase, 'with_sensefield');
  assert.ok(state.visionOnlyMisses >= 1);

  // In phase 2, SenseField announces incoming sectors so player can counter every cue.
  let assistedCues = 0;
  while (state.phase === 'with_sensefield') {
    const ev = stepTunnelState(state, 200);
    if (ev.cueSector) {
      assistedCues++;
      assert.equal(respondToSector(state, ev.cueSector), true);
    }
  }
  assert.equal(state.phase, 'finished');
  assert.ok(assistedCues >= 3);
  assert.equal(state.assistedHits, assistedCues);
  assert.equal(state.assistedMisses, 0);
  assert.ok(state.elapsedMs >= TOTAL_DURATION_MS);
});

test('responding to wrong sector never falsely counters an active threat', () => {
  const state = createTunnelState();
  startTunnelSession(state);
  spawnThreat(state, 'nw');
  assert.equal(respondToSector(state, 'se'), false);
  assert.equal(respondToSector(state, 'nw'), true);
  assert.equal(state.visionOnlyHits, 1);
});
