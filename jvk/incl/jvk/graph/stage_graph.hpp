#pragma once
#include "frame.hpp"
#include "stage.hpp"
#include "stage_graph_config.hpp"
#include "submitted_states.hpp"

#include "jvk/base/stasis.hpp"
#include "jvk/sync/resource_tracker.hpp"

#include "cvk/base/queue/submit_info.hpp"
#include "cvk/render/sync/barrier.hpp"

#include <volk.h>

#include <cth/coro/catching_scope.hpp>
#include <cth/coro/tasks/executor_task.hpp>
#include <cth/ptr/ref_wrapper.hpp>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <ranges>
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
 * - the stages of a frame record at the same time, on any thread
 * - the submit or the skip of frame N signals N on `Stage::semaphore()`, a wait for a frame
 *   before `firstFrameNumber()` is reached from the start
 * - the first uses of a submit resolve against the resource states after all submits, also
 *   across queue families
 */
class StageGraph {
public:
    using Config = StageGraphConfig;

    // no base constructor and create(): the graph has no wrap or release
    /**
     * creates the stage slots and the frame slots
     * @pre `Core::created()`
     * @pre the config passes `Config::debug_check()`
     * @throws cvk::vk_result_exception result of a create of the semaphores or command buffers
     */
    StageGraph(Core&, Config);

    /**
     * waits until the gpu finished the submits of every slot, destroys the slots
     * @details skips the unsubmitted stages first, see `skip()`
     * @details a failed skip terminates: the waiters of the stage would hang
     * @attention blocks the calling thread: a worker of the core must be free for the submissions
     */
    ~StageGraph();

    /**
     * constructs the frame and its stages in the next slot
     * @details waits until the gpu finished the old frame of the slot
     * @pre every stage of the frame before is submitted or skipped
     * @pre no stage of the frame before records or submits: `nextFrame()` ends the frame
     * @throws std::exception the first stored error of a submission, a `submit()` or a `skip()`
     * @throws cth::except::group_coro_exception reason: the wait for a stage of the old frame
     *  failed, `exceptions()` holds a `cth::except::coro_exception` per stage
     * @attention not thread safe
     */
    [[nodiscard]] cth::co::executor_task<Frame&> nextFrame();

    /**
     * submits the primary of the stage
     * @details
     * - returns at once, the submit follows the waited stages
     * - resolves the first uses against the states after all submits, also across queue families
     * - waits for the stage waits of the config and `Stage::await()`, signals `Stage::semaphore()`
     * - presents the images of `Stage::present()` after the submit, a failed present or transfer
     *   goes to their presenter
     * - destroys the retained objects after the gpu finished
     * @details a failure: no throw, the stage stays `UNSUBMITTED`, the next `nextFrame()`
     *  rethrows it
     * @pre the stage is of this graph, `Stage::begin()` in this frame, `Stage::status()` is
     *  `UNSUBMITTED`
     * @pre the primary and its secondaries belong to the queue family of `Stage::queue()`
     * @note ends the rendering and the primary
     * @note thread safe for different stages
     */
    void submit(Stage&) noexcept;

    /**
     * submits no work for the stage in this frame
     * @details like `submit()` without the primary: waits and signals, drops the images of
     *  `Stage::present()`, discards a begun recording
     * @pre the stage is of this graph
     * @pre `Stage::status()` is `UNSUBMITTED`
     */
    void skip(Stage&) noexcept;

    /**
     * sets the state of the image after all submits, without a barrier
     * @pre the submissions before that use the image appended their states: they are marked
     * @note thread safe
     * @see `ResourceTracker::assume()`
     */
    void assume(cvk::Image const&, ImageState const& state);

    /**
     * removes the state and the last queue of the image
     * @details call it before the image is destroyed: a new image can get its handle
     * @details `Stage::retain()` does it for the retained images
     * @pre the gpu finished the last submit that uses the image
     * @note thread safe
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
    using release_map_t = dev::SubmittedStates::release_map_t;

    [[nodiscard]] auto allStageSlots() {
        return _frameSlots | std::views::transform(&dev::FrameSlot::stageSlots) | std::views::join;
    }

    [[nodiscard]] auto allStages() {
        return _frameSlots | std::views::transform(&dev::FrameSlot::stages) | std::views::join;
    }

    /** also for the frames before `firstFrameNumber()` */
    [[nodiscard]] dev::FrameSlot& slotOf(uint64_t frameNumber);

    void connect(dev::StageSlot&);

    void skipUnsubmitted();

    void waitForGpu();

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

    [[nodiscard]] cth::co::executor_task<void> submitRecording(dev::StageSlot&);

    void appendPresents(dev::StageSlot&, release_map_t& releases);

    // noexcept: a failed start of the task leaves the slot unmarked, the waiters would hang
    [[nodiscard]] cth::co::executor_task<void> skipSubmit(dev::StageSlot&) noexcept;

    [[nodiscard]] cth::co::executor_task<void> retire(
        dev::StageSlot&,
        uint64_t frameNumber,
        dev::RetainedResources const& retained,
        Stasis::pos stasisEnd
    );

    // jvk waits: they join the jvk extra waits of the stage
    [[nodiscard]] cth::co::executor_task<std::vector<SemaphoreSubmitInfo>> release(
        release_map_t releases
    );

    /**
     * presents the images of the stage slot after the submit, a failed transfer drops its image
     * @details erases the state of each image in the graph before its hand back
     * @details no throw: a failure goes to `_submissions`
     */
    [[nodiscard]] cth::co::executor_task<void> present(dev::StageSlot&, uint64_t frameNumber);

    [[nodiscard]] cth::co::executor_task<void> presentImage(
        dev::StageSlot const&,
        uint64_t frameNumber,
        Presenter::AcquiredImage&
    );

    /** @return the value that the transfer signals */
    [[nodiscard]] cth::co::executor_task<SemaphoreSubmitInfo> transfer(
        dev::StageSlot const&,
        uint64_t frameNumber,
        Presenter::AcquiredImage const&
    );

    /**
     * erases the state of the image in the graph, then presents it, see `Presenter::present()`
     * @pre the submit or the transfer of its stage signals
     *  `Presenter::AcquiredImage::presentSemaphore()`
     */
    [[nodiscard]] cth::co::executor_task<void> handOver(Presenter::AcquiredImage);

    /**
     * erases the state of the image in the graph, then drops it, see `Presenter::drop()`
     * @pre the submit or the skip of its stage signaled `Presenter::AcquiredImage::ready()`
     */
    void handBack(Presenter::AcquiredImage);

    static void endPrimary(PrimaryCmdBuffer&);

    cth::ref_wrapper<Core> _core;
    Config _config;

    std::deque<dev::FrameSlot> _frameSlots{};

    dev::SubmittedStates _states{};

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
