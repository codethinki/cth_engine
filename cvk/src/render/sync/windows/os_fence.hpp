#pragma once
#include "cvk/base/core.hpp"
#include "cvk/render/sync/fence.hpp"
#include "cvk/utility/constant/os_constants.hpp"
#include "cvk/utility/vk_exceptions.hpp"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <vulkan/vulkan_win32.h>

/**
 * @file windows/os_fence.hpp
 * windows implementation of `Fence::exportOsHandle()`, an opaque win32 handle
 * @attention only `os_fence.hpp` includes it, not a standalone header
 */
namespace cvk {
cth::os::unique_native_handle Fence::exportOsHandle() const {
    // volk loads platform functions only if it was built with the platform define
    auto const getHandle = reinterpret_cast<PFN_vkGetFenceWin32HandleKHR>(
        vkGetDeviceProcAddr(core().vkDevice(), "vkGetFenceWin32HandleKHR")
    );
    CVK_STABLE_THROW(getHandle == nullptr, "vkGetFenceWin32HandleKHR not available") {}

    VkFenceGetWin32HandleInfoKHR const info{
        .sType = VK_STRUCTURE_TYPE_FENCE_GET_WIN32_HANDLE_INFO_KHR,
        .pNext = nullptr,
        .fence = _handle.get(),
        .handleType = constants::OS_FENCE_HANDLE_TYPE,
    };
    HANDLE handle = nullptr;
    auto const result = getHandle(core().vkDevice(), &info, &handle);

    CVK_RESULT_STABLE_THROW(result != VK_SUCCESS, result, "failed to export the fence") {}

    return cth::os::unique_native_handle{handle};
}
}
