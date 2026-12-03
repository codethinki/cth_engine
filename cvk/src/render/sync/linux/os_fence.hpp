#pragma once
#include "cvk/base/core.hpp"
#include "cvk/render/sync/fence.hpp"
#include "cvk/utility/constant/os_constants.hpp"
#include "cvk/utility/vk_exceptions.hpp"

#include <cth/os/exception.hpp>

/**
 * @file linux/os_fence.hpp
 * linux implementation of `Fence::exportOsHandle()`, a sync fd
 * @attention only `os_fence.hpp` includes it, not a standalone header
 */
namespace cvk {
cth::os::unique_native_handle Fence::exportOsHandle() const {
    VkFenceGetFdInfoKHR const info{
        .sType = VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR,
        .pNext = nullptr,
        .fence = _handle.get(),
        .handleType = constants::OS_FENCE_HANDLE_TYPE,
    };
    int handle = cth::os::invalid_handle();
    auto const result = core().functions()->vkGetFenceFdKHR(core().vkDevice(), &info, &handle);

    CVK_RESULT_STABLE_THROW(result != VK_SUCCESS, result, "failed to export the fence") {}

    cth::os::unique_native_handle exported{handle};

    // the export of a sync fd resets the fence (copy transference), the temporary import of a copy
    // gives the state back until the next reset
    // https://registry.khronos.org/vulkan/specs/latest/html/vkspec.html#synchronization-fences-importing
    // https://registry.khronos.org/vulkan/specs/latest/html/vkspec.html#VkImportFenceFdInfoKHR
    // exported -1: already signaled, the import of -1 signals the fence too
    cth::os::unique_native_handle copy{};
    try {
        if(exported)
            copy.reset(cth::os::duplicate_handle(exported.get()));
    }
    catch(cth::except::os_exception const& e) { throw cvk::cvk_exception{e}; }

    VkImportFenceFdInfoKHR const importInfo{
        .sType = VK_STRUCTURE_TYPE_IMPORT_FENCE_FD_INFO_KHR,
        .pNext = nullptr,
        .fence = _handle.get(),
        .flags = VK_FENCE_IMPORT_TEMPORARY_BIT,
        .handleType = constants::OS_FENCE_HANDLE_TYPE,
        .fd = copy.get(),
    };
    auto const importResult =
        core().functions()->vkImportFenceFdKHR(core().vkDevice(), &importInfo);

    // a failed import keeps the copy, its unique handle closes it
    CVK_RESULT_STABLE_THROW(
        importResult != VK_SUCCESS,
        importResult,
        "failed to import the copy of the fence"
    ) {}

    // the import owns the copy now
    [[maybe_unused]] auto const imported = copy.release();

    return exported;
}
}
