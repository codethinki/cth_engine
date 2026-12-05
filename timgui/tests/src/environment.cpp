#include "test.hpp"

#include "cgfw/window/context.hpp"

#include "cvk/base/cvk.hpp"

#include <gtest/gtest.h>

#include <optional>


namespace timgui::test {
namespace {
    /**
     * holds the vulkan loader and the cgfw context for all tests
     * @details the context only with a display: `RGFW_init()` needs one
     */
    class Environment : public testing::Environment {
    public:
        void SetUp() override {
            _cvk.emplace();
            if(display_available())
                _contextOpt.emplace();
        }
        void TearDown() override {
            _contextOpt.reset();
            _cvk.reset();
        }

        [[nodiscard]] cgfw::Context const& context() const { return _contextOpt.value(); }

    private:
        std::optional<cvk::Cvk> _cvk{};
        std::optional<cgfw::Context> _contextOpt{};
    };

    Environment* const ENVIRONMENT = static_cast<Environment*>(
        testing::AddGlobalTestEnvironment(new Environment{})
    );
}

cgfw::Context const& cgfw_context() { return ENVIRONMENT->context(); }
}
