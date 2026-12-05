#include "jvk/sync/resource_tracker.hpp"

#include "cvk/data/buffer/base_buffer.hpp"
#include "cvk/data/img/image.hpp"


namespace jvk {
using cvk::BaseBuffer;
using cvk::Image;

void ResourceTracker::access(Image const& image, ImageAccess const& access, cvk::Barrier& barrier) {
    Image::debug_check_mip_range(image, access.firstMipLevel, access.mipLevels);

    ImageState const state{
        .layout = access.layout,
        .scope = {.stages = access.stages, .access = access.access},
    };
    recorded_image const next{
        .aspectMask = image.aspectMask(),
        .sharingMode = image.config().sharingMode(),
        .discard = access.discard,
        .states = {.firstOpt = state, .last = state},
    };

    auto const count = image.mipCount(access.firstMipLevel, access.mipLevels);
    for(uint32_t level = access.firstMipLevel; level < access.firstMipLevel + count; ++level)
        append(image_key_t{image.get(), level}, next, barrier);
}

void ResourceTracker::access(
    BaseBuffer const& buffer,
    BufferAccess const& access,
    cvk::Barrier& barrier
) {
    BaseBuffer::debug_check(buffer);

    BufferState const state{.scope = {.stages = access.stages, .access = access.access}};
    append(
        buffer.get(),
        recorded_buffer{
            .sharingMode = buffer.config().sharingMode(),
            .states = {.firstOpt = state, .last = state},
        },
        barrier
    );
}

void ResourceTracker::assume(
    Image const& image,
    ImageState const& state,
    uint32_t firstMipLevel,
    uint32_t mipLevels
) {
    Image::debug_check_mip_range(image, firstMipLevel, mipLevels);

    recorded_image const assumed{
        .aspectMask = image.aspectMask(),
        .sharingMode = image.config().sharingMode(),
        .states = {.firstOpt = std::nullopt, .last = state, .barrier = true},
    };

    auto const count = image.mipCount(firstMipLevel, mipLevels);
    for(uint32_t level = firstMipLevel; level < firstMipLevel + count; ++level) {
        auto const [it, inserted] = _images.try_emplace(image_key_t{image.get(), level}, assumed);
        if(!inserted)
            it->second.states.set(state);
    }
}

void ResourceTracker::assume(BaseBuffer const& buffer, BufferState const& state) {
    BaseBuffer::debug_check(buffer);

    auto const [it, inserted] = _buffers.try_emplace(
        buffer.get(),
        recorded_buffer{
            .sharingMode = buffer.config().sharingMode(),
            .states = {.firstOpt = std::nullopt, .last = state, .barrier = true},
        }
    );
    if(!inserted)
        it->second.states.set(state);
}

void ResourceTracker::extend(
    Image const& image,
    cvk::BarrierScope const& scope,
    uint32_t firstMipLevel,
    uint32_t mipLevels
) {
    Image::debug_check_mip_range(image, firstMipLevel, mipLevels);

    auto const count = image.mipCount(firstMipLevel, mipLevels);
    for(uint32_t level = firstMipLevel; level < firstMipLevel + count; ++level) {
        auto const it = _images.find(image_key_t{image.get(), level});
        if(it != _images.end())
            it->second.states.extend(scope);
    }
}

void ResourceTracker::append(ResourceTracker const& next, cvk::Barrier& barrier) {
    for(auto const& [key, image] : next._images)
        append(key, image, barrier);
    for(auto const& [vkBuffer, buffer] : next._buffers)
        append(vkBuffer, buffer, barrier);
}

std::optional<ImageState> ResourceTracker::first(VkImage vkImage, uint32_t mipLevel) const {
    auto const it = _images.find(image_key_t{vkImage, mipLevel});
    return it == _images.end() ? std::nullopt : it->second.states.firstOpt;
}

bool ResourceTracker::discards(VkImage vkImage, uint32_t mipLevel) const {
    auto const it = _images.find(image_key_t{vkImage, mipLevel});
    return it != _images.end() && it->second.discard;
}

std::optional<ImageState> ResourceTracker::last(VkImage vkImage, uint32_t mipLevel) const {
    auto const it = _images.find(image_key_t{vkImage, mipLevel});
    return it == _images.end() ? std::nullopt : std::optional{it->second.states.last};
}

std::optional<BufferState> ResourceTracker::first(VkBuffer vkBuffer) const {
    auto const it = _buffers.find(vkBuffer);
    return it == _buffers.end() ? std::nullopt : it->second.states.firstOpt;
}

std::optional<BufferState> ResourceTracker::last(VkBuffer vkBuffer) const {
    auto const it = _buffers.find(vkBuffer);
    return it == _buffers.end() ? std::nullopt : std::optional{it->second.states.last};
}

std::optional<ImageState> ResourceTracker::first(Image const& image, uint32_t mipLevel) const {
    return first(image.get(), mipLevel);
}

bool ResourceTracker::discards(Image const& image, uint32_t mipLevel) const {
    return discards(image.get(), mipLevel);
}

std::optional<ImageState> ResourceTracker::last(Image const& image, uint32_t mipLevel) const {
    return last(image.get(), mipLevel);
}

std::optional<BufferState> ResourceTracker::first(BaseBuffer const& buffer) const {
    return first(buffer.get());
}

std::optional<BufferState> ResourceTracker::last(BaseBuffer const& buffer) const {
    return last(buffer.get());
}

void ResourceTracker::erase(Image const& image) {
    for(uint32_t level = 0; level < image.mipLevels(); ++level)
        erase(image.get(), level);
}

void ResourceTracker::erase(BaseBuffer const& buffer) { erase(buffer.get()); }

void ResourceTracker::erase(VkImage vkImage, uint32_t mipLevel) {
    _images.erase(image_key_t{vkImage, mipLevel});
}

void ResourceTracker::erase(VkBuffer vkBuffer) { _buffers.erase(vkBuffer); }

bool ResourceTracker::contains(Image const& image) const {
    for(uint32_t level = 0; level < image.mipLevels(); ++level)
        if(_images.contains(image_key_t{image.get(), level}))
            return true;
    return false;
}

bool ResourceTracker::contains(BaseBuffer const& buffer) const {
    return _buffers.contains(buffer.get());
}

void ResourceTracker::append(
    image_key_t const& key,
    recorded_image const& next,
    cvk::Barrier& barrier
) {
    auto const [it, inserted] = _images.try_emplace(key, next);
    if(inserted)
        return;

    auto& states = it->second.states;
    // no first state: an assume() before the first access of next, no barrier
    auto const& firstOpt = next.states.firstOpt;
    bool const needsBarrier = firstOpt.has_value()
        && (next.discard || states.last.needsBarrier(*firstOpt));
    if(needsBarrier) {
        auto const [vkImage, mipLevel] = key;
        addImageBarrier(
            barrier,
            vkImage,
            next.aspectMask,
            states.last.barrierTo(*firstOpt, next.discard, mipLevel)
        );
    }
    states.append(next.states, needsBarrier);
}

void ResourceTracker::append(
    VkBuffer vkBuffer,
    recorded_buffer const& next,
    cvk::Barrier& barrier
) {
    auto const [it, inserted] = _buffers.try_emplace(vkBuffer, next);
    if(inserted)
        return;

    auto& states = it->second.states;
    // no first state: an assume() before the first access of next, no barrier
    auto const& firstOpt = next.states.firstOpt;
    bool const needsBarrier = firstOpt.has_value() && states.last.needsBarrier(*firstOpt);
    if(needsBarrier)
        barrier.add(vkBuffer, states.last.barrierTo(*firstOpt));
    states.append(next.states, needsBarrier);
}

void ResourceTracker::addImageBarrier(
    cvk::Barrier& barrier,
    VkImage vkImage,
    VkImageAspectFlags aspectMask,
    cvk::ImageBarrierInfo const& info
) {
    barrier.add(vkImage, aspectMask, info);

    auto& images = barrier.images;
    if(images.size() < 2)
        return;

    auto& last = images[images.size() - 2];
    auto const& next = images.back();
    auto& lastRange = last.subresourceRange;
    auto const& nextRange = next.subresourceRange;
    bool const continues = last.image == next.image && last.oldLayout == next.oldLayout
        && last.newLayout == next.newLayout
        && last.srcStageMask == next.srcStageMask && last.srcAccessMask == next.srcAccessMask
        && last.dstStageMask == next.dstStageMask && last.dstAccessMask == next.dstAccessMask
        && last.srcQueueFamilyIndex == next.srcQueueFamilyIndex
        && last.dstQueueFamilyIndex == next.dstQueueFamilyIndex
        && lastRange.aspectMask == nextRange.aspectMask
        && lastRange.baseArrayLayer == nextRange.baseArrayLayer
        && lastRange.layerCount == nextRange.layerCount
        && lastRange.levelCount != VK_REMAINING_MIP_LEVELS
        && lastRange.baseMipLevel + lastRange.levelCount == nextRange.baseMipLevel;
    if(!continues)
        return;
    lastRange.levelCount += nextRange.levelCount;
    images.pop_back();
}
}
