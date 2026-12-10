// SPDX-License-Identifier: MPL-2.0
// cheapib b1's game-thread part (b1_on/tag, the capture hooks gx2_core/cheapib call in the fast
// build) for non-Vulkan builds: the Vulkan backend includes cheapib_b1.h itself, where the
// definitions live; deko3d (Switch) has no such TU, so they are defined here instead (the
// render-replay parts stay compiled out without WWHD_HAS_VULKAN + WWHD_NATIVE_DRAW).
#ifndef WWHD_HAS_VULKAN
#include <deque>  // (cheapib_b1.h's Tag queue; the Vulkan backend TU gets it transitively)
#include "cheapib_b1.h"
#endif
