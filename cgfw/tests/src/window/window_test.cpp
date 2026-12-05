#include "context.hpp"
#include "test.hpp"

#include "cgfw/window/window.hpp"

#include "cvk/base/instance.hpp"
#include "cvk/surface/surface.hpp"

#include <cth/os/osdef.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <string>


namespace cgfw {
CGFW_TEST(Window, base_constructor_does_not_create) {
    Window const window{test::window_config()};

    EXPECT_FALSE(window.created());
    EXPECT_EQ(window.get(), nullptr);
    EXPECT_EQ(window.config().title, test::window_config().title);
}

CGFW_TEST(Window, events_are_empty_before_poll_events) {
    Window const window{test::window_config()};

    EXPECT_TRUE(window.events().empty());
}

CGFW_TEST(Window, create_and_destroy) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    Window window{test::window_config()};

    window.create(test::cgfw_context());
    ASSERT_TRUE(window.created());
    EXPECT_NE(window.get(), nullptr);

    window.destroy();
    EXPECT_FALSE(window.created());
}

CGFW_TEST(Window, constructor_creates) {
    CGFW_SKIP_WITHOUT_DISPLAY();

    Window const window{test::window_config(), test::cgfw_context()};

    EXPECT_TRUE(window.created());
    EXPECT_FALSE(window.shouldClose());
}

CGFW_TEST(Window, release_and_wrap) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    Window window{test::window_config(), test::cgfw_context()};
    auto const rgfwWindow = window.get();

    auto const state = window.release();
    EXPECT_FALSE(window.created());
    EXPECT_EQ(state.rgfwWindow.get(), rgfwWindow);

    Window const wrapped{test::window_config(), state};
    EXPECT_TRUE(wrapped.created());
    EXPECT_EQ(wrapped.get(), rgfwWindow);
}

CGFW_TEST(Window, move_keeps_the_window) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    Window window{test::window_config(), test::cgfw_context()};
    auto const rgfwWindow = window.get();

    Window moved{std::move(window)};

    EXPECT_FALSE(window.created());
    EXPECT_EQ(moved.get(), rgfwWindow);
    moved.pollEvents();
    EXPECT_FALSE(moved.shouldClose());
}

CGFW_TEST(Window, poll_events_returns_without_events) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    Window window{test::window_config(), test::cgfw_context()};

    // a render loop polls every frame: no wait for an event, the bound is far above a poll
    auto const start = std::chrono::steady_clock::now();
    for(int i = 0; i < 100; ++i)
        window.pollEvents();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds{2});
    EXPECT_FALSE(window.shouldClose());
}

CGFW_TEST(Window, move_assignment_destroys_the_old_window) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    Window window{test::window_config("old"), test::cgfw_context()};
    Window other{test::window_config("new"), test::cgfw_context()};
    auto const rgfwWindow = other.get();

    window = std::move(other);

    EXPECT_EQ(window.get(), rgfwWindow);
    EXPECT_EQ(window.config().title, "new");
    EXPECT_FALSE(other.created());
}

CGFW_TEST(Window, windows_exist_at_the_same_time) {
    CGFW_SKIP_WITHOUT_DISPLAY();

    std::array<Window, 3> windows{
        Window{test::window_config("first"), test::cgfw_context()},
        Window{test::window_config("second"), test::cgfw_context()},
        Window{test::window_config("third"), test::cgfw_context()},
    };

    windows[0].pollEvents();
    for(auto const& window : windows) {
        EXPECT_TRUE(window.created());
        EXPECT_FALSE(window.shouldClose());
    }
    EXPECT_NE(windows[0].get(), windows[1].get());
    EXPECT_NE(windows[1].get(), windows[2].get());
    EXPECT_NE(windows[0].get(), windows[2].get());
}

CGFW_TEST(Window, native_handles_are_not_nullptr) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    Window const window{test::window_config(), test::cgfw_context()};

    auto const [display, nativeWindow] = window.nativeWindow();

    EXPECT_NE(display, nullptr);
    EXPECT_NE(nativeWindow, nullptr);
}

CGFW_TEST(Window, windows_at_the_same_time_have_the_same_display) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    Window const first{test::window_config("first"), test::cgfw_context()};
    Window const second{test::window_config("second"), test::cgfw_context()};

    auto const firstNative = first.nativeWindow();
    auto const secondNative = second.nativeWindow();

    EXPECT_EQ(firstNative.display, secondNative.display);
    EXPECT_NE(firstNative.window, secondNative.window);
}

CGFW_TEST(Window, surface_of_an_instance_with_the_extensions) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    test::InstanceContext const context{};
    Window const window{test::window_config(), test::cgfw_context()};

    auto const surface = window.surface(context.instance);

    EXPECT_TRUE(surface.created());
}

CGFW_TEST(Window, extent_is_the_size_of_the_window) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    Window window{test::window_config(), test::cgfw_context()};
    window.pollEvents();

    // the window manager can change the size of the config, a tiling one does
    auto const extent = window.extent();

    EXPECT_GT(extent.width, 0);
    EXPECT_GT(extent.height, 0);
}

CGFW_TEST(Window, extent_callback_of_the_surface_reads_the_window) {
    CGFW_SKIP_WITHOUT_DISPLAY();
    test::InstanceContext const context{};
    Window window{test::window_config(), test::cgfw_context()};
    window.pollEvents();
    auto surface = window.surface(context.instance);

    auto const state = surface.release();
    ASSERT_TRUE(static_cast<bool>(state.extentCallback));
    auto const extent = state.extentCallback();
    EXPECT_EQ(extent.width, window.extent().width);
    EXPECT_EQ(extent.height, window.extent().height);

    cvk::destroy(context.instance.get(), state.vkSurface.get());
}

CGFW_TEST(instance_extensions, contain_the_surface_extensions) {
    auto const extensions = instance_extensions();

    ASSERT_FALSE(extensions.empty());
    EXPECT_TRUE(std::ranges::contains(extensions, std::string{VK_KHR_SURFACE_EXTENSION_NAME}));
#ifdef CTH_PLATFORM_WINDOWS
    EXPECT_TRUE(std::ranges::contains(extensions, std::string{"VK_KHR_win32_surface"}));
#else
    EXPECT_TRUE(std::ranges::contains(extensions, std::string{"VK_KHR_wayland_surface"}));
#endif
}
}
