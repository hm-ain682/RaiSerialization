/// @file VariantConverterTest.cpp
/// @brief JSON トークンで判別する variant 変換を検証する。

#include <gtest/gtest.h>
#include <cstddef>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <variant>

import rai.serialization.core;
import rai.serialization.json_io;
import rai.serialization.test_helper;

using namespace rai::serialization;
using namespace rai::serialization::test;

namespace {

/// @brief 数値フィールドを持つオブジェクトの選択肢。
struct NumberObject {
    int number = 0; ///< JSON の number フィールドに保存する数値。

    //! 数値フィールドの値を比較する。
    bool operator==(const NumberObject&) const = default;
};

/// @brief 文字列マーカーとタグを持たないオブジェクトの混在を検証する型。
using MixedValue = std::variant<std::monostate, NumberObject>;

//! JSON トークンの登録順と variant の選択肢順を変えたコンバーターを作る。
auto makeMixedValueConverter() {
    static const auto fields = getFieldSet(getRequiredField(&NumberObject::number, "number"));
    return getVariantConverter<MixedValue>(std::tuple{
        makeVariantConverterEntry(
            FormatTokenType::StartObject, getObjectSerializerConverter<NumberObject>(fields)),
        makeVariantConverterEntry(
            FormatTokenType::String, getFixedValueConverter(std::string("self"), std::monostate{})),
    });
}

} // namespace

//! 固定文字列とオブジェクトを別の変換器で読み書きする。
TEST(JsonVariantConverterTest, RoundTripsDifferentJsonTokenTypes) {
    const auto converter = makeMixedValueConverter();
    testJsonRoundTrip(MixedValue{std::monostate{}}, "\"self\"", converter);
    testJsonRoundTrip(MixedValue{NumberObject{7}}, "{number:7}", converter);
}

//! const 修飾だけが異なる選択肢に対して、それぞれの変換器を使う。
TEST(JsonVariantConverterTest, DistinguishesConstAlternativeOnWrite) {
    struct ConstZeroConverter {
        using Value = const int;

        //! 固定の文字列を検証する。選択肢はデフォルト構築で 0 になる。
        std::size_t read(FormatReader& parser, Value&) const {
            int zero = 0;
            return getFixedValueConverter("zero", 0).read(parser, zero);
        }

        //! const の 0 を固定の文字列で書き出す。
        void write(FormatWriter& writer, const Value& value) const {
            getFixedValueConverter("zero", 0).write(writer, value);
        }
    };

    using Value = std::variant<int, const int>;
    const auto converter = getVariantConverter<Value>(std::tuple{
        makeVariantConverterEntry(FormatTokenType::String, ConstZeroConverter{}),
        makeVariantConverterEntry(FormatTokenType::Integer, getConverter<int>()),
    });
    testJsonRoundTrip(Value{std::in_place_index<0>, 0}, "0", converter);
    testJsonRoundTrip(Value{std::in_place_index<1>, 0}, "\"zero\"", converter);
}

//! 未登録のトークンと選択肢内の不正値を拒否し、以前の選択肢を保持する。
TEST(JsonVariantConverterTest, RetainsValueOnInvalidInput) {
    const auto converter = makeMixedValueConverter();
    const MixedValue previous{NumberObject{7}};
    for (const char* input : {"null", "[]", "\"other\"", "{}"}) {
        SCOPED_TRACE(input);
        MixedValue value = previous;
        EXPECT_THROW(readJsonString(input, value, converter), std::runtime_error);
        EXPECT_EQ(value, previous);
    }
}

#ifdef GTEST_HAS_DEATH_TEST
//! 同じトークンの複数登録や、値を開始できないトークンの登録をデバッグ時に検出する。
TEST(JsonVariantConverterDeathTest, DetectsInvalidTokenRegistrations) {
    using Value = std::variant<std::monostate, bool>;
    const auto markerConverter = getFixedValueConverter("self", std::monostate{});
    const auto boolConverter = getConverter<bool>();
    const auto duplicateToken = std::tuple{
        makeVariantConverterEntry(FormatTokenType::String, markerConverter),
        makeVariantConverterEntry(FormatTokenType::String, boolConverter),
    };
    const auto invalidToken = std::tuple{
        makeVariantConverterEntry(FormatTokenType::String, markerConverter),
        makeVariantConverterEntry(FormatTokenType::Key, boolConverter),
    };
    EXPECT_DEBUG_DEATH((void)getVariantConverter<Value>(duplicateToken),
        "Duplicate variant converter token");
    EXPECT_DEBUG_DEATH((void)getVariantConverter<Value>(invalidToken),
        "A variant converter entry must start with a JSON value");
}
#endif
