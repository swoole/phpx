#include "phpx_test.h"
#include "typephp_helper.h"

using namespace php;
using detail::FilterResult;
using detail::filterRows;

namespace {
int activeRow(const zval *row) {
    if (Z_TYPE_P(row) != IS_ARRAY) {
        return -1;
    }
    auto *flag = zend_hash_str_find(Z_ARRVAL_P(row), ZEND_STRL("active"));
    return !flag || (Z_TYPE_P(flag) != IS_FALSE && Z_TYPE_P(flag) != IS_TRUE) ? -1 : Z_TYPE_P(flag) == IS_TRUE;
}
std::string encodeRows(const Variant &value) {
    return call("serialize", {value}).toStdString();
}
}  // namespace

TEST(array_callback_consumers, mixed_keys_missing_columns_and_nulls_match_zend) {
    for (auto input : {"[]", "[['active'=>false]]",
                       "[-7=>['active'=>true,'id'=>null,0=>'a'], 5=>['active'=>false,'id'=>1],"
                       "'08'=>['active'=>true], 's'=>['active'=>true,'id'=>[42],0=>2]]"}) {
        const std::string init = std::string("$rows=") + input + ";";
        Array source(eval((init + "return $rows;").c_str()));
        Array expected(eval((init + "return array_filter($rows, static fn($r) => $r['active']);").c_str()));
        const auto before = encodeRows(source);
        auto miss = [] { ADD_FAILURE() << "Unexpected fallback"; return Array(); };
        auto values = filterRows<FilterResult::Values>(source, activeRow, miss);
        auto keys = filterRows<FilterResult::Keys>(source, activeRow, miss);
        EXPECT_EQ(encodeRows(values), encodeRows(call("array_values", {expected})));
        EXPECT_EQ(encodeRows(keys), encodeRows(call("array_keys", {expected})));
        EXPECT_EQ(filterRows<FilterResult::Count>(source, activeRow, [] { return Int{-1}; }), Int(expected.count()));
        for (auto key : {"id", "0", "absent"}) {
            auto column = filterRows<FilterResult::Column>(source, activeRow, miss, String(key));
            EXPECT_EQ(encodeRows(column), encodeRows(call("array_column", {expected, String(key)})));
        }
        auto first = filterRows<FilterResult::Column>(source, activeRow, miss, Int{0});
        EXPECT_EQ(encodeRows(first), encodeRows(call("array_column", {expected, 0})));
        EXPECT_EQ(encodeRows(source), before);
    }
}

TEST(array_callback_consumers, discard_partial_results_before_fallback) {
    Array rows(eval("return [['active'=>true], ['active'=>false], ['invalid'=>1]];"));
    auto *first = zend_hash_index_find(rows.array(), 0);
    const auto refs = Z_REFCOUNT_P(first);
    int calls = 0;
    auto miss = [&] {
        ++calls;
        EXPECT_EQ(Z_REFCOUNT_P(first), refs);
        Array out;
        out.append(99);
        return out;
    };
    auto result = filterRows<FilterResult::Values>(rows, activeRow, miss);
    EXPECT_EQ(calls, 1);
    EXPECT_EQ(result.item(Int{0}).toInt(), 99);
    Array references(eval("$id = 3; return [['active'=>true, 'id'=>&$id]];"));
    filterRows<FilterResult::Column>(references, activeRow, miss, String("id"));
    EXPECT_EQ(calls, 2);
}

TEST(array_callback_consumers, mapped_integer_sum_checks_projection_and_accumulation) {
    int calls = 0;
    auto twice = [](const zval *item, Int &out) {
        return Z_TYPE_P(item) == IS_LONG && !detail::intMulOverflow(Z_LVAL_P(item), Int{2}, &out);
    };
    auto miss = [&] { ++calls; return Variant(1.5); };
    Array source(eval("return [5=>7, 'x'=>-4, -1=>2];"));
    EXPECT_EQ(detail::sumMappedIntegers(Array(), twice, miss).toInt(), 0);
    EXPECT_EQ(detail::sumMappedIntegers(source, twice, miss).toInt(), 10);
    EXPECT_EQ(calls, 0);
    for (auto input : {"[3, PHP_INT_MAX]", "[intdiv(PHP_INT_MAX, 2), 1]", "[1, 2.5]"}) {
        Array rows(eval((std::string("return ") + input + ";").c_str()));
        EXPECT_TRUE(detail::sumMappedIntegers(rows, twice, miss).isFloat());
    }
    EXPECT_EQ(calls, 3);
}
