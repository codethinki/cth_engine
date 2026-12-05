#include "cvk/data/descriptor/resource_heap.hpp"

#include "cvk/base/core.hpp"
#include "cvk/base/physical_device.hpp"
#include "cvk/utility/vk_exceptions.hpp"

#include <algorithm>


namespace cvk {
ResourceHeap::ResourceHeap(Core const& core, Config const& config) : BaseHeap{core},
    _config{config} {}

ResourceHeap::ResourceHeap(Core const& core, Config const& config, create_t) : ResourceHeap{
    core,
    config
} { create(); }

void ResourceHeap::create() {
    Core::debug_check(core());

    auto const [sampledImages, storageImages, inputAttachments] = _config;
    auto const& properties = core().physicalDevice().descriptorHeapProperties();

    BaseHeap::create(
        Layout{
            .name = "resource",
            .descriptors = size_t{sampledImages} + storageImages + inputAttachments,
            .descriptorSize = properties.imageDescriptorSize,
            .descriptorAlignment = properties.imageDescriptorAlignment,
            .reservedAlignment = std::max(
                properties.bufferDescriptorAlignment,
                properties.imageDescriptorAlignment
            ),
            .reservedSize = properties.minResourceHeapReservedRange,
            .alignment = properties.resourceHeapAlignment,
            .maxSize = properties.maxResourceHeapSize,
        }
    );
}

void ResourceHeap::write(uint32_t idx, SampledImageDescriptor const& descriptor) {
    write(idx, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, descriptor);
}

void ResourceHeap::write(uint32_t idx, StorageImageDescriptor const& descriptor) {
    write(idx, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, descriptor);
}

void ResourceHeap::write(uint32_t idx, InputAttachmentDescriptor const& descriptor) {
    write(idx, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, descriptor);
}

template<descriptor_of<ResourceHeap> Descriptor>
void ResourceHeap::write(uint32_t idx, VkDescriptorType type, Descriptor const& descriptor) {
    debug_check(*this);
    CTH_CRITICAL(
        idx >= DescriptorSpan<Descriptor>{*this}.size(),
        "index must lie in the descriptors of the type, got {} of {}",
        idx,
        DescriptorSpan<Descriptor>{*this}.size()
    ) {}
    auto const& [image, view, layout] = descriptor;
    ImageViewConfig::debug_check(view, *image);

    auto const viewInfo = view.createInfo(*image);
    VkImageDescriptorInfoEXT const imageInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_DESCRIPTOR_INFO_EXT,
        .pNext = nullptr,
        .pView = &viewInfo,
        .layout = layout,
    };
    VkResourceDescriptorInfoEXT const info{
        .sType = VK_STRUCTURE_TYPE_RESOURCE_DESCRIPTOR_INFO_EXT,
        .pNext = nullptr,
        .type = type,
        .data = {.pImage = &imageInfo},
    };
    auto const cellOffset = offset<Descriptor>() + idx * stride();
    auto const cell = this->cell(cellOffset);

    auto const result = core().functions()->vkWriteResourceDescriptorsEXT(
        core().vkDevice(),
        1,
        &info,
        &cell
    );
    CVK_RESULT_STABLE_THROW(result != VK_SUCCESS, result, "failed to write the image descriptor") {}

    flushCell(cellOffset);
}
}
