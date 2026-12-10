// Score math for the web bench. Pure module (no DOM).

export const SCENES = ["sprites2d", "city3d", "particles3d"];
export const DRIVERS = ["webgpu", "webgl2"];

// Calibrated reference workloads: score_n equal to REF_N gives a scene score of 1000.
export const REF_N = Object.freeze({
  sprites2d: 2000,
  city3d: 400,
  particles3d: 50000,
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
 * Backend score = rounded geometric mean of its scene scores.
 * Any failed scene (score 0) makes the whole backend score 0.
 */
export function backendScore(sceneScores) {
  if (!Array.isArray(sceneScores) || sceneScores.length === 0) {
    return 0;
  }
  if (sceneScores.some((score) => !Number.isFinite(score) || score <= 0)) {
    return 0;
  }
  const meanLog = sceneScores.reduce((sum, score) => sum + Math.log(score), 0) / sceneScores.length;
  return Math.round(Math.exp(meanLog));
}

/** WebGPU / WebGL2 score ratio with one decimal; null when either score is 0. */
export function ratio(webgpu, webgl) {
  if (!Number.isFinite(webgpu) || !Number.isFinite(webgl) || webgpu <= 0 || webgl <= 0) {
    return null;
  }
  return Math.round((webgpu / webgl) * 10) / 10;
}

/**
 * Summarize raw runs (objects with scene, driver, status, score_n) into:
 *   { scenes: [{ scene, webgpu: {status, score_n, score}, webgl: {...} }],
 *     webgpu: { score, failed }, webgl: { score, failed }, ratio }
 */
export function summarize(runs) {
  const list = Array.isArray(runs) ? runs : [];
  const scenes = SCENES.map((scene) => {
    const row = { scene };
    for (const driver of DRIVERS) {
      const run = list.find((entry) => entry.scene === scene && entry.driver === driver);
      const ok = Boolean(run) && run.status === "ok";
      const scoreN = ok && Number.isFinite(run.score_n) ? run.score_n : 0;
      const key = driver === "webgl2" ? "webgl" : "webgpu";
      row[key] = {
        status: run ? run.status : "missing",
        score_n: scoreN,
        score: sceneScore(scene, scoreN),
      };
    }
    return row;
  });

  const webgpu = backendScore(scenes.map((row) => row.webgpu.score));
  const webgl = backendScore(scenes.map((row) => row.webgl.score));
  return {
    scenes,
    webgpu: { score: webgpu, failed: webgpu === 0 },
    webgl: { score: webgl, failed: webgl === 0 },
    ratio: ratio(webgpu, webgl),
  };
}
