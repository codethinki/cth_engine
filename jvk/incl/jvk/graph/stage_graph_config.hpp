#pragma once
#include <volk.h>

#include <cth/io/log.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <vector>


namespace jvk {
/**
 * wait of a submit for a stage
 * @details `frameOffset > 0` -> timeline wait for an earlier frame of the stage
 */
struct StageWait {
    size_t stageId; ///< id of the waited stage, see `StageGraphConfig::stages`

    /** stages of the waiting submit that wait */
    VkPipelineStageFlags2 stages = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    /** frames before the current frame (`0` => the same frame, `1` => the previous frame) */
    uint32_t frameOffset = 0;
};

/**
 * config of a `Stage`
 */
struct StageConfig {
    size_t queueIdx; ///< index of the queue in `cvk::CoreConfig::queueProperties`

    std::vector<StageWait> waits{};

    /**
     * secondary command buffers per frame slot
     * @see `Stage::secondary()`
     */
    size_t secondaries = 0;
};

/**
 * config of a `StageGraph`
 */
struct StageGraphConfig {
    std::vector<StageConfig> stages{}; ///< the stages, the id of a stage is its index

    /**
     * frames that the gpu works on at the same time
     * @pre `frameSlots > 0`
     */
    size_t frameSlots = 2;

    /**
     * @return number of the first frame: `1 +` the largest `StageWait::frameOffset`
     */
    [[nodiscard]] constexpr uint64_t firstFrameNumber() const {
        uint32_t maxOffset = 0;
        for(auto const& stage : stages)
            for(auto const& wait : stage.waits)
                maxOffset = std::max(maxOffset, wait.frameOffset);
        return uint64_t{maxOffset} + 1;
    }

    /**
     * checks the config
     * @details checks:
     * - the waits name stages of the config
     * - the waits with `frameOffset == 0` form no cycle
     */
    static constexpr void debug_check(StageGraphConfig const&);

private:
    /**
     * @return the waits with `frameOffset == 0` form a cycle
     * @pre the waits name stages of the config
     */
    [[nodiscard]] constexpr bool hasWaitCycle() const;
};
}

namespace jvk {
constexpr void StageGraphConfig::debug_check(StageGraphConfig const& config) {
    CTH_CRITICAL(config.frameSlots == 0, "frameSlots must be > 0") {}

    auto const stageCount = config.stages.size();
    auto const waits = config.stages | std::views::transform(&StageConfig::waits)
        | std::views::join;
    auto const unknown = [stageCount](StageWait const& wait) { return wait.stageId >= stageCount; };
    CTH_CRITICAL(
        std::ranges::any_of(waits, unknown),
        "the waits must name stages of the config, got {} for {} stages",
        (*std::ranges::find_if(waits, unknown)).stageId,
        stageCount
    ) {}
    CTH_CRITICAL(config.hasWaitCycle(), "the waits with frameOffset == 0 must form no cycle") {}
}

constexpr bool StageGraphConfig::hasWaitCycle() const {
    // the waits with frameOffset == 0 per stage
    std::vector<size_t> waitCounts(stages.size(), 0);
    for(size_t stageId = 0; stageId < stages.size(); ++stageId)
        for(auto const& wait : stages[stageId].waits)
            if(wait.frameOffset == 0)
                ++waitCounts[stageId];

    // removes the stages without open waits until none is left, a rest is a cycle
    std::vector<size_t> ready{};
    for(size_t stageId = 0; stageId < stages.size(); ++stageId)
        if(waitCounts[stageId] == 0)
            ready.push_back(stageId);

    size_t removed = 0;
    while(!ready.empty()) {
        auto const doneId = ready.back();
        ready.pop_back();
        ++removed;

        for(size_t stageId = 0; stageId < stages.size(); ++stageId)
            for(auto const& wait : stages[stageId].waits)
                if(wait.frameOffset == 0 && wait.stageId == doneId && --waitCounts[stageId] == 0)
                    ready.push_back(stageId);
    }
    return removed != stages.size();
}
}
