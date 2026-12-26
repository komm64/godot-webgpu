/**************************************************************************/
/*  web_callback.h                                                        */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "godot_js.h"

#include "core/object/callable_mp.h"
#include "core/os/thread.h"

#ifdef WEBGPU_ENABLED
// Whether events deferred during a GPU wait are still in the message queue.
inline bool web_callback_queued = false;

inline void web_callback_queue_flushed() {
	web_callback_queued = false;
}
#endif

// A JavaScript event arriving during a GPU wait must not run engine code mid-frame,
// and an event arriving later must not overtake the ones that were deferred.
inline bool web_callback_must_defer() {
#ifdef PROXY_TO_PTHREAD_ENABLED
	if (!Thread::is_main_thread()) {
		return true;
	}
#endif
#ifdef WEBGPU_ENABLED
	if (!web_callback_queued && godot_js_webgpu_is_suspended()) {
		// Runs right before the first deferred event.
		web_callback_queued = true;
		callable_mp_static(&web_callback_queue_flushed).call_deferred();
	}
	return web_callback_queued;
#else
	return false;
#endif
}

// A promising WebAssembly export returns a Promise, so pass the return value to JS before returning.
inline int web_callback_return(int p_value) {
#ifdef WEBGPU_ENABLED
	godot_js_webgpu_callback_return(p_value);
#endif
	return p_value;
}
