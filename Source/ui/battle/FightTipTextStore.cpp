#include "FightTipTextStore.h"

#include "rapidjson/document.h"
#include "rapidjson/error/en.h"
#include "rapidjson/memorystream.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <utility>

namespace gameui
{
namespace
{
constexpr std::string_view kSource = "/UI/fight_tips.json";
constexpr std::uint64_t kLargestExactOdd = (std::uint64_t{1} << 53) - 1;
static_assert(std::numeric_limits<double>::is_iec559 && std::numeric_limits<double>::radix == 2 &&
              std::numeric_limits<double>::digits == 53 && std::numeric_limits<double>::max_exponent == 1024);

std::string_view stringBytes(const rapidjson::Value& value)
{
    return {value.GetString(), value.GetStringLength()};
}

// 解码转义后的字节也必须是 Unicode 标量；U+0000 是合法文本内容。
bool scalarString(const rapidjson::Value& value)
{
    if (!value.IsString())
        return false;
    rapidjson::MemoryStream bytes(value.GetString(), value.GetStringLength());
    while (bytes.Tell() < value.GetStringLength())
    {
        unsigned codepoint = 0;
        if (!rapidjson::UTF8<>::Decode(bytes, &codepoint) || codepoint > 0x10ffff ||
            (codepoint >= 0xd800 && codepoint <= 0xdfff))
            return false;
    }
    return true;
}

bool positiveKey(std::string_view key, std::int32_t& id)
{
    if (key.empty() || key.front() < '1' || key.front() > '9' ||
        !std::all_of(key.begin(), key.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
        return false;
    const auto parsed = std::from_chars(key.data(), key.data() + key.size(), id);
    return parsed.ec == std::errc{} && parsed.ptr == key.data() + key.size();
}

bool parseRoot(std::string_view json, rapidjson::Document& document, std::string& error)
{
    if (json.empty())
    {
        error = std::string(kSource) + " at byte 0: expected a complete JSON object";
        return false;
    }
    const auto nul = json.find('\0');
    if (nul != std::string_view::npos)
    {
        error = std::string(kSource) + " at byte " + std::to_string(nul) + ": raw NUL in JSON source";
        return false;
    }
    document.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseFullPrecisionFlag>(json.data(),
                                                                                          json.size());
    if (document.HasParseError())
    {
        error = std::string(kSource) + " at byte " + std::to_string(document.GetErrorOffset()) + ": " +
                rapidjson::GetParseError_En(document.GetParseError());
        return false;
    }
    if (!document.IsObject())
    {
        error = std::string(kSource) + " at byte 0: root must be an object";
        return false;
    }
    return true;
}

// 长度参与字段比较，避免转义别名和含 NUL 的名称绕过唯一性检查。
bool exactFields(const rapidjson::Value& row, const std::string& context, std::string& error)
{
    constexpr std::array<std::string_view, 7> fields = {
        "textContentId", "text", "type", "priority", "time", "nextTips", "image"};
    if (!row.IsObject() || row.MemberCount() != fields.size())
    {
        error = context + ".fields must be an object with exactly seven required fields";
        return false;
    }
    for (const auto field : fields)
    {
        std::size_t count = 0;
        for (const auto& member : row.GetObj())
            count += stringBytes(member.name) == field;
        if (count != 1)
        {
            error = context + "." + std::string(field) + " must occur exactly once; unknown fields are rejected";
            return false;
        }
    }
    return true;
}

bool exactMagnitude(std::uint64_t magnitude)
{
    if (magnitude == 0)
        return true;
    while ((magnitude & 1u) == 0)
        magnitude >>= 1;
    return magnitude <= kLargestExactOdd;
}

// 全精度数字解析已排除溢出；合法非零整数每次除二都会缩短剩余因子。
bool exactDecimalInteger(std::string_view token)
{
    if (token.front() == '-')
        token.remove_prefix(1);
    if (token == "0")
        return true;
    std::string odd(token);
    while ((odd.back() - '0') % 2 == 0)
    {
        int remainder = 0;
        std::size_t output = 0;
        for (const char digit : odd)
        {
            const int current = remainder * 10 + (digit - '0');
            const int half = current / 2;
            remainder = current % 2;
            if (half != 0 || output != 0)
                odd[output++] = static_cast<char>('0' + half);
        }
        odd.resize(output);
    }
    constexpr std::string_view largestOdd = "9007199254740991";
    return odd.size() < largestOdd.size() || (odd.size() == largestOdd.size() && odd.compare(largestOdd) <= 0);
}

bool readTime(const rapidjson::Value& number, const rapidjson::Value& rawNumber, const std::string& context,
              double& time, std::string& error)
{
    if (!number.IsNumber())
    {
        error = context + ".time must be a finite binary64 number";
        return false;
    }
    // 同一文档的数字保留为 token；数值 DOM 已拒绝带引号的伪数字。
    const auto token = stringBytes(rawNumber);
    if (token.find_first_of(".eE") == std::string_view::npos)
    {
        bool exact = false;
        if (number.IsInt64())
        {
            const auto integer = number.GetInt64();
            const auto unsignedValue = static_cast<std::uint64_t>(integer);
            // 无符号模运算也覆盖 INT64_MIN，不能在有符号域直接取负。
            const auto magnitude = integer < 0 ? std::uint64_t{0} - unsignedValue : unsignedValue;
            exact = exactMagnitude(magnitude);
        }
        else if (number.IsUint64())
            exact = exactMagnitude(number.GetUint64());
        else
            exact = exactDecimalInteger(token);
        if (!exact)
        {
            error = context + ".time integer token is not exactly representable as binary64";
            return false;
        }
    }
    const double candidate = number.GetDouble();
    if (!std::isfinite(candidate))
    {
        error = context + ".time must be finite binary64";
        return false;
    }
    time = candidate;
    return true;
}
}  // namespace

bool FightTipTextStore::load(std::string_view json, std::string& error)
{
    m_records.clear();
    m_loaded = false;
    error.clear();

    rapidjson::Document document;
    if (!parseRoot(json, document, error))
        return false;
    // 第二份 DOM 仅保留原始数字拼写，以分辨已经舍入为 Double 的超宽整数。
    rapidjson::Document tokens;
    tokens.Parse<rapidjson::kParseValidateEncodingFlag | rapidjson::kParseNumbersAsStringsFlag>(json.data(),
                                                                                            json.size());
    if (tokens.HasParseError())
    {
        error = std::string(kSource) + " numeric tokens at byte " + std::to_string(tokens.GetErrorOffset()) + ": " +
                rapidjson::GetParseError_En(tokens.GetParseError());
        return false;
    }

    std::map<std::int32_t, FightTipTextRecord> candidate;
    auto tokenMember = tokens.MemberBegin();
    std::size_t memberIndex = 0;
    for (const auto& member : document.GetObj())
    {
        std::int32_t id = 0;
        if (!positiveKey(stringBytes(member.name), id))
        {
            error = std::string(kSource) + " member[" + std::to_string(memberIndex) +
                    "].key must be a canonical positive int32 decimal";
            return false;
        }
        const std::string context = std::string(kSource) + "[" + std::to_string(id) + "]";
        if (candidate.contains(id))
        {
            error = context + ".key duplicates a decoded record ID";
            return false;
        }
        const auto& row = member.value;
        if (!exactFields(row, context, error))
            return false;
        if (!row["textContentId"].IsInt() || row["textContentId"].GetInt() <= 0)
        {
            error = context + ".textContentId must be a positive int32 integer";
            return false;
        }
        for (const char* field : {"type", "priority", "nextTips"})
        {
            if (!row[field].IsInt())
            {
                error = context + "." + field + " must be a signed int32 integer";
                return false;
            }
        }
        if (!scalarString(row["text"]))
        {
            error = context + ".text must be a scalar UTF-8 string";
            return false;
        }
        std::variant<std::int32_t, std::string> image;
        if (row["image"].IsInt() && row["image"].GetInt() == 0)
            image = std::int32_t{0};
        else if (scalarString(row["image"]))
            image = std::string(stringBytes(row["image"]));
        else
        {
            error = context + ".image must be integer zero or a scalar UTF-8 string";
            return false;
        }
        double time = 0.0;
        if (!readTime(row["time"], tokenMember->value["time"], context, time, error))
            return false;
        candidate.emplace(id, FightTipTextRecord{row["textContentId"].GetInt(), std::string(stringBytes(row["text"])),
                                                row["type"].GetInt(), row["priority"].GetInt(), time,
                                                row["nextTips"].GetInt(), std::move(image)});
        ++tokenMember;
        ++memberIndex;
    }
    // 只验证正向引用是否存在，不沿图递归；共享、自环和循环都是有效数据。
    for (const auto& [id, row] : candidate)
    {
        if (row.nextTips > 0 && !candidate.contains(row.nextTips))
        {
            error = std::string(kSource) + "[" + std::to_string(id) + "].nextTips references missing record " +
                    std::to_string(row.nextTips);
            return false;
        }
    }
    m_records = std::move(candidate);
    m_loaded = true;
    return true;
}

bool FightTipTextStore::loaded() const noexcept
{
    return m_loaded;
}

const FightTipTextRecord* FightTipTextStore::find(std::int32_t fightTipsId) const noexcept
{
    const auto found = m_records.find(fightTipsId);
    return found == m_records.end() ? nullptr : &found->second;
}
}  // namespace gameui
