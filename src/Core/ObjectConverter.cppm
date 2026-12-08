/// @file ObjectConverter.cppm
/// @brief JSONの値変換コンバータ群を提供する。

module;
#include <cassert>
#include <memory>
#include <concepts>
#include <cstddef>
#include <type_traits>
#include <utility>
#include <string>
#include <string_view>
#include <stdexcept>
#include <algorithm>
#include <array>
#include <optional>
#include <variant>
#include <functional>
#include <ranges>
#include <span>
#include <tuple>

export module rai.serialization.core:object_converter;

import :format_io;
import :object_serializer;
import rai.collection.sorted_hash_array_map;
import rai.serialization.token_manager;
import rai.serialization.json;

export namespace rai::serialization {

// ******************************************************************************** concept

/// @brief フォーマットへの書き出しと読み込みを行うコンバータに要求される条件を定義する concept。
/// @tparam Converter コンバータ型
/// @tparam Value コンバータが扱う値の型
template <typename Converter, typename Value>
concept IsObjectConverter = std::is_class_v<Converter>
    && requires { typename Converter::Value; }
    && std::is_same_v<typename Converter::Value, Value>
    && requires(const Converter& converter, FormatWriter& writer, const Value& value) {
        converter.write(writer, value);
    }
    && requires(const Converter& converter, FormatReader& parser, Value& value) {
        { converter.read(parser, value) } -> std::same_as<std::size_t>;
    };

/// @brief readメソッドを持つ型を表すconcept。
/// @tparam T 型。
template <typename T>
concept HasReadFormatCore = requires(T& obj, FormatReader& parser) {
    { obj.read(parser) } -> std::same_as<std::size_t>;
};

/// @brief writeメソッドを持つ型を表すconcept。
/// @tparam T 型。
template <typename T>
concept HasWriteFormatCore = requires(const T& obj, FormatWriter& writer) {
    { obj.write(writer) } -> std::same_as<void>;
};

/// @brief std::optional 型かどうかを判定する trait。
/// @tparam T 判定対象の型。
template <typename T>
struct IsStdOptionalCore : std::false_type {};

/// @brief std::optional 型かどうかを判定する trait の特殊化。
/// @tparam T optional の要素型。
template <typename T>
struct IsStdOptionalCore<std::optional<T>> : std::true_type {};

/// @brief std::optional 型かどうかを判定する concept。
/// @tparam T 判定対象の型。
template <typename T>
concept IsStdOptional = IsStdOptionalCore<std::remove_cvref_t<T>>::value;

/// @brief 文字列系型かどうかを判定するconcept。
/// @tparam T 判定対象の型。
template <typename T>
concept LikesString = std::is_same_v<T, std::string> || std::is_same_v<T, std::string_view>;

/// @brief string 系を除くレンジ（配列/コンテナ）を表す concept。
/// @details std::ranges::range を満たし、かつ `LikesString` を除外することで
///          `std::string` を配列として誤判定しないようにします。
/// @tparam T 判定対象の型。
template<typename T>
concept IsContainer = std::ranges::range<T> && !LikesString<T>;

/// @brief 型 `T` に応じた既定のコンバータを返すユーティリティの前方宣言。
/// @tparam T 変換対象型。
/// @return 型 `T` に対応する既定コンバータへの参照。
template <typename T>
constexpr auto& getConverter();

// ******************************************************************************** 基本型用変換方法

/// @brief プリミティブ型（int, double, bool など）かどうかを判定するconcept。
/// @tparam T 判定対象の型。
template <typename T>
concept IsFundamentalValue = std::is_fundamental_v<T>;

/// @brief スカラー値型かどうかを判定するconcept。
/// @tparam T 判定対象の型。
template <typename T>
concept IsScalarValue = IsFundamentalValue<T> || std::same_as<T, std::string>;

/// @brief プリミティブ型、文字列型の変換方法。
template <typename T>
struct FundamentalConverter {
    static_assert(IsScalarValue<T>, "FundamentalConverter requires T to be a fundamental JSON value or std::string");
    using Value = T;

    void write(JsonWriter& writer, const T& value) const {
        writer.writeObject(value);
    }

    std::size_t read(JsonParser& parser, T& out) const {
        parser.readTo(out);
        return parser.nextPosition();
    }
};

/// @brief 指定されたObjectSerializer派生クラスによる任意型の変換方法。
/// @tparam T 変換対象型
/// @tparam Serializer ObjectSerializer派生クラス
template <typename T, typename Serializer>
struct ObjectSerializerConverter {
    using Value = T;

    explicit ObjectSerializerConverter(const Serializer& serializer)
        : serializer_(serializer) {}

    void write(JsonWriter& writer, const Value& value) const {
        writer.startObject();
        serializer_.writeFields(writer, static_cast<const void*>(&value));
        writer.endObject();
    }

    std::size_t read(JsonParser& parser, Value& out) const {
        parser.startObject();
        serializer_.readFields(parser, static_cast<void*>(&out));
        parser.endObject();
        return parser.nextPosition();
    }

private:
    const Serializer& serializer_;
};

/// @brief ObjectSerializer派生を指定して ObjectSerializerConverter を作成する。
/// @tparam T 対象オブジェクト型
/// @tparam Serializer ObjectSerializer派生クラス
/// @param serializer ObjectSerializer派生クラスのインスタンス
/// @return ObjectSerializerConverter のインスタンス
template <typename T, typename Serializer>
constexpr auto getObjectSerializerConverter(const Serializer& serializer) {
    return ObjectSerializerConverter<T, Serializer>{serializer};
}

/// @brief 指定したトークン種別と固定値に一致する JSON を、一つの C++ 値に対応付ける。
/// @tparam T 呼び出し側の C++ 値の型。
/// @tparam JsonValue JsonParser::readTo で読み込んで比較する JSON 値の型。
template <typename T, typename JsonValue>
    requires std::copyable<T> && std::equality_comparable<T> &&
             std::copy_constructible<JsonValue> && std::equality_comparable<JsonValue> &&
             requires(JsonParser& parser, JsonValue& value) { parser.readTo(value); }
class FixedValueConverter {
public:
    using Value = T;

    /// @param tokenType jsonValue の書き出しが生成する先頭の JSON トークン種別。
    /// @param jsonValue 読み取り時に比較し、書き出し時に使う固定値。
    /// @param value JSON の固定値に対応する C++ 値。
    constexpr FixedValueConverter(JsonTokenType tokenType, JsonValue jsonValue, Value value)
        : tokenType_(tokenType), jsonValue_(std::move(jsonValue)), value_(std::move(value)) {}

    //! トークン種別と固定値を検証し、対応する C++ 値を設定する。
    std::size_t read(JsonParser& parser, Value& out) const {
        if (parser.nextTokenType() != tokenType_) {
            throw std::runtime_error("Unexpected JSON token for fixed value");
        }
        // readTo が通知先の許可を得て回復した場合は、この初期値が残る。
        JsonValue parsed = jsonValue_;
        parser.readTo(parsed);
        if (parsed != jsonValue_) {
            throw std::runtime_error("Unexpected fixed JSON value");
        }
        out = value_;
        return parser.nextPosition();
    }

    //! 対応する C++ 値を固定の JSON 値として書き出す。
    void write(JsonWriter& writer, const Value& value) const {
        if (value != value_) {
            throw std::runtime_error("Value does not match the fixed converter value");
        }
        if constexpr (std::same_as<JsonValue, std::nullptr_t>) {
            writer.null();
        }
        else {
            writer.writeObject(jsonValue_);
        }
    }

private:
    JsonTokenType tokenType_; ///< 入力に要求する JSON トークンの種別。
    JsonValue jsonValue_;     ///< 入出力に使う固定の JSON 値。
    Value value_;             ///< JSON の固定値に対応する C++ 値。
};

//! JSON の null と指定した C++ 値を対応付ける。
template <typename T>
constexpr auto getFixedValueConverter(std::nullptr_t, T value) {
    return FixedValueConverter<T, std::nullptr_t>(JsonTokenType::Null, nullptr, std::move(value));
}

//! JSON の固定文字列をコピーし、指定した C++ 値に対応付ける。
template <typename T>
constexpr auto getFixedValueConverter(std::string_view jsonValue, T value) {
    return FixedValueConverter<T, std::string>(
        JsonTokenType::String, std::string(jsonValue), std::move(value));
}

/// @brief serializer()メンバー関数を持つかどうかを判定するconcept。
/// @tparam T 判定対象の型。
template <typename T>
concept HasSerializer = requires(const T& t) { t.serializer(); };

/// @brief serializer() を直接使う型のコンバータ。
template <typename T>
struct SerializerConverter {
    static_assert(HasSerializer<T> && std::default_initializable<T>,
        "SerializerConverter requires T to have serializer() and be default-initializable");
    using Value = T;

    void write(FormatWriter& writer, const T& obj) const {
        writer.startObject();
        const auto& fields = obj.serializer();
        fields.writeFields(writer, static_cast<const void*>(&obj));
        writer.endObject();
    }

    std::size_t read(FormatReader& parser, T& obj) const {
        parser.startObject();
        auto& fields = obj.serializer();
        fields.readFields(parser, static_cast<void*>(&obj));
        parser.endObject();
        return parser.nextPosition();
    }
};

/// @brief readメソッドを持つ型を表すconcept。
/// @tparam T 型。
template <typename T>
concept HasReadFormat = HasReadFormatCore<T>;

/// @brief writeメソッドを持つ型を表すconcept。
/// @tparam T 型。
template <typename T>
concept HasWriteFormat = HasWriteFormatCore<T>;

/// @brief write/readを持つ型のコンバータ
template <typename T>
struct ReadWriteFormatConverter {
    static_assert(HasReadFormat<T> && HasWriteFormat<T> && std::default_initializable<T>,
        "ReadWriteFormatConverter requires T to have read/write and be default-initializable");
    using Value = T;

    void write(FormatWriter& writer, const T& obj) const {
        obj.write(writer);
    }
    std::size_t read(FormatReader& parser, T& out) const {
        return out.read(parser);
    }
};

// ******************************************************************************** optional用変換方法

/// @brief std::optional 用のコンバータ。
/// @tparam T std::optional 型。
/// @tparam ElementConverter optional の要素型に対するコンバータ。
template <typename T, typename ElementConverter>
struct OptionalConverter {
    static_assert(IsStdOptional<T>, "OptionalConverter requires T to be std::optional<U>");

    using Value = T;
    using Element = typename T::value_type;
    using ElementConverterType = std::remove_cvref_t<ElementConverter>;
    static_assert(IsObjectConverter<ElementConverterType, Element>,
        "OptionalConverter requires ElementConverter to satisfy IsObjectConverter");

    /// @brief 要素コンバータを指定して構築する。
    /// @param converter optional の要素型に対するコンバータ。
    /// @param allowNull null と空の optional の変換を許可するか。
    constexpr explicit OptionalConverter(const ElementConverter& converter, bool allowNull = true)
        : elementConverter_(std::cref(converter)), allowNull_(allowNull) {}

    /// @brief optional値をJSONへ書き出す。
    /// @param writer 出力先ライタ。
    /// @param value 書き出す optional 値。
    void write(JsonWriter& writer, const T& value) const {
        if (!value.has_value()) {
            if (!allowNull_) {
                throw std::runtime_error("Cannot write an empty optional when null is forbidden");
            }
            writer.null();
            return;
        }
        elementConverter_.get().write(writer, *value);
    }

    /// @brief JSONからoptional値を読み込む。
    /// @param parser 入力元パーサ。
    /// @return 読み込んだ optional 値。
    std::size_t read(JsonParser& parser, T& out) const {
        if (parser.nextIsNull()) {
            if (!allowNull_) {
                throw std::runtime_error("Unexpected null for an optional value");
            }
            parser.skipValue();
            out.reset();
            return parser.nextPosition();
        }
        return elementConverter_.get().read(parser, out.emplace());
    }

private:
    /// @brief optional の要素型に対するコンバータ参照。
    std::reference_wrapper<const ElementConverterType> elementConverter_{};
    /// @brief null と空の optional の変換を許可するか。
    bool allowNull_;
};

/// @brief std::optional 型に対応する既定の `OptionalConverter` を作成する。
/// @tparam T std::optional 型。
/// @return `T` に対応する既定の OptionalConverter 参照。
template <typename T>
constexpr auto& getOptionalConverter() {
    static_assert(IsStdOptional<T>, "getOptionalConverter requires T to be std::optional<U>");

    using Element = typename T::value_type;
    const auto& elementConverter = getConverter<Element>();
    using ElementConverterType = std::remove_cvref_t<decltype(elementConverter)>;
    static const OptionalConverter<T, ElementConverterType> instance{ elementConverter };
    return instance;
}

/// @brief 要素コンバータを指定して `OptionalConverter` を作成する。
/// @tparam T std::optional 型。
/// @tparam ElementConverter 要素コンバータ型。
/// @param elementConverter optional の要素型に対するコンバータ。
/// @param allowNull null と空の optional の変換を許可するか。
/// @return 要素コンバータ指定済みの OptionalConverter。
template <typename T, typename ElementConverter>
constexpr auto getOptionalConverter(const ElementConverter& elementConverter,
    bool allowNull = true) {
    return OptionalConverter<T, ElementConverter>(elementConverter, allowNull);
}

/// @brief 標準でサポートする型を判定する。
/// @tparam T 判定対象の型
template <typename T>
concept IsDefaultConverterSupported
    = IsFundamentalValue<T>
    || std::same_as<T, std::string>
    || IsStdOptional<T>
    || HasSerializer<T>
    || (HasReadFormat<T> && HasWriteFormat<T>);

/// @brief 型 `T` に応じた既定のコンバータを返すユーティリティ。
/// @note 基本型、`HasSerializer`、`HasReadFormat`/`HasWriteFormat` を持つ型を自動的に扱い、その他の複雑な型は明確な static_assert で除外します。
template <typename T>
constexpr auto& getConverter() {
    if constexpr (IsFundamentalValue<T> || std::same_as<T, std::string>) {
        static const FundamentalConverter<T> inst{};
        return inst;
    }
    else if constexpr (IsStdOptional<T>) {
        return getOptionalConverter<T>();
    }
    else if constexpr (HasSerializer<T>) {
        static const SerializerConverter<T> inst{};
        return inst;
    }
    else if constexpr (HasReadFormat<T> && HasWriteFormat<T>) {
        static const ReadWriteFormatConverter<T> inst{};
        return inst;
    }
    else {
        static_assert(false,
            "getConverter: unsupported type");
    }
}

// ******************************************************************************** enum用変換方法

// EnumTextMapのように、enum <-> 文字列名の双方向マップを提供する型のconcept。
template <typename Map>
concept IsEnumTextMap
    = requires { typename Map::Enum; }
    && std::is_enum_v<typename Map::Enum>
    && requires(const Map& m, std::string_view s, typename Map::Enum v) {
        { m.fromName(s) } -> std::same_as<std::optional<typename Map::Enum>>;
        { m.toName(v) } -> std::same_as<std::optional<std::string_view>>;
    };

/// @brief EnumEntry は enum 値と文字列名の対応を保持します
template <typename EnumType>
struct EnumEntry {
    EnumType value;   ///< Enum値。
    const char* name; ///< 対応する文字列名。
};

/// @brief EnumEntry を利用して enum <-> name の双方向マップを持つ再利用可能な型。
/// @tparam EnumType enum 型
/// @tparam N エントリ数（静的）
template <typename EnumType, std::size_t N>
struct EnumTextMap {
    using Enum = EnumType;

    /// @brief std::span ベースのコンストラクタ（C配列やstd::arrayからの変換を受け取ります）
    constexpr explicit EnumTextMap(std::span<const EnumEntry<Enum>> entries) {
        if (entries.size() != N) {
            throw std::runtime_error("EnumTextMap(span): size must match template parameter N");
        }
        std::pair<std::string_view, Enum> nv[N];
        for (std::size_t i = 0; i < N; ++i) {
            nv[i] = { entries[i].name, entries[i].value };
        }
        nameToValue_ = collection::SortedHashArrayMap<std::string_view, Enum, N>(nv);

        std::pair<Enum, std::string_view> vn[N];
        for (std::size_t i = 0; i < N; ++i) {
            vn[i] = { entries[i].value, entries[i].name };
        }
        valueToName_ = collection::SortedHashArrayMap<Enum, std::string_view, N>(vn);
    }

    /// @brief 文字列から enum を得る。見つからない場合は nullopt。
    constexpr std::optional<Enum> fromName(std::string_view name) const {
        if (auto p = nameToValue_.findValue(name)) {
            return *p;
        }
        return std::nullopt;
    }

    /// @brief enum から文字列名を得る。見つからない場合は nullopt。
    constexpr std::optional<std::string_view> toName(Enum v) const {
        if (auto p = valueToName_.findValue(v)) {
            return *p;
        }
        return std::nullopt;
    }

private:
    ///! 名前からenum値へのマップ。
    collection::SortedHashArrayMap<std::string_view, Enum, N> nameToValue_{};
    ///! enum値から名前へのマップ。
    collection::SortedHashArrayMap<Enum, std::string_view, N> valueToName_{};
};

/// @brief 列挙型用のコンバータ
/// @tparam MapType EnumTextMap型など
template <typename MapType>
struct EnumConverter {
    static_assert(IsEnumTextMap<MapType>,
        "EnumConverter requires MapType to satisfy IsEnumTextMap");
    using Enum = typename MapType::Enum;
    using Value = Enum;
    
    constexpr explicit EnumConverter(const MapType& map)
        : map_(map) {}

    void write(JsonWriter& writer, const Enum& value) const {
        if (auto name = map_.toName(value)) {
            writer.writeObject(*name);
            return;
        }
        throw std::runtime_error("Failed to convert enum to string");
    }

    std::size_t read(JsonParser& parser, Enum& out) const {
        std::string jsonValue;
        parser.readTo(jsonValue);
        if (auto v = map_.fromName(jsonValue)) {
            out = *v;
            return parser.nextPosition();
        }
        throw std::runtime_error(std::string("Failed to convert string to enum: ") + jsonValue);
    }
private:
    MapType map_;
};

/// @brief C 配列から EnumConverter を構築する。
template <typename Enum, std::size_t N>
constexpr auto getEnumConverter(const EnumEntry<Enum> (&entries)[N]) {
    const EnumTextMap<Enum, N> map{ std::span<const EnumEntry<Enum>, N>(entries) };
    return EnumConverter<EnumTextMap<Enum, N>>(map);
}

/// @brief array から EnumConverter を構築する。
template <typename Enum, std::size_t M>
constexpr auto getEnumConverter(const std::array<EnumEntry<Enum>, M>& entries) {
    const EnumTextMap<Enum, M> map{ std::span<const EnumEntry<Enum>, M>(entries.data(), M) };
    return EnumConverter<EnumTextMap<Enum, M>>(map);
}

/// @brief spanから EnumConverter を構築する。
template <typename Enum, std::size_t N>
constexpr auto getEnumConverter(std::span<const EnumEntry<Enum>, N> entries) {
    const EnumTextMap<Enum, N> map{ entries };
    return EnumConverter<EnumTextMap<Enum, N>>(map);
}

// ******************************************************************************** pointer用変換方法

/// @brief pointer-like 型から参照先の要素型を取り出す。
template <typename T, typename = void>
struct PointerElementType {};

template <typename T>
struct PointerElementType<
    T,
    std::void_t<typename std::pointer_traits<std::remove_cvref_t<T>>::element_type>> {
    using type = std::remove_cv_t<
        typename std::pointer_traits<std::remove_cvref_t<T>>::element_type>;
};

/// @brief pointer-like 型から実ポインタを取得する。
/// @details smart pointer 風の型は get() を使い、生ポインタはそのまま返す。
template <typename T>
    requires std::is_pointer_v<std::remove_cvref_t<T>>
constexpr auto getRawPointer(T& pointer) {
    return pointer;
}

template <typename T>
    requires (!std::is_pointer_v<std::remove_cvref_t<T>>)
        && requires(T& pointer) { pointer.get(); }
constexpr auto getRawPointer(T& pointer) {
    return pointer.get();
}

/// @brief get() で実ポインタを取り出せる pointer-like 型かどうかを判定する。
/// @details 生ポインタは get() を持たないため、getRawPointer() 内で直接扱う。
template <typename T>
concept HasGetRawPointer = requires(T& pointer, const T& constPointer) {
    typename PointerElementType<T>::type;
    { getRawPointer(pointer) } -> std::convertible_to<typename PointerElementType<T>::type*>;
    { getRawPointer(constPointer) } -> std::convertible_to<typename PointerElementType<T>::type*>;
};

/// @brief null を表せて参照先を読み書きできる pointer-like 型かどうかを判定する。
template <typename T>
concept IsPointerLike = HasGetRawPointer<T>
    && std::constructible_from<T, std::nullptr_t>
    && requires(const T& pointer) {
        typename PointerElementType<T>::type;
        { pointer == nullptr } -> std::convertible_to<bool>;
        { pointer != nullptr } -> std::convertible_to<bool>;
        { *pointer } -> std::convertible_to<const typename PointerElementType<T>::type&>;
    };

/// @brief PointerConverter の既定生成方法。
/// @details unique_ptr/shared_ptr は標準の生成関数を使い、それ以外は Element* から
///          Ptr を構築できる場合だけ new Element(...) を渡す。
template <typename Ptr>
struct DefaultPointerFactory {
    using Element = typename PointerElementType<Ptr>::type;
    Ptr operator()(JsonParser& parser, Element&& value) const
        requires std::constructible_from<Ptr, Element*> {
        return Ptr(new Element(std::move(value)));
    }
};

template <typename T, typename Deleter>
struct DefaultPointerFactory<std::unique_ptr<T, Deleter>> {
    std::unique_ptr<T, Deleter> operator()(JsonParser& parser, T&& value) const
        requires std::default_initializable<Deleter> {
        return std::unique_ptr<T, Deleter>(new T(std::move(value)), Deleter{});
    }
};

template <typename T>
struct DefaultPointerFactory<std::shared_ptr<T>> {
    std::shared_ptr<T> operator()(JsonParser& parser, T&& value) const {
        return std::make_shared<T>(std::move(value));
    }
};

/// @brief nullable pointer-like 型のコンバータ。
template <
    typename T,
    typename TargetConverter,
    typename PointerFactory = DefaultPointerFactory<T>>
struct PointerConverter {
    using Value = T;
    using Element = typename PointerElementType<T>::type;
    using ElemConvT = std::remove_cvref_t<TargetConverter>;
    using FactoryT = std::remove_cvref_t<PointerFactory>;
    static_assert(IsPointerLike<T>, "PointerConverter requires T to be a nullable pointer-like type");
    static_assert(IsObjectConverter<ElemConvT, Element>,
        "PointerConverter requires ElementConverter to be an ObjectConverter for element type");
    static_assert(requires(const FactoryT& factory, JsonParser& parser, Element&& element) {
        { factory(parser, std::move(element)) } -> std::same_as<T>;
    }, "PointerConverter requires PointerFactory to create T from Element&&");

    PointerConverter()
        : targetConverter_(std::cref(getConverter<Element>())), pointerFactory_{} {}

    constexpr explicit PointerConverter(const ElemConvT& conv)
        : targetConverter_(std::cref(conv)), pointerFactory_{} {}

    constexpr PointerConverter(const ElemConvT& conv, FactoryT factory)
        : targetConverter_(std::cref(conv)), pointerFactory_(std::move(factory)) {}

    void write(JsonWriter& writer, const T& ptr) const {
        if (ptr == nullptr) {
            writer.null();
            return;
        }
        targetConverter_.get().write(writer, *ptr);
    }

    std::size_t read(JsonParser& parser, T& out) const {
        if (parser.nextIsNull()) {
            parser.skipValue();
            out = nullptr;
            return parser.nextPosition();
        }
        Element elem{};
        targetConverter_.get().read(parser, elem);
        out = pointerFactory_(parser, std::move(elem));
        return parser.nextPosition();
    }

private:
    std::reference_wrapper<const ElemConvT> targetConverter_;
    FactoryT pointerFactory_;
};

/// @brief pointer-like 型のjson変換方法を返す。※インスタンスはstatic。
template <typename T>
constexpr auto& getPointerConverter() {
    using TargetConverter = decltype(getConverter<typename PointerElementType<T>::type>());
    static const PointerConverter<T, TargetConverter> inst{};
    return inst;
}

/// @brief 参照先の変換方法を指定して pointer-like 型のjson変換方法を返す。
template <typename T, typename ElementConverter>
constexpr auto getPointerConverter(const ElementConverter& elementConverter) {
    return PointerConverter<T, ElementConverter>(elementConverter);
}

/// @brief 参照先の変換方法とポインタ生成方法を指定して pointer-like 型のjson変換方法を返す。
template <typename T, typename ElementConverter, typename PointerFactory>
constexpr auto getPointerConverter(
    const ElementConverter& elementConverter, PointerFactory pointerFactory) {
    return PointerConverter<T, ElementConverter, PointerFactory>(
        elementConverter, std::move(pointerFactory));
}

// ******************************************************************************** トークン種別毎の分岐用

/// @brief トークン種別ごとの読み取り／書き出しを提供する基底的な変換方法。
/// @tparam ValueType 値の型
template <typename ValueType>
struct TokenConverter {
    using Value = ValueType;

    // 読み取り（各トークン種別ごとにオーバーライド可能）
    Value readNull(JsonParser& parser) const {
        if constexpr (std::is_constructible_v<Value, std::nullptr_t>) {
            parser.skipValue();
            return Value(nullptr);
        }
        else {
            throw std::runtime_error("Null is not supported for TokenConverter");
        }
    }

    Value readBool(JsonParser& parser) const {
        return this->template read<bool>(parser, "Bool is not supported for TokenConverter");
    }

    Value readInteger(JsonParser& parser) const {
        return this->template read<int>(parser, "Integer is not supported for TokenConverter");
    }

    Value readNumber(JsonParser& parser) const {
        return this->template read<double>(parser, "Number is not supported for TokenConverter");
    }

    Value readString(JsonParser& parser) const {
        return this->template read<std::string>(parser, "String is not supported for TokenConverter");
    }

    Value readStartObject(JsonParser& parser) const {
        if constexpr (HasSerializer<Value> || (HasReadFormat<Value> && HasWriteFormat<Value>)) {
            Value value{};
            getConverter<Value>().read(parser, value);
            return value;
        }
        else {
            throw std::runtime_error("Object is not supported for TokenConverter");
        }
    }

    Value readStartArray(JsonParser& parser) const {
        // デフォルトでは配列はサポートしない（必要なら派生で実装）
        throw std::runtime_error("Array is not supported for TokenConverter");
    }
protected:
    template <typename T>
    static constexpr Value read(JsonParser& parser, const char* errorMessage) {
        if constexpr (std::is_constructible_v<Value, T>) {
            T s;
            parser.readTo(s);
            return Value(s);
        }
        else {
            throw std::runtime_error(errorMessage);
        }
    }

    void write(JsonWriter& writer, const Value& value) const {
        if constexpr (IsDefaultConverterSupported<Value>) {
            getConverter<Value>().write(writer, value);
        }
        else {
            static_assert(false, "TokenConverter::write: unsupported Value type");
        }
    }
};

/// @brief トークン種別に応じた変換方法
template <typename ValueType, typename TokenConv = TokenConverter<ValueType>>
struct TokenDispatchConverter {
    using Value = ValueType;
    using TokenConvT = std::remove_cvref_t<TokenConv>;
    static_assert(std::is_base_of_v<TokenConverter<Value>, TokenConvT>,
        "TokenConv must be TokenConverter<Value> or derived from it");

    // コンストラクタ（TokenConverter を受け取る）
    constexpr explicit TokenDispatchConverter(const TokenConvT& conv = TokenConvT())
        : tokenConverter_(conv) {}

    /// @brief トークン種別に応じて適切な変換関数を呼び出して値を読み取る。
    std::size_t read(JsonParser& parser, ValueType& out) const {
        switch (parser.nextTokenType()) {
        case JsonTokenType::Null:        out = tokenConverter_.readNull(parser); break;
        case JsonTokenType::Bool:        out = tokenConverter_.readBool(parser); break;
        case JsonTokenType::Integer:     out = tokenConverter_.readInteger(parser); break;
        case JsonTokenType::Number:      out = tokenConverter_.readNumber(parser); break;
        case JsonTokenType::String:      out = tokenConverter_.readString(parser); break;
        case JsonTokenType::StartObject: out = tokenConverter_.readStartObject(parser); break;
        case JsonTokenType::StartArray:  out = tokenConverter_.readStartArray(parser); break;
        default: throw std::runtime_error("Unsupported token type");
        }
        return parser.nextPosition();
    }

    /// @brief 値を JSON に書き出すための関数を呼び出す。
    void write(JsonWriter& writer, const ValueType& value) const {
        tokenConverter_.write(writer, value);
    }

private:
    TokenConvT tokenConverter_{};
};

// ******************************************************************************** variant用変換方法

/// @brief std::variant 型かどうかを判定する concept（std::variant 固有の trait を確認）。
/// @tparam T 判定対象の型。
template <typename T>
concept IsStdVariant = requires {
    typename std::variant_size<T>::type;
};

/// @brief JSON 値の先頭トークンと、一つの variant 選択肢の変換器を結び付ける登録。
template <typename Converter>
    requires IsObjectConverter<Converter, typename Converter::Value>
struct VariantConverterEntry {
    using Value = typename Converter::Value;

    JsonTokenType tokenType; ///< 読み込み時に選択肢を識別する先頭トークン。
    Converter converter;     ///< 選択肢の値を読み書きする変換器。
};

//! 選択肢の変換器を保持する登録を作る。選択肢の型は Converter::Value から決まる。
template <typename Converter>
constexpr auto makeVariantConverterEntry(JsonTokenType tokenType, Converter converter) {
    return VariantConverterEntry<Converter>{tokenType, std::move(converter)};
}

/// @brief 既定または登録済みの変換器で variant の選択肢を読み書きする。
/// @tparam Variant 変換する std::variant 型。
/// @tparam Converters 登録する変換器の型。空の場合、既定のトークン処理を派生型で拡張できる。
template <IsStdVariant Variant, typename... Converters>
class VariantElementConverter : public TokenConverter<Variant> {
    /// @brief 選択肢ごとの変換器を登録順に保持する。
    using Entries = std::tuple<VariantConverterEntry<Converters>...>;
    static constexpr bool hasRegistrations = sizeof...(Converters) != 0;

public:
    using Value = Variant;

    //! 型から決まる既定の変換方法を使う。
    constexpr VariantElementConverter()
        requires(!hasRegistrations)
    = default;

    /// @param entries 全選択肢に対応する登録。選択肢はデフォルト構築とムーブ構築が可能で、
    /// 型と先頭トークンはそれぞれ重複不可。変換器の出力は登録した先頭トークンに一致すること。
    explicit VariantElementConverter(Entries entries)
        requires hasRegistrations
        : entries_(std::move(entries)) {
        static_assert(std::same_as<Value, std::remove_cv_t<Value>>, "The variant must be mutable");
        static_assert(sizeof...(Converters) == std::variant_size_v<Value>,
            "Register every variant alternative");
        static_assert(
            (std::is_constructible_v<Value, std::in_place_type_t<typename Converters::Value>> &&
                ...),
            "Each registered type must be a unique, default-constructible variant alternative");
        static_assert((std::is_move_constructible_v<typename Converters::Value> && ...),
            "Each registered variant alternative must be move-constructible");
        static_assert(((entryCount<typename Converters::Value> == 1) && ...),
            "Register each variant alternative only once");

#ifndef NDEBUG
        auto tokens = std::apply(
            [](const auto&... entry) {
                return std::array<JsonTokenType, sizeof...(Converters)>{entry.tokenType...};
            },
            entries_);
        assert(std::ranges::all_of(tokens, isValueStartToken) &&
            "A variant converter entry must start with a JSON value");
        std::ranges::sort(tokens);
        assert(std::ranges::adjacent_find(tokens) == tokens.end() &&
            "Duplicate variant converter token");
#endif
    }

    //! 値を開始できるトークンだけを読み込みの判別に使う。
    static constexpr bool isValueStartToken(JsonTokenType tokenType) {
        switch (tokenType) {
        case JsonTokenType::Null:
        case JsonTokenType::Bool:
        case JsonTokenType::Integer:
        case JsonTokenType::Number:
        case JsonTokenType::String:
        case JsonTokenType::StartObject:
        case JsonTokenType::StartArray:
            return true;
        default:
            return false;
        }
    }

    //! 登録済みトークンの値を読み取り、変換が成功した後で選択肢を置き換える。
    std::size_t read(JsonParser& parser, Value& out) const
        requires hasRegistrations
    {
        const auto tokenType = parser.nextTokenType();
        std::size_t endPosition = 0;
        const auto readIfMatching = [&](const auto& entry) {
            if (entry.tokenType != tokenType) {
                return false;
            }
            using Alternative = typename std::remove_cvref_t<decltype(entry)>::Value;
            Alternative value{};
            endPosition = entry.converter.read(parser, value);
            out.template emplace<Alternative>(std::move(value));
            return true;
        };
        const bool matched = std::apply(
            [&](const auto&... entry) { return (readIfMatching(entry) || ...); }, entries_);
        if (!matched) {
            throw std::runtime_error("No variant converter registered for this JSON token");
        }
        return endPosition;
    }

    /// @brief Null トークンを読み取り、variant を返す。
    /// @param parser 読み取り元の JsonParser
    /// @return 読み取った値
    Variant readNull(JsonParser& parser) const
        requires(!hasRegistrations)
    {
        (void)parser;
        if constexpr (canAssignNullptr()) {
            return Variant{nullptr};
        }
        throw std::runtime_error("Null is not supported in variant");
    }

    /// @brief Bool トークンを読み取り、variant を返す。
    /// @param parser 読み取り元の JsonParser
    /// @return 読み取った値
    Variant readBool(JsonParser& parser) const
        requires(!hasRegistrations)
    {
        if constexpr (canAssign<bool>()) {
            bool value{};
            parser.readTo(value);
            return Variant{value};
        }
        throw std::runtime_error("Bool is not supported in variant");
    }

    /// @brief Integer トークンを読み取り、variant を返す。
    /// @param parser 読み取り元の JsonParser
    /// @return 読み取った値
    Variant readInteger(JsonParser& parser) const
        requires(!hasRegistrations)
    {
        if constexpr (canAssign<int>()) {
            int value{};
            parser.readTo(value);
            return Variant{value};
        }
        throw std::runtime_error("Integer is not supported in variant");
    }

    /// @brief Number トークンを読み取り、variant を返す。
    /// @param parser 読み取り元の JsonParser
    /// @return 読み取った値
    Variant readNumber(JsonParser& parser) const
        requires(!hasRegistrations)
    {
        if constexpr (canAssign<double>()) {
            double value{};
            parser.readTo(value);
            return Variant{value};
        }
        throw std::runtime_error("Number is not supported in variant");
    }

    /// @brief String トークンを読み取り、variant を返す。
    /// @param parser 読み取り元の JsonParser
    /// @return 読み取った値
    Variant readString(JsonParser& parser) const
        requires(!hasRegistrations)
    {
        if constexpr (canAssign<std::string>()) {
            std::string value{};
            parser.readTo(value);
            return Variant{std::move(value)};
        }
        throw std::runtime_error("String is not supported in variant");
    }

    /// @brief StartArray トークンを読み取り、variant を返す。
    /// @param parser 読み取り元の JsonParser
    /// @return 読み取った値
    Variant readStartArray(JsonParser& parser) const
        requires(!hasRegistrations)
    {
        (void)parser;
        throw std::runtime_error("Array is not supported in variant");
    }

    /// @brief StartObject トークンを読み取り、variant を返す。
    /// @param parser 読み取り元の JsonParser
    /// @return 読み取った値
    Variant readStartObject(JsonParser& parser) const
        requires(!hasRegistrations)
    {
        bool found = false;
        Variant out{};
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            // Evaluate alternatives in order; stop at the first that matches
            ((void)(!found && ([&]() {
                using Alt = std::remove_cvref_t<typename std::variant_alternative_t<I, Variant>>;
                if constexpr (HasSerializer<Alt> || (HasReadFormat<Alt> && HasWriteFormat<Alt>)) {
                    getConverter<Alt>().read(parser, out.template emplace<Alt>());
                    found = true;
                }
                return 0;
            }())),
                ...);
        }(std::make_index_sequence<std::variant_size_v<Variant>>{});

        if (!found) {
            throw std::runtime_error("Object is not supported in variant");
        }
        return out;
    }

    //! 現在の選択肢を、既定または登録済みの変換器で書き出す。
    void write(JsonWriter& writer, const Value& value) const {
        assert(!value.valueless_by_exception());
        // 添字で選ぶことで、const 修飾だけが異なる選択肢も区別できる。
        static constexpr auto writers = []<std::size_t... Index>(std::index_sequence<Index...>) {
            return std::array{&VariantElementConverter::template writeAlternative<Index>...};
        }(std::make_index_sequence<std::variant_size_v<Value>>{});
        writers[value.index()](*this, writer, value);
    }

    //! 個々の選択肢を書き出す既定処理。派生型でも使用できる。
    template <typename T>
    void write(JsonWriter& writer, const T& value) const
        requires(!hasRegistrations)
    {
        static const auto& conv = getConverter<std::remove_cvref_t<T>>();
        conv.write(writer, value);
    }

protected:
    using TokenConverter<Variant>::read;

private:
    static constexpr bool canAssignNullptr() noexcept {
        using Null = std::nullptr_t;
        return []<size_t... I>(std::index_sequence<I...>) {
            return (std::is_assignable_v<typename std::variant_alternative_t<I, Variant>&, Null> ||
                    ...);
        }(std::make_index_sequence<std::variant_size_v<Variant>>{});
    }
    template <class T>
    static constexpr bool canAssign() noexcept {
        using U = std::remove_cvref_t<T>;
        return []<size_t... I>(std::index_sequence<I...>) {
            return (std::is_same_v<U,
                        std::remove_cvref_t<typename std::variant_alternative_t<I, Variant>>> ||
                    ...);
        }(std::make_index_sequence<std::variant_size_v<Variant>>{});
    }

    /// @brief 同じ選択肢への登録数。すべての選択肢で一件に制限する。
    template <typename Alternative>
    static constexpr auto entryCount =
        (std::size_t{0} + ... + std::same_as<Alternative, typename Converters::Value>);

    //! 選択肢の添字から宣言型を取り出し、対応する変換器で書き出す。
    template <std::size_t Index>
    static void writeAlternative(
        const VariantElementConverter& converter, JsonWriter& writer, const Value& value) {
        const auto& alternative = std::get<Index>(value);
        if constexpr (hasRegistrations) {
            using Alternative = std::variant_alternative_t<Index, Value>;
            constexpr std::array matches{std::same_as<Alternative, typename Converters::Value>...};
            constexpr auto entryIndex = std::ranges::find(matches, true) - matches.begin();
            std::get<entryIndex>(converter.entries_).converter.write(writer, alternative);
        }
        else {
            converter.write(writer, alternative);
        }
    }

    Entries entries_; ///< 変換器の登録。既定変換では空の組。
};

/// @brief Variant 用の TokenDispatchConverter を構築するヘルパー（既定の要素変換器）。
template <typename Variant>
constexpr const auto& getVariantConverter() {
    static_assert(
        IsStdVariant<Variant>, "getVariantConverter requires Variant to be a std::variant");
    using ElementConverter = VariantElementConverter<Variant>;
    static TokenDispatchConverter<Variant, ElementConverter> converter(ElementConverter{});
    return converter;
}

/// @brief Variant 用の TokenDispatchConverter を構築するヘルパー（要素変換器指定）。
template <typename Variant, typename ElementConverterType>
constexpr auto getVariantConverter(ElementConverterType elementConverter) {
    static_assert(
        IsStdVariant<Variant>, "getVariantConverter requires Variant to be a std::variant");
    static_assert(std::is_base_of_v<VariantElementConverter<Variant>,
                      std::remove_cvref_t<ElementConverterType>>,
        "ElementConverterType must be derived from VariantElementConverter<Variant>");
    using ElementConverter = std::remove_cvref_t<ElementConverterType>;
    return TokenDispatchConverter<Variant, ElementConverter>(
        ElementConverter(std::move(elementConverter)));
}

//! 選択肢と登録の並び順に依存せず、登録した変換器を使う variant 変換器を作る。
template <IsStdVariant Variant, typename... Converters>
auto getVariantConverter(std::tuple<VariantConverterEntry<Converters>...> entries) {
    return VariantElementConverter<Variant, Converters...>(std::move(entries));
}

/// @brief 一つの選択肢に対応する判別タグとフィールド定義。
template <typename Alternative>
class VariantObjectSerializerEntry {
public:
    /// @brief 選択肢のフィールドを、指定したシリアライザーで読み書きする登録を作る。
    /// @param typeName 判別キーの文字列値。コンバーターより長寿命であり、構築後は変更しないこと。
    /// @param serializer Alternative のシリアライザー。コンバーターより長寿命であり、
    /// 判別キーをフィールドに含まないこと。
    template <std::derived_from<ObjectSerializer> Serializer>
    static VariantObjectSerializerEntry make(
        std::string_view typeName, const Serializer& serializer) {
        if constexpr (requires { typename Serializer::Owner; }) {
            static_assert(std::same_as<typename Serializer::Owner, Alternative>,
                "The field serializer must match the registered variant alternative");
        }
        return VariantObjectSerializerEntry(typeName, &serializer);
    }

    /// @brief 判別キーだけを持つオブジェクトを、状態を持たない選択肢として登録する。
    /// @param typeName 判別キーの文字列値。`make` と同じ寿命・不変性の条件を満たすこと。
    static VariantObjectSerializerEntry makeTagOnly(std::string_view typeName) {
        static_assert(std::is_empty_v<Alternative>, "A tag-only alternative must be empty");
        return VariantObjectSerializerEntry(typeName, nullptr);
    }

    /// @brief 判別キーの文字列値を返す。
    std::string_view typeName() const { return typeName_; }

    /// @brief フィールドを処理するシリアライザーを返す。タグのみの登録では nullptr。
    const ObjectSerializer* serializer() const { return serializer_; }

private:
    /// @brief 読み込み可能な選択肢のフィールド定義を保持する。
    VariantObjectSerializerEntry(std::string_view typeName, const ObjectSerializer* serializer)
        : typeName_(typeName), serializer_(serializer) {
        static_assert(std::is_default_constructible_v<Alternative>,
            "The registered variant alternative must be default-constructible");
        static_assert(std::is_convertible_v<Alternative*, void*>,
            "The registered variant alternative must support mutable field access");
    }

    /// @brief 判別キーの文字列値。
    std::string_view typeName_;
    /// @brief フィールドを処理するシリアライザー。タグだけのオブジェクトでは nullptr。
    const ObjectSerializer* serializer_;
};

/// @brief 選択肢の判別タグとフィールドのシリアライザーを登録する。
/// @param typeName 判別タグ。コンバーターより長寿命であり、構築後は変更しないこと。
/// @param serializer 選択肢のフィールド定義。コンバーターより長寿命であること。
template <typename Alternative, std::derived_from<ObjectSerializer> Serializer>
auto makeVariantObjectSerializerEntry(std::string_view typeName, const Serializer& serializer) {
    return VariantObjectSerializerEntry<Alternative>::make(typeName, serializer);
}

/// @brief フィールドを持たない選択肢を判別タグだけで登録する。
/// @param typeName 判別タグ。コンバーターより長寿命であり、構築後は変更しないこと。
template <typename Alternative>
auto makeVariantObjectSerializerEntry(std::string_view typeName) {
    return VariantObjectSerializerEntry<Alternative>::makeTagOnly(typeName);
}

/// @brief 先頭の文字列タグで選択肢を判別するオブジェクト用コンバーター。
template <IsStdVariant Variant, std::size_t N>
class VariantObjectConverter {
    /// @brief タグから選択肢のインデックスを引く固定長マップ。
    using TagIndex = collection::SortedHashArrayMap<std::string_view, std::monostate, N>;
    /// @brief 値の variant に対応する全選択肢の添字列。
    using AlternativeIndices = std::make_index_sequence<N>;

    /// @brief コンバーターが添字順に保持するフィールド定義。
    struct Fields {
        std::string_view typeName; ///< 判別キーの文字列値。
        const ObjectSerializer* serializer; ///< フィールドの処理先。タグだけなら nullptr。
    };

public:
    /// @brief 変換対象の値型。
    using Value = Variant;
    /// @brief 登録を検査し、選択肢のインデックス順の配列とタグ検索用の索引を作る。
    template <typename... Alternatives>
    explicit VariantObjectConverter(
        const std::tuple<VariantObjectSerializerEntry<Alternatives>...>& entries,
        const char* jsonKey)
        : jsonKey_(jsonKey) {
        static_assert(N == std::variant_size_v<Value> && N == sizeof...(Alternatives),
            "Register every variant alternative");
        std::array<bool, N> registered{};
        std::array<std::pair<std::string_view, std::monostate>, N> tags;
        const auto registerEntry = [&]<typename Alternative>(
            const VariantObjectSerializerEntry<Alternative>& entry) {
            constexpr auto index = findAlternativeIndex<Alternative>(AlternativeIndices{});
            if (registered[index]) {
                throw std::invalid_argument("Duplicate variant alternative registration");
            }
            registered[index] = true;
            entries_[index] = {entry.typeName(), entry.serializer()};
            tags[index] = {entry.typeName(), {}};
        };
        std::apply([&](const auto&... entry) { (registerEntry(entry), ...); }, entries);
        indicesByTag_ = TagIndex(tags);
        if (std::ranges::adjacent_find(indicesByTag_, {}, &TagIndex::FieldInfo::key)
            != indicesByTag_.end()) {
            throw std::invalid_argument("Duplicate variant object tag");
        }
    }

    /// @brief 先頭の判別キーを読み、選択肢の値を復元する。
    std::size_t read(JsonParser& parser, Value& out) const {
        parser.startObject();
        parser.expectKey(jsonKey_);
        if (parser.nextTokenType() != JsonTokenType::String) {
            throw std::runtime_error("Expected a string variant object tag");
        }
        std::string typeName;
        parser.readTo(typeName);
        const auto index = indicesByTag_.findIndex(std::string_view(typeName));
        if (!index) {
            throw std::runtime_error("Unknown variant object tag: " + typeName);
        }

        static constexpr auto readers = makeReaders(AlternativeIndices{});
        auto value = readers[*index](parser, entries_[*index].serializer);
        parser.endObject();
        out = std::move(value);
        return parser.nextPosition();
    }

    /// @brief 判別キーを先頭に出力し、続けて選択肢のフィールドを書き出す。
    void write(JsonWriter& writer, const Value& value) const {
        if (value.valueless_by_exception()) {
            throw std::runtime_error("Cannot write a valueless variant object");
        }
        const auto& entry = entries_[value.index()];
        writer.startObject();
        writer.key(jsonKey_);
        writer.writeObject(std::string(entry.typeName));
        if (const auto* serializer = entry.serializer) {
            std::visit([&](const auto& alternative) {
                serializer->writeFields(writer, std::addressof(alternative));
            }, value);
        }
        writer.endObject();
    }

private:
    /// @brief Alternative が variant で一意になる位置をコンパイル時に取得する。
    template <typename Alternative, std::size_t... Index>
    static consteval std::size_t findAlternativeIndex(std::index_sequence<Index...>) {
        constexpr std::array matches{
            std::is_same_v<Alternative, std::variant_alternative_t<Index, Variant>>...};
        static_assert(std::count(matches.begin(), matches.end(), true) == 1,
            "The registered type must occur exactly once in the variant");
        return static_cast<std::size_t>(
            std::find(matches.begin(), matches.end(), true) - matches.begin());
    }

    /// @brief 選択肢を構築し、対応するシリアライザーでフィールドを読み込む。
    template <std::size_t Index>
    static Value readAlternative(JsonParser& parser, const ObjectSerializer* serializer) {
        Value value(std::in_place_index<Index>);
        if (serializer != nullptr) {
            serializer->readFields(parser, std::addressof(std::get<Index>(value)));
        }
        return value;
    }

    /// @brief variant の添字順に並べた読み込み関数表を作る。
    template <std::size_t... Index>
    static constexpr auto makeReaders(std::index_sequence<Index...>) {
        return std::array{&readAlternative<Index>...};
    }

    /// @brief 選択肢のインデックス順のフィールド定義。
    std::array<Fields, N> entries_{};
    /// @brief 読み込み時に使用するタグ検索の索引。
    TagIndex indicesByTag_{};
    /// @brief 判別キー。コンバーターより長寿命であること。
    const char* jsonKey_;
};

/// @brief 判別キー付きオブジェクトを値型の variant に変換するコンバーターを作る。
template <IsStdVariant Variant, typename... Alternatives>
auto getVariantObjectConverter(
    const std::tuple<VariantObjectSerializerEntry<Alternatives>...>& entries,
    const char* jsonKey = "type") {
    return VariantObjectConverter<Variant, sizeof...(Alternatives)>(entries, jsonKey);
}

}  // namespace rai::serialization
