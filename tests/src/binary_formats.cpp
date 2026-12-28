#include "phpx_test.h"
#include "std/pack.h"
#include "std/float16.h"
#include <cmath>
#include <limits>

using namespace php;
using binary::Order;

namespace {
template <typename Unsigned, Order Endian, bool Signed = false>
void checkInteger(char code) {
    for (Int value : {ZEND_LONG_MIN, Int{-65537}, Int{-1}, Int{0}, Int{255}, Int{65536}, ZEND_LONG_MAX}) {
        SCOPED_TRACE(code);
        SCOPED_TRACE(value);
        String format(&code, 1);
        auto expected = call("pack", VarList{format, value}).toString();
        auto actual = binary::allocate(sizeof(Unsigned));
        binary::writeInteger<Unsigned, Endian>(ZSTR_VAL(actual.str()), value);
        EXPECT_TRUE(actual.equals(expected));
        auto decoded = Array(call("unpack", VarList{format, expected})).get(1).toInt();
        EXPECT_EQ((binary::readInteger<Unsigned, Endian, Signed>(expected.data())), decoded);
    }
}

template <typename FloatType, Order Endian>
void checkFloat(char code) {
    for (Float value : {Float{-0.0}, Float{1.25}, Float{-1.5}, std::numeric_limits<Float>::infinity(),
                        -std::numeric_limits<Float>::infinity(), std::numeric_limits<Float>::quiet_NaN()}) {
        SCOPED_TRACE(code);
        String format(&code, 1);
        auto expected = call("pack", VarList{format, value}).toString();
        auto actual = binary::allocate(sizeof(FloatType));
        binary::writeFloat<FloatType, Endian>(ZSTR_VAL(actual.str()), value);
        EXPECT_TRUE(actual.equals(expected));
        auto decoded = Array(call("unpack", VarList{format, expected})).get(1).toFloat();
        auto read = binary::readFloat<FloatType, Endian>(expected.data());
        if (std::isnan(decoded)) { EXPECT_TRUE(std::isnan(read)); }
        else { EXPECT_EQ(read, decoded); EXPECT_EQ(std::signbit(read), std::signbit(decoded)); }
    }
}

template <typename Codec, int FractionBits, int Bias>
void checkShortFloat() {
    constexpr int unit = 1 << FractionBits;
    for (unsigned raw = 0; raw <= 0xffff; ++raw) {
        const int exponent = (raw & 0x7fff) >> FractionBits;
        const int fraction = raw & (unit - 1);
        const double decoded = Codec::decode(static_cast<uint16_t>(raw));
        if (exponent == 2 * Bias + 1 && fraction != 0) {
            ASSERT_TRUE(std::isnan(decoded)) << raw;
            ASSERT_TRUE(std::isnan(Codec::decode(Codec::encode(decoded)))) << raw;
            continue;
        }
        ASSERT_EQ(std::signbit(decoded), (raw & 0x8000) != 0) << raw;
        if (exponent == 2 * Bias + 1) {
            ASSERT_TRUE(std::isinf(decoded)) << raw;
        } else {
            const double expected = std::ldexp(exponent ? unit + fraction : fraction,
                                               (exponent ? exponent : 1) - Bias - FractionBits);
            ASSERT_EQ(std::abs(decoded), expected) << raw;
        }
        ASSERT_EQ(Codec::encode(decoded), raw) << raw;
    }

    // Check midpoint ties in both directions, including the zero/subnormal boundary.
    const double step = std::ldexp(1.0, -FractionBits);
    const double tie = 1.0 + step / 2;
    EXPECT_EQ(Codec::encode(tie), Bias * unit);
    EXPECT_EQ(Codec::encode(std::nextafter(tie, 2.0)), Bias * unit + 1);
    EXPECT_EQ(Codec::encode(tie + step), Bias * unit + 2);
    const double tiny = std::ldexp(1.0, -Bias - FractionBits);
    EXPECT_EQ(Codec::encode(tiny), 0);
    EXPECT_EQ(Codec::encode(-tiny), 0x8000);
    EXPECT_EQ(Codec::encode(std::nextafter(tiny, 1.0)), 1);
    EXPECT_EQ(Codec::encode((unit - 0.5) * tiny * 2), unit);
    const double overflow = std::ldexp(2.0 - step / 2, Bias);
    EXPECT_EQ(Codec::encode(std::nextafter(overflow, 0.0)), (2 * Bias + 1) * unit - 1);
    EXPECT_EQ(Codec::encode(overflow), (2 * Bias + 1) * unit);
}
}  // namespace

TEST(binary_formats, integer_codecs_match_zend_at_signed_boundaries) {
    checkInteger<uint8_t, Order::Native, true>('c');
    checkInteger<uint8_t, Order::Native>('C');
    checkInteger<uint16_t, Order::Native, true>('s');
    checkInteger<uint16_t, Order::Native>('S');
    checkInteger<uint16_t, Order::Big>('n');
    checkInteger<uint16_t, Order::Little>('v');
    checkInteger<uint32_t, Order::Native, true>('i');
    checkInteger<uint32_t, Order::Native>('I');
    checkInteger<uint32_t, Order::Native, true>('l');
    checkInteger<uint32_t, Order::Native>('L');
    checkInteger<uint32_t, Order::Big>('N');
    checkInteger<uint32_t, Order::Little>('V');
#if SIZEOF_ZEND_LONG == 8
    checkInteger<uint64_t, Order::Native, true>('q');
    checkInteger<uint64_t, Order::Native>('Q');
    checkInteger<uint64_t, Order::Big>('J');
    checkInteger<uint64_t, Order::Little>('P');
#endif
}

TEST(binary_formats, narrow_fields_preserve_adjacent_bytes_and_extend_the_wire_sign) {
    char bytes[] = "abcdefghijk";
    binary::writeInteger<uint32_t, Order::Big, 3>(bytes + 1, -2);
    EXPECT_EQ(std::string(bytes, 11), std::string("a\xff\xff\xfe" "efghijk", 11));
    EXPECT_EQ((binary::readInteger<uint32_t, Order::Big, true, 3>(bytes + 1)), -2);
    EXPECT_EQ((binary::readInteger<uint32_t, Order::Big, false, 3>(bytes + 1)), 0xfffffe);
#if SIZEOF_ZEND_LONG == 8
    binary::writeInteger<uint64_t, Order::Little, 6>(bytes + 4, 0x800000000001);
    EXPECT_EQ(std::string(bytes, 11), std::string("a\xff\xff\xfe\x01\0\0\0\0\x80k", 11));
    EXPECT_EQ((binary::readInteger<uint64_t, Order::Little, true, 6>(bytes + 4)), -0x7fffffffffff);
    EXPECT_EQ((binary::readInteger<uint64_t, Order::Little, false, 6>(bytes + 4)), 0x800000000001);
#endif
}

TEST(binary_formats, short_floats_match_all_bit_patterns_and_round_to_nearest_even) {
    checkShortFloat<binary::Float16, 10, 15>();
    checkShortFloat<binary::BFloat16, 7, 127>();
}

TEST(binary_formats, floating_codecs_match_zend_including_nan_and_signed_zero) {
    checkFloat<float, Order::Native>('f');
    checkFloat<float, Order::Little>('g');
    checkFloat<float, Order::Big>('G');
    checkFloat<double, Order::Native>('d');
    checkFloat<double, Order::Little>('e');
    checkFloat<double, Order::Big>('E');
}

TEST(binary_formats, result_keys_and_owned_strings_survive_replacement) {
    Array result(static_cast<size_t>(8));
    String key("name"), value("a\0b", 3), numeric("1");
    auto storage = value.str();
    binary::put(result, key.str(), value);
    EXPECT_EQ(result.get(key).toString().str(), storage);
    EXPECT_TRUE(value.equals(String("a\0b", 3)));
    binary::put(result, numeric.str(), Int{42});
    EXPECT_EQ(result.get(1).toInt(), 42);
    binary::put(result, key.str(), Int{7});
    EXPECT_EQ(result.get(key).toInt(), 7);
    EXPECT_TRUE(value.equals(String("a\0b", 3)));
    EXPECT_TRUE(binary::numberedKey("field", 123).equals("field123"));
}

TEST(binary_formats, diagnostics_cross_the_native_boundary_immediately) {
    eval("set_error_handler(static function ($severity, $message, $file, $line) { throw new RuntimeException($message); });");
    bool continued = false, caught = false;
    String input("a");
    try {
        binary::Reader reader(input, 0);
        reader.need(4, 'N');
        continued = true;
    } catch (zend_object *) { caught = true; }
    EXPECT_TRUE(caught);
    EXPECT_FALSE(continued);
    ASSERT_NE(EG(exception), nullptr);
    EXPECT_TRUE(catchException().instanceOf("RuntimeException"));
    call("restore_error_handler", VarList{});
    EXPECT_EQ(EG(exception), nullptr);
}

TEST(binary_formats, typed_snapshots_own_borrowed_input_without_scalar_conversion) {
    Variant source("ABCD");
    String borrowed(source.ptr(), Ctor::Indirect);
    auto owned = binary::snapshot(borrowed);
    source = Variant("Q");
    EXPECT_TRUE(owned.equals("ABCD"));
    binary::Reader reader(owned, 1);
    EXPECT_EQ(reader.remaining(), 3U);
    EXPECT_EQ(reader.current()[0], 'B');
    reader.advance(2);
    EXPECT_EQ(reader.current()[0], 'D');
    reader.back(9);
    EXPECT_EQ(reader.current()[0], 'B');
    reader.seek(2);
    EXPECT_EQ(reader.current()[0], 'D');
    EXPECT_TRUE(reader.skip(1));
    EXPECT_EQ(reader.remaining(), 0U);
    EXPECT_TRUE(reader.need(0, 'a'));
    auto variantSnapshot = binary::snapshot(Variant("XYZ"));
    EXPECT_TRUE(variantSnapshot.equals("XYZ"));
}

TEST(binary_formats, reader_cold_checks_preserve_cursor_and_diagnostic_order) {
    eval(R"PHP(
        $GLOBALS['binary_reader_errors'] = [];
        set_error_handler(static function ($severity, $message, $file, $line) {
            $GLOBALS['binary_reader_errors'][] = $message;
            return true;
        });
    )PHP");
    String bytes("!ABCD");
    binary::Reader reader(bytes, 1);
    reader.advance(2);
    EXPECT_FALSE(reader.need(INT_MAX, 'a'));
    reader.seek(99);
    EXPECT_EQ(reader.remaining(), 2U);
    EXPECT_EQ(reader.current()[0], 'C');
    EXPECT_FALSE(reader.skip(9));
    EXPECT_EQ(reader.remaining(), 0U);
    call("restore_error_handler", VarList{});
    Array errors(global("binary_reader_errors"));
    ASSERT_EQ(errors.count(), 3U);
    EXPECT_TRUE(errors.get(0).toString().equals("unpack(): Type a: integer overflow"));
    EXPECT_TRUE(errors.get(1).toString().equals("unpack(): Type @: outside of string"));
    EXPECT_TRUE(errors.get(2).toString().equals(
        "unpack(): Type x: not enough input values, need 1 values but only 0 were provided"));
    eval("unset($GLOBALS['binary_reader_errors']);");
    EXPECT_EQ(EG(exception), nullptr);
}
