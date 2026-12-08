/// @file FixedValueConverterTest.cpp
/// @brief 固定の JSON 値と C++ 値の対応を検証する。

#include <gtest/gtest.h>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>

import rai.serialization.core;
import rai.serialization.json;
import rai.serialization.json_io;
import rai.serialization.test_helper;

using namespace rai::serialization;
using namespace rai::serialization::test;

//! bool に対応付けた null を読み書きし、対応付けていない bool 値を拒否する。
TEST(JsonFixedValueConverterTest, MapsNullToTrue) {
    const auto converter = getFixedValueConverter(nullptr, true);
    testJsonRoundTrip(true, "null", converter);
    EXPECT_THROW(getJsonContent(false, converter), std::runtime_error);

    for (const char* input : {"true", "false", "\"null\"", "{}"}) {
        SCOPED_TRACE(input);
        bool value = false;
        EXPECT_THROW(readJsonString(input, value, converter), std::runtime_error);
        EXPECT_FALSE(value);
    }
}

//! 空文字列も固定文字列として扱い、null を拒否する。
TEST(JsonFixedValueConverterTest, DistinguishesEmptyStringFromNull) {
    const auto converter = getFixedValueConverter("", true);
    testJsonRoundTrip(true, "\"\"", converter);
    EXPECT_THROW(getJsonContent(false, converter), std::runtime_error);

    bool value = false;
    EXPECT_THROW(readJsonString("null", value, converter), std::runtime_error);
    EXPECT_FALSE(value);
}

//! コンストラクターで指定したトークン種別と読み込み値の両方を照合する。
TEST(JsonFixedValueConverterTest, MatchesConfiguredTokenAndValue) {
    const FixedValueConverter<bool, std::int64_t> converter(FormatTokenType::Integer, 7, true);
    testJsonRoundTrip(true, "7", converter);

    for (const char* input : {"8", "7.0", "\"7\""}) {
        SCOPED_TRACE(input);
        bool value = false;
        EXPECT_THROW(readJsonString(input, value, converter), std::runtime_error);
        EXPECT_FALSE(value);
    }
}

//! エラー通知先が継続を許可した場合にだけ、固定値の読み取りを続ける。
TEST(JsonFixedValueConverterTest, ContinuesAfterReportedReadError) {
    struct ContinueOnError : FormatIssueSink {
        std::size_t errorCount = 0;

        //! 回復可能な読み取りエラーで継続を許可する。
        bool recoverableError(std::string_view, std::size_t) override {
            ++errorCount;
            return true;
        }
    } issueSink;

    const FixedValueConverter<bool, wchar_t> converter(FormatTokenType::String, L'x', true);
    bool value = false;
    EXPECT_THROW(readJsonString("\"long\"", value, converter), std::runtime_error);
    EXPECT_FALSE(value);

    EXPECT_NO_THROW(readJsonString("\"long\"", value, issueSink, converter));
    EXPECT_EQ(issueSink.errorCount, 1u);
    EXPECT_TRUE(value);
}
