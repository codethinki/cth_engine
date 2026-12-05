#pragma once
#include "descriptor.hpp"

#include "cvk/data/buffer/base_buffer.hpp"

#include <volk.h>

#include <cth/io/log.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>


namespace cvk {
class Core;

/**
 * descriptor heap
 * @details base of `ResourceHeap` and `SamplerHeap`
 * @details
 * - owns a buffer with the memory and the layout of the descriptors
 * - the descriptors follow each other, the reserved range of the driver lies at the end
 * @see `BaseCmdBuffer::bind()`
 */
class BaseHeap {
public:
    /**
     * destroys the heap buffer and forgets
     * @pre `created()`
     * @pre the gpu does not use the heap
     */
    void destroy();

    /**
     * if `created()` -> calls `destroy()`
     */
    void optDestroy() {
        if(created())
            destroy();
    }

    /**
     * @return the whole heap with its reserved range
     * @pre `created()`
     */
    [[nodiscard]] VkBindHeapInfoEXT bindInfo() const;

    [[nodiscard]] constexpr bool created() const { return _buffer.created(); }
    [[nodiscard]] constexpr Core const& core() const { return _buffer.core(); }

protected:
    /**
     * what the heap type decides about the heap buffer
     */
    struct Layout {
        std::string_view name; ///< of the heap in the messages
        size_t descriptors;
        size_t descriptorSize; ///< aligned to `descriptorAlignment` -> `stride()`
        size_t descriptorAlignment;
        size_t reservedAlignment;
        size_t reservedSize;
        size_t alignment; ///< of the heap
        size_t maxSize; ///< of the heap, with the reserved range
    };

    /**
     * base constructor
     */
    explicit BaseHeap(Core const&);

    /**
     * @note calls `optDestroy()`
     */
    ~BaseHeap() { optDestroy(); }

    /**
     * creates the heap buffer
     * @pre `Core::created()`
     * @pre `Layout::descriptors > 0`
     * @post `created()`
     * @note calls `optDestroy()`
     * @throws cvk::cvk_exception reason: the heap size exceeds `Layout::maxSize`
     * @throws cvk::vk_result_exception result of `vmaCreateBuffer()`
     */
    void create(Layout const&);

    /**
     * maps a shader array of `Descriptor` onto the descriptors from `offset`
     */
    template<descriptor Descriptor>
    [[nodiscard]] constexpr VkDescriptorSetAndBindingMappingEXT mapping(
        uint32_t set,
        uint32_t binding,
        size_t offset
    ) const;

    /**
     * maps a shader variable of `Descriptor` onto the descriptor at an index in the push data
     * @details index 0 -> the descriptor at `offset`
     */
    template<descriptor Descriptor>
    [[nodiscard]] constexpr VkDescriptorSetAndBindingMappingEXT pushMapping(
        uint32_t set,
        uint32_t binding,
        uint32_t pushOffset,
        size_t offset
    ) const;

    /**
     * @return the host memory of the descriptor at `offset`
     */
    [[nodiscard]] VkHostAddressRangeEXT cell(size_t offset) const;

    /**
     * makes the host write of the descriptor at `offset` visible to the device
     */
    void flushCell(size_t offset) const { _buffer.flush({.offset = offset, .size = _stride}); }

    /**
     * @return bytes from descriptor to descriptor
     */
    [[nodiscard]] constexpr size_t stride() const { return _stride; }

private:
    template<descriptor Descriptor>
    [[nodiscard]] static constexpr VkDescriptorSetAndBindingMappingEXT bindingMapping(
        uint32_t set,
        uint32_t binding,
        VkDescriptorMappingSourceEXT source,
        VkDescriptorMappingSourceDataEXT const& sourceData
    );

    void forget();

    BaseBuffer _buffer;
    size_t _stride = 0;
    size_t _reservedOffset = 0;
    size_t _reservedSize = 0;

public:
    BaseHeap(BaseHeap const& other) = delete;
    BaseHeap(BaseHeap&& other) noexcept = default;
    BaseHeap& operator=(BaseHeap const& other) = delete;
    BaseHeap& operator=(BaseHeap&& other) noexcept = default;

    static constexpr void debug_check(BaseHeap const&);

    /**
     * checks `created()`, the offset and the stride fit into the 32 bits of a mapping
     */
    static constexpr void debug_check_mapping(BaseHeap const&, size_t offset);
};
}

namespace cvk {
template<descriptor Descriptor>
constexpr VkDescriptorSetAndBindingMappingEXT BaseHeap::mapping(
    uint32_t set,
    uint32_t binding,
    size_t offset
) const {
    debug_check_mapping(*this, offset);

    return bindingMapping<Descriptor>(
        set,
        binding,
        VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_CONSTANT_OFFSET_EXT,
        VkDescriptorMappingSourceDataEXT{
            .constantOffset = {
                .heapOffset = static_cast<uint32_t>(offset),
                .heapArrayStride = static_cast<uint32_t>(_stride),
                .pEmbeddedSampler = nullptr,
                .samplerHeapOffset = 0,
                .samplerHeapArrayStride = 0,
            },
        }
    );
}

template<descriptor Descriptor>
constexpr VkDescriptorSetAndBindingMappingEXT BaseHeap::pushMapping(
    uint32_t set,
    uint32_t binding,
    uint32_t pushOffset,
    size_t offset
) const {
    debug_check_mapping(*this, offset);
    CTH_CRITICAL(
        pushOffset % 4 != 0,
        "the push offset must be a multiple of 4, got {}",
        pushOffset
    ) {}

    return bindingMapping<Descriptor>(
        set,
        binding,
        VK_DESCRIPTOR_MAPPING_SOURCE_HEAP_WITH_PUSH_INDEX_EXT,
        VkDescriptorMappingSourceDataEXT{
            .pushIndex = {
                .heapOffset = static_cast<uint32_t>(offset),
                .pushOffset = pushOffset,
                .heapIndexStride = static_cast<uint32_t>(_stride),
                .heapArrayStride = static_cast<uint32_t>(_stride),
                .pEmbeddedSampler = nullptr,
                .useCombinedImageSamplerIndex = VK_FALSE,
                .samplerHeapOffset = 0,
                .samplerPushOffset = 0,
                .samplerHeapIndexStride = 0,
                .samplerHeapArrayStride = 0,
            },
        }
    );
}

template<descriptor Descriptor>
constexpr VkDescriptorSetAndBindingMappingEXT BaseHeap::bindingMapping(
    uint32_t set,
    uint32_t binding,
    VkDescriptorMappingSourceEXT source,
    VkDescriptorMappingSourceDataEXT const& sourceData
) {
    return VkDescriptorSetAndBindingMappingEXT{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_AND_BINDING_MAPPING_EXT,
        .pNext = nullptr,
        .descriptorSet = set,
        .firstBinding = binding,
        .bindingCount = 1,
        .resourceMask = dev::resource_mask<Descriptor>,
        .source = source,
        .sourceData = sourceData,
    };
}

constexpr void BaseHeap::debug_check(BaseHeap const& heap) {
    CTH_CRITICAL(!heap.created(), "descriptor heap must be created") {}
}

constexpr void BaseHeap::debug_check_mapping(BaseHeap const& heap, size_t offset) {
    debug_check(heap);
    CTH_CRITICAL(
        std::max(offset, heap._stride) > std::numeric_limits<uint32_t>::max(),
        "offset and stride must fit into 32 bits, got {}, {}",
        offset,
        heap._stride
    ) {}
}
}
