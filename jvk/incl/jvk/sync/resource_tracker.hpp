#pragma once
#include "cvk/render/sync/barrier.hpp"

#include <volk.h>

#include <cth/data/hash_map.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>


namespace cvk {
class BaseBuffer;
class Image;
}

namespace jvk::dev {
/** `src` of an acquire operation: chains with the wait of its submit for the release */
constexpr cvk::BarrierScope ACQUIRE_SRC{.stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};

/**
 * sets the queue families of a queue family ownership transfer
 * @tparam Barrier `cvk::ImageBarrierInfo` or `cvk::BufferBarrierInfo`
 * @param barrier of the release or the acquire operation
 * @param lastFamily queue family of the last use
 * @param family queue family of the first use
 * @return the barrier with the families
 */
template<class Barrier>
[[nodiscard]] constexpr Barrier transfer(
    Barrier barrier,
    cvk::queue_family_index_t lastFamily,
    cvk::queue_family_index_t family
) {
    barrier.srcQueueFamilyIndex = lastFamily;
    barrier.dstQueueFamilyIndex = family;
    return barrier;
}
}

namespace jvk {
/**
 * state of one mip level after an access
 */
struct ImageState {
    VkImageLayout layout;

    cvk::BarrierScope scope; ///< stages and access of the access

    /**
     * @return a write or another layout: the next access needs a barrier after this one
     */
    [[nodiscard]] constexpr bool needsBarrier(ImageState const& next) const {
        return layout != next.layout || scope.writes() || next.scope.writes();
    }

    /**
     * @param next state after the barrier
     * @param discard `true` -> the mip level loses its contents
     * @param mipLevel of the barrier
     * @return barrier from this state to the next one, for one mip level
     */
    [[nodiscard]] constexpr cvk::ImageBarrierInfo barrierTo(
        ImageState const& next,
        bool discard,
        uint32_t mipLevel
    ) const {
        return cvk::ImageBarrierInfo{
            .src = scope.srcScope(),
            .dst = next.scope,
            .newLayout = next.layout,
            .oldLayout = discard ? VK_IMAGE_LAYOUT_UNDEFINED : layout,
            .firstMipLevel = mipLevel,
            .mipLevels = 1,
        };
    }

    /**
     * barrier from `VK_IMAGE_LAYOUT_UNDEFINED` to this state, for one mip level
     * @details `src` waits for the stages of this state, no access: like `cvk::layout_transition()`
     * @param mipLevel of the barrier
     */
    [[nodiscard]] constexpr cvk::ImageBarrierInfo fromUndefined(uint32_t mipLevel) const {
        ImageState const undefined{
            .layout = VK_IMAGE_LAYOUT_UNDEFINED,
            .scope = {.stages = scope.stages},
        };
        return undefined.barrierTo(*this, false, mipLevel);
    }

    /**
     * the release operation of a queue family ownership transfer from this state
     * @details transitions to the layout of `first`, like the matching `acquire()`
     * @param first state of the first use after the transfer
     * @param lastFamily queue family of this state
     * @param family queue family of `first`
     * @param mipLevel of the barrier
     */
    [[nodiscard]] constexpr cvk::ImageBarrierInfo release(
        ImageState const& first,
        cvk::queue_family_index_t lastFamily,
        cvk::queue_family_index_t family,
        uint32_t mipLevel
    ) const {
        ImageState const released{.layout = first.layout, .scope = {}};
        return dev::transfer(barrierTo(released, false, mipLevel), lastFamily, family);
    }

    /**
     * the acquire operation of a queue family ownership transfer to this state
     * @details transitions from the layout of `last`, like the matching `release()`
     * @details `src` is `dev::ACQUIRE_SRC`
     * @param last state of the last use before the transfer
     * @param lastFamily queue family of `last`
     * @param family queue family of this state
     * @param mipLevel of the barrier
     */
    [[nodiscard]] constexpr cvk::ImageBarrierInfo acquire(
        ImageState const& last,
        cvk::queue_family_index_t lastFamily,
        cvk::queue_family_index_t family,
        uint32_t mipLevel
    ) const {
        ImageState const released{.layout = last.layout, .scope = dev::ACQUIRE_SRC};
        return dev::transfer(released.barrierTo(*this, false, mipLevel), lastFamily, family);
    }
};

/**
 * image access of a command
 * @details all layers and aspects of the mip levels
 */
struct ImageAccess {
    VkImageLayout layout;

    VkPipelineStageFlags2 stages;
    VkAccessFlags2 access;

    uint32_t firstMipLevel = 0;

    /** (`VK_REMAINING_MIP_LEVELS` => to the last mip level) */
    uint32_t mipLevels = VK_REMAINING_MIP_LEVELS;

    /**
     * the access does not need the previous contents
     * @attention all layers and aspects of the mip levels lose their contents
     */
    bool discard = false;
};

/**
 * state of a buffer after an access
 */
struct BufferState {
    cvk::BarrierScope scope; ///< stages and access of the access

    /**
     * @return a write: the next access needs a barrier after this one
     */
    [[nodiscard]] constexpr bool needsBarrier(BufferState const& next) const {
        return scope.writes() || next.scope.writes();
    }

    /**
     * @return barrier from this state to the next one, for the whole buffer
     */
    [[nodiscard]] constexpr cvk::BufferBarrierInfo barrierTo(BufferState const& next) const {
        return cvk::BufferBarrierInfo{.src = scope.srcScope(), .dst = next.scope};
    }

    /**
     * the release operation of a queue family ownership transfer from this state
     * @param lastFamily queue family of this state
     * @param family queue family of the first use after the transfer
     */
    [[nodiscard]] constexpr cvk::BufferBarrierInfo release(
        cvk::queue_family_index_t lastFamily,
        cvk::queue_family_index_t family
    ) const {
        return dev::transfer(barrierTo(BufferState{.scope = {}}), lastFamily, family);
    }

    /**
     * the acquire operation of a queue family ownership transfer to this state
     * @details `src` is `dev::ACQUIRE_SRC`
     * @param lastFamily queue family of the last use before the transfer
     * @param family queue family of this state
     */
    [[nodiscard]] constexpr cvk::BufferBarrierInfo acquire(
        cvk::queue_family_index_t lastFamily,
        cvk::queue_family_index_t family
    ) const {
        BufferState const released{.scope = dev::ACQUIRE_SRC};
        return dev::transfer(released.barrierTo(*this), lastFamily, family);
    }
};

/**
 * buffer access of a command
 * @details the whole buffer
 */
struct BufferAccess {
    VkPipelineStageFlags2 stages;
    VkAccessFlags2 access;
};

/**
 * mip level of an image with a state in a `ResourceTracker`
 */
struct ImageMip {
    VkImage vkImage;
    uint32_t mipLevel;
    VkImageAspectFlags aspectMask; ///< of the image
    VkSharingMode sharingMode; ///< of the image
};

/**
 * resource state tracker of one recording
 * @details
 * - one state per (image, mip level), for all layers and aspects
 * - one state per buffer
 * - keeps the handles, the aspect mask and the sharing mode, no reference to the objects
 * @attention not thread safe
 * @attention call `erase()` before an image or buffer is destroyed: a new one can get its handle
 */
class ResourceTracker {
public:
    /**
     * records the access of the mip levels
     * @details no state -> first use without a barrier
     * @param[out] barrier gets the barriers, record it before the command of the access
     * @pre the mip range lies in the image
     */
    void access(cvk::Image const&, ImageAccess const&, cvk::Barrier& barrier);

    /**
     * records the access of the buffer
     * @details no state -> first use without a barrier
     * @param[out] barrier gets the barrier, record it before the command of the access
     */
    void access(cvk::BaseBuffer const&, BufferAccess const&, cvk::Barrier& barrier);

    /**
     * sets the last state of the mip levels after untracked code, without a barrier
     * @details no state -> no first use
     * @param state unknown -> `VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT`, `VK_ACCESS_2_MEMORY_WRITE_BIT`
     * @pre the mip range lies in the image
     */
    void assume(
        cvk::Image const&,
        ImageState const& state,
        uint32_t firstMipLevel = 0,
        uint32_t mipLevels = VK_REMAINING_MIP_LEVELS
    );

    /**
     * sets the last state of the buffer after untracked code, without a barrier
     * @details no state -> no first use
     * @param state unknown -> `VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT`, `VK_ACCESS_2_MEMORY_WRITE_BIT`
     */
    void assume(cvk::BaseBuffer const&, BufferState const& state);

    /**
     * adds the stages and the access to the last state of the mip levels, without a barrier
     * @details no state -> stays without a state
     * @details no barrier since the first use -> adds them to the first state too
     * @pre the mip range lies in the image
     */
    void extend(
        cvk::Image const&,
        cvk::BarrierScope const& scope,
        uint32_t firstMipLevel = 0,
        uint32_t mipLevels = VK_REMAINING_MIP_LEVELS
    );

    /**
     * appends the states of a later recording
     * @param[out] barrier gets the barriers, record it before the commands of next
     */
    void append(ResourceTracker const& next, cvk::Barrier& barrier);

    /**
     * @return `std::nullopt` -> no access or an `assume()` before it
     */
    [[nodiscard]] std::optional<ImageState> first(VkImage, uint32_t mipLevel) const;

    /**
     * @return the first use of the mip level has `ImageAccess::discard`
     */
    [[nodiscard]] bool discards(VkImage, uint32_t mipLevel) const;

    /**
     * @return `std::nullopt` -> no access and no `assume()`
     */
    [[nodiscard]] std::optional<ImageState> last(VkImage, uint32_t mipLevel) const;

    /**
     * @return `std::nullopt` -> no access or an `assume()` before it
     */
    [[nodiscard]] std::optional<BufferState> first(VkBuffer) const;

    /**
     * @return `std::nullopt` -> no access and no `assume()`
     */
    [[nodiscard]] std::optional<BufferState> last(VkBuffer) const;

    /**
     * @see @ref first(VkImage, uint32_t) const
     */
    [[nodiscard]] std::optional<ImageState> first(cvk::Image const&, uint32_t mipLevel) const;

    /**
     * @see @ref discards(VkImage, uint32_t) const
     */
    [[nodiscard]] bool discards(cvk::Image const&, uint32_t mipLevel) const;

    /**
     * @see @ref last(VkImage, uint32_t) const
     */
    [[nodiscard]] std::optional<ImageState> last(cvk::Image const&, uint32_t mipLevel) const;

    /**
     * @see @ref first(VkBuffer) const
     */
    [[nodiscard]] std::optional<BufferState> first(cvk::BaseBuffer const&) const;

    /**
     * @see @ref last(VkBuffer) const
     */
    [[nodiscard]] std::optional<BufferState> last(cvk::BaseBuffer const&) const;

    void erase(cvk::Image const&);
    void erase(cvk::BaseBuffer const&);

    /**
     * erases the state of the mip level
     * @details also for an image whose object released its handle
     */
    void erase(VkImage, uint32_t mipLevel);

    /**
     * erases the state of the buffer
     * @details also for a buffer whose object released its handle
     */
    void erase(VkBuffer);

    void clear() {
        _images.clear();
        _buffers.clear();
    }

    /**
     * @return a mip level of the image has a state
     */
    [[nodiscard]] bool contains(cvk::Image const&) const;
    [[nodiscard]] bool contains(cvk::BaseBuffer const&) const;

    /**
     * @return number of mip levels and buffers with a state
     */
    [[nodiscard]] size_t size() const { return _images.size() + _buffers.size(); }

    [[nodiscard]] bool empty() const { return _images.empty() && _buffers.empty(); }

    /**
     * @return view of the mip levels with a state
     */
    [[nodiscard]] auto images() const {
        return _images | std::views::transform(
            [](auto const& entry) {
                auto const& [key, image] = entry;
                return ImageMip{
                    .vkImage = key.first,
                    .mipLevel = key.second,
                    .aspectMask = image.aspectMask,
                    .sharingMode = image.sharingMode,
                };
            }
        );
    }

    /**
     * @return view of the buffers with a state: `std::pair` of the buffer and its sharing mode
     */
    [[nodiscard]] auto buffers() const {
        return _buffers | std::views::transform(
            [](auto const& entry) { return std::pair{entry.first, entry.second.sharingMode}; }
        );
    }

private:
    using image_key_t = std::pair<VkImage, uint32_t>;

    /**
     * the states of one resource in the recording
     */
    template<class State>
    struct recorded_states {
        /** `std::nullopt` -> `assume()` before the first access */
        std::optional<State> firstOpt;
        State last;

        bool barrier = false; ///< a barrier or `assume()` after the first use: `firstOpt` is final

        /** the state after a barrier or an `assume()` */
        constexpr void set(State const& state) {
            last = state;
            barrier = true;
        }

        /** one more access without a barrier */
        constexpr void extend(cvk::BarrierScope const& scope) {
            last.scope.merge(scope);
            if(!barrier && firstOpt.has_value())
                firstOpt->scope.merge(scope);
        }

        /**
         * the states of a later recording
         * @param needsBarrier a barrier to the first state of next comes before it
         */
        constexpr void append(recorded_states const& next, bool needsBarrier) {
            // read after read in the same layout
            if(next.firstOpt.has_value() && !needsBarrier)
                extend(next.firstOpt->scope);
            if(next.barrier || needsBarrier)
                set(next.last);
        }
    };

    struct recorded_image {
        VkImageAspectFlags aspectMask;
        VkSharingMode sharingMode;
        bool discard = false; ///< of the first use
        recorded_states<ImageState> states;
    };

    struct recorded_buffer {
        VkSharingMode sharingMode;
        recorded_states<BufferState> states;
    };

    void append(image_key_t const&, recorded_image const& next, cvk::Barrier& barrier);
    void append(VkBuffer, recorded_buffer const& next, cvk::Barrier& barrier);

    /** extends the last image barrier of `barrier` if the new one only continues its mip levels */
    static void addImageBarrier(
        cvk::Barrier& barrier,
        VkImage,
        VkImageAspectFlags aspectMask,
        cvk::ImageBarrierInfo const&
    );

    cth::dt::flat_hash_map<image_key_t, recorded_image> _images{};
    cth::dt::flat_hash_map<VkBuffer, recorded_buffer> _buffers{};
};
}
