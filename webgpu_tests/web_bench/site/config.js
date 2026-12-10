// Deployment configuration for the web bench. Pure module (no DOM).

// Where reports are POSTed (Cloudflare Worker route).
export const REPORT_URL = "https://webgpu-bench.example/report";

// Base URL of the public site (share pages live at SHARE_URL + "/s", stats at "/stats").
export const SHARE_URL = "https://webgpu-bench.example";

// Godot exports: GAME_DIR + "webgpu/" and GAME_DIR + "webgl2/".
export const GAME_DIR = "game/";

export const BUILD = "dev";
