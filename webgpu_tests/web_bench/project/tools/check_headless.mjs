#!/usr/bin/env node
// Headless smoke test for the web bench Godot project (SPEC.md section 1).
// Node 22, no dependencies:
//
//   node webgpu_tests/web_bench/project/tools/check_headless.mjs
//
// Uses the Godot binary from $GODOT (default C:/tools/komm64-godot/godot.exe).
// Imports the project once, then runs it with --bench-fast. Every one of the
// three scenes must report ready, at least one step, and done with a numeric
// score_n, and the output must not contain script or engine errors.

import { spawnSync } from "node:child_process";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const SCENES = ["sprites2d", "forest3d", "crowd3d", "city3d"];
const TIMEOUT_MS = 90_000;
const projectDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const godot = process.env.GODOT || "C:/tools/komm64-godot/godot.exe";

function run(args) {
	const started = Date.now();
	const result = spawnSync(godot, args, {
		encoding: "utf8",
		timeout: TIMEOUT_MS,
		maxBuffer: 16 * 1024 * 1024,
		windowsHide: true,
	});
	return {
		...result,
		elapsedMs: Date.now() - started,
		output: (result.stdout ?? "") + (result.stderr ?? ""),
	};
}

function describeFailure(result) {
	if (result.error) return result.error.message;
	if (result.signal) return `terminated by ${result.signal}`;
	return `exit code ${result.status}`;
}

console.log(`Godot: ${godot}`);
console.log(`Project: ${projectDir}`);

const importRun = run(["--headless", "--path", projectDir, "--import"]);
if (importRun.error || importRun.status !== 0) {
	console.error(`import failed: ${describeFailure(importRun)}`);
	console.error(importRun.output);
	process.exit(1);
}
console.log(`import ok (${(importRun.elapsedMs / 1000).toFixed(1)}s)`);

const bench = run(["--headless", "--path", projectDir, "++", "--bench-fast"]);
if (bench.error || bench.status !== 0) {
	console.error(`bench run failed: ${describeFailure(bench)}`);
	console.error(bench.output);
	process.exit(1);
}
console.log(`bench-fast finished in ${(bench.elapsedMs / 1000).toFixed(1)}s`);

const lines = bench.output.split(/\r?\n/);
const events = [];
for (const line of lines) {
	const index = line.indexOf("WGB|");
	if (index < 0) {
		continue;
	}
	try {
		events.push(JSON.parse(line.slice(index + 4)));
	} catch {
		console.error(`bad WGB line: ${line}`);
	}
}

const problems = [];
for (const event of events) {
	if (event.ev === "error") {
		problems.push(`error event in ${event.scene || "?"}: ${event.msg ?? ""}`);
	}
}
for (const line of lines) {
	const text = line.trim();
	if (/^(SCRIPT ERROR|ERROR):/.test(text)) {
		problems.push(`engine error: ${text}`);
	}
}

for (const scene of SCENES) {
	const own = events.filter((event) => event.scene === scene);
	const ready = own.some((event) => event.ev === "ready");
	const steps = own.filter((event) => event.ev === "step").length;
	const done = own.find((event) => event.ev === "done");
	const score = done?.score_n;
	const numericScore = typeof score === "number" && Number.isFinite(score);
	if (!ready) {
		problems.push(`${scene}: no ready event`);
	}
	if (steps === 0) {
		problems.push(`${scene}: no step event`);
	}
	if (!done) {
		problems.push(`${scene}: no done event`);
	} else if (!numericScore) {
		problems.push(`${scene}: done.score_n is not numeric (${JSON.stringify(score)})`);
	}
	console.log(
		`  ${scene.padEnd(12)} ready=${ready ? "yes" : "no"} steps=${steps} ` +
			`done=${done ? "yes" : "no"} score=${numericScore ? score : "-"}`,
	);
}

if (problems.length > 0) {
	console.error("\nFAIL");
	for (const problem of problems) {
		console.error(`  - ${problem}`);
	}
	console.error("\nWGB events:");
	for (const event of events) {
		console.error(`  ${JSON.stringify(event)}`);
	}
	process.exitCode = 1;
} else {
	console.log("\nPASS");
}
