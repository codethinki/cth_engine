#include "cvk/data/descriptor/base_heap.hpp"

#include "cvk/base/core.hpp"
#include "cvk/utility/vk_exceptions.hpp"

#include <cth/numeric.hpp>


namespace cvk {
namespace {
    constexpr BaseBuffer::Config BUFFER_CONFIG{
        .usage = VK_BUFFER_USAGE_DESCRIPTOR_HEAP_BIT_EXT
        | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
        .memory = {
            .flags = VMA_ALLOCATION_CREATE_MAPPED_BIT
            | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE,
        },
    };
}

void BaseHeap::destroy() {
    debug_check(*this);

    _buffer.destroy();

    forget();
}

VkBindHeapInfoEXT BaseHeap::bindInfo() const {
    debug_check(*this);

    return VkBindHeapInfoEXT{
        .sType = VK_STRUCTURE_TYPE_BIND_HEAP_INFO_EXT,
        .pNext = nullptr,
        .heapRange = {.address = _buffer.address().get(), .size = _buffer.size()},
        .reservedRangeOffset = _reservedOffset,
        .reservedRangeSize = _reservedSize,
    };
}

BaseHeap::BaseHeap(Core const& core) : _buffer{core, BUFFER_CONFIG} {}

void BaseHeap::create(Layout const& layout) {
    CTH_CRITICAL(
        layout.descriptors == 0,
        "{} heap must have at least one descriptor",
        layout.name
    ) {}

    optDestroy();

    auto const stride = cth::num::align_to(layout.descriptorSize, layout.descriptorAlignment);
    auto const reservedOffset = cth::num::align_to(
        layout.descriptors * stride,
        layout.reservedAlignment
    );
    auto const size = reservedOffset + layout.reservedSize;
    CVK_STABLE_THROW(
        size > layout.maxSize,
        "{} heap size exceeds the device limit, got {} of {}",
        layout.name,
        size,
        layout.maxSize
    ) {}

    auto config = BUFFER_CONFIG;
    config.memory.minAlignment = layout.alignment;
    _buffer = BaseBuffer{core(), config, size};

    CTH_WARN(
        (_buffer.memory()->properties() & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0,
        "{} heap memory is not device local, the gpu fetches the descriptors from host memory",
        layout.name
    ) {}

    _stride = stride;
    _reservedOffset = reservedOffset;
    _reservedSize = layout.reservedSize;
}

VkHostAddressRangeEXT BaseHeap::cell(size_t offset) const {
    auto const mapped = _buffer.memory()->mapped();
    CTH_CRITICAL(mapped.empty(), "the heap memory must be mapped") {}
    CTH_CRITICAL(
        offset + _stride > mapped.size(),
        "the cell must lie in the heap, got {} + {} of {}",
        offset,
        _stride,
        mapped.size()
    ) {}

    return VkHostAddressRangeEXT{.address = mapped.data() + offset, .size = _stride};
}

void BaseHeap::forget() {
    _stride = 0;
    _reservedOffset = 0;
    _reservedSize = 0;
}
}
