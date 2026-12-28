#include "phpx_test.h"
#include "typephp_buffer.h"

TEST(typephp_buffer, readers_share_storage_and_clone_the_cursor) {
    php::String source("abcd");
    auto r = php::buffer::createReader(source);
    EXPECT_STREQ(ZSTR_VAL(r.ce()->name), "Std\\ReadBuffer");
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
    EXPECT_STREQ(ZSTR_VAL(w.ce()->name), "Std\\WriteBuffer");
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

TEST(typephp_buffer, slices_share_bytes_with_independent_bounds) {
    php::String source("01234567");
    auto parent = php::buffer::createReader(source);
    php::buffer::seek(parent, 2);
    auto view = php::buffer::slice(parent, 4);
    EXPECT_EQ(php::buffer::tell(parent), 6);
    EXPECT_EQ(php::buffer::tell(view), 0);
    EXPECT_EQ(php::buffer::length(view), 4);
    EXPECT_EQ(php::buffer::detail::readField(view, 1), ZSTR_VAL(source.str()) + 2);
    auto child = php::buffer::slice(view, 2);
    EXPECT_EQ(php::buffer::detail::readField(child, 1), ZSTR_VAL(source.str()) + 3);
    EXPECT_EQ(php::buffer::toString(child).toStdString(), "34");
    EXPECT_EQ(php::buffer::readBytes(child).toStdString(), "4");
    EXPECT_TRUE(php::buffer::eof(child));
    EXPECT_EQ(php::buffer::readBytes(view).toStdString(), "5");
    EXPECT_EQ(php::buffer::readBytes(parent).toStdString(), "67");
}

TEST(typephp_buffer, truncate_preserves_capacity_and_only_detaches_shared_writes) {
    auto w = php::buffer::createWriter(32);
    php::buffer::writeBytes(w, php::String("abcde"));
    auto *data = php::buffer::toString(w).str();
    php::buffer::truncate(w, 4);
    EXPECT_EQ(php::buffer::toString(w).str(), data);
    EXPECT_EQ(php::buffer::tell(w), 4);
    auto snapshot = php::buffer::toString(w);
    php::buffer::seek(w, 1);
    php::buffer::truncate(w, 2);
    EXPECT_EQ(php::buffer::tell(w), 1);
    EXPECT_EQ(php::buffer::capacity(w), 32);
    EXPECT_EQ(php::buffer::toString(w).toStdString(), "ab");
    EXPECT_EQ(snapshot.toStdString(), "abcd");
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

#ifndef PHPX_NANO
TEST(typephp_buffer, bigint_fields_keep_unsigned_magnitudes_and_twos_complement) {
    using php::binary::Order;
    auto w = php::buffer::createWriter();
    php::buffer::writeByte(w, 42);
    auto x = php::BigInt::newInstance(php::Variant("18446744073709551615"));
    php::buffer::writeBigInt<8, false, Order::Little>(w, x);
    php::buffer::writeBigInt<16, false, Order::Big>(w, x);
    auto y = php::toBigInt(php::Int{-2});
    php::buffer::writeBigInt<16, true, Order::Little>(w, y);
    EXPECT_EQ(y.toBox<php::BigInt>()->value.get_str(), "-2");
    auto bytes = php::buffer::toString(w);
    EXPECT_EQ(bytes.toStdString(), "*" + std::string(8, '\xff') + std::string(8, '\0') +
                                       std::string(8, '\xff') + '\xfe' + std::string(15, '\xff'));

    auto r = php::buffer::createReader(bytes);
    php::buffer::seek(r, 1);
    auto first = php::buffer::readBigInt<8, false, Order::Little>(r);
    auto second = php::buffer::readBigInt<16, false, Order::Big>(r);
    auto third = php::buffer::readBigInt<16, true, Order::Little>(r);
    EXPECT_EQ(first.toBox<php::BigInt>()->value.get_str(), "18446744073709551615");
    EXPECT_EQ(second.toBox<php::BigInt>()->value.get_str(), "18446744073709551615");
    EXPECT_EQ(third.toBox<php::BigInt>()->value.get_str(), "-2");
    EXPECT_TRUE(php::buffer::eof(r));
}
#endif
