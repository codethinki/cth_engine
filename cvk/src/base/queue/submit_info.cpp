#include "cvk/base/queue/submit_info.hpp"

#include "cvk/render/sync/semaphore.hpp"
#include "cvk/render/sync/timeline_semaphore.hpp"

#include <cth/io/log.hpp>

#include <concepts>
#include <variant>


namespace cvk {
VkSemaphoreSubmitInfo SemaphoreSubmitInfo::waitInfo() const {
    return vkInfo(&TimelineSemaphore::value);
}

VkSemaphoreSubmitInfo SemaphoreSubmitInfo::signalInfo() const {
    return vkInfo(&TimelineSemaphore::next);
}

VkSemaphoreSubmitInfo SemaphoreSubmitInfo::vkInfo(
    uint64_t (TimelineSemaphore::*resolveValue)() const
) const {
    VkSemaphoreSubmitInfo info{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .pNext = nullptr,
        .semaphore = VK_NULL_HANDLE,
        .value = 0,
        .stageMask = stages,
        .deviceIndex = 0,
    };
    std::visit(
        [&]<class T>(cth::ref_wrapper<T const> semaphore) {
            T::debug_check(semaphore);
            info.semaphore = semaphore->get();

            if constexpr(std::same_as<T, TimelineSemaphore>)
                info.value = value.has_value() ? *value : (semaphore.get().*resolveValue)();
            else
                CTH_CRITICAL(value.has_value(), "binary semaphores have no value") {}
        },
        semaphore
    );
    return info;
}
}
