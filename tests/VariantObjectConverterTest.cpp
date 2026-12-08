// variant オブジェクト変換器の JSON テスト
#include <gtest/gtest.h>
#include <array>
#include <cstddef>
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

/// @brief 数値フィールドを持つ判別付きオブジェクトの選択肢。
struct TaggedObjectNumber {
    /// @brief JSON の number フィールドに保存する数値。
    int number = 0;

    /// @brief number フィールドの値が等しければ真を返す。
    bool operator==(const TaggedObjectNumber&) const = default;
};

/// @brief テキストフィールドを持つ判別付きオブジェクトの選択肢。
struct TaggedObjectText {
    /// @brief JSON の text フィールドに保存する文字列。
    std::string text;

    /// @brief text フィールドの値が等しければ真を返す。
    bool operator==(const TaggedObjectText&) const = default;
};

/// @brief 判別タグだけで表すオブジェクトの選択肢。
struct TaggedObjectMarker {
    /// @brief マーカー同士は常に等しい。
    bool operator==(const TaggedObjectMarker&) const = default;
};

/// @brief 追加フィールドを持つ二つの型とタグのみの型を含むテスト用 variant。
using TaggedObject = std::variant<TaggedObjectNumber, TaggedObjectText, TaggedObjectMarker>;

/// @brief variant の選択肢と異なる順序で登録項目を作る。
auto makeTaggedObjectEntries() {
    static const auto numberFields =
        getFieldSet(getRequiredField(&TaggedObjectNumber::number, "number"));
    static const auto textFields = getFieldSet(getRequiredField(&TaggedObjectText::text, "text"));
    return std::tuple{
        makeVariantObjectSerializerEntry<TaggedObjectText>("Text", textFields),
        makeVariantObjectSerializerEntry<TaggedObjectMarker>("Marker"),
        makeVariantObjectSerializerEntry<TaggedObjectNumber>("Number", numberFields),
    };
}

/// @brief タグ検索のテストで各選択肢を区別する空の型。
template <std::size_t Index>
struct IndexedTag {};

/// @brief 多数のタグで読み書き双方が同じ選択肢を参照することを確認する。
template <std::size_t... Index>
void checkVariantTagLookup(std::index_sequence<Index...>) {
    using Value = std::variant<IndexedTag<Index>...>;
    const std::array tags{("Tag" + std::to_string(Index))...};
    const auto converter = getVariantObjectConverter<Value>(
        std::tuple{makeVariantObjectSerializerEntry<IndexedTag<Index>>(tags[Index])...});

    for (std::size_t index = 0; index < tags.size(); ++index) {
        const auto input = "{type:\"" + tags[index] + "\"}";
        SCOPED_TRACE(input);
        Value parsed;
        readJsonString(input, parsed, converter);
        EXPECT_EQ(parsed.index(), index);
        EXPECT_EQ(getJsonContent(parsed, converter), input);
    }
}

} // namespace

/// @brief 登録順にかかわらず各選択肢を判別し、判別キーを先頭に出力する。
TEST(JsonVariantObjectConverterTest, RoundTripsAlternativesRegisteredOutOfOrder) {
    const auto converter =
        getVariantObjectConverter<TaggedObject>(makeTaggedObjectEntries(), "kind");

    testJsonRoundTrip(TaggedObject{TaggedObjectNumber{7}}, "{kind:\"Number\",number:7}", converter);
    testJsonRoundTrip(
        TaggedObject{TaggedObjectText{"value"}}, "{kind:\"Text\",text:\"value\"}", converter);
    testJsonRoundTrip(TaggedObject{TaggedObjectMarker{}}, "{kind:\"Marker\"}", converter);
}

/// @brief 10件を超えるタグのそれぞれを検索できる。
TEST(JsonVariantObjectConverterTest, RoundTripsManyTaggedAlternatives) {
    checkVariantTagLookup(std::make_index_sequence<12>{});
}

/// @brief 判別キーまたはタグのみの選択肢が形式に従わない場合に読み込みを拒否する。
TEST(JsonVariantObjectConverterTest, RejectsInvalidTaggedObjects) {
    const auto converter = getVariantObjectConverter<TaggedObject>(makeTaggedObjectEntries());
    constexpr std::array inputs{
        "{}",
        "{number:7}",
        "{number:7,type:\"Number\"}",
        "{type:7,number:7}",
        "{type:\"Unknown\"}",
        "{type:\"Marker\",number:7}",
    };
    for (const char* input : inputs) {
        SCOPED_TRACE(input);
        TaggedObject parsed;
        EXPECT_THROW(readJsonString(input, parsed, converter), std::runtime_error);
    }
}

/// @brief 型とタグのどちらかが重複する登録を拒否する。
TEST(JsonVariantObjectConverterTest, RejectsDuplicateRegistrations) {
    const auto [text, marker, number] = makeTaggedObjectEntries();
    const auto duplicateType =
        std::tuple{text, marker, makeVariantObjectSerializerEntry<TaggedObjectMarker>("Other")};
    const auto duplicateTag =
        std::tuple{text, makeVariantObjectSerializerEntry<TaggedObjectMarker>("Text"), number};

    EXPECT_THROW(getVariantObjectConverter<TaggedObject>(duplicateType), std::invalid_argument);
    EXPECT_THROW(getVariantObjectConverter<TaggedObject>(duplicateTag), std::invalid_argument);
}

/// @brief 同じ登録項目を選択肢順の異なる二つの variant の読み書きに再利用できる。
TEST(JsonVariantObjectConverterTest, ReusesEntriesAcrossVariantAlternativeOrders) {
    using ReorderedTaggedObject =
        std::variant<TaggedObjectText, TaggedObjectMarker, TaggedObjectNumber>;
    const auto entries = makeTaggedObjectEntries();
    const auto converter = getVariantObjectConverter<TaggedObject>(entries);
    const auto reorderedConverter = getVariantObjectConverter<ReorderedTaggedObject>(entries);

    constexpr auto numberJson = "{type:\"Number\",number:7}";
    constexpr auto markerJson = "{type:\"Marker\"}";
    testJsonRoundTrip(TaggedObject{TaggedObjectNumber{7}}, numberJson, converter);
    testJsonRoundTrip(TaggedObject{TaggedObjectMarker{}}, markerJson, converter);
    testJsonRoundTrip(ReorderedTaggedObject{TaggedObjectNumber{7}}, numberJson, reorderedConverter);
    testJsonRoundTrip(ReorderedTaggedObject{TaggedObjectMarker{}}, markerJson, reorderedConverter);
}
