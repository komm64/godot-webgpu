'use strict';

const assert = require('node:assert/strict');
const { readFileSync } = require('node:fs');
const path = require('node:path');
const test = require('node:test');
const vm = require('node:vm');

const source = readFileSync(path.join(__dirname, 'capture_frame.js'), 'utf8');

// A canvas whose picture is a function of the position (0..1), so scaling needs no pixels.
class Canvas {
	constructor(paint = () => 0, width = 300, height = 150) {
		Object.assign(this, { paint, width, height, reads: 0, serialized: 0 });
	}

	getContext() {
		return {
			canvas: this,
			drawImage: (image) => {
				assert.ok(image.width && image.height, 'an empty canvas cannot be drawn');
				this.paint = image.paint;
			},
			getImageData: (x, y, width, height) => {
				this.reads++;
				const data = new Uint8ClampedArray(width * height * 4);
				for (let i = 0; i < width * height; i++) {
					data.fill(this.paint((i % width) / width, Math.floor(i / width) / height), i * 4, i * 4 + 3);
					data[i * 4 + 3] = 255;
				}
				return { data };
			},
		};
	}

	toDataURL(type) {
		this.serialized++;
		return `${type} ${this.width}x${this.height} ${this.paint.id}`;
	}
}

const flat = () => 40;
const frame = (id) => Object.assign((x) => x * 255, { id });

function setup(maxSide = 640) {
	const created = [];
	const document = {
		createElement() {
			created.push(new Canvas());
			return created.at(-1);
		},
	};
	const context = vm.createContext({});
	vm.runInContext(source, context);
	return {
		capture: context.createFrameCapture(document, maxSide),
		canvas: new Canvas(flat, 1280, 720),
		reads: () => created.reduce((sum, c) => sum + c.reads, 0),
		serialized: () => created.reduce((sum, c) => sum + c.serialized, 0),
	};
}

test('one acquisition is enough', () => {
	const { capture, canvas } = setup();
	capture.acquire(canvas);
	canvas.paint = frame('only');
	capture.submit();
	assert.equal(capture.picture(), 'image/jpeg 640x360 only');
	assert.equal(capture.picture(), 'image/jpeg 640x360 only');
});

test('without a drawn frame nothing is serialized', () => {
	const { capture, canvas, serialized } = setup();
	assert.equal(capture.picture(), null);
	capture.submit();
	assert.equal(capture.picture(), null);
	capture.acquire(canvas);
	assert.equal(capture.picture(), null);
	canvas.width = 0;
	capture.submit();
	assert.equal(capture.picture(), null);
	assert.equal(serialized(), 0);
});

test('the last submit of an acquisition wins, also after picture()', () => {
	const { capture, canvas, reads } = setup();
	capture.acquire(canvas);
	for (const id of ['partial', 'more']) {
		canvas.paint = frame(id);
		capture.submit();
	}
	assert.equal(reads(), 0, 'a submit must not read pixels back');
	assert.match(capture.picture(), / more$/);
	canvas.paint = frame('complete');
	capture.submit();
	assert.match(capture.picture(), / complete$/);
	canvas.paint = flat;
	capture.submit();
	assert.equal(capture.picture(), null);
});

test('flat frames are skipped and the first other one is kept', () => {
	const { capture, canvas, reads } = setup();
	for (const paint of [flat, flat, frame('first'), frame('second'), flat]) {
		capture.acquire(canvas);
		canvas.paint = paint;
		capture.submit();
	}
	assert.equal(reads(), 3, 'one check per acquisition until a frame is kept');
	assert.match(capture.picture(), / first$/);
});

test('an acquisition without a submit does not bring back a flat frame', () => {
	const { capture, canvas } = setup();
	capture.acquire(canvas);
	capture.submit();
	capture.acquire(canvas);
	assert.equal(capture.picture(), null);
});

test('rounding differences count as flat, a small detail does not', () => {
	const { capture, canvas } = setup();
	capture.acquire(canvas);
	canvas.paint = (x) => (x < 0.5 ? 40 : 41);
	capture.submit();
	assert.equal(capture.picture(), null);
	canvas.paint = Object.assign((x, y) => (x > 0.9 && y > 0.9 ? 60 : 40), { id: 'detail' });
	capture.submit();
	assert.match(capture.picture(), / detail$/);
});

test('the picture keeps the aspect ratio, is never enlarged and follows a resize', () => {
	const { capture, canvas } = setup(100);
	canvas.paint = frame('sized');
	capture.acquire(canvas);
	for (const [width, height, expected] of [[200, 400, '50x100'], [80, 60, '80x60'], [5000, 1, '100x1']]) {
		Object.assign(canvas, { width, height });
		capture.submit();
		assert.equal(capture.picture(), `image/jpeg ${expected} sized`);
	}
});

test('a canvas outside the page is not captured', () => {
	const { capture, canvas } = setup();
	const reader = Object.assign(new Canvas(frame('data')), { isConnected: false });
	capture.acquire(reader);
	capture.submit();
	assert.equal(capture.picture(), null);
	capture.acquire(Object.assign(canvas, { isConnected: true, paint: frame('game') }));
	capture.submit();
	assert.match(capture.picture(), / game$/);
});
