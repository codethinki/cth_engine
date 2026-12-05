#include "jvk/graph/stage.hpp"

#include "jvk/base/core.hpp"
#include "jvk/graph/stage_graph.hpp"

#include "cvk/base/queue/queue.hpp"
#include "cvk/data/descriptor/resource_heap.hpp"
#include "cvk/data/descriptor/sampler_heap.hpp"
#include "cvk/render/sync/semaphore.hpp"

#include <cth/io/log.hpp>

#include <exception>
#include <span>
#include <utility>
#include <vector>


namespace jvk::dev {
void SlotSubmit::skipInfo(
    SubmitInfo& info,
    std::span<SemaphoreSubmitInfo const> extraWaits,
    std::span<cvk::SemaphoreSubmitInfo const> extraBinaryWaits
) const {
    info.clear();
    info.waits.reserve(waits.size() + extraWaits.size());
    info.waits.append_range(waits);
    info.waits.append_range(extraWaits);
    info.binaryWaits.append_range(extraBinaryWaits);
    info.signals.push_back(signal);
}

void SlotSubmit::addCmdBuffers(SubmitInfo& info, bool prologue, bool epilogue) const {
    // the order of SlotSubmit::cmdBuffers: the prologue, the primary, the epilogue
    if(prologue)
        info.cmdBuffers.push_back(cmdBuffers[0]);
    info.cmdBuffers.push_back(cmdBuffers[1]);
    if(epilogue)
        info.cmdBuffers.push_back(cmdBuffers[2]);
}

StageSlot::StageSlot(
    StageGraph& graph,
    size_t stageId,
    size_t slot,
    Queue& queue,
    size_t secondaries
) :
    graph{graph},
    stageId{stageId},
    slot{slot},
    queue{queue},
    heaps{boundHeaps(graph.core(), queue)},
    semaphore{graph.core(), cvk::create, graph.firstFrameNumber() - 1},
    slotSubmit{.signal = {.semaphore = semaphore, .value = graph.firstFrameNumber() + slot}},
    submitDone{graph.firstFrameNumber() - 1},
    previous{*this},
    prologue{graph.core(), queue.vk().familyIndex(), cvk::create},
    primary{graph.core(), queue.vk().familyIndex(), cvk::create},
    epilogue{graph.core(), queue.vk().familyIndex(), cvk::create},
    stasis{graph.core()} {
    slotSubmit.cmdBuffers = {prologue, primary, epilogue};

    this->secondaries.reserve(secondaries);
    for(size_t i = 0; i < secondaries; ++i)
        this->secondaries.emplace_back(graph.core(), queue.vk().familyIndex(), cvk::create);
}

cth::co::executor_task<void> StageSlot::awaitMarks(uint64_t frameNumber) const noexcept {
    // a loop, no co::all(): a set mark returns at once, the wait ends with the last mark either way,
    // the loop allocates nothing
    co_await previous->semaphore.submitted(frameNumber - 1);
    for(auto const& wait : slotSubmit.waits)
        co_await wait.semaphore->submitted(wait.value);
    for(auto const& wait : extraWaits)
        co_await wait.semaphore->submitted(wait.value);
}

void StageSlot::begin() {
    auto& info = submitInfo;

    // the values of this frame, then next(): the submission of the next frame of the slot reads
    // them after the mark
    // noexcept: without the skip info no skip submit marks the slot, the waiters would hang
    [&]() noexcept {
        slotSubmit.skipInfo(info, extraWaits, extraBinaryWaits);
        // the submit or the skip comes after every use of the images: the ready point of a drop
        for(auto const& image : presents)
            info.signals.push_back(image.ready());
    }();
    extraWaits.clear();
    extraBinaryWaits.clear();
    slotSubmit.next(graph->config().frameSlots);
}

void StageSlot::presentBarriers() {
    auto const family = queue->vk().familyIndex();
    presentReleases.clear();

    for(auto const& image : presents) {
        auto const presentFamily = image.presenter().queue().vk().familyIndex();
        if(presentFamily == family)
            continue;
        cvk::Image const& vkImage = image.image();
        presentReleases.add(
            vkImage.get(),
            vkImage.aspectMask(),
            PRESENT_STATE.release(PRESENT_STATE, family, presentFamily, 0)
        );
    }
}

std::pair<bool, bool> StageSlot::recordBarriers(cvk::Barrier const& prologueBarriers) {
    // off the strand: the prologue and the epilogue belong to the submission of the slot
    bool const withPrologue = !prologueBarriers.empty();
    if(withPrologue) {
        // the explicit end throws with its result, the scope covers an exception
        auto recording = prologue.begin(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
        prologueBarriers.execute(prologue);
        recording.end();
    }

    bool const withEpilogue = !epilogueBarriers.empty() || !presentReleases.empty();
    if(withEpilogue) {
        auto recording = epilogue.begin(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
        // two executes: two barriers of one image in one execute have no order
        epilogueBarriers.execute(epilogue);
        presentReleases.execute(epilogue);
        recording.end();
    }
    return {withPrologue, withEpilogue};
}

cvk::HeapInheritance StageSlot::boundHeaps(Core const& core, Queue const& queue) {
    cvk::Core const& vk = core;
    auto const* familyPtr = vk.physicalDevice().queueFamily(queue.vk().familyIndex());
    VkQueueFlags const queueFlags = familyPtr != nullptr ? familyPtr->vkProperties.queueFlags : 0;
    bool const binds = (queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != 0;
    if(!binds)
        return {};

    auto const& heaps = core.config().heaps;
    return cvk::HeapInheritance{
        .resourceHeapPtr = heaps.createsResourceHeap() ? &core.resourceHeap().vk() : nullptr,
        .samplerHeapPtr = heaps.createsSamplerHeap() ? &core.samplerHeap().vk() : nullptr,
    };
}
}


namespace jvk {
Stage::Stage(dev::StageSlot& stageSlot, uint64_t frameNumber) : _stageSlot{stageSlot},
    _frameNumber{frameNumber} {}

std::pair<dev::RetainedResources, Stasis::pos> Stage::takeRetained() {
    std::scoped_lock const lock{_stageSlot->stasisMutex};
    return {std::move(_retained), _stageSlot->stasis.end()};
}

scoped_submit Stage::begin() {
    debug_check_unsubmitted(*this);

    // the submit or the skip ends the primary, see scoped_submit
    _stageSlot->primary.begin(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT).release();

    cvk::PrimaryCmdBuffer const& vk = _stageSlot->primary;
    auto const [resourceHeapPtr, samplerHeapPtr] = _stageSlot->heaps;
    if(resourceHeapPtr != nullptr)
        vk.bind(*resourceHeapPtr);
    if(samplerHeapPtr != nullptr)
        vk.bind(*samplerHeapPtr);

    return scoped_submit{*this};
}

scoped_secondary_recording Stage::beginSecondary(
    size_t secondaryIdx,
    std::optional<Inheritance> const& inheritanceOpt
) {
    auto& secondary = this->secondary(secondaryIdx);
    if(inheritanceOpt.has_value())
        return secondary.begin(*inheritanceOpt, 0, _stageSlot->heaps);
    return secondary.begin(0, _stageSlot->heaps);
}

SecondaryCmdBuffer& Stage::secondary(size_t secondaryIdx) {
    auto& secondaries = _stageSlot->secondaries;
    CTH_CRITICAL(
        secondaryIdx >= secondaries.size(),
        "secondary index must be < {}, got {}",
        secondaries.size(),
        secondaryIdx
    ) {}
    return secondaries[secondaryIdx];
}

SecondaryCmdBuffer Stage::persistentSecondary() const {
    return SecondaryCmdBuffer{_stageSlot->graph->core(), queue().vk().familyIndex(), cvk::create};
}

void Stage::await(SemaphoreSubmitInfo const& wait) {
    debug_check_unsubmitted(*this);
    _stageSlot->extraWaits.push_back(wait);
}

void Stage::await(cvk::Semaphore const& binary, VkPipelineStageFlags2 stages) {
    debug_check_unsubmitted(*this);
    _stageSlot->extraBinaryWaits.emplace_back(binary, stages);
}

void Stage::present(Presenter::AcquiredImage image) {
    debug_check_unsubmitted(*this);
    _stageSlot->presents.push_back(std::move(image));
}

void Stage::submit() noexcept { _stageSlot->graph->submit(*this); }

void Stage::skip() noexcept { _stageSlot->graph->skip(*this); }

scoped_submit::~scoped_submit() {
    if(!_stagePtr || _stagePtr->status() != Stage::Status::UNSUBMITTED)
        return;

    // an exception: the recording is incomplete, the skip lets the waiters go on
    if(std::uncaught_exceptions() > _uncaughtExceptions)
        _stagePtr->skip();
    else
        _stagePtr->submit();
}
}
