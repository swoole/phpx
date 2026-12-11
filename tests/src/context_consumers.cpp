#include "phpx_test.h"
#include "std/string.h"
#include "std/array.h"

using namespace php;
namespace {
std::string serialized(const Variant &value) { return call("serialize", {value}).toStdString(); }
struct Outcome { std::string value, error, warnings; };
template<class F> Outcome observe(F run) {
    eval("$GLOBALS['context_warnings']=[];");
    Outcome result;
    try { result.value = serialized(run()); }
    catch (zend_object *) {
        auto error = catchException();
        result.error = error.call("getMessage").toStdString();
    }
    result.warnings = eval("return serialize($GLOBALS['context_warnings']);").toStdString();
    EXPECT_EQ(EG(exception), nullptr);
    return result;
}
void sameOutcome(const Outcome &left, const Outcome &right) {
    EXPECT_EQ(left.value, right.value); EXPECT_EQ(left.error, right.error); EXPECT_EQ(left.warnings, right.warnings);
}
}

TEST(context_consumers, byte_deletion_matches_native_binary_inputs_and_preserves_aliases) {
    const std::string sets[] = {"\r\n", std::string("\0\xff.", 3), "abc", std::string(1, '\0')};
    for (const auto &characters : sets) {
        fn::TrimMask mask(0, 0, 0, 0);
        Array search = Array::emptyValue();
        for (unsigned char c : characters) { mask.bytes[c] = true; search.append(String(std::string(1, c))); }
        for (size_t length : {0, 1, 2, 7, 64, 1024}) {
            for (unsigned seed : {0U, 1U, 37U, 255U}) {
                std::string input;
                for (size_t i = 0; i < length; ++i) { input += static_cast<char>((i * seed + seed) & 255); }
                String source(input), alias(source);
                const auto *original = source.str();
                const auto expected = call("str_replace", {search, "", source}).toStdString();
                const auto actual = fn::deleteBytes(source, mask, String(characters));
                EXPECT_EQ(actual.toStdString(), expected);
                EXPECT_EQ(alias.toStdString(), input);
                EXPECT_EQ(source.str(), original);
                if (expected == input) { EXPECT_EQ(actual.str(), original); }
            }
        }
    }
}

TEST(context_consumers, token_all_positions_limits_key_coercions_and_diagnostics_match_php) {
    eval("function contexts_native_token($d,$s,$k,$l){return explode($d,$s,$l)[$k];}"
         "set_error_handler(function($code,$message,$file,$line){$GLOBALS['context_warnings'][]=[$code,$message];return true;});");
    const std::pair<std::string, std::string> cases[] = {{":", "a::b:"}, {"<>", "a<>b<>c"},
        {"abc", "x"}, {":", ""}, {std::string("\0",1), std::string("a\0b\0",4)}, {"", "a:b"}};
    const char *keys[] = {"0", "1", "2", "3", "4", "-1", "PHP_INT_MAX", "PHP_INT_MIN", "'1'", "'01'",
        "'x'", "''", "null", "true", "false", "1.0", "1.5", "NAN", "INF", "[]", "(object)[]"};
    for (const auto &entry : cases) {
        const auto &delimiter = entry.first;
        const auto &source = entry.second;
        for (Int limit : {Int(0), Int(1), Int(2), Int(-1), Int(-2), ZEND_LONG_MIN, ZEND_LONG_MAX}) {
            for (const auto *expression : keys) {
                SCOPED_TRACE(expression);
                Variant key = eval((std::string("return ") + expression + ";").c_str());
                auto expected = observe([&]() { return call("contexts_native_token", {String(delimiter), String(source), key, limit}); });
                sameOutcome(observe([&]() { return fn::explodeItem(String(delimiter), String(source), key, limit); }), expected);
                if (!delimiter.empty()) {
                    fn::ExplodeTokens tokens(String(delimiter), String(source), limit);
                    sameOutcome(observe([&]() { return tokens.item(key); }), expected);
                }
            }
        }
    }
    eval("restore_error_handler();unset($GLOBALS['context_warnings']);");
}

TEST(context_consumers, token_warning_handler_exceptions_propagate_and_whole_input_is_shared) {
    String source("a:b:c");
    auto whole = fn::explodeItem(String(":"), source, Int(0), Int(1));
    EXPECT_EQ(Z_STR_P(whole.unwrap_ptr()), source.str());
    eval("set_error_handler(function($code,$message,$file,$line){throw new RuntimeException($message);});");
    bool caught = false;
    try { fn::explodeItem(String(":"), source, Int(99)); }
    catch (zend_object *) { auto error = catchException(); EXPECT_EQ(error.call("getMessage").toStdString(), "Undefined array key 99"); caught = true; }
    EXPECT_TRUE(caught);
    eval("restore_error_handler();");
}

TEST(context_consumers, merge_shape_reference_cow_and_cursor_fallbacks_match_native) {
    const char *sources[] = {"[]", "[1,2,'x',null,false]", "['x'=>1,0=>2,1=>3]", "[9=>1,-1=>2,'x'=>3]",
        "(function(){$a=[0,1,2];unset($a[1]);return $a;})()",
        "(function(){$a=['a'=>1,'b'=>2,'c'=>3];unset($a['a']);return $a;})()",
        "(function(){$v=1;return ['x'=>&$v];})()", "['x'=>(object)['v'=>1]]", "['x'=>[1,2]]"};
    const char *others[] = {"[]", "[4,5]", "['x'=>8,9=>9]", "['a'=>null,2=>[7]]"};
    for (const auto *first : sources) {
        for (const auto *second : others) {
            for (bool shared : {false, true}) {
                SCOPED_TRACE(first);
                SCOPED_TRACE(second);
                Array target(eval((std::string("return ") + first + ";").c_str()));
                Array source(eval((std::string("return ") + second + ";").c_str()));
                Array expected(call("array_merge", {target, source}));
                Array alias = shared ? target : Array::emptyValue();
                auto before = serialized(alias);
                target = fn::arrayMergeAssign(target, source);
                EXPECT_EQ(serialized(target), serialized(expected));
                target.append(77); expected.append(77);
                EXPECT_EQ(serialized(target), serialized(expected));
                EXPECT_EQ(serialized(alias), before);
                EXPECT_EQ(serialized(call("key", {target})), serialized(call("key", {expected})));
                EXPECT_EQ(serialized(call("current", {target})), serialized(call("current", {expected})));
            }
        }
    }
}

TEST(context_consumers, merge_reuses_only_owned_scalar_canonical_tables) {
    for (const auto *expression : {"[1,2,3]", "['x'=>1,0=>2,1=>3]"}) {
        Array target(eval((std::string("return ") + expression + ";").c_str()));
        Array source(eval("return ['x'=>4,9=>5];"));
        auto *original = target.array();
        target = fn::arrayMergeAssign(target, source);
        EXPECT_EQ(target.array(), original);
    }
    Array target(eval("return [1,2,3];")), alias(target), source(eval("return [4];"));
    auto *original = target.array();
    target = fn::arrayMergeAssign(target, source);
    EXPECT_NE(target.array(), original); EXPECT_EQ(alias.count(), 3);
    target = fn::arrayMergeAssign(target, target);
    EXPECT_EQ(target.count(), 8);
    Array referenced(eval("$GLOBALS['context_merge_ref']=[1,2];return $GLOBALS['context_merge_ref'];"));
    referenced = fn::arrayMergeAssign(referenced, source);
    EXPECT_EQ(eval("return count($GLOBALS['context_merge_ref']);").toInt(), 2);
    eval("unset($GLOBALS['context_merge_ref']);");
}

TEST(context_consumers, merge_does_not_mutate_a_table_with_an_active_hash_iterator) {
    Array target(eval("return [1,2,3];")), source(eval("return [4];"));
    auto iterator = zend_hash_iterator_add(target.array(), 0);
    Array result = fn::arrayMergeAssign(target, source);
    EXPECT_NE(target.array(), result.array());
    EXPECT_EQ(target.count(), 3);
    EXPECT_EQ(result.count(), 4);
    zend_hash_iterator_del(iterator);
}
