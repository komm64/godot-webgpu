/**************************************************************************/
/*  web_jspi.h                                                            */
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

// Emscripten imports implemented by library_godot_jspi.js.
extern "C" {
extern int godot_js_jspi_main_loop_start(void (*p_callback)());
extern void godot_js_jspi_main_loop_stop();
extern void godot_js_jspi_wait();
extern void godot_js_jspi_wake();
}

// Waiting on the main thread with JavaScript Promise Integration (JSPI).
// The browser keeps running while the frame waits; where JSPI is unavailable
// web_jspi_can_wait() is false and callers keep their synchronous path.

bool web_jspi_can_wait();
// Returns after the next web_jspi_wake().
void web_jspi_wait();
void web_jspi_wake();

enum WebBootTraceSite {
	WEB_BOOT_TRACE_PIPELINE_WAIT = 1,
	WEB_BOOT_TRACE_READBACK_WAIT = 2,
	WEB_BOOT_TRACE_PIPELINE_SYNC_BUILD = 3,
	WEB_BOOT_TRACE_PRESENT = 4,
};

void web_boot_trace_note(int p_site, int p_arg = 0);
