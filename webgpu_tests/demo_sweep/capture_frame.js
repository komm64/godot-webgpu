'use strict';

// Keeps a copy of the first frame that is not one flat color. A WebGPU canvas can only be read
// in the task that drew it, so the copy is made at each submit. The caller reports the engine's
// calls; nothing is patched here. See README.md.
globalThis.createFrameCapture = function (document, maxSide) {
	const CHECK_SIDE = 64;
	const copy = document.createElement('canvas').getContext('2d', { alpha: false });
	const check = document.createElement('canvas').getContext('2d', { alpha: false, willReadFrequently: true });
	check.canvas.width = CHECK_SIDE;
	check.canvas.height = CHECK_SIDE;
	let source = null;
	let copied = false; // The copy holds a frame of the latest acquisition.
	let done = false; // The copy holds the final picture.

	function draw(target, image) {
		const { width, height } = target.canvas;
		target.globalCompositeOperation = 'copy'; // Resizing resets it.
		target.imageSmoothingQuality = 'high';
		target.drawImage(image, 0, 0, width, height);
	}

	function hasContent() {
		draw(check, copy.canvas);
		const { data } = check.getImageData(0, 0, CHECK_SIDE, CHECK_SIDE);
		// Allow for rounding when scaling a flat color.
		return data.some((value, i) => i % 4 !== 3 && Math.abs(value - data[i % 4]) > 2);
	}

	return {
		// Call after each getCurrentTexture().
		acquire(canvas) {
			if (done) {
				return;
			}
			done = copied && hasContent();
			copied = false;
			// Without JSPI the driver also reads buffers through a canvas outside the page.
			source = done || canvas.isConnected === false ? null : canvas;
		},

		// Call after every GPUQueue.submit(). A frame can take several, so the last one wins.
		submit() {
			if (!source || !source.width || !source.height) {
				return;
			}
			const scale = Math.min(1, maxSide / Math.max(source.width, source.height));
			const width = Math.max(1, Math.round(source.width * scale));
			const height = Math.max(1, Math.round(source.height * scale));
			if (copy.canvas.width !== width || copy.canvas.height !== height) {
				copy.canvas.width = width;
				copy.canvas.height = height;
			}
			draw(copy, source);
			copied = true;
		},

		// Returns a JPEG data URL, or null if every frame so far was flat.
		picture() {
			return done || (copied && hasContent()) ? copy.canvas.toDataURL('image/jpeg') : null;
		},
	};
};
