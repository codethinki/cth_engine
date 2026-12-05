#include "cgfw/window/context.hpp"

#include "cgfw/utility/exception.hpp"

#include <RGFW.h>

#include <cth/io/log.hpp>


namespace cgfw {
Context::Context() {
    CTH_CRITICAL(RGFW_getInfo() != nullptr, "only one context may exist") {}

    // RGFW_initVulkan: RGFW_window_createSurface_Vulkan() needs the Vulkan library of RGFW
    auto const initResult = RGFW_init(nullptr, RGFW_initVulkan);
    CGFW_STABLE_THROW(
        initResult < 0,
        "failed to initialize RGFW, e.g. no display, got {}",
        initResult
    ) {}

    // the queue holds the events between two pollEvents(), also the first ones of a window
    RGFW_setQueueEvents(RGFW_TRUE);
}

Context::~Context() { RGFW_deinit(); }
}
