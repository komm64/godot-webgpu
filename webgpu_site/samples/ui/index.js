'use strict';

const threads = Boolean(CATALOG.builds.threads) && globalThis.crossOriginIsolated;
let build = threads && localStorage.getItem('build') !== 'single' ? 'threads' : 'single';

function element(tag, properties = {}, ...children) {
	const node = Object.assign(document.createElement(tag), properties);
	node.append(...children);
	return node;
}

function showSamples() {
	const groups = Map.groupBy ? Map.groupBy(CATALOG.samples, (s) => s.group) : new Map();
	if (!groups.size) {
		CATALOG.samples.forEach((s) => groups.set(s.group, [...(groups.get(s.group) || []), s]));
	}
	document.getElementById('samples').replaceChildren(...[...groups].map(([group, samples]) => element('section', {},
		element('h2', { textContent: group }),
		element('ul', {}, ...samples.map((sample) => element('li', {},
			element('a', { href: `play.html?sample=${sample.id}&build=${build}` },
				element('img', { src: `samples/${sample.id}/thumb.jpg`, alt: '', width: 640, height: 360, loading: 'lazy' }),
				element('strong', { textContent: sample.title })),
			element('p', { textContent: sample.text }),
			element('small', {},
				`${sample.renderer === 'mobile' ? 'Mobile' : 'Forward+'} · `,
				element('a', { href: `samples/${sample.id}/credits.txt`, textContent: 'credits' }))))))));
}

function showBuilds() {
	const names = { threads: 'With threads', single: 'Without threads' };
	const box = document.getElementById('build');
	box.hidden = false;
	box.replaceChildren(...Object.entries(names).map(([name, text]) => {
		const input = element('input', { type: 'radio', name: 'build', value: name, checked: name === build });
		input.addEventListener('change', () => {
			build = name;
			localStorage.setItem('build', name);
			showSamples();
		});
		return element('label', {}, input, text);
	}));
}

document.getElementById('unsupported').hidden = Boolean(navigator.gpu);
document.getElementById('commit').textContent = `(commit ${CATALOG.commit.slice(0, 10)})`;
if (threads) {
	showBuilds();
}
showSamples();
