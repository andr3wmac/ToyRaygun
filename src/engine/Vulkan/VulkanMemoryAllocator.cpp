/*
 * Toy Raygun
 * MIT License: https://github.com/andr3wmac/ToyRaygun/LICENSE
 *
 * Implementation unit for the Vulkan Memory Allocator (VMA) single header library.
 */

// bx's MSVC compat inttypes.h (lib/bx/include/compat/msvc) shadows the system one and only
// defines the PRIu32/PRIu64 format macros VMA uses when this is set.
#ifndef __STDC_FORMAT_MACROS
#define __STDC_FORMAT_MACROS
#endif

// Vulkan functions are loaded at runtime by volk, so VMA must fetch them dynamically
// rather than linking against the loader's static prototypes.
#include <volk.h>

#define VMA_STATIC_VULKAN_FUNCTIONS 0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1
#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>
