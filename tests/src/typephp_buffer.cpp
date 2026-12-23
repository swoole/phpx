#include "phpx_test.h"
#include "typephp_buffer.h"

TEST(typephp_buffer, snapshots_share_storage_until_mutation) {
    php::String source("abcd");
    const auto hash = source.hashCode();
    auto value = php::buffer::create(source);
    auto snapshot = php::buffer::toString(value);
    ASSERT_EQ(source.str(), snapshot.str());
    php::buffer::write(value, 1, php::String("xy!"), 2);
    auto updated = php::buffer::toString(value);
    EXPECT_NE(updated.str(), source.str());
    EXPECT_EQ(updated.toStdString(), "axyd");
    EXPECT_EQ(source.hashCode(), hash);
    EXPECT_EQ(snapshot.toStdString(), "abcd");
    EXPECT_EQ(php::buffer::toString(value).str(), updated.str());
    php::buffer::append(value, updated);
    EXPECT_EQ(php::buffer::toString(value).toStdString(), "axydaxyd");
    EXPECT_EQ(updated.toStdString(), "axyd");
}

TEST(typephp_buffer, reuse_invalidates_cached_hash_and_utf8) {
    auto value = php::buffer::create();
    php::buffer::reserve(value, 256);
    php::buffer::append(value, php::String("abc"));
    auto *data = php::buffer::toString(value).str();
    zend_string_hash_val(data);
    GC_ADD_FLAGS(data, IS_STR_VALID_UTF8);
    php::buffer::write(value, 0, php::String("\xff", 1));
    EXPECT_EQ(php::buffer::toString(value).str(), data);
    EXPECT_EQ(ZSTR_H(data), 0u);
    EXPECT_FALSE(GC_FLAGS(data) & IS_STR_VALID_UTF8);
    php::buffer::clear(value);
    EXPECT_EQ(php::buffer::capacity(value), 256);
    php::buffer::resize(value, 3);
    EXPECT_EQ(php::buffer::toString(value).toStdString(), std::string(3, '\0'));
    EXPECT_EQ(ZSTR_VAL(data)[3], '\0');
}

TEST(typephp_buffer, clone_shares_storage_but_not_the_object) {
    auto a = php::buffer::create(php::String("A"));
    php::Object b(a.object()->handlers->clone_obj(a.object()), php::Ctor::Move);
    ASSERT_NE(a.object(), b.object());
    ASSERT_EQ(php::buffer::toString(a).str(), php::buffer::toString(b).str());
    b.offsetSet(0, "Z");
    EXPECT_EQ(php::buffer::toString(a).toStdString(), "A");
    EXPECT_EQ(php::buffer::toString(b).toStdString(), "Z");
}
