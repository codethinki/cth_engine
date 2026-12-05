#include "jvk/graph/stage_graph.hpp"

#include "jvk/base/core.hpp"
#include "jvk/base/queue.hpp"
#include "jvk/utility/exception.hpp"

#include "cvk/data/buffer/base_buffer.hpp"
#include "cvk/data/img/image.hpp"
#include "cvk/render/sync/timeline_semaphore.hpp"
#include "cvk/utility/vk_exceptions.hpp"

#include <cth/coro/all.hpp>
#include <cth/coro/executor.hpp>
#include <cth/io/log.hpp>

#include <array>
#include <exception>
#include <execution>
#include <mutex>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>


namespace jvk {
using std::vector;

StageGraph::StageGraph(Core& core, Config config) :
    _core{core},
    _config{std::move(config)},
    _firstFrameNumber{_config.firstFrameNumber()},
    _frameNumber{_firstFrameNumber - 1} {
    Core::debug_check(core);
    Config::debug_check(_config);

    for(size_t slot = 0; slot < _config.frameSlots; ++slot)
        _frameSlots.emplace_back(*this, slot);
    // once all slots exist: the stage slots refer to the stage slots of other frame slots
    for(auto& stageSlot : allStageSlots())
        connect(stageSlot);
}

dev::FrameSlot& StageGraph::slotOf(uint64_t frameNumber) {
    // frameNumber - _firstFrameNumber modulo frameSlots, without an underflow
    auto const frameSlots = _config.frameSlots;
    auto const firstRemainder = _firstFrameNumber % frameSlots;
    return _frameSlots[(frameNumber % frameSlots + frameSlots - firstRemainder) % frameSlots];
}

void StageGraph::connect(dev::StageSlot& stageSlot) {
    // the values of the first frame of the slot, SlotSubmit::next() advances them
    auto const firstNumber = _firstFrameNumber + stageSlot.slot;
    stageSlot.previous = slotOf(firstNumber - 1).stageSlots[stageSlot.stageId];

    for(auto const& wait : _config.stages[stageSlot.stageId].waits) {
        auto const waitedNumber = firstNumber - wait.frameOffset;
        stageSlot.slotSubmit.waits.push_back(
            SemaphoreSubmitInfo{
                .semaphore = slotOf(waitedNumber).stageSlots[wait.stageId].semaphore,
                .stages = wait.stages,
                .value = waitedNumber,
            }
        );
    }
}

StageGraph::~StageGraph() {
    skipUnsubmitted();
    _submissions.wait();
    waitForGpu();
}

void StageGraph::skipUnsubmitted() {
    // the waiters of an unsubmitted stage would hang in _submissions.wait(): the frame of the last
    // nextFrame(), an exception outside of a scope, a failed submit() or skip()
    for(auto& stage : allStages()) {
        if(stage.status() != Stage::Status::UNSUBMITTED)
            continue;
        // the skip drops the presents of the stage: the surfaces outlive the graph
        skip(stage);
        // a failed skip leaves the stage unsubmitted: nothing marks it, its waiters and
        // _submissions.wait() would hang
        if(stage.status() == Stage::Status::UNSUBMITTED) {
            JVK_STABLE_ERR(
                true,
                "the skip of an unsubmitted stage in ~StageGraph() failed, got stage {} of "
                "frame {}",
                stage.id(),
                stage.frameNumber()
            ) {}
            std::terminate();
        }
    }
}

void StageGraph::waitForGpu() {
    for(auto const& stageSlot : allStageSlots()) {
        // a destructor does not throw: a failed wait leaves the gpu work, the destruction goes on
        try {
            cvk::TimelineSemaphore const& semaphore = stageSlot.semaphore;
            semaphore.wait(stageSlot.semaphore.submittedValue());
        }
        catch(cvk::vk_result_exception const& e) {
            JVK_STABLE_ERR(
                true,
                "failed to wait for stage {} in ~StageGraph(), got {}",
                stageSlot.stageId,
                e.vkResult()
            ) {}
        }
    }
}

cth::co::executor_task<Frame&> StageGraph::nextFrame() {
    if(_submissions.failed())
        _submissions.rethrow();

    if(_frameNumber >= _firstFrameNumber)
        dev::FrameSlot::debug_check_ended(slotOf(_frameNumber));

    auto const number = ++_frameNumber;
    auto& frameSlot = slotOf(number);
    if(frameSlot.frameOpt.has_value()) {
        // the submissions first: the gpu can finish before the submission marks the submit, the
        // submission uses the slot until it ended its presents
        // seq: the children only wait, a post buys nothing
        co_await cth::co::all(
            std::execution::seq,
            frameSlot.stages
            | std::views::transform(
                [](Stage const& stage) {
                    return stage._stageSlot->submitDone.wait(stage.frameNumber());
                }
            )
        );
        co_await cth::co::all(std::execution::seq, frameSlot.stages);
    }

    frameSlot.begin(number);
    co_return *frameSlot.frameOpt;
}

void StageGraph::submit(Stage& stage) noexcept {
    detachSubmission(stage, Stage::Status::SUBMITTED);
}

void StageGraph::skip(Stage& stage) noexcept { detachSubmission(stage, Stage::Status::SKIPPED); }

void StageGraph::assume(cvk::Image const& image, ImageState const& state) {
    _states.assume(image, state);
}

void StageGraph::erase(cvk::Image const& image) { _states.erase(image); }

void StageGraph::erase(cvk::BaseBuffer const& buffer) { _states.erase(buffer); }

void StageGraph::endPrimary(PrimaryCmdBuffer& primary) {
    if(primary.rendering() != nullptr)
        primary.endRendering();
    primary.optEnd();
}

void StageGraph::detachSubmission(Stage& stage, Stage::Status targetStatus) noexcept {
    auto& stageSlot = *stage._stageSlot;
    CTH_CRITICAL(&*stageSlot.graph != this, "the stage must be of this graph") {}
    Stage::debug_check_unsubmitted(stage);

    // a failure: the stage stays unsubmitted, the next nextFrame() rethrows the error,
    // ~StageGraph() skips the stage
    try {
        // a skip discards the recording of a begun primary, the next begin resets it
        endPrimary(stageSlot.primary);

        // the status after the detach: a failed allocation leaves the stage unsubmitted, the moved
        // data is lost
        auto [retained, stasisEnd] = stage.takeRetained();
        core().executor().detach(
            _submissions,
            submission(stageSlot, stage._frameNumber, std::move(retained), stasisEnd, targetStatus)
        );
        stage._status = targetStatus;
    }
    catch(...) { _submissions.store(std::current_exception()); }
}

cth::co::executor_task<void> StageGraph::submission(
    dev::StageSlot& stageSlot,
    uint64_t frameNumber,
    dev::RetainedResources retained,
    Stasis::pos stasisEnd,
    Stage::Status targetStatus
) {
    // the marks first, off the strand: a wait before the signal on one queue would block it, the
    // appends follow the dependency order
    co_await stageSlot.awaitMarks(frameNumber);
    stageSlot.begin();

    bool submitted = false;
    if(targetStatus == Stage::Status::SUBMITTED) {
        try {
            co_await submitRecording(stageSlot);
            submitted = true;
        }
        // the submission goes on with the skip
        catch(...) { _submissions.store(std::current_exception()); }
    }

    if(submitted)
        co_await present(stageSlot, frameNumber);
    // a skip, also of a failed submit: the gpu waits of other stages and the waits in
    // ~StageGraph() end
    else
        co_await skipSubmit(stageSlot);

    // the last use of the slot by the submission, after the presents and the drops, before the
    // gpu wait: nextFrame() hands the slot out after it
    stageSlot.submitDone.set(frameNumber);
    co_await retire(stageSlot, frameNumber, retained, stasisEnd);
}

cth::co::executor_task<void> StageGraph::submitRecording(dev::StageSlot& stageSlot) {
    auto& info = stageSlot.submitInfo;
    auto& queue = *stageSlot.queue;

    cvk::Barrier prologue{};
    release_map_t releases{};
    // two locks: another submission that uses these resources appends after the mark of this
    // submission, the mark follows both appends
    _states.append(stageSlot.primary.states(), queue, prologue, releases);
    appendPresents(stageSlot, releases);
    stageSlot.presentBarriers();
    // the skip of a failed submit waits for the releases too
    if(!releases.empty())
        info.waits.append_range(co_await release(std::move(releases)));

    auto const [withPrologue, withEpilogue] = stageSlot.recordBarriers(prologue);

    // the queue of the stage and the presenter queue of one family: the submit signals the
    // present semaphore, another family: the transfer to the presenter queue signals it
    auto const family = queue.vk().familyIndex();
    auto const sameFamily = [family](Presenter::AcquiredImage const& image) {
        return image.presenter().queue().vk().familyIndex() == family;
    };
    info.binarySignals.append_range(
        stageSlot.presents | std::views::filter(sameFamily)
        | std::views::transform(&Presenter::AcquiredImage::presentSemaphore)
    );

    stageSlot.slotSubmit.addCmdBuffers(info, withPrologue, withEpilogue);
    co_await queue.submit(info);
}

void StageGraph::appendPresents(dev::StageSlot& stageSlot, release_map_t& releases) {
    // the presents after the primary: uses of the images in the epilogue
    auto& uses = stageSlot.epilogueUses;
    uses.clear();
    stageSlot.epilogueBarriers.clear();
    // the first use of each image in the tracker: no barrier
    for(auto const& image : stageSlot.presents)
        uses.access(image.image(), dev::PRESENT_ACCESS, stageSlot.epilogueBarriers);
    _states.append(uses, *stageSlot.queue, stageSlot.epilogueBarriers, releases);
}

cth::co::executor_task<void> StageGraph::skipSubmit(dev::StageSlot& stageSlot) noexcept {
    auto& info = stageSlot.submitInfo;

    // noexcept: a failed start of the skip submit leaves the slot unmarked, the waiters would
    // hang
    auto skip = [&]() noexcept {
        info.cmdBuffers.clear();
        // the present semaphores of a failed submit: no present waits for them
        info.binarySignals.clear();
        return stageSlot.queue->skipSubmit(info, _submissions);
    }();
    co_await std::move(skip);

    // the skip signaled the ready points: the spares wait for them
    for(auto& image : stageSlot.presents)
        handBack(std::move(image));
    stageSlot.presents.clear();
}

cth::co::executor_task<void> StageGraph::retire(
    dev::StageSlot& stageSlot,
    uint64_t frameNumber,
    dev::RetainedResources const& retained,
    Stasis::pos stasisEnd
) {
    if(retained.images.empty() && retained.buffers.empty()) {
        std::scoped_lock const lock{stageSlot.stasisMutex};
        if(stageSlot.stasis.empty(stasisEnd))
            co_return;
    }

    // after the mark: a failed gpu wait escapes, _submissions stores it, the retained objects stay
    // for the destruction of the graph
    // the submission never touches the stage: nextFrame() destroys the stages after the gpu wait
    co_await stageSlot.semaphore.wait(frameNumber);

    _states.erase(retained);
    std::scoped_lock const lock{stageSlot.stasisMutex};
    stageSlot.stasis.clear(stasisEnd);
}

cth::co::executor_task<void> StageGraph::present(dev::StageSlot& stageSlot, uint64_t frameNumber) {
    for(auto& image : stageSlot.presents)
        co_await presentImage(stageSlot, frameNumber, image);
    stageSlot.presents.clear();
}

cth::co::executor_task<void> StageGraph::presentImage(
    dev::StageSlot const& stageSlot,
    uint64_t frameNumber,
    Presenter::AcquiredImage& image
) {
    if(image.presenter().queue().vk().familyIndex() == stageSlot.queue->vk().familyIndex()) {
        co_await handOver(std::move(image));
        co_return;
    }

    std::optional<SemaphoreSubmitInfo> transferredOpt = std::nullopt;
    try { transferredOpt = co_await transfer(stageSlot, frameNumber, image); }
    catch(...) { _submissions.store(std::current_exception()); }
    // a failed transfer: the image goes back behind the submit that released it, the submit
    // signaled its ready point
    if(!transferredOpt.has_value()) {
        handBack(std::move(image));
        co_return;
    }
    co_await handOver(std::move(image));

    // the transfer waits for the semaphore of the slot: ~StageGraph() destroys it after the
    // submissions ended
    try { co_await transferredOpt->semaphore->wait(transferredOpt->value); }
    catch(...) { _submissions.store(std::current_exception()); }
}

cth::co::executor_task<SemaphoreSubmitInfo> StageGraph::transfer(
    dev::StageSlot const& stageSlot,
    uint64_t frameNumber,
    Presenter::AcquiredImage const& image
) {
    auto& presentQueue = image.presenter().queue();
    auto const family = stageSlot.queue->vk().familyIndex();
    cvk::Image const& vkImage = image.image();
    cvk::Barrier acquire{};
    acquire.add(
        vkImage.get(),
        vkImage.aspectMask(),
        dev::PRESENT_STATE.acquire(dev::PRESENT_STATE, family, presentQueue.vk().familyIndex(), 0)
    );
    std::array const waits{
        SemaphoreSubmitInfo{.semaphore = stageSlot.semaphore, .value = frameNumber}
    };
    std::array const signals{cvk::SemaphoreSubmitInfo{image.presentSemaphore()}};
    co_return co_await presentQueue.transfer(std::move(acquire), waits, signals);
}

cth::co::executor_task<void> StageGraph::handOver(Presenter::AcquiredImage image) {
    erase(image.image());
    auto& presenter = image.presenter();
    return presenter.present(std::move(image));
}

void StageGraph::handBack(Presenter::AcquiredImage image) {
    // the image leaves the graph: an acquire of the image assumes its state again
    erase(image.image());
    auto& presenter = image.presenter();
    presenter.drop(std::move(image));
}

cth::co::executor_task<vector<SemaphoreSubmitInfo>> StageGraph::release(release_map_t releases) {
    vector<SemaphoreSubmitInfo> waits{};
    waits.reserve(releases.size());
    for(auto& [queuePtr, barrier] : releases)
        waits.push_back(co_await queuePtr->transfer(std::move(barrier)));
    co_return waits;
}
}
