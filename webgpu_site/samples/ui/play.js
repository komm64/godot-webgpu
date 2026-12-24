'use strict';

// The bar stays outside the frame: Godot sizes its canvas to the whole window.
const sample = CATALOG.samples.find((s) => s.id === new URLSearchParams(location.search).get('sample'));
if (sample) {
	const game = document.getElementById('game');
	document.title = `${sample.title} · Godot WebGPU samples`;
	document.getElementById('title').textContent = sample.title;
	document.getElementById('controls').textContent = sample.controls;
	document.getElementById('source').href = `https://github.com/godotengine/godot-demo-projects/tree/b761b4cd5718a7118f2c95eb55f181d0a5f004f1/${sample.project}`;
	document.getElementById('fullscreen').addEventListener('click', () => game.requestFullscreen().then(() => game.contentWindow.focus()));
	game.addEventListener('load', () => game.contentWindow.focus());
	game.src = `game.html${location.search}`;
} else {
	location.replace('./');
}
