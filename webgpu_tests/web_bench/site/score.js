// Score math for the web bench. Pure module (no DOM). WebGPU only.

export const SCENES = ["sprites2d", "forest3d", "crowd3d", "city3d"];

// Calibrated reference workloads: score_n equal to REF_N gives a scene score of 1000.
export const REF_N = Object.freeze({
  sprites2d: 24000,
  forest3d: 1400000,
  crowd3d: 1000,
  city3d: 2700,
});

/**
 * Scene score = round(1000 * score_n / REF_N[scene]).
 * Failed / unsupported scenes pass score_n 0 and score 0.
 */
export function sceneScore(scene, scoreN) {
  const ref = REF_N[scene];
  if (!ref || !Number.isFinite(scoreN) || scoreN <= 0) {
    return 0;
  }
  return Math.round((1000 * scoreN) / ref);
}

/**
 * Total score = rounded geometric mean of the scene scores.
 * Any failed scene (score 0) makes the total 0.
 */
export function totalScore(sceneScores) {
  if (!Array.isArray(sceneScores) || sceneScores.length === 0) {
    return 0;
  }
  if (sceneScores.some((score) => !Number.isFinite(score) || score <= 0)) {
    return 0;
  }
  const meanLog = sceneScores.reduce((sum, score) => sum + Math.log(score), 0) / sceneScores.length;
  return Math.round(Math.exp(meanLog));
}

/**
 * Summarize raw runs (objects with scene, driver, status, score_n) into:
 *   { scenes: [{ scene, status, score_n, score }], total: { score, failed } }
 */
export function summarize(runs) {
  const list = Array.isArray(runs) ? runs : [];
  const scenes = SCENES.map((scene) => {
    const run = list.find((entry) => entry.scene === scene);
    const ok = Boolean(run) && run.status === "ok";
    const scoreN = ok && Number.isFinite(run.score_n) ? run.score_n : 0;
    return {
      scene,
      status: run ? run.status : "missing",
      score_n: scoreN,
      score: sceneScore(scene, scoreN),
    };
  });

  const total = totalScore(scenes.map((row) => row.score));
  return {
    scenes,
    total: { score: total, failed: total === 0 },
  };
}
