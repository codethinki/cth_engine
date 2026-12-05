#include "jvk/graph/submitted_states.hpp"

#include "jvk/base/queue.hpp"
#include "jvk/graph/stage.hpp"

#include "cvk/data/buffer/base_buffer.hpp"
#include "cvk/data/img/image.hpp"

#include <mutex>


namespace jvk::dev {
void SubmittedStates::append(
    ResourceTracker const& recording,
    Queue& queue,
    cvk::Barrier& prologue,
    release_map_t& releases
) {
    auto const family = queue.vk().familyIndex();

    std::scoped_lock const lock{_mutex};
    for(auto const& imageMip : recording.images())
        appendImage(recording, imageMip, family, prologue, releases);
    for(auto const& [vkBuffer, sharingMode] : recording.buffers())
        appendBuffer(recording, vkBuffer, sharingMode, family, prologue, releases);

    _tracker.append(recording, prologue);
    recordLastQueues(recording, queue);
}

void SubmittedStates::assume(cvk::Image const& image, ImageState const& state) {
    cvk::Image::debug_check(image);

    std::scoped_lock const lock{_mutex};
    _tracker.assume(image, state);
}

void SubmittedStates::erase(cvk::Image const& image) {
    cvk::Image::debug_check(image);

    std::scoped_lock const lock{_mutex};
    eraseStates(image.get(), image.mipLevels());
}

void SubmittedStates::erase(cvk::BaseBuffer const& buffer) {
    cvk::BaseBuffer::debug_check(buffer);

    std::scoped_lock const lock{_mutex};
    eraseStates(buffer.get());
}

void SubmittedStates::erase(RetainedResources const& retained) {
    std::scoped_lock const lock{_mutex};
    for(auto const& [vkImage, mipLevels] : retained.images)
        eraseStates(vkImage, mipLevels);
    for(auto const vkBuffer : retained.buffers)
        eraseStates(vkBuffer);
}

void SubmittedStates::appendImage(
    ResourceTracker const& recording,
    ImageMip const& imageMip,
    cvk::queue_family_index_t family,
    cvk::Barrier& prologue,
    release_map_t& releases
) {
    auto const& [vkImage, mipLevel, aspectMask, sharingMode] = imageMip;
    auto const firstOpt = recording.first(vkImage, mipLevel);
    // an assume() before the first use: ResourceTracker::append() takes the state
    if(!firstOpt.has_value())
        return;

    auto const lastOpt = _tracker.last(vkImage, mipLevel);
    if(!lastOpt.has_value()) {
        prologue.add(vkImage, aspectMask, firstOpt->fromUndefined(mipLevel));
        return;
    }

    auto* const lastQueuePtr =
        otherFamilyQueue(_imageQueues, image_mip_t{vkImage, mipLevel}, family);
    if(lastQueuePtr == nullptr || sharingMode != VK_SHARING_MODE_EXCLUSIVE)
        return;

    // ResourceTracker::append() inserts the state of the recording without a barrier
    _tracker.erase(vkImage, mipLevel);

    if(recording.discards(vkImage, mipLevel) || lastOpt->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        prologue.add(vkImage, aspectMask, firstOpt->fromUndefined(mipLevel));
        return;
    }

    auto const lastFamily = lastQueuePtr->vk().familyIndex();
    auto const release = lastOpt->release(*firstOpt, lastFamily, family, mipLevel);
    releases[lastQueuePtr].add(vkImage, aspectMask, release);
    prologue.add(vkImage, aspectMask, firstOpt->acquire(*lastOpt, lastFamily, family, mipLevel));
}

void SubmittedStates::appendBuffer(
    ResourceTracker const& recording,
    VkBuffer vkBuffer,
    VkSharingMode sharingMode,
    cvk::queue_family_index_t family,
    cvk::Barrier& prologue,
    release_map_t& releases
) {
    auto const firstOpt = recording.first(vkBuffer);
    auto const lastOpt = _tracker.last(vkBuffer);
    // unknown buffer: no barrier
    if(!firstOpt.has_value() || !lastOpt.has_value())
        return;

    auto* const lastQueuePtr = otherFamilyQueue(_bufferQueues, vkBuffer, family);
    if(lastQueuePtr == nullptr || sharingMode != VK_SHARING_MODE_EXCLUSIVE)
        return;

    _tracker.erase(vkBuffer);

    auto const lastFamily = lastQueuePtr->vk().familyIndex();
    releases[lastQueuePtr].add(vkBuffer, lastOpt->release(lastFamily, family));
    prologue.add(vkBuffer, firstOpt->acquire(lastFamily, family));
}

void SubmittedStates::recordLastQueues(ResourceTracker const& recording, Queue& queue) {
    for(auto const& [vkImage, mipLevel, aspectMask, sharingMode] : recording.images())
        _imageQueues.insert_or_assign(
            image_mip_t{vkImage, mipLevel},
            cth::ref_wrapper<Queue>{queue}
        );
    for(auto const& [vkBuffer, sharingMode] : recording.buffers())
        _bufferQueues.insert_or_assign(vkBuffer, cth::ref_wrapper<Queue>{queue});
}

template<class Key>
Queue* SubmittedStates::otherFamilyQueue(
    last_queue_map_t<Key> const& lastQueues,
    Key const& key,
    cvk::queue_family_index_t family
) {
    auto const it = lastQueues.find(key);
    if(it == lastQueues.end() || it->second->vk().familyIndex() == family)
        return nullptr;
    return &it->second.get();
}

void SubmittedStates::eraseStates(VkImage vkImage, uint32_t mipLevels) {
    for(uint32_t level = 0; level < mipLevels; ++level) {
        _tracker.erase(vkImage, level);
        _imageQueues.erase(image_mip_t{vkImage, level});
    }
}

void SubmittedStates::eraseStates(VkBuffer vkBuffer) {
    _tracker.erase(vkBuffer);
    _bufferQueues.erase(vkBuffer);
}
}
