#include "phpx_test.h"
#include "typephp_helper.h"

#include <cmath>

using namespace php;

TEST(float_arithmetic, mixed_add_matches_zend) {
    Variant left(1.25);
    for (const auto *expression : {"17", "-0.25", "' 2.5e1 '", "'-12'", "'9223372036854775808'",
                                   "'1e400'", "true", "null", "INF", "NAN"}) {
        auto right = eval((std::string("return ") + expression + ";").c_str());
        Variant expected;
        ASSERT_EQ(add_function(expected.ptr(), left.ptr(), right.ptr()), SUCCESS);
        const auto actual = typephp_float_add(1.25, right);
        if (std::isnan(expected.toFloat())) {
            EXPECT_TRUE(std::isnan(actual));
        } else {
            EXPECT_EQ(actual, expected.toFloat()) << expression;
        }
    }
}

TEST(float_arithmetic, mixed_add_preserves_object_operand_order) {
    auto handlers = std_object_handlers;
    handlers.do_operation = [](zend_uchar opcode, zval *result, zval *left, zval *right) -> zend_result {
        if (opcode != ZEND_ADD || Z_TYPE_P(left) != IS_DOUBLE || Z_TYPE_P(right) != IS_OBJECT) {
            return FAILURE;
        }
        ZVAL_DOUBLE(result, Z_DVAL_P(left) + 0.5);
        return SUCCESS;
    };
    auto object = newObject("stdClass");
    object.object()->handlers = &handlers;
    EXPECT_EQ(typephp_float_add(1.25, object), 1.75);
}
