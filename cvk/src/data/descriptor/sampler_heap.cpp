#include "cvk/data/descriptor/sampler_heap.hpp"

#include "cvk/base/core.hpp"
#include "cvk/base/physical_device.hpp"
#include "cvk/utility/vk_exceptions.hpp"

#include <algorithm>


namespace cvk {
SamplerHeap::SamplerHeap(Core const& core, Config const& config) : BaseHeap{core},
    _config{config} {}

SamplerHeap::SamplerHeap(Core const& core, Config const& config, create_t) : SamplerHeap{
    core,
    config
} { create(); }

void SamplerHeap::create() {
    Core::debug_check(core());

    auto const& properties = core().physicalDevice().descriptorHeapProperties();

    BaseHeap::create(
        Layout{
            .name = "sampler",
            .descriptors = _config.samplers,
            .descriptorSize = properties.samplerDescriptorSize,
            .descriptorAlignment = properties.samplerDescriptorAlignment,
            .reservedAlignment = properties.samplerDescriptorAlignment,
            .reservedSize = properties.minSamplerHeapReservedRange,
            .alignment = properties.samplerHeapAlignment,
            .maxSize = properties.maxSamplerHeapSize,
        }
    );
}

void SamplerHeap::write(uint32_t idx, SamplerConfig const& sampler) {
    debug_check(*this);
    CTH_CRITICAL(
        idx >= _config.samplers,
        "index must lie in the samplers, got {} of {}",
        idx,
        _config.samplers
    ) {}

    auto const limit = core().physicalDevice().limits().maxSamplerAnisotropy;
    CTH_WARN(
        sampler.maxAnisotropy > limit,
        "maxAnisotropy clamped to the device limit {}, got {}",
        limit,
        sampler.maxAnisotropy
    ) {}

    auto info = sampler.createInfo();
    info.maxAnisotropy = std::min(info.maxAnisotropy, limit);

    auto const cellOffset = idx * stride();
    auto const cell = this->cell(cellOffset);

    auto const result = core().functions()->vkWriteSamplerDescriptorsEXT(
        core().vkDevice(),
        1,
        &info,
        &cell
    );
    CVK_RESULT_STABLE_THROW(
        result != VK_SUCCESS,
        result,
        "failed to write the sampler descriptor"
    ) {}

    flushCell(cellOffset);
}
}
