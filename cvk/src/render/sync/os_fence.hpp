#pragma once
#include <cth/os/osdef.hpp>

#ifdef CTH_PLATFORM_WINDOWS
#include "windows/os_fence.hpp"
#else
#include "linux/os_fence.hpp"
#endif

/**
 * @file os_fence.hpp
 * picks the implementation of `Fence::exportOsHandle()` for the os
 * @attention only `fence.cpp` includes it, not a standalone header
 */
