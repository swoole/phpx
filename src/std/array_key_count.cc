#include "std/array.h"

namespace php::fn {
Int countKeyTypes(Array source, uint32_t types) {
    auto *table = source.array();
    const bool integers = (types & (1U << IS_LONG)) != 0;
    const bool strings = (types & (1U << IS_STRING)) != 0;
    Int count = 0;
    if (integers && strings) {
        count = static_cast<Int>(zend_hash_num_elements(table));
    } else if (integers || strings) {
        if (HT_IS_PACKED(table)) {
            count = integers ? static_cast<Int>(zend_hash_num_elements(table)) : 0;
        } else {
            zend_string *key;
            ZEND_HASH_FOREACH_STR_KEY(table, key) {
                count += key ? strings : integers;
            }
            ZEND_HASH_FOREACH_END();
        }
    }
    // array_keys releases its source before the pure filter/count consumers.
    // No key is destructible, so the intermediate arrays need no lifetime keeper.
    source.unset();
    throwErrorIfOccurred();
    return count;
}
}  // namespace php::fn
