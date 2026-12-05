#include "test.hpp"

#include "cgfw/utility/exception.hpp"
#include "cgfw/window/context.hpp"


namespace cgfw {
CGFW_TEST(Context, constructor_throws_without_a_display) {
    if(test::display_available())
        GTEST_SKIP() << "a display";

    EXPECT_THROW(Context{}, cgfw_exception);
}
}
