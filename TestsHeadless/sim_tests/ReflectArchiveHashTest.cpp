#include "doctest.h"

#include "mugen/core/reflect/SchemaHash.h"
#include "mugen/core/serialize/BinaryArchive.h"
#include "mugen/core/serialize/Hash.h"

#include <cstring>
#include <cstdlib>
#include <type_traits>
#include <utility>

using namespace mugen;

static_assert(!std::is_copy_constructible_v<ByteBuffer>);
static_assert(!std::is_copy_assignable_v<ByteBuffer>);
static_assert(!std::is_move_assignable_v<ByteBuffer>);
static_assert(std::is_nothrow_move_constructible_v<ByteBuffer>);
static_assert(std::has_virtual_destructor_v<ByteBuffer>);

namespace
{
enum class TestKind : uint16_t
{
    Alpha = 7,
    Beta  = 9,
};

enum class CharKind : char
{};

static_assert(reflect::isSupported<bool>);
static_assert(reflect::isSupported<int8_t> && reflect::isSupported<uint8_t>);
static_assert(reflect::isSupported<int16_t> && reflect::isSupported<uint16_t>);
static_assert(reflect::isSupported<int32_t> && reflect::isSupported<uint32_t>);
static_assert(reflect::isSupported<int64_t> && reflect::isSupported<uint64_t>);
static_assert(reflect::isSupported<const TestKind&>);
static_assert(!reflect::isSupported<char> && !reflect::isSupported<wchar_t>);
static_assert(!reflect::isSupported<float> && !reflect::isSupported<CharKind>);
static_assert(!reflect::isSupported<std::vector<std::optional<CharKind>>>);
static_assert(!reflect::isSupported<std::variant<uint32_t, char>>);

// 只实例化容器规则，避免为边界用例生成数百个读写分支。
template <std::size_t... Index>
constexpr bool supportsVariantSize(std::index_sequence<Index...>)
{
    using Choice = std::variant<std::array<uint8_t, Index>...>;
    return reflect::IsSupportedContainer<Choice>::value;
}

static_assert(supportsVariantSize(std::make_index_sequence<256>{}));
static_assert(!supportsVariantSize(std::make_index_sequence<257>{}));

struct Nested
{
    int32_t id = 0;
    FixedVec2 position;
    MG_REFLECT(Nested, id, position)
};

struct ArchiveData
{
    bool enabled = false;
    TestKind kind = TestKind::Alpha;
    Fixed fixed;
    FixedVec3 direction;
    std::string name;
    std::vector<std::vector<int32_t>> matrix;
    std::array<uint16_t, 2> pair{};
    std::optional<Nested> nested;
    std::variant<int32_t, std::string> choice;
    std::map<int32_t, Nested> entries;
    MG_REFLECT(ArchiveData, enabled, kind, fixed, direction, name, matrix, pair, nested, choice, entries)
};

static_assert(reflect::isSupported<ArchiveData>);

struct BaseData
{
    int32_t base = 0;
    MG_REFLECT(BaseData, base)
};

struct DerivedData : BaseData
{
    int32_t child = 0;
    MG_REFLECT_DERIVED(DerivedData, BaseData, child)
};

struct SchemaBefore
{
    int32_t id = 0;
    MG_REFLECT(SchemaBefore, id)
};

struct SchemaAfter
{
    int32_t id    = 0;
    int32_t extra = 0;
    MG_REFLECT(SchemaAfter, id, extra)
};

struct SchemaReordered
{
    int32_t id    = 0;
    int32_t extra = 0;
    MG_REFLECT(SchemaReordered, extra, id)
};

struct SchemaTwinOne
{
    int32_t id = 0;
    MG_REFLECT(SchemaTwinOne, id)
};

struct SchemaTwinTwo
{
    int32_t id = 0;
    MG_REFLECT(SchemaTwinTwo, id)
};

class ResizableBuffer : public ByteBuffer
{
public:
    using ByteBuffer::ByteBuffer;
    using ByteBuffer::resize;
};

ArchiveData makeData()
{
    ArchiveData value;
    value.enabled   = true;
    value.kind      = TestKind::Beta;
    value.fixed     = Fixed::ratio(3, 2);
    value.direction = {Fixed::fromInt(1), Fixed::fromInt(-2), Fixed::ratio(1, 4)};
    value.name      = "canonical";
    value.matrix    = {{1, 2}, {3, 4, 5}};
    value.pair      = {11, 12};
    value.nested    = Nested{42, {Fixed::fromInt(6), Fixed::fromInt(7)}};
    value.choice    = std::string("variant");
    value.entries.emplace(2, Nested{8, {Fixed::fromInt(9), Fixed::fromInt(10)}});
    value.entries.emplace(1, Nested{7, {Fixed::fromInt(4), Fixed::fromInt(5)}});
    return value;
}
}

TEST_CASE("Reflect archive round trip preserves canonical bytes")
{
    const ArchiveData source = makeData();
    ByteBuffer first;
    BinaryWriter firstWriter(first);
    CHECK(firstWriter.write(source));
    firstWriter.finish();

    ArchiveData decoded;
    BinaryReader reader(first);
    REQUIRE(reader.read(decoded));
    CHECK(reader.ok());
    CHECK(first.getPosition() == first.len());
    CHECK(decoded.enabled);
    CHECK(decoded.kind == TestKind::Beta);
    CHECK(decoded.fixed == Fixed::ratio(3, 2));
    REQUIRE(decoded.nested.has_value());
    CHECK(decoded.nested->id == 42);
    CHECK(decoded.choice == source.choice);
    REQUIRE(decoded.entries.size() == 2);
    CHECK(decoded.entries.begin()->second.id == 7);

    ByteBuffer second;
    BinaryWriter secondWriter(second);
    CHECK(secondWriter.write(decoded));
    secondWriter.finish();
    REQUIRE(first.len() == second.len());
    CHECK(std::memcmp(first.data(), second.data(), first.len()) == 0);
}

TEST_CASE("Reflect derived visits base fields first")
{
    DerivedData value;
    value.base  = 0x01020304;
    value.child = 0x05060708;
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    writer.write(value);
    writer.finish();
    CHECK(buffer.len() == 8);
    CHECK(buffer.data()[0] == 1);
    CHECK(buffer.data()[4] == 5);
}

TEST_CASE("Archive malformed input fails without crashing")
{
    ArchiveData source = makeData();
    ByteBuffer complete;
    BinaryWriter writer(complete);
    writer.write(source);
    writer.finish();
    ByteBuffer truncated(complete.data(), complete.len() - 1);
    ArchiveData decoded;
    decoded.entries.emplace(99, Nested{});
    BinaryReader reader(truncated);
    CHECK_FALSE(reader.read(decoded));
    CHECK_FALSE(reader.ok());
    CHECK(decoded.name == source.name);
    REQUIRE(decoded.entries.size() == 1);
    CHECK(decoded.entries.begin()->first == 99);

    const uint8_t malformedVariant[] = {9, 42};
    ByteBuffer malformed(malformedVariant, sizeof(malformedVariant));
    std::variant<int32_t, std::string> choice = std::string("prior");
    const auto prior = choice;
    BinaryReader malformedReader(malformed);
    CHECK_FALSE(malformedReader.read(choice));
    CHECK(choice == prior);
    CHECK_FALSE(malformedReader.ok());
    uint8_t next = 17;
    CHECK_FALSE(malformedReader.read(next));
    CHECK(next == 17);
    CHECK(malformed.getPosition() == 1);

    const uint8_t shortVariant[] = {0, 1, 2, 3};
    ByteBuffer shortValue(shortVariant, sizeof(shortVariant));
    BinaryReader shortReader(shortValue);
    CHECK_FALSE(shortReader.read(choice));
    CHECK(choice == prior);
    CHECK(shortValue.getPosition() == 1);
}

TEST_CASE("Archive rejects a mismatched array length before reading elements")
{
    const uint8_t bytes[] = {0, 0, 0, 1, 7};
    ByteBuffer buffer(bytes, sizeof(bytes));
    BinaryReader reader(buffer);
    std::array<uint8_t, 2> values{1, 2};
    const auto prior = values;
    CHECK_FALSE(reader.read(values));
    CHECK(values == prior);
    CHECK(buffer.getPosition() == 4);
}

TEST_CASE("Archive rejects duplicate map keys without replacing the destination")
{
    const uint8_t bytes[] = {0, 0, 0, 2, 7, 10, 7, 20};
    ByteBuffer buffer(bytes, sizeof(bytes));
    BinaryReader reader(buffer);
    std::map<uint8_t, uint8_t> entries{{1, 2}};
    const auto prior = entries;
    CHECK_FALSE(reader.read(entries));
    CHECK_FALSE(reader.ok());
    CHECK(entries == prior);
    CHECK(buffer.getPosition() == sizeof(bytes));
}

TEST_CASE("Archive encodes enum width and variant tag in declaration order")
{
    const std::variant<std::monostate, TestKind> choice = TestKind::Beta;
    ByteBuffer buffer;
    BinaryWriter writer(buffer);
    REQUIRE(writer.write(choice));
    writer.finish();
    const uint8_t expected[] = {1, 0, 9};
    REQUIRE(buffer.len() == sizeof(expected));
    CHECK(std::memcmp(buffer.data(), expected, sizeof(expected)) == 0);
}

TEST_CASE("Hash uses canonical archive bytes")
{
    ArchiveData first = makeData();
    ArchiveData same  = makeData();
    CHECK(hashCanonical(first) == hashCanonical(same));
    same.name = "changed";
    CHECK(hashCanonical(first) != hashCanonical(same));
}

TEST_CASE("Hash matches seed-zero XXH64 vectors across tail and stripe boundaries")
{
    std::array<uint8_t, 33> bytes{};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<uint8_t>(i);

    CHECK(xxh64(nullptr, 0) == 0xef46db3751d8e999ULL);
    CHECK(xxh64(bytes.data(), 3) == 0xe5c7bb4533bc65ddULL);
    CHECK(xxh64(bytes.data(), 4) == 0xffced8604453cc1eULL);
    CHECK(xxh64(bytes.data(), 5) == 0xdd0274386e26030cULL);
    CHECK(xxh64(bytes.data(), 7) == 0x14cc643f630c72d2ULL);
    CHECK(xxh64(bytes.data(), 8) == 0x884a173614b81b8dULL);
    CHECK(xxh64(bytes.data(), 9) == 0x67d85784a7c78c5bULL);
    CHECK(xxh64(bytes.data(), 31) == 0xc346d2b59b4d8ee1ULL);
    CHECK(xxh64(bytes.data(), 32) == 0xcbf59c5116ff32b4ULL);
    CHECK(xxh64(bytes.data(), 33) == 0x0c535d1acafb8eadULL);
}

TEST_CASE("SchemaHash changes when a field is added")
{
    // 小端 u64 长度前缀的 "struct"、"id"、"i"，随后是小端 u64 的 4。
    CHECK(reflect::schemaHash<SchemaBefore>() == 0x769585c0e7dcee3cULL);
    CHECK(reflect::schemaHash<SchemaBefore>() != reflect::schemaHash<SchemaAfter>());
    CHECK(reflect::schemaHash<SchemaAfter>() != reflect::schemaHash<SchemaReordered>());
    CHECK(reflect::schemaHash<SchemaTwinOne>() == reflect::schemaHash<SchemaTwinTwo>());
}

TEST_CASE("SchemaHash preserves array length and variant tag order")
{
    using Pair   = std::array<uint16_t, 2>;
    using Triple = std::array<uint16_t, 3>;
    CHECK(reflect::schemaHash<Pair>() != reflect::schemaHash<Triple>());
    using First    = std::variant<int32_t, std::string>;
    using Reversed = std::variant<std::string, int32_t>;
    CHECK(reflect::schemaHash<First>() != reflect::schemaHash<Reversed>());
}

TEST_CASE("ByteBuffer zero capacity owns a null pointer")
{
    ByteBuffer buffer(nullptr, 0);
    CHECK(buffer.data() == nullptr);
    CHECK(buffer.len() == 0);
}

TEST_CASE("ByteBuffer resize preserves unread bytes")
{
    std::array<uint8_t, 8> bytes{1, 2, 3, 4, 5, 6, 7, 8};
    ResizableBuffer buffer(bytes.data(), static_cast<uint32_t>(bytes.size()));
    uint8_t first = 0;
    CHECK(buffer.getByte(first));
    CHECK(first == 1);
    buffer.resize(128);
    CHECK(buffer.data()[7] == 8);
}

TEST_CASE("ByteBuffer strings use an exact u32 length prefix")
{
    CHECK(ByteBuffer::isStringLengthValid(std::numeric_limits<uint32_t>::max()));
    if constexpr (sizeof(std::size_t) > sizeof(uint32_t))
        CHECK_FALSE(ByteBuffer::isStringLengthValid(static_cast<std::size_t>(std::numeric_limits<uint32_t>::max()) + 1));
    ByteBuffer buffer;
    buffer.writeString(std::string("abc"));
    buffer.writeFinish();
    CHECK(buffer.len() == 7);
    CHECK(buffer.data()[0] == 0);
    CHECK(buffer.data()[3] == 3);
}

TEST_CASE("ByteBuffer primitives preserve exact big endian bytes")
{
    const uint8_t expected[] = {
        0xab, 0x89, 0xab, 0x89, 0xab, 0xcd, 0xef, 0x81, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef,
        0xfe, 0xff, 0xfe, 0xff, 0xff, 0xff, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe,
        0x00, 0x01, 0x00, 0x00, 0x00, 0x03, 0x41, 0x00, 0xff, 0x00, 0x00, 0x00, 0x00};
    ByteBuffer written(1);
    written.writeByte(0xab);
    written.writeUint16(0x89ab);
    written.writeUint32(0x89abcdef);
    written.writeUint64(0x8123456789abcdefULL);
    written.writeInt8(-2);
    written.writeInt16(-2);
    written.writeInt32(-2);
    written.writeInt64(-2);
    written.writeBool(false);
    written.writeBool(true);
    written.writeString(std::string("A\0\xff", 3));
    written.writeString(std::string_view{});
    CHECK(written.getPosition() == sizeof(expected));
    written.writeFinish();
    REQUIRE(written.len() == sizeof(expected));
    CHECK(std::memcmp(written.data(), expected, sizeof(expected)) == 0);

    ByteBuffer read(expected, sizeof(expected));
    byte raw = 0;
    uint16_t u16 = 0;
    uint32_t u32 = 0;
    uint64_t u64 = 0;
    int8_t i8 = 0;
    int16_t i16 = 0;
    int32_t i32 = 0;
    int64_t i64 = 0;
    bool flag = true;
    std::string text;
    REQUIRE(read.getByte(raw));
    CHECK(raw == 0xab);
    REQUIRE(read.getUint16(u16));
    CHECK(u16 == 0x89ab);
    REQUIRE(read.getUint32(u32));
    CHECK(u32 == 0x89abcdef);
    REQUIRE(read.getUint64(u64));
    CHECK(u64 == 0x8123456789abcdefULL);
    REQUIRE(read.getInt8(i8));
    CHECK(i8 == -2);
    REQUIRE(read.getInt16(i16));
    CHECK(i16 == -2);
    REQUIRE(read.getInt32(i32));
    CHECK(i32 == -2);
    REQUIRE(read.getInt64(i64));
    CHECK(i64 == -2);
    REQUIRE(read.getBool(flag));
    CHECK_FALSE(flag);
    REQUIRE(read.getBool(flag));
    CHECK(flag);
    REQUIRE(read.getString(text));
    CHECK(text == std::string("A\0\xff", 3));
    REQUIRE(read.getString(text));
    CHECK(text.empty());
    CHECK(read.getPosition() == sizeof(expected));

    const uint8_t noncanonicalBool[] = {0x80};
    ByteBuffer boolean(noncanonicalBool, sizeof(noncanonicalBool));
    REQUIRE(boolean.getBool(flag));
    CHECK(flag);
}

TEST_CASE("ByteBuffer copies bytes but transfers malloc storage and move cursors")
{
    uint8_t source[] = {1, 2, 3, 4};
    ByteBuffer copied(source, sizeof(source));
    CHECK(copied.data() != source);
    CHECK(copied.getCapacity() == sizeof(source));
    source[0] = 9;
    CHECK(copied.data()[0] == 1);
    copied.data()[1] = 8;
    CHECK(source[1] == 2);

    auto* storage = static_cast<uint8_t*>(std::malloc(3));
    REQUIRE(storage != nullptr);
    storage[0] = 5;
    storage[1] = 6;
    storage[2] = 7;
    copied.fastSet(storage, 3);
    CHECK(copied.data() == storage);
    CHECK(copied.len() == 3);
    CHECK(copied.getCapacity() == 3);
    CHECK(copied.getPosition() == 0);
    copied.resetPosition(1);
    ByteBuffer moved(std::move(copied));
    CHECK(moved.data() == storage);
    CHECK(moved.len() == 3);
    CHECK(moved.getCapacity() == 3);
    CHECK(moved.getPosition() == 1);
    byte next = 0;
    REQUIRE(moved.getByte(next));
    CHECK(next == 6);
    CHECK(copied.data() == nullptr);
    CHECK(copied.len() == 0);
    CHECK(copied.getCapacity() == 0);
    CHECK(copied.getPosition() == 0);
}

TEST_CASE("ByteBuffer failed reads preserve primitive cursors and consume string prefixes")
{
    const uint8_t shortBytes[] = {0xaa, 0xbb, 0xcc};
    ByteBuffer primitive(shortBytes, sizeof(shortBytes));
    primitive.resetPosition(1);
    uint32_t number = 42;
    CHECK_FALSE(primitive.getUint32(number));
    CHECK(number == 42);
    CHECK(primitive.getPosition() == 1);
    int64_t signedNumber = -7;
    CHECK_FALSE(primitive.getInt64(signedNumber));
    CHECK(signedNumber == -7);
    CHECK(primitive.getPosition() == 1);
    primitive.resetPosition(3);
    bool flag = true;
    CHECK_FALSE(primitive.getBool(flag));
    CHECK(flag);
    CHECK(primitive.getPosition() == 3);

    ByteBuffer shortPrefix(shortBytes, sizeof(shortBytes));
    std::string text = "old";
    CHECK_FALSE(shortPrefix.getString(text));
    CHECK(text.empty());
    CHECK(shortPrefix.getPosition() == 0);

    const uint8_t shortPayload[] = {0x00, 0x00, 0x00, 0x03, 0x41, 0x42};
    ByteBuffer payload(shortPayload, sizeof(shortPayload));
    text = "old";
    CHECK_FALSE(payload.getString(text));
    CHECK(text.empty());
    CHECK(payload.getPosition() == 4);
    byte remaining = 0;
    REQUIRE(payload.getByte(remaining));
    CHECK(remaining == 0x41);
}
