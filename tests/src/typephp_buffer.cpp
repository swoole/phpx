#include "phpx_test.h"
#include "typephp_buffer.h"

TEST(typephp_buffer, readers_share_storage_and_clone_the_cursor) {
    php::String source("abcd");
    auto r = php::buffer::createReader(source);
    ASSERT_EQ(source.str(), php::buffer::toString(r).str());
    EXPECT_EQ(source.str(), php::buffer::readBytes(r).str());
    EXPECT_TRUE(php::buffer::eof(r));
    php::buffer::seek(r, -3, SEEK_END);
    php::Object copy(r.object()->handlers->clone_obj(r.object()), php::Ctor::Move);
    EXPECT_EQ(php::buffer::readByte(copy), 'b');
    EXPECT_EQ(php::buffer::tell(r), 1);
    EXPECT_EQ(php::buffer::readBytes(r, 2).toStdString(), "bc");
    EXPECT_EQ(php::buffer::remaining(r), 1);
}

TEST(typephp_buffer, initial_capacity_preallocates_storage_without_writing) {
    auto w = php::buffer::createWriter(32);
    EXPECT_EQ(php::buffer::capacity(w), 32);
    EXPECT_EQ(php::buffer::length(w), 0);
    EXPECT_EQ(php::buffer::tell(w), 0);
    auto *data = php::buffer::toString(w).str();
    php::buffer::writeByte(w, 'A');
    php::buffer::fill(w, 'B', 31);
    EXPECT_EQ(php::buffer::toString(w).str(), data);
    EXPECT_EQ(php::buffer::capacity(w), 32);
    php::buffer::writeByte(w, 'C');
    EXPECT_GE(php::buffer::capacity(w), 33);
    EXPECT_EQ(php::buffer::toString(w).toStdString(), "A" + std::string(31, 'B') + "C");
}

TEST(typephp_buffer, writers_keep_snapshots_and_overwrite_without_truncating) {
    auto w = php::buffer::createWriter();
    php::buffer::reserve(w, 256);
    php::buffer::writeBytes(w, php::String("abcd"));
    auto snapshot = php::buffer::toString(w);
    const auto hash = snapshot.hashCode();
    php::buffer::seek(w, 1);
    php::buffer::fill(w, 'x', 2);
    EXPECT_NE(php::buffer::toString(w).str(), snapshot.str());
    EXPECT_EQ(snapshot.hashCode(), hash);
    EXPECT_EQ(snapshot.toStdString(), "abcd");
    EXPECT_EQ(php::buffer::toString(w).toStdString(), "axxd");
    auto *data = php::buffer::toString(w).str();
    zend_string_hash_val(data);
    GC_ADD_FLAGS(data, IS_STR_VALID_UTF8);
    php::buffer::writeByte(w, 255);
    EXPECT_EQ(php::buffer::toString(w).str(), data);
    EXPECT_EQ(ZSTR_H(data), 0u);
    EXPECT_FALSE(GC_FLAGS(data) & IS_STR_VALID_UTF8);
    php::buffer::clear(w);
    EXPECT_EQ(php::buffer::toString(w).str(), data);
    EXPECT_EQ(php::buffer::length(w), 0);
    EXPECT_EQ(php::buffer::capacity(w), 256);
    EXPECT_EQ(php::buffer::tell(w), 0);
}

TEST(typephp_buffer, clear_detaches_shared_storage_and_reuses_the_full_capacity) {
    auto w = php::buffer::createWriter(64);
    php::buffer::writeBytes(w, php::String("first"));
    auto snapshot = php::buffer::toString(w);
    const auto hash = snapshot.hashCode();
    php::buffer::clear(w);
    auto *empty = php::buffer::toString(w).str();
    ASSERT_NE(empty, snapshot.str());
    ASSERT_EQ(php::buffer::capacity(w), 64);
    EXPECT_EQ(php::buffer::length(w), 0);
    EXPECT_EQ(php::buffer::tell(w), 0);
    EXPECT_EQ(ZSTR_VAL(empty)[0], '\0');
    php::buffer::fill(w, 'x', 64);
    EXPECT_EQ(php::buffer::toString(w).str(), empty);
    EXPECT_EQ(php::buffer::toString(w).toStdString(), std::string(64, 'x'));
    EXPECT_EQ(snapshot.toStdString(), "first");
    EXPECT_EQ(snapshot.hashCode(), hash);
    php::buffer::clear(w);
    EXPECT_EQ(php::buffer::toString(w).str(), empty);
}

TEST(typephp_buffer, sparse_seek_only_allocates_when_writing) {
    auto w = php::buffer::createWriter();
    php::buffer::seek(w, 1024);
    php::buffer::fill(w, 0, 0);
    EXPECT_EQ(php::buffer::capacity(w), 0);
    EXPECT_EQ(php::buffer::length(w), 0);
    php::buffer::writeByte(w, 255);
    EXPECT_EQ(php::buffer::toString(w).toStdString(), std::string(1024, '\0') + "\xff");
}
