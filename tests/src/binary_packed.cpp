#include "phpx_test.h"
#include "std/pack.h"
#include <utility>

using namespace php;

namespace {
template <size_t... Index>
void checkPackedBoundary(std::index_sequence<Index...>) {
    constexpr auto count = sizeof...(Index);
    binary::Result builder(count + 1);
    (binary::putPacked<Index + 1>(builder.table(), Int{Index + 1}), ...);
    EXPECT_TRUE(HT_IS_PACKED(builder.table()));
    EXPECT_TRUE(Z_ISUNDEF(builder.table()->arPacked[0]));
    EXPECT_EQ(builder.table()->nNumUsed, count + 1);
    EXPECT_EQ(builder.table()->nNumOfElements, count);
    EXPECT_EQ(builder.table()->nNextFreeElement, count + 1);
    Array result(builder.release());
    EXPECT_FALSE(result.exists(zend_ulong{0}));
    EXPECT_FALSE(result.isList());
    EXPECT_EQ(result.get(1).toInt(), 1);
    EXPECT_EQ(result.get(count).toInt(), count);
    Array copy(result);
    copy.append(Variant(99));
    EXPECT_EQ(copy.get(count + 1).toInt(), 99);
    EXPECT_EQ(result.count(), count);
    EXPECT_FALSE(result.exists(count + 1));
    copy.set("mixed", Variant("value"));
    EXPECT_TRUE(copy.get("mixed").toString().equals("value"));
}
}

TEST(binary_packed, one_based_keys_survive_capacity_boundaries_cow_and_mixed_conversion) {
    checkPackedBoundary(std::make_index_sequence<1>{});
    checkPackedBoundary(std::make_index_sequence<4>{});
    checkPackedBoundary(std::make_index_sequence<7>{});
    checkPackedBoundary(std::make_index_sequence<8>{});
    checkPackedBoundary(std::make_index_sequence<16>{});
    checkPackedBoundary(std::make_index_sequence<256>{});
}

TEST(binary_packed, string_and_float_values_keep_ownership_and_partial_cleanup) {
    String payload("a\0b", 3);
    const auto refs = GC_REFCOUNT(payload.str());
    {
        binary::Result builder(4);
        binary::putPacked<1>(builder.table(), payload);
        binary::putPacked<2>(builder.table(), Float{-1.5});
        binary::putPacked<3>(builder.table(), Int{-7});
        EXPECT_EQ(GC_REFCOUNT(payload.str()), refs + 1);
        Array result(builder.release());
        EXPECT_TRUE(result.get(1).toString().equals(payload));
        EXPECT_EQ(result.get(2).toFloat(), -1.5);
        EXPECT_EQ(result.get(3).toInt(), -7);
    }
    EXPECT_EQ(GC_REFCOUNT(payload.str()), refs);
    try {
        binary::Result partial(4);
        binary::putPacked<1>(partial.table(), payload);
        throw 42;
    } catch (int error) { EXPECT_EQ(error, 42); }
    EXPECT_EQ(GC_REFCOUNT(payload.str()), refs);
    EXPECT_TRUE(payload.equals(String("a\0b", 3)));
}
