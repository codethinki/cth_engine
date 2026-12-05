#pragma once
#include "image_config.hpp"
#include "image_format.hpp"

#include "cvk/base/device_table.hpp"
#include "cvk/data/memory/memory.hpp"
#include "cvk/utility/handle/core_handle.hpp"
#include "cvk/utility/handle/destroy.hpp"
#include "cvk/utility/types.hpp"

#include <volk.h>
#include <vulkan/vk_enum_string_helper.h>

#include <cth/io/log.hpp>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <limits>
#include <optional>
#include <tuple>


namespace cvk {
class BaseBuffer;
class BaseCmdBuffer;
class Core;

/**
 * `VkImage` wrapper
 * @details owns the image and its memory, wrapped images may have no memory
 * @details holds no layout, the commands take it as a parameter
 */
class Image {
public:
    using Config = ImageConfig;
    struct State;

    /**
     * base constructor
     */
    Image(Core const&, Config const&);

    /**
     * constructs and wraps
     * @details calls @ref Image(Core const&, Config const&), `wrap()`
     */
    Image(Core const&, Config const&, State const&);

    /**
     * constructs and creates
     * @details calls @ref Image(Core const&, Config const&), `create()`
     */
    Image(Core const&, Config const&, VkExtent2D extent);

    /**
     * @note calls `optDestroy()`
     */
    ~Image() { optDestroy(); }

    /**
     * wraps the state
     * @details `std::nullopt` `State::memory` -> no own memory, `destroy()` only destroys the image
     * @pre `Core::created()`
     * @pre the image is bound to its memory
     * @pre the image was created with the config
     * @post `created()`
     * @note calls `optDestroy()`
     */
    void wrap(State const&);

    /**
     * creates the image and its memory
     * @pre `Core::created()`
     * @post `created()`
     * @note calls `optDestroy()`
     * @throws cvk::vk_result_exception result of `vmaCreateImage()`
     */
    void create(VkExtent2D extent);

    /**
     * destroys the image, then its memory, and forgets
     * @pre `created()`
     * @pre the gpu does not use the image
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
     * releases ownership of the image and its memory, returns the state and forgets
     * @pre `created()`
     */
    State release();

    /**
     * records a copy from the buffer into every layer of the mip level
     * @param srcOffset in bytes, the layers follow each other in the buffer
     * @param layout of the mip level, `VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL` or `VK_IMAGE_LAYOUT_GENERAL`
     * @pre `created()` and `src` created
     * @pre `BaseCmdBuffer::recording()`
     * @pre `mipLevel < mipLevels()`
     * @pre `aspectMask()` has one bit
     * @pre `src` usage has `VK_BUFFER_USAGE_TRANSFER_SRC_BIT`, the usage has `VK_IMAGE_USAGE_TRANSFER_DST_BIT`
     */
    void copy(
        BaseCmdBuffer const&,
        BaseBuffer const& src,
        size_t srcOffset = 0,
        uint32_t mipLevel = 0,
        VkImageLayout layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
    ) const;

    /**
     * records a copy from every layer of the mip level into the buffer
     * @param dstOffset in bytes, the layers follow each other in the buffer
     * @param layout of the mip level, `VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL` or `VK_IMAGE_LAYOUT_GENERAL`
     * @pre `created()` and `dst` created
     * @pre `BaseCmdBuffer::recording()`
     * @pre `mipLevel < mipLevels()`
     * @pre `aspectMask()` has one bit
     * @pre the usage has `VK_IMAGE_USAGE_TRANSFER_SRC_BIT`, dst usage has `VK_BUFFER_USAGE_TRANSFER_DST_BIT`
     * @pre the mip level fits into `dst` after `dstOffset`
     */
    void copyTo(
        BaseCmdBuffer const&,
        BaseBuffer const& dst,
        size_t dstOffset = 0,
        uint32_t mipLevel = 0,
        VkImageLayout layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
    ) const;

    /**
     * records blits that fill each mip level from the level before it, every layer
     * @param firstMipLevel first level to fill, the blits read from `firstMipLevel - 1`
     * @param mipLevels (`VK_REMAINING_MIP_LEVELS` => to the last mip level)
     * @param filter depth formats need `VK_FILTER_NEAREST`
     * @pre `created()`, `BaseCmdBuffer::recording()`
     * @pre `0 < firstMipLevel`, the levels lie in the image
     * @pre the usage has `VK_IMAGE_USAGE_TRANSFER_SRC_BIT` and `VK_IMAGE_USAGE_TRANSFER_DST_BIT`
     * @pre the format supports blits and the filter
     * @pre the levels from `firstMipLevel - 1` to the last filled level are in `VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL`
     * @post the same levels are in `VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL`
     */
    void blitMipLevels(
        BaseCmdBuffer const&,
        uint32_t firstMipLevel = 1,
        uint32_t mipLevels = VK_REMAINING_MIP_LEVELS,
        VkFilter filter = VK_FILTER_LINEAR
    ) const;

    [[nodiscard]] constexpr bool created() const { return static_cast<bool>(_handle); }
    [[nodiscard]] constexpr VkImage get() const { return _handle.get(); }
    [[nodiscard]] constexpr Core const& core() const { return _handle.core(); }
    [[nodiscard]] constexpr Config const& config() const { return _config; }

    [[nodiscard]] constexpr VkExtent2D extent() const { return _extent; }
    [[nodiscard]] constexpr VkFormat format() const { return _config.format; }
    /**
     * @return `Config::aspectMask`, `0` -> the aspects of the format
     */
    [[nodiscard]] constexpr VkImageAspectFlags aspectMask() const {
        return _config.aspectMask != 0 ? _config.aspectMask : format_aspects(_config.format);
    }
    [[nodiscard]] constexpr uint32_t mipLevels() const { return _config.mipLevels; }
    [[nodiscard]] constexpr uint32_t arrayLayers() const { return _config.arrayLayers; }

    /**
     * @return `count`, `VK_REMAINING_MIP_LEVELS` -> the mip levels from `firstMipLevel` to the last
     * @pre the mip range lies in the image
     */
    [[nodiscard]] constexpr uint32_t mipCount(uint32_t firstMipLevel, uint32_t count) const {
        return count == VK_REMAINING_MIP_LEVELS ? mipLevels() - firstMipLevel : count;
    }

    /**
     * @return `nullptr` -> the image does not own its memory
     */
    [[nodiscard]] constexpr Memory const* memory() const {
        return _memoryOpt.has_value() && _memoryOpt->created() ? &*_memoryOpt : nullptr;
    }

private:
    [[nodiscard]] VkBufferImageCopy2 bufferCopy(
        BaseCmdBuffer const&,
        BaseBuffer const& buffer,
        size_t bufferOffset,
        uint32_t mipLevel
    ) const;

    [[nodiscard]] constexpr VkImageSubresourceLayers subresourceLayers(uint32_t mipLevel) const {
        return VkImageSubresourceLayers{
            .aspectMask = aspectMask(),
            .mipLevel = mipLevel,
            .baseArrayLayer = 0,
            .layerCount = arrayLayers(),
        };
    }

    void forget();

    // declared before the memory: move assignment destroys the old image before its memory
    core_handle<VkImage> _handle;
    std::optional<Memory> _memoryOpt = std::nullopt;
    Config _config;
    VkExtent2D _extent{};

public:
    Image(Image const& other) = delete;
    Image(Image&& other) noexcept = default;
    Image& operator=(Image const& other) = delete;
    Image& operator=(Image&& other) noexcept = default;

    static constexpr void debug_check(Image const&);

    /**
     * checks `created()`, the usage of the config has every flag
     */
    static constexpr void debug_check_usage(Image const&, VkImageUsageFlags);

    /**
     * checks `created()`, the range has a mip level and lies in the image
     * @details `count` `VK_REMAINING_MIP_LEVELS` -> to the last mip level
     */
    static constexpr void debug_check_mip_range(Image const&, uint32_t first, uint32_t count);

    /**
     * checks `created()`, the range has a layer and lies in the image
     * @details `count` `VK_REMAINING_ARRAY_LAYERS` -> to the last layer
     */
    static constexpr void debug_check_layer_range(Image const&, uint32_t first, uint32_t count);
};

/**
 * @return mip levels down to 1x1
 * @pre `width > 0`, `height > 0`
 */
[[nodiscard]] constexpr uint32_t mip_level_count(VkExtent2D extent) {
    return static_cast<uint32_t>(std::bit_width(std::max(extent.width, extent.height)));
}

/**
 * @return extent of the mip level, at least 1x1, also beyond `mip_level_count()`
 */
[[nodiscard]] constexpr VkExtent2D mip_extent(VkExtent2D extent, uint32_t mipLevel) {
    // a shift by the bit count or more is undefined
    auto const shrink = [mipLevel](uint32_t size) {
        return mipLevel < std::numeric_limits<uint32_t>::digits
            ? std::max(size >> mipLevel, 1u)
            : 1u;
    };
    return VkExtent2D{shrink(extent.width), shrink(extent.height)};
}
}

namespace cvk {
struct Image::State {
    vk_not_null<VkImage> vkImage;
    VkExtent2D extent;
    /** `std::nullopt` -> the image does not own its memory */
    std::optional<Memory::State> memory = std::nullopt;

    /**
     * the raw handles to destroy, in destruction order
     * @return the image, then its own memory, `std::nullopt` -> no own memory
     */
    [[nodiscard]] constexpr std::tuple<VkImage, std::optional<VmaAllocation>> decompose() && {
        return {
            vkImage.get(),
            memory.transform([](Memory::State const& state) { return state.vmaAllocation.get(); })
        };
    }
};
}

namespace cvk {
constexpr void Image::debug_check(Image const& image) {
    CTH_CRITICAL(!image.created(), "image must be created") {}
}

constexpr void Image::debug_check_usage(Image const& image, VkImageUsageFlags usage) {
    debug_check(image);
    CTH_CRITICAL(
        (image._config.usage & usage) != usage,
        "image usage must have {}, got {}",
        string_VkImageUsageFlags(usage),
        string_VkImageUsageFlags(image._config.usage)
    ) {}
}

constexpr void Image::debug_check_mip_range(Image const& image, uint32_t first, uint32_t count) {
    debug_check(image);
    CTH_CRITICAL(
        first >= image.mipLevels() || count == 0
        || image.mipCount(first, count) > image.mipLevels() - first,
        "mip levels must be > 0 and lie in the image, got {} from {} of {}",
        count,
        first,
        image.mipLevels()
    ) {}
}

constexpr void Image::debug_check_layer_range(Image const& image, uint32_t first, uint32_t count) {
    debug_check(image);
    CTH_CRITICAL(
        first >= image.arrayLayers() || count == 0
        || (count != VK_REMAINING_ARRAY_LAYERS && count > image.arrayLayers() - first),
        "array layers must be > 0 and lie in the image, got {} from {} of {}",
        count,
        first,
        image.arrayLayers()
    ) {}
}
}
