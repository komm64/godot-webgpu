/**************************************************************************/
/*  spirv_cross_wgsl_wrapper.h                                            */
/**************************************************************************/
/*                       This file is part of:                            */
/*                           GODOT ENGINE                                 */
/*                      https://godotengine.org                           */
/**************************************************************************/
/* Thin wrapper around spirv-cross-wgsl (SPIR-V to WGSL backend of a      */
/* SPIRV-Cross fork) so that Godot driver code never includes             */
/* spirv-cross headers directly.  Same contract as tint_wrapper.h.        */
/**************************************************************************/

#ifndef SPIRV_CROSS_WGSL_WRAPPER_H
#define SPIRV_CROSS_WGSL_WRAPPER_H

#include <cstddef>
#include <cstdint>

// Convert SPIR-V binary to WGSL text.
// On success: returns a malloc'd null-terminated string (caller must free).
// On failure: returns nullptr and writes an error message to *r_error
//             (also malloc'd, caller must free).
char *spirv_cross_wgsl_spirv_to_wgsl(const uint32_t *p_spirv_words, size_t p_word_count, char **r_error);

#endif // SPIRV_CROSS_WGSL_WRAPPER_H
