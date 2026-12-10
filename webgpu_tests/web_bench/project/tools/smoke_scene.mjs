#!/usr/bin/env node
// node webgpu_tests/web_bench/project/tools/smoke_scene.mjs <scene_id>
// Imports the project, runs tools/smoke_scene.gd for one scene in headless
// Godot ($GODOT, default C:/tools/komm64-godot/godot.exe) and fails on
// missing "SMOKE OK" or any script/engine error in the output.
import { spawnSync } from "node:child_process";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const id = process.argv[2];
if (!id) { console.error("usage: smoke_scene.mjs <scene_id>"); process.exit(2); }
const project = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const godot = process.env.GODOT || "C:/tools/komm64-godot/godot.exe";
const run = (args) => spawnSync(godot, ["--headless", "--path", project, ...args],
  { encoding: "utf8", timeout: 180_000, maxBuffer: 16 << 20, windowsHide: true });

run(["--import"]);
const r = run(["--script", "res://tools/smoke_scene.gd", "--", id]);
const out = `${r.stdout || ""}\n${r.stderr || ""}`;
console.log(out.split("\n").filter((l) => /SMOKE|ERROR|error/i.test(l)).join("\n"));
const bad = /SCRIPT ERROR|^ERROR:|Parse Error|SMOKE FAIL/m.test(out) || !out.includes("SMOKE OK");
console.log(bad ? "FAIL" : "PASS");
process.exit(bad ? 1 : 0);
