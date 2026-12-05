#pragma once
#include "frame.hpp"
#include "stage.hpp"
#include "stage_graph_config.hpp"

#include "jvk/base/stasis.hpp"
#include "jvk/sync/resource_tracker.hpp"

#include "cvk/base/queue/submit_info.hpp"
#include "cvk/render/sync/barrier.hpp"

#include <volk.h>

#include <cth/coro/catching_scope.hpp>
#include <cth/coro/tasks/executor_task.hpp>
#include <cth/data/hash_map.hpp>
#include <cth/ptr/ref_wrapper.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <mutex>
#include <utility>
#include <vector>


namespace cvk {
class BaseBuffer;
class Image;
}

namespace jvk {
class Core;
class Queue;
}

namespace jvk {
/**
 * stages with their waits, once per frame, in frame slots
 * @details
 * - one `Semaphore` per stage slot: the submit or the skip of frame N signals N
 * - the frame numbers start at `firstFrameNumber()`, the semaphores at the number before: a wait for a frame before
 *   the first frame is reached from the start
 * - the stages of a frame record at the same time, on any thread
 * - the submits of a stage follow the frame order
 * - the resource states after all submits resolve the first uses of each submit in its prologue
 * - a resource of another queue family: the last queue releases it, the prologue acquires it
 */
class StageGraph {
public:
    using Config = StageGraphConfig;

    // no base constructor and create(): the graph has no wrap or release
    /**
     * creates the stage slots and the frame slots
     * @details computes `firstFrameNumber()` from the config
     * @pre `Core::created()`
     * @pre the config passes `Config::debug_check()`
     * @throws cvk::vk_result_exception result of a create of the semaphores or command buffers
     */
    StageGraph(Core&, Config);

    /**
     * waits until the gpu finished the submits of every slot, destroys the slots
     * @details skips the unsubmitted stages first, their waiters go on:
     * - the stages of the frame of the last `nextFrame()`
     * - a stage with an exception outside of a `scoped_submit`
     * - a stage that a failed `submit()` or `skip()` left `UNSUBMITTED`
     * @details
     * - the skip drops the images of `Stage::present()`, see `StageGraph::skip()`
     * - waits for the end of every submission
     * - a failed skip terminates: the waiters of the stage would hang
     * - a failed wait does not stop the destruction
     * @attention blocks the calling thread: a worker of the core must be free for the submissions
     */
    ~StageGraph();

    // awaits Stage::submitted() of the old frame: the gpu can finish before the submission marks
    // the submit
    /**
     * constructs the frame and its stages in the next slot
     * @details the old frame of the slot: awaits `StageSlot::submitDone` of its stages: their
     *  submissions ended the submits, the presents and the drops, then the stages: the gpu
     *  finished them, both with `cth::co::all()` and `std::execution::seq`
     * @return the frame of the slot
     * @pre every stage of the frame before is submitted or skipped: `Stage::submit()`,
     *  `Stage::skip()` or the end of its `scoped_submit`
     * @pre no stage of the frame before records or submits: `nextFrame()` ends the frame
     * @throws std::exception the first error of a submission, a `submit()` or a `skip()`, stored
     *  before the call
     * @throws cth::except::group_coro_exception reason: the wait for a stage of the old frame
     *  failed, after the waits for all its stages: `exceptions()` holds the
     *  `cth::except::coro_exception` per stage
     * @attention not thread safe
     */
    [[nodiscard]] cth::co::executor_task<Frame&> nextFrame();

    /**
     * submits the primary of the stage
     * @details
     * - sets the status of the stage to `SUBMITTED`
     * - thread safe for different stages
     * - returns at once, the strand of the queue submits after the waited stages submitted
     * - resolves the first uses of the primary against the resource states after all submits
     * - an unknown image: the prologue transitions it from `VK_IMAGE_LAYOUT_UNDEFINED`
     * - an `EXCLUSIVE` resource of another queue family: `Queue::transfer()` of the release half on
     *   its last queue, the prologue acquires it
     * - waits for the stage waits of the config and the waits of `Stage::await()`
     * - signals `Stage::semaphore()` with `Stage::frameNumber()`
     * - the images of `Stage::present()`: uses after the primary, in the epilogue, the submit
     *   signals their present semaphores and their ready points, `Presenter::present()` follows
     *   the submit, see `Stage::present()`
     * - erases the state of a presented image in the graph before `Presenter::present()`: the
     *   next acquire of the image assumes it again
     * - another queue family of the last use of a presented image: the last queue releases it,
     *   the epilogue acquires it
     * - another queue family of the presenter queue: the epilogue releases the image,
     *   `Queue::transfer()` on the presenter queue acquires it and signals the present semaphore
     * - an error of the submission: skips, `nextFrame()` rethrows the error
     * - a failed present: the presenter of the image gets the error, see `Presenter::present()`
     * - a failed transfer: drops the image, see `Presenter::drop()`
     * - after the gpu finished: destroys the retained objects
     * @details a failure here, `vkEndCommandBuffer()` or the allocation of the submission:
     * - no throw, the stage stays `UNSUBMITTED`
     * - the next `nextFrame()` rethrows the failure
     * - `~StageGraph()` skips the stage
     * @pre the stage is of this graph
     * @pre `Stage::begin()` in this frame
     * @pre `Stage::status()` is `UNSUBMITTED`
     * @pre the primary and its executed secondaries belong to the queue family of `Stage::queue()`
     * @note ends the rendering and the primary
     */
    void submit(Stage&) noexcept;

    /**
     * submits no work for the stage in this frame
     * @details sets the status of the stage to `SKIPPED`, thread safe for different stages
     * @details returns at once, the strand of the queue submits after the waited stages submitted
     * @details skip submit on the queue of the stage, no command buffers:
     * - waits for the stage waits of the config and the waits of `Stage::await()`
     * - signals `Stage::semaphore()` with `Stage::frameNumber()`
     * @details the skip signals the ready points of the images of `Stage::present()`, then erases
     *  their states in the graph and drops them, see `Presenter::drop()`
     * @details after the gpu finished the skip submit: destroys the retained objects
     * @details a begun primary: ends its rendering and the primary, discards the recording
     * @details a failure: the failure of `submit()`
     * @pre the stage is of this graph
     * @pre `Stage::status()` is `UNSUBMITTED`
     */
    void skip(Stage&) noexcept;

    /**
     * sets the state of the image after all submits, without a barrier
     * @details
     * - the first use of the next submit starts from the state
     * - thread safe
     * @pre the submissions before that use the image appended their states: they are marked
     * @see `ResourceTracker::assume()`
     */
    void assume(cvk::Image const&, ImageState const& state);

    /**
     * removes the state and the last queue of the image
     * @details
     * - call it before the image is destroyed: a new image can get its handle
     * - `Stage::retain()` does it for the retained images
     * - thread safe
     * @pre the gpu finished the last submit that uses the image
     */
    void erase(cvk::Image const&);

    /**
     * removes the state and the last queue of the buffer
     * @details the details of @ref erase(cvk::Image const&)
     * @pre the gpu finished the last submit that uses the buffer
     */
    void erase(cvk::BaseBuffer const&);

    /**
     * @return number of the first frame: `1 +` the largest `StageWait::frameOffset` of the config
     */
    [[nodiscard]] constexpr uint64_t firstFrameNumber() const { return _firstFrameNumber; }

    [[nodiscard]] constexpr Core& core() const { return *_core; }
    [[nodiscard]] constexpr Config const& config() const { return _config; }

private:
    using image_mip_t = std::pair<VkImage, uint32_t>;

    template<class Key>
    using last_queue_map_t = cth::dt::flat_hash_map<Key, cth::ref_wrapper<Queue>>;

    using release_map_t = cth::dt::flat_hash_map<Queue*, cvk::Barrier>;

    /** a failure stores its error, the stage stays `UNSUBMITTED` */
    void detachSubmission(Stage&, Stage::Status targetStatus) noexcept;

    // no marks as parameters: the submission awaits Semaphore::submitted() of the slots, they live
    // as long as the graph
    // next() before the mark: the submission of the next frame of the slot awaits the mark, it
    // reads the values
    [[nodiscard]] cth::co::executor_task<void> submission(
        dev::StageSlot&,
        uint64_t frameNumber,
        dev::RetainedResources retained,
        Stasis::pos stasisEnd,
        Stage::Status targetStatus
    );

    /** the caller holds `_statesMutex` */
    void append(
        ResourceTracker const& recording,
        Queue& queue,
        cvk::Barrier& prologue,
        release_map_t& releases
    );

    // jvk waits: they join the jvk extra waits of the stage
    [[nodiscard]] cth::co::executor_task<std::vector<SemaphoreSubmitInfo>> release(
        release_map_t releases
    );

    void presentBarriers(dev::StageSlot&);

    /**
     * presents the images of the stage slot after the submit, a failed transfer drops its image
     * @details erases the state of each image in the graph before its hand back
     * @details no throw: a failure goes to `_submissions`
     */
    [[nodiscard]] cth::co::executor_task<void> present(dev::StageSlot&, uint64_t frameNumber);

    /**
     * erases the state of the image in the graph, then drops it, see `Presenter::drop()`
     * @pre the submit or the skip of its stage signaled `Presenter::AcquiredImage::ready()`
     */
    void handBack(Presenter::AcquiredImage);

    /** the caller holds `_statesMutex` */
    void eraseStates(VkImage, uint32_t mipLevels);

    /** the caller holds `_statesMutex` */
    void eraseStates(VkBuffer);

    static void endPrimary(PrimaryCmdBuffer&);

    /** `src` waits for the stages of the first use, no access: like `cvk::layout_transition()` */
    [[nodiscard]] static cvk::ImageBarrierInfo fromUndefined(
        ImageState const& first,
        uint32_t mipLevel
    );

    /**
     * @param barrier `ImageBarrierInfo` or `BufferBarrierInfo`
     * @return the barrier with the families of the transfer
     */
    template<class Barrier>
    [[nodiscard]] static constexpr Barrier transfer(
        Barrier barrier,
        cvk::queue_family_index_t lastFamily,
        cvk::queue_family_index_t family
    ) {
        barrier.srcQueueFamilyIndex = lastFamily;
        barrier.dstQueueFamilyIndex = family;
        return barrier;
    }

    // both halves of a queue family transfer have the same families and layouts
    [[nodiscard]] static cvk::ImageBarrierInfo releaseHalf(
        ImageState const& last,
        ImageState const& first,
        cvk::queue_family_index_t lastFamily,
        cvk::queue_family_index_t family,
        uint32_t mipLevel
    );
    [[nodiscard]] static cvk::ImageBarrierInfo acquireHalf(
        ImageState const& last,
        ImageState const& first,
        cvk::queue_family_index_t lastFamily,
        cvk::queue_family_index_t family,
        uint32_t mipLevel
    );
    [[nodiscard]] static cvk::BufferBarrierInfo releaseHalf(
        BufferState const& last,
        cvk::queue_family_index_t lastFamily,
        cvk::queue_family_index_t family
    );
    [[nodiscard]] static cvk::BufferBarrierInfo acquireHalf(
        BufferState const& first,
        cvk::queue_family_index_t lastFamily,
        cvk::queue_family_index_t family
    );

    cth::ref_wrapper<Core> _core;
    Config _config;

    std::deque<dev::FrameSlot> _frameSlots{};

    std::mutex _statesMutex{}; ///< locks `_states`, `_imageQueues` and `_bufferQueues`

    ResourceTracker _states{};

    last_queue_map_t<image_mip_t> _imageQueues{};

    last_queue_map_t<VkBuffer> _bufferQueues{};

    cth::co::catching_scope _submissions{};

    uint64_t _firstFrameNumber;

    uint64_t _frameNumber;

public:
    StageGraph(StageGraph const& other) = delete;
    StageGraph(StageGraph&& other) = delete;
    StageGraph& operator=(StageGraph const& other) = delete;
    StageGraph& operator=(StageGraph&& other) = delete;
};
}
