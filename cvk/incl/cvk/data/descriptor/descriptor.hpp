#pragma once
#include "image_descriptor.hpp"

#include "cvk/data/img/sampler_config.hpp"

#include <volk.h>

#include <cth/meta/concepts.hpp>

#include <concepts>
#include <type_traits>


namespace cvk {
class ResourceHeap;
class SamplerHeap;

/**
 * descriptor type of a heap
 * @details `ResourceHeap`: `SampledImageDescriptor`, `StorageImageDescriptor`, `InputAttachmentDescriptor`
 * @details `SamplerHeap`: `SamplerConfig`
 */
template<class T>
concept descriptor = cth::mta::is_any_of<
    T,
    SampledImageDescriptor,
    StorageImageDescriptor,
    InputAttachmentDescriptor,
    SamplerConfig>;

/**
 * heap of the descriptor type
 * @details `type`: `SamplerHeap` for `SamplerConfig`, else `ResourceHeap`
 */
template<descriptor T>
struct heap_of {
    using type = std::conditional_t<std::same_as<T, SamplerConfig>, SamplerHeap, ResourceHeap>;
};

template<descriptor T>
using heap_of_t = typename heap_of<T>::type;

/**
 * descriptor type of the heap
 */
template<class T, class Heap>
concept descriptor_of = descriptor<T> && std::same_as<heap_of_t<T>, Heap>;
}

namespace cvk::dev {
/** image descriptors with `Sampled` 2: with and without `NonWritable` */
template<descriptor T>
inline constexpr VkSpirvResourceTypeFlagsEXT resource_mask = [] {
    if constexpr(std::same_as<T, SampledImageDescriptor>)
        return VK_SPIRV_RESOURCE_TYPE_SAMPLED_IMAGE_BIT_EXT;
    else if constexpr(std::same_as<T, SamplerConfig>)
        return VK_SPIRV_RESOURCE_TYPE_SAMPLER_BIT_EXT;
    else
        return VK_SPIRV_RESOURCE_TYPE_READ_ONLY_IMAGE_BIT_EXT
            | VK_SPIRV_RESOURCE_TYPE_READ_WRITE_IMAGE_BIT_EXT;
}();
}
