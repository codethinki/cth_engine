#include "cvk/data/img/image.hpp"

#include "cvk/base/allocator.hpp"
#include "cvk/base/core.hpp"
#include "cvk/data/buffer/base_buffer.hpp"
#include "cvk/render/cmd/cmd_buffer.hpp"
#include "cvk/render/sync/barrier.hpp"
#include "cvk/utility/vk_exceptions.hpp"

#include <algorithm>
#include <bit>


namespace cvk {
Image::Image(Core const& core, Config const& config) : _handle{core}, _config{config} {
    Config::debug_check(config);
}

Image::Image(Core const& core, Config const& config, State const& state) : Image{core, config} {
    wrap(state);
}

Image::Image(Core const& core, Config const& config, VkExtent2D extent) : Image{core, config} {
    create(extent);
}

void Image::wrap(State const& state) {
    Core::debug_check(core());

    optDestroy();

    _handle.reset(state.vkImage.get(), core());
    if(state.memory.has_value())
        _memoryOpt.emplace(core(), _config.memory, *state.memory);
    _extent = state.extent;
}

void Image::create(VkExtent2D extent) {
    Core::debug_check(core());
    CTH_CRITICAL(
        (_config.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) != 0 && extent.width != extent.height,
        "a cube compatible image needs a square extent"
    ) {}

    optDestroy();

    auto const imageInfo = _config.createInfo(extent);
    auto const allocationInfo = _config.memory.createInfo();

    VkImage vkImage = VK_NULL_HANDLE;
    VmaAllocation vmaAllocation = VK_NULL_HANDLE;
    auto const result = vmaCreateImage(
        core().allocator().get(),
        &imageInfo,
        &allocationInfo,
        &vkImage,
        &vmaAllocation,
        nullptr
    );

    CTH_STABLE_ERR(result != VK_SUCCESS, "failed to create image") {
        forget();
        throw cvk::vk_result_exception{result, details->exception()};
    }

    _handle.reset(vkImage, core());
    _memoryOpt.emplace(core(), _config.memory, Memory::State{vmaAllocation});
    _extent = extent;
}

void Image::destroy() {
    debug_check(*this);

    _handle.reset();

    forget();
}

Image::State Image::release() {
    debug_check(*this);

    State state{
        .vkImage = _handle.release(),
        .extent = _extent,
        .memory = std::nullopt,
    };
    if(_memoryOpt.has_value())
        state.memory = _memoryOpt->release();

    forget();
    return state;
}

void Image::copy(
    BaseCmdBuffer const& cmdBuffer,
    BaseBuffer const& src,
    size_t srcOffset,
    uint32_t mipLevel,
    VkImageLayout layout
) const {
    auto const region = bufferCopy(cmdBuffer, src, srcOffset, mipLevel);
    BaseBuffer::debug_check_usage(src, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    debug_check_usage(*this, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    CTH_CRITICAL(
        layout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && layout != VK_IMAGE_LAYOUT_GENERAL,
        "mip level must be in VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL or VK_IMAGE_LAYOUT_GENERAL, got {}",
        layout
    ) {}

    VkCopyBufferToImageInfo2 const info{
        .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2,
        .pNext = nullptr,
        .srcBuffer = src.get(),
        .dstImage = get(),
        .dstImageLayout = layout,
        .regionCount = 1,
        .pRegions = &region,
    };
    core().functions()->vkCmdCopyBufferToImage2(cmdBuffer.get(), &info);
}

void Image::copyTo(
    BaseCmdBuffer const& cmdBuffer,
    BaseBuffer const& dst,
    size_t dstOffset,
    uint32_t mipLevel,
    VkImageLayout layout
) const {
    auto const region = bufferCopy(cmdBuffer, dst, dstOffset, mipLevel);
    BaseBuffer::debug_check_usage(dst, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    debug_check_usage(*this, VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    CTH_CRITICAL(
        layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && layout != VK_IMAGE_LAYOUT_GENERAL,
        "mip level must be in VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL or VK_IMAGE_LAYOUT_GENERAL, got {}",
        layout
    ) {}

    VkCopyImageToBufferInfo2 const info{
        .sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,
        .pNext = nullptr,
        .srcImage = get(),
        .srcImageLayout = layout,
        .dstBuffer = dst.get(),
        .regionCount = 1,
        .pRegions = &region,
    };
    core().functions()->vkCmdCopyImageToBuffer2(cmdBuffer.get(), &info);
}

void Image::blitMipLevels(
    BaseCmdBuffer const& cmdBuffer,
    uint32_t firstMipLevel,
    uint32_t mipLevels,
    VkFilter filter
) const {
    BaseCmdBuffer::debug_check_recording(cmdBuffer);
    debug_check_usage(*this, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    debug_check_mip_range(*this, firstMipLevel, mipLevels);
    CTH_CRITICAL(firstMipLevel == 0, "mip level 0 has no level before it to blit from") {}

    auto const levels = mipCount(firstMipLevel, mipLevels);

    auto const corner = [this](uint32_t mipLevelIdx) {
        auto const extent = mip_extent(_extent, mipLevelIdx);
        return VkOffset3D{
            static_cast<int32_t>(extent.width),
            static_cast<int32_t>(extent.height),
            1
        };
    };
    // the level is written, the next blit reads it
    auto const toSrc = [&](uint32_t mipLevelIdx) {
        Barrier barrier{};
        barrier.addTransition(
            *this,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            Barrier::INFERRED_SHADER_STAGES,
            mipLevelIdx,
            1
        );
        barrier.execute(cmdBuffer);
    };

    for(uint32_t mipLevelIdx = firstMipLevel; mipLevelIdx < firstMipLevel + levels; ++mipLevelIdx) {
        toSrc(mipLevelIdx - 1);

        VkImageBlit2 const region{
            .sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2,
            .pNext = nullptr,
            .srcSubresource = subresourceLayers(mipLevelIdx - 1),
            .srcOffsets = {{0, 0, 0}, corner(mipLevelIdx - 1)},
            .dstSubresource = subresourceLayers(mipLevelIdx),
            .dstOffsets = {{0, 0, 0}, corner(mipLevelIdx)},
        };
        VkBlitImageInfo2 const info{
            .sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2,
            .pNext = nullptr,
            .srcImage = get(),
            .srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .dstImage = get(),
            .dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .regionCount = 1,
            .pRegions = &region,
            .filter = filter,
        };
        core().functions()->vkCmdBlitImage2(cmdBuffer.get(), &info);
    }
    toSrc(firstMipLevel + levels - 1);
}

VkBufferImageCopy2 Image::bufferCopy(
    BaseCmdBuffer const& cmdBuffer,
    BaseBuffer const& buffer,
    size_t bufferOffset,
    uint32_t mipLevel
) const {
    debug_check(*this);
    BaseBuffer::debug_check(buffer);
    BaseCmdBuffer::debug_check_recording(cmdBuffer);
    CTH_CRITICAL(mipLevel >= mipLevels(), "mip level must lie in the image") {}
    CTH_CRITICAL(!std::has_single_bit(aspectMask()), "a copy needs exactly one aspect") {}

    auto const extent = mip_extent(_extent, mipLevel);
    return VkBufferImageCopy2{
        .sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
        .pNext = nullptr,
        .bufferOffset = bufferOffset,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = subresourceLayers(mipLevel),
        .imageOffset = {0, 0, 0},
        .imageExtent = {extent.width, extent.height, 1},
    };
}

void destroy(DeviceTable table, VkImage vkImage) {
    CTH_WARN(vkImage == VK_NULL_HANDLE, "vkImage invalid (VK_NULL_HANDLE)") {}

    table->vkDestroyImage(table.device(), vkImage, nullptr);
}

void Image::forget() {
    _memoryOpt.reset();
    _extent = {};
}
}
