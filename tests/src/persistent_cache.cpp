#include "phpx_test.h"
#include "typephp_helper.h"

TEST(persistent_cache, resolves_once_and_resets) {
    php::PersistentCacheSlot<int *> slot{};
    int first = 1;
    int second = 2;
    int calls = 0;

    auto *value = php::getPersistentCache(slot, [&]() {
        calls++;
        return &first;
    });
    ASSERT_EQ(value, &first);

    value = php::getPersistentCache(slot, [&]() {
        calls++;
        return &second;
    });
    ASSERT_EQ(value, &first);
    ASSERT_EQ(calls, 1);

    php::resetPersistentCache(slot);
    value = php::getPersistentCache(slot, [&]() {
        calls++;
        return &second;
    });
    ASSERT_EQ(value, &second);
    ASSERT_EQ(calls, 2);
}

TEST(persistent_cache, supports_integral_sentinel) {
    php::PersistentCacheSlot<uint32_t> slot{};
    int calls = 0;

    auto value = php::getPersistentCache(slot, [&]() {
        calls++;
        return uint32_t{1024};
    });
    ASSERT_EQ(value, 1024u);
    ASSERT_EQ(php::getPersistentCache(slot,
                                      [&]() {
                                          calls++;
                                          return uint32_t{2048};
                                      }),
              1024u);
    ASSERT_EQ(calls, 1);
}

TEST(persistent_cache, only_publish_stable_functions) {
    php::PersistentCacheSlot<zend_function *> slot{};
    zend_function replacement{};
    replacement.type = ZEND_USER_FUNCTION;
    ASSERT_EQ(php::getPersistentCache(slot, [&]() { return &replacement; }), &replacement);

    auto *builtin = zend_fetch_function_str(ZEND_STRL("array_merge"));
    ASSERT_NE(builtin, nullptr);
    zend_function temporary{};
    temporary.internal_function = builtin->internal_function;
    temporary.common.fn_flags |= ZEND_ACC_NEVER_CACHE;
    ASSERT_EQ(php::getPersistentCache(slot, [&]() { return &temporary; }), &temporary);

    zend_module_entry module{};
    module.type = MODULE_TEMPORARY;
    temporary.internal_function = builtin->internal_function;
    temporary.internal_function.module = &module;
    ASSERT_EQ(php::getPersistentCache(slot, [&]() { return &temporary; }), &temporary);

    ASSERT_EQ(php::getPersistentCache(slot, [&]() { return builtin; }), builtin);
    ASSERT_EQ(php::getPersistentCache(slot, [&]() { return &replacement; }), builtin);
}

TEST(persistent_cache, builtin_slots_match_live_function_table) {
    using php::detail::Builtin;
    ASSERT_EQ(php::detail::findBuiltin(Builtin::ArrayMerge), zend_fetch_function_str(ZEND_STRL("array_merge")));
    ASSERT_EQ(php::detail::findBuiltin(Builtin::ArrayFilter), zend_fetch_function_str(ZEND_STRL("array_filter")));
    ASSERT_EQ(php::detail::findBuiltin(Builtin::Hash), zend_fetch_function_str(ZEND_STRL("hash")));
    ASSERT_EQ(php::detail::findBuiltin(Builtin::JsonLastErrorMsg), zend_fetch_function_str(ZEND_STRL("json_last_error_msg")));
}
