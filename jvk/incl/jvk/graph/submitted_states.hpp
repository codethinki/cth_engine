#pragma once
#include "jvk/sync/resource_tracker.hpp"

#include "cvk/render/sync/barrier.hpp"

#include <volk.h>

#include <cth/data/hash_map.hpp>
#include <cth/ptr/ref_wrapper.hpp>

#include <cstdint>
#include <mutex>
#include <utility>


namespace cvk {
class BaseBuffer;
class Image;
}

namespace jvk {
class Queue;
}

namespace jvk::dev {
struct RetainedResources;
}

namespace jvk::dev {
/**
 * the resource states after all submits of a graph, with the queue of the last use
 * @details
 * - one state per (image, mip level) and per buffer, see `ResourceTracker`
 * - thread safe
 */
class SubmittedStates {
public:
    using release_map_t = cth::dt::flat_hash_map<Queue*, cvk::Barrier>;

    /**
     * appends the states of a recording on the queue
     * @details resolves the first uses of the recording, also across queue families
     * @param[out] prologue gets the barriers, record it before the recording
     * @param[out] releases gets the release operations per last queue
     */
    void append(
        ResourceTracker const& recording,
        Queue& queue,
        cvk::Barrier& prologue,
        release_map_t& releases
    );

    /**
     * sets the state of the image, without a barrier
     * @see `ResourceTracker::assume()`
     */
    void assume(cvk::Image const&, ImageState const& state);

    /**
     * removes the state and the last queue of the image
     */
    void erase(cvk::Image const&);

    /**
     * removes the state and the last queue of the buffer
     */
    void erase(cvk::BaseBuffer const&);

    /**
     * removes the states and the last queues of the retained images and buffers
     */
    void erase(RetainedResources const&);

private:
    using image_mip_t = std::pair<VkImage, uint32_t>;

    template<class Key>
    using last_queue_map_t = cth::dt::flat_hash_map<Key, cth::ref_wrapper<Queue>>;

    // the barriers that ResourceTracker::append() does not add: an unknown image, a transfer
    /** externally synced */
    void append(
        ResourceTracker const& recording,
        ImageMip const&,
        cvk::queue_family_index_t family,
        cvk::Barrier& prologue,
        release_map_t& releases
    );

    /** externally synced */
    void append(
        ResourceTracker const& recording,
        VkBuffer,
        VkSharingMode sharingMode,
        cvk::queue_family_index_t family,
        cvk::Barrier& prologue,
        release_map_t& releases
    );

    /** externally synced */
    void recordLastQueues(ResourceTracker const& recording, Queue& queue);

    /** @return the last queue, `nullptr` -> no last queue or a queue of `family` */
    template<class Key>
    [[nodiscard]] static Queue* otherFamilyQueue(
        last_queue_map_t<Key> const& lastQueues,
        Key const& key,
        cvk::queue_family_index_t family
    );

    /** externally synced */
    void erase(VkImage, uint32_t mipLevels);

    /** externally synced */
    void erase(VkBuffer);

    std::mutex _mutex{}; ///< locks the members below

    ResourceTracker _tracker{};

    last_queue_map_t<image_mip_t> _imageQueues{};

    last_queue_map_t<VkBuffer> _bufferQueues{};
};
}
