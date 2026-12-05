#include "cvk/render/sync/barrier.hpp"

#include "cvk/base/core.hpp"
#include "cvk/data/buffer/base_buffer.hpp"
#include "cvk/data/img/image.hpp"
#include "cvk/data/img/image_view.hpp"
#include "cvk/render/cmd/cmd_buffer.hpp"

#include <cth/io/log.hpp>

#include <algorithm>
#include <bit>


namespace cvk {
void Barrier::add(BaseBuffer const& buffer, BufferInfo const& info) {
    BaseBuffer::debug_check(buffer);
    CTH_CRITICAL(
        info.offset > buffer.size()
        || (info.size != VK_WHOLE_SIZE && info.size > buffer.size() - info.offset),
        "range must lie in the buffer ({}), got {} from {}",
        buffer.size(),
        info.size,
        info.offset
    ) {}

    add(buffer.get(), info);
}

void Barrier::add(Image const& image, ImageInfo const& info) {
    Image::debug_check_mip_range(image, info.firstMipLevel, info.mipLevels);
    Image::debug_check_layer_range(image, info.firstArrayLayer, info.arrayLayers);

    add(image.get(), image.aspectMask(), info);
}

void Barrier::addTransition(
    Image const& image,
    VkImageLayout newLayout,
    VkImageLayout oldLayout,
    VkPipelineStageFlags2 shaderStages,
    uint32_t firstMipLevel,
    uint32_t mipLevels
) {
    auto const transition = layout_transition(
        newLayout,
        oldLayout,
        image.aspectMask(),
        shaderStages
    );
    CTH_CRITICAL(
        !transition.has_value(),
        "layout transition {} -> {} has no scope for a layout, use add() with scopes",
        oldLayout,
        newLayout
    ) {}

    add(
        image,
        ImageInfo::LayoutTransition(
            newLayout,
            oldLayout,
            transition->dst,
            transition->src,
            firstMipLevel,
            mipLevels
        )
    );
}

void Barrier::execute(BaseCmdBuffer const& cmdBuffer) const {
    BaseCmdBuffer::debug_check_recording(cmdBuffer);

    if(cmdBuffer.insideRendering())
        debug_check_rendering(*this, cmdBuffer);

    VkDependencyInfo const dependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .pNext = nullptr,
        .dependencyFlags = flags,
        .memoryBarrierCount = static_cast<uint32_t>(memory.size()),
        .pMemoryBarriers = memory.data(),
        .bufferMemoryBarrierCount = static_cast<uint32_t>(buffers.size()),
        .pBufferMemoryBarriers = buffers.data(),
        .imageMemoryBarrierCount = static_cast<uint32_t>(images.size()),
        .pImageMemoryBarriers = images.data(),
    };
    cmdBuffer.core().functions()->vkCmdPipelineBarrier2(cmdBuffer.get(), &dependency);
}

void Barrier::debug_check_rendering(Barrier const& barrier, BaseCmdBuffer const& cmdBuffer) {
    auto const any = [&barrier](auto const& test) {
        return std::ranges::any_of(barrier.memory, test)
            || std::ranges::any_of(barrier.buffers, test)
            || std::ranges::any_of(barrier.images, test);
    };
    auto const usesOtherStages = [](auto const& vkBarrier) {
        constexpr VkPipelineStageFlags2 framebufferStages = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT
            | VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT
            | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT
            | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        return ((vkBarrier.srcStageMask | vkBarrier.dstStageMask) & ~framebufferStages) != 0;
    };
    auto const hasSrcStages = [](auto const& vkBarrier) {
        return vkBarrier.srcStageMask != VK_PIPELINE_STAGE_2_NONE;
    };
    auto const transfers = [](auto const& vkBarrier) {
        return vkBarrier.srcQueueFamilyIndex != vkBarrier.dstQueueFamilyIndex;
    };
    auto const transitions = [](VkImageMemoryBarrier2 const& vkBarrier) {
        return vkBarrier.oldLayout != vkBarrier.newLayout;
    };
    // a continuing secondary does not know the attachment images
    auto const attached = [renderingPtr = cmdBuffer.rendering()](VkImage vkImage) {
        if(renderingPtr == nullptr)
            return false;
        auto const uses = [vkImage](RenderingAttachment const& attachment) {
            return attachment.view->image().get() == vkImage
                || (attachment.resolveViewPtr != nullptr
                    && attachment.resolveViewPtr->image().get() == vkImage);
        };
        return std::ranges::any_of(renderingPtr->colorAttachments, uses)
            || (renderingPtr->depthAttachment.has_value() && uses(*renderingPtr->depthAttachment))
            || (renderingPtr->stencilAttachment.has_value()
                && uses(*renderingPtr->stencilAttachment));
    };
    auto const leavesLocalRead = [&attached](VkImageMemoryBarrier2 const& vkBarrier) {
        return vkBarrier.newLayout != VK_IMAGE_LAYOUT_RENDERING_LOCAL_READ_KHR
            && vkBarrier.newLayout != VK_IMAGE_LAYOUT_GENERAL && attached(vkBarrier.image);
    };

    CTH_CRITICAL(
        any(usesOtherStages),
        "barriers inside a rendering must only use framebuffer space stages"
    ) {}
    CTH_CRITICAL(
        (barrier.flags & VK_DEPENDENCY_BY_REGION_BIT) == 0 && any(hasSrcStages),
        "barriers inside a rendering need VK_DEPENDENCY_BY_REGION_BIT"
    ) {}
    CTH_CRITICAL(
        (barrier.flags & VK_DEPENDENCY_VIEW_LOCAL_BIT) == 0
        && std::popcount(cmdBuffer.renderingViewMask()) > 1,
        "barriers inside a rendering with more than one view need VK_DEPENDENCY_VIEW_LOCAL_BIT"
    ) {}
    CTH_CRITICAL(
        std::ranges::any_of(barrier.buffers, transfers)
        || std::ranges::any_of(barrier.images, transfers),
        "barriers inside a rendering have no queue family ownership transfer"
    ) {}
    CTH_CRITICAL(
        std::ranges::any_of(barrier.images, transitions),
        "barriers inside a rendering have no layout transition"
    ) {}
    CTH_CRITICAL(
        std::ranges::any_of(barrier.images, leavesLocalRead),
        "attachments inside a rendering must be in the rendering local read or general layout, "
        "got {}",
        std::ranges::find_if(barrier.images, leavesLocalRead)->newLayout
    ) {}
}
}
