#pragma once


namespace cgfw {
/**
 * the RGFW context, one per process
 * @details
 * - initializes RGFW with Vulkan, the events go into the queue of RGFW
 * - parent of every `Window`
 */
class Context {
public:
    // no base constructor and create(): RGFW has no handle to wrap or release
    /**
     * initializes RGFW
     * @pre no other `Context` exists
     * @throws cgfw::cgfw_exception reason: `RGFW_init()` failed, e.g. no display
     */
    Context();

    /**
     * deinitializes RGFW
     */
    ~Context();

    Context(Context const& other) = delete;
    Context(Context&& other) = delete;
    Context& operator=(Context const& other) = delete;
    Context& operator=(Context&& other) = delete;
};
}
