#include "rock_installer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace polylua::runtime::packages
{
namespace
{
using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;

constexpr std::size_t MaxArchiveBytes = 256U * 1024U * 1024U;
constexpr std::size_t MaxExpandedBytes = 256U * 1024U * 1024U;
constexpr std::size_t MaxEntryBytes = 64U * 1024U * 1024U;
constexpr std::size_t MaxArchiveEntries = 8192U;
constexpr std::uint32_t LocalFileHeaderSignature = 0x04034b50U;
constexpr std::uint32_t CentralDirectorySignature = 0x02014b50U;
constexpr std::uint32_t EndOfCentralDirectorySignature = 0x06054b50U;

struct ArchiveEntry final
{
    std::string name;
    Bytes contents;
    bool directory = false;
};

[[nodiscard]] std::uint16_t read_u16(const Bytes& data, std::size_t offset)
{
    if (offset > data.size() || data.size() - offset < 2)
        throw std::runtime_error("Truncated ZIP archive");

    return static_cast<std::uint16_t>(data[offset]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(data[offset + 1]) << 8U);
}

[[nodiscard]] std::uint32_t read_u32(const Bytes& data, std::size_t offset)
{
    if (offset > data.size() || data.size() - offset < 4)
        throw std::runtime_error("Truncated ZIP archive");

    return static_cast<std::uint32_t>(data[offset]) |
           (static_cast<std::uint32_t>(data[offset + 1]) << 8U) |
           (static_cast<std::uint32_t>(data[offset + 2]) << 16U) |
           (static_cast<std::uint32_t>(data[offset + 3]) << 24U);
}

[[nodiscard]] std::string read_string(
    const Bytes& data,
    std::size_t offset,
    std::size_t length)
{
    if (offset > data.size() || length > data.size() - offset)
        throw std::runtime_error("Truncated ZIP archive entry name");

    return std::string(
        reinterpret_cast<const char*>(data.data() + offset), length);
}

class BitReader final
{
public:
    explicit BitReader(const Bytes& input) : input_(input) {}

    [[nodiscard]] std::uint32_t read(unsigned int count)
    {
        if (count > 24U)
            throw std::runtime_error("Invalid DEFLATE bit count");

        std::uint32_t result = 0;
        for (unsigned int bit = 0; bit < count; ++bit)
        {
            if (bit_position_ >= input_.size() * 8U)
                throw std::runtime_error("Truncated DEFLATE stream");

            const std::size_t byte_index = bit_position_ / 8U;
            const unsigned int bit_index = static_cast<unsigned int>(bit_position_ % 8U);
            const std::uint32_t value =
                static_cast<std::uint32_t>((input_[byte_index] >> bit_index) & 1U);

            result |= value << bit;
            ++bit_position_;
        }
        return result;
    }

    [[nodiscard]] std::uint32_t read_huffman_bit()
    {
        if (bit_position_ >= input_.size() * 8U)
            throw std::runtime_error("Truncated DEFLATE Huffman code");

        const std::size_t byte_index = bit_position_ / 8U;
        const unsigned int bit_index = static_cast<unsigned int>(bit_position_ % 8U);
        ++bit_position_;
        return static_cast<std::uint32_t>((input_[byte_index] >> bit_index) & 1U);
    }

    void align_to_byte() noexcept
    {
        bit_position_ = (bit_position_ + 7U) & ~static_cast<std::size_t>(7U);
    }

private:
    const Bytes& input_;
    std::size_t bit_position_ = 0;
};

class HuffmanTable final
{
public:
    void build(const std::vector<Byte>& lengths)
    {
        std::array<unsigned int, 16> counts{};
        unsigned int maximum_length = 0;

        for (const Byte length : lengths)
        {
            if (length > 15U)
                throw std::runtime_error("Invalid DEFLATE Huffman code length");
            if (length != 0)
            {
                ++counts[length];
                maximum_length = std::max(maximum_length, static_cast<unsigned int>(length));
            }
        }

        if (maximum_length == 0)
            throw std::runtime_error("Empty DEFLATE Huffman table");

        int remaining = 1;
        for (unsigned int length = 1; length <= 15U; ++length)
        {
            remaining <<= 1;
            remaining -= static_cast<int>(counts[length]);
            if (remaining < 0)
                throw std::runtime_error("Oversubscribed DEFLATE Huffman table");
        }

        std::array<unsigned int, 16> next_code{};
        unsigned int code = 0;
        for (unsigned int length = 1; length <= 15U; ++length)
        {
            code = (code + counts[length - 1U]) << 1U;
            next_code[length] = code;
        }

        lookup_.clear();
        lookup_.resize(maximum_length + 1U);

        for (unsigned int length = 1; length <= maximum_length; ++length)
            lookup_[length].assign(static_cast<std::size_t>(1U << length), -1);

        for (std::size_t symbol = 0; symbol < lengths.size(); ++symbol)
        {
            const unsigned int length = lengths[symbol];
            if (length == 0)
                continue;

            const unsigned int assigned = next_code[length]++;
            if (assigned >= lookup_[length].size())
                throw std::runtime_error("Invalid DEFLATE Huffman code");

            lookup_[length][assigned] = static_cast<int>(symbol);
        }

        maximum_length_ = maximum_length;
    }

    [[nodiscard]] unsigned int decode(BitReader& reader) const
    {
        unsigned int code = 0;
        for (unsigned int length = 1; length <= maximum_length_; ++length)
        {
            code = (code << 1U) | reader.read_huffman_bit();
            if (code < lookup_[length].size())
            {
                const int symbol = lookup_[length][code];
                if (symbol >= 0)
                    return static_cast<unsigned int>(symbol);
            }
        }

        throw std::runtime_error("Invalid DEFLATE Huffman symbol");
    }

private:
    std::vector<std::vector<int>> lookup_;
    unsigned int maximum_length_ = 0;
};

void append_byte(Bytes& output, Byte value, std::size_t expected_size)
{
    if (output.size() >= expected_size || output.size() >= MaxEntryBytes)
        throw std::runtime_error("Expanded ZIP entry exceeds its declared size");
    output.push_back(value);
}

void decode_compressed_block(
    BitReader& reader,
    const HuffmanTable& literal_length_table,
    const HuffmanTable& distance_table,
    Bytes& output,
    std::size_t expected_size)
{
    static constexpr std::array<unsigned int, 29> LengthBase{
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr std::array<unsigned int, 29> LengthExtra{
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr std::array<unsigned int, 30> DistanceBase{
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
        6145, 8193, 12289, 16385, 24577};
    static constexpr std::array<unsigned int, 30> DistanceExtra{
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    for (;;)
    {
        const unsigned int symbol = literal_length_table.decode(reader);

        if (symbol < 256U)
        {
            append_byte(output, static_cast<Byte>(symbol), expected_size);
            continue;
        }

        if (symbol == 256U)
            return;

        if (symbol < 257U || symbol > 285U)
            throw std::runtime_error("Reserved DEFLATE length symbol");

        const std::size_t length_index = static_cast<std::size_t>(symbol - 257U);
        const unsigned int length =
            LengthBase[length_index] + reader.read(LengthExtra[length_index]);

        const unsigned int distance_symbol = distance_table.decode(reader);
        if (distance_symbol >= DistanceBase.size())
            throw std::runtime_error("Reserved DEFLATE distance symbol");

        const std::size_t distance_index = static_cast<std::size_t>(distance_symbol);
        const unsigned int distance =
            DistanceBase[distance_index] + reader.read(DistanceExtra[distance_index]);

        if (distance == 0U || distance > output.size())
            throw std::runtime_error("Invalid DEFLATE back-reference distance");
        if (length > expected_size - output.size())
            throw std::runtime_error("Expanded ZIP entry exceeds its declared size");

        for (unsigned int index = 0; index < length; ++index)
        {
            const std::size_t source_index = output.size() - distance;
            append_byte(output, output[source_index], expected_size);
        }
    }
}

void build_fixed_tables(HuffmanTable& literal_length, HuffmanTable& distance)
{
    std::vector<Byte> literal_lengths(288);
    for (std::size_t symbol = 0; symbol <= 143; ++symbol)
        literal_lengths[symbol] = 8;
    for (std::size_t symbol = 144; symbol <= 255; ++symbol)
        literal_lengths[symbol] = 9;
    for (std::size_t symbol = 256; symbol <= 279; ++symbol)
        literal_lengths[symbol] = 7;
    for (std::size_t symbol = 280; symbol <= 287; ++symbol)
        literal_lengths[symbol] = 8;

    literal_length.build(literal_lengths);
    distance.build(std::vector<Byte>(32, 5));
}

void build_dynamic_tables(
    BitReader& reader,
    HuffmanTable& literal_length,
    HuffmanTable& distance)
{
    static constexpr std::array<unsigned int, 19> CodeLengthOrder{
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

    const unsigned int literal_count = reader.read(5) + 257U;
    const unsigned int distance_count = reader.read(5) + 1U;
    const unsigned int code_length_count = reader.read(4) + 4U;

    if (literal_count > 286U || distance_count > 32U)
        throw std::runtime_error("Invalid DEFLATE dynamic table dimensions");

    std::vector<Byte> code_lengths(19, 0);
    for (unsigned int index = 0; index < code_length_count; ++index)
        code_lengths[CodeLengthOrder[index]] = static_cast<Byte>(reader.read(3));

    HuffmanTable code_length_table;
    code_length_table.build(code_lengths);

    const std::size_t total_count =
        static_cast<std::size_t>(literal_count + distance_count);
    std::vector<Byte> combined_lengths;
    combined_lengths.reserve(total_count);

    while (combined_lengths.size() < total_count)
    {
        const unsigned int symbol = code_length_table.decode(reader);
        if (symbol <= 15U)
        {
            combined_lengths.push_back(static_cast<Byte>(symbol));
            continue;
        }

        unsigned int repeat_count = 0;
        Byte repeat_value = 0;

        if (symbol == 16U)
        {
            if (combined_lengths.empty())
                throw std::runtime_error("Invalid DEFLATE repeat code");
            repeat_count = reader.read(2) + 3U;
            repeat_value = combined_lengths.back();
        }
        else if (symbol == 17U)
        {
            repeat_count = reader.read(3) + 3U;
        }
        else if (symbol == 18U)
        {
            repeat_count = reader.read(7) + 11U;
        }
        else
        {
            throw std::runtime_error("Invalid DEFLATE code-length symbol");
        }

        if (repeat_count > total_count - combined_lengths.size())
            throw std::runtime_error("DEFLATE code-length repeat exceeds table size");

        combined_lengths.insert(
            combined_lengths.end(), repeat_count, repeat_value);
    }

    std::vector<Byte> literal_lengths(
        combined_lengths.begin(), combined_lengths.begin() + literal_count);
    std::vector<Byte> distance_lengths(
        combined_lengths.begin() + literal_count, combined_lengths.end());

    if (literal_lengths.size() <= 256U || literal_lengths[256] == 0)
        throw std::runtime_error("DEFLATE literal table has no end-of-block symbol");

    literal_length.build(literal_lengths);
    distance.build(distance_lengths);
}

[[nodiscard]] Bytes inflate_raw(
    const Bytes& compressed,
    std::size_t expected_size)
{
    if (expected_size > MaxEntryBytes)
        throw std::runtime_error("ZIP entry exceeds the supported expanded-size limit");

    BitReader reader(compressed);
    Bytes output;
    output.reserve(expected_size);

    bool final_block = false;
    while (!final_block)
    {
        final_block = reader.read(1) != 0U;
        const unsigned int block_type = reader.read(2);

        if (block_type == 0U)
        {
            reader.align_to_byte();
            const std::uint32_t length = reader.read(16);
            const std::uint32_t inverse_length = reader.read(16);
            if ((length ^ 0xffffU) != inverse_length)
                throw std::runtime_error("Invalid uncompressed DEFLATE block length");
            if (length > expected_size - output.size())
                throw std::runtime_error("Expanded ZIP entry exceeds its declared size");

            for (std::uint32_t index = 0; index < length; ++index)
                append_byte(output, static_cast<Byte>(reader.read(8)), expected_size);
        }
        else if (block_type == 1U || block_type == 2U)
        {
            HuffmanTable literal_length;
            HuffmanTable distance;

            if (block_type == 1U)
                build_fixed_tables(literal_length, distance);
            else
                build_dynamic_tables(reader, literal_length, distance);

            decode_compressed_block(
                reader, literal_length, distance, output, expected_size);
        }
        else
        {
            throw std::runtime_error("Reserved DEFLATE block type");
        }
    }

    if (output.size() != expected_size)
        throw std::runtime_error("ZIP entry expanded to an unexpected size");

    return output;
}

[[nodiscard]] std::uint32_t calculate_crc32(const Bytes& data) noexcept
{
    std::uint32_t crc = 0xffffffffU;
    for (const Byte value : data)
    {
        crc ^= value;
        for (unsigned int bit = 0; bit < 8U; ++bit)
        {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1U) ^ (0xedb88320U & mask);
        }
    }
    return ~crc;
}

[[nodiscard]] Bytes read_file(const std::filesystem::path& path)
{
    std::error_code error;
    const std::uintmax_t file_size = std::filesystem::file_size(path, error);
    if (error)
        throw std::runtime_error("Unable to read rock archive: " + path.string());
    if (file_size > MaxArchiveBytes)
        throw std::runtime_error("Rock archive exceeds the supported size limit");

    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("Unable to open rock archive: " + path.string());

    Bytes contents(static_cast<std::size_t>(file_size));
    if (!contents.empty())
    {
        input.read(
            reinterpret_cast<char*>(contents.data()),
            static_cast<std::streamsize>(contents.size()));
        if (!input)
            throw std::runtime_error("Failed while reading rock archive: " + path.string());
    }
    return contents;
}

void validate_archive_member_name(std::string_view name, bool directory)
{
    if (name.empty())
        throw std::runtime_error("Rock archive contains an empty member name");
    if (name.front() == '/' || name.find('\\') != std::string_view::npos ||
        name.find(':') != std::string_view::npos ||
        name.find('\0') != std::string_view::npos)
    {
        throw std::runtime_error("Rock archive contains an unsafe member path: " +
                                 std::string(name));
    }

    for (const char character : name)
    {
        const unsigned char value = static_cast<unsigned char>(character);
        if (value < 0x20U || value == 0x7fU)
            throw std::runtime_error("Rock archive path contains a control character");
    }

    if (directory)
    {
        if (name.back() != '/')
            throw std::runtime_error("Invalid ZIP directory entry name");
        name.remove_suffix(1U);
    }

    if (name.empty())
        throw std::runtime_error("Rock archive contains an empty member path");

    std::size_t begin = 0;
    while (begin < name.size())
    {
        const std::size_t end = name.find('/', begin);
        const std::string_view component = name.substr(
            begin, end == std::string_view::npos ? name.size() - begin : end - begin);

        if (component.empty() || component == "." || component == "..")
        {
            throw std::runtime_error("Rock archive contains an unsafe member path: " +
                                     std::string(name));
        }

        if (end == std::string_view::npos)
            break;
        begin = end + 1U;
    }
}

[[nodiscard]] std::vector<ArchiveEntry> read_zip_archive(
    const std::filesystem::path& archive_path)
{
    const Bytes data = read_file(archive_path);
    if (data.size() < 22U)
        throw std::runtime_error("Invalid ZIP rock archive");

    const std::size_t search_start = data.size() > 65557U
        ? data.size() - 65557U
        : 0U;

    std::size_t end_record = std::string::npos;
    for (std::size_t position = data.size() - 22U;; --position)
    {
        if (read_u32(data, position) == EndOfCentralDirectorySignature)
        {
            const std::uint16_t comment_length = read_u16(data, position + 20U);
            if (position + 22U + comment_length == data.size())
            {
                end_record = position;
                break;
            }
        }

        if (position == search_start)
            break;
    }

    if (end_record == std::string::npos)
        throw std::runtime_error("ZIP end-of-central-directory record was not found");

    const std::uint16_t disk_number = read_u16(data, end_record + 4U);
    const std::uint16_t central_disk = read_u16(data, end_record + 6U);
    const std::uint16_t entries_on_disk = read_u16(data, end_record + 8U);
    const std::uint16_t entry_count = read_u16(data, end_record + 10U);
    const std::uint32_t central_size = read_u32(data, end_record + 12U);
    const std::uint32_t central_offset = read_u32(data, end_record + 16U);

    if (disk_number != 0U || central_disk != 0U || entries_on_disk != entry_count)
        throw std::runtime_error("Multi-volume ZIP archives are not supported");
    if (entry_count == 0xffffU || central_size == 0xffffffffU ||
        central_offset == 0xffffffffU)
    {
        throw std::runtime_error("ZIP64 rock archives are not supported");
    }
    if (central_offset > data.size() || central_size > data.size() - central_offset ||
        static_cast<std::size_t>(central_offset) + central_size > end_record)
    {
        throw std::runtime_error("Invalid ZIP central-directory bounds");
    }

    if (entry_count > MaxArchiveEntries)
        throw std::runtime_error("Rock archive contains too many entries");

    std::vector<ArchiveEntry> entries;
    entries.reserve(entry_count);
    std::unordered_set<std::string> names;
    std::size_t central_position = central_offset;
    std::size_t expanded_total = 0;

    for (std::uint32_t index = 0; index < entry_count; ++index)
    {
        if (read_u32(data, central_position) != CentralDirectorySignature)
            throw std::runtime_error("Invalid ZIP central-directory entry");

        const std::uint16_t made_by = read_u16(data, central_position + 4U);
        const std::uint16_t flags = read_u16(data, central_position + 8U);
        const std::uint16_t method = read_u16(data, central_position + 10U);
        const std::uint32_t expected_crc = read_u32(data, central_position + 16U);
        const std::uint32_t compressed_size = read_u32(data, central_position + 20U);
        const std::uint32_t expanded_size = read_u32(data, central_position + 24U);
        const std::uint16_t name_length = read_u16(data, central_position + 28U);
        const std::uint16_t extra_length = read_u16(data, central_position + 30U);
        const std::uint16_t comment_length = read_u16(data, central_position + 32U);
        const std::uint16_t start_disk = read_u16(data, central_position + 34U);
        const std::uint32_t external_attributes = read_u32(data, central_position + 38U);
        const std::uint32_t local_header_offset = read_u32(data, central_position + 42U);

        const std::size_t variable_size =
            static_cast<std::size_t>(name_length) + extra_length + comment_length;
        if (central_position > data.size() || data.size() - central_position < 46U + variable_size)
            throw std::runtime_error("Truncated ZIP central-directory entry");

        if (compressed_size == 0xffffffffU || expanded_size == 0xffffffffU ||
            local_header_offset == 0xffffffffU || start_disk != 0U)
        {
            throw std::runtime_error("ZIP64 or split ZIP entries are not supported");
        }

        constexpr std::uint16_t AllowedFlags = 0x0006U | 0x0008U | 0x0800U;
        if ((flags & 0x0001U) != 0U || (flags & ~AllowedFlags) != 0U)
            throw std::runtime_error("Encrypted or unsupported ZIP entry flags");
        if (method != 0U && method != 8U)
            throw std::runtime_error("Rock archive uses an unsupported ZIP compression method");
        if (expanded_size > MaxEntryBytes || compressed_size > MaxArchiveBytes ||
            expanded_size > MaxExpandedBytes - expanded_total)
        {
            throw std::runtime_error("Rock archive exceeds the supported expanded-size limit");
        }

        const std::string name = read_string(
            data, central_position + 46U, name_length);
        const bool directory = !name.empty() && name.back() == '/';
        validate_archive_member_name(name, directory);

        if (!names.emplace(name).second)
            throw std::runtime_error("Rock archive contains a duplicate member: " + name);

        const unsigned int creator_os = made_by >> 8U;
        if (creator_os == 3U)
        {
            const std::uint32_t unix_mode = external_attributes >> 16U;
            const std::uint32_t file_type = unix_mode & 0170000U;
            if (file_type == 0120000U)
                throw std::runtime_error("Symbolic links in rock archives are not supported");
            if (file_type != 0U && file_type != 0100000U && file_type != 0040000U)
                throw std::runtime_error("Special files in rock archives are not supported");
        }

        ArchiveEntry entry;
        entry.name = name;
        entry.directory = directory;

        if (!directory)
        {
            const std::size_t local = local_header_offset;
            if (local > data.size() || data.size() - local < 30U ||
                read_u32(data, local) != LocalFileHeaderSignature)
            {
                throw std::runtime_error("Invalid ZIP local-file header");
            }

            const std::uint16_t local_flags = read_u16(data, local + 6U);
            const std::uint16_t local_method = read_u16(data, local + 8U);
            const std::uint32_t local_crc = read_u32(data, local + 14U);
            const std::uint32_t local_compressed_size = read_u32(data, local + 18U);
            const std::uint32_t local_expanded_size = read_u32(data, local + 22U);
            const std::uint16_t local_name_length = read_u16(data, local + 26U);
            const std::uint16_t local_extra_length = read_u16(data, local + 28U);

            if (local_method != method || local_flags != flags)
                throw std::runtime_error("ZIP local and central entry metadata disagree");

            const std::string local_name = read_string(
                data, local + 30U, local_name_length);
            if (local_name != name)
                throw std::runtime_error("ZIP local and central entry names disagree");

            if ((flags & 0x0008U) == 0U &&
                (local_crc != expected_crc || local_compressed_size != compressed_size ||
                 local_expanded_size != expanded_size))
            {
                throw std::runtime_error("ZIP local and central entry sizes disagree");
            }

            const std::size_t payload_offset =
                local + 30U + local_name_length + local_extra_length;
            if (payload_offset > data.size() || compressed_size > data.size() - payload_offset ||
                payload_offset + compressed_size > central_offset)
            {
                throw std::runtime_error("ZIP entry data is outside the archive data region");
            }

            Bytes compressed(
                data.begin() + static_cast<std::ptrdiff_t>(payload_offset),
                data.begin() + static_cast<std::ptrdiff_t>(payload_offset + compressed_size));

            if (method == 0U)
            {
                if (compressed.size() != expanded_size)
                    throw std::runtime_error("Stored ZIP entry has inconsistent sizes");
                entry.contents = std::move(compressed);
            }
            else
            {
                entry.contents = inflate_raw(compressed, expanded_size);
            }

            if (calculate_crc32(entry.contents) != expected_crc)
                throw std::runtime_error("ZIP entry CRC mismatch: " + name);

            expanded_total += entry.contents.size();
        }

        entries.push_back(std::move(entry));
        central_position += 46U + variable_size;
    }

    if (central_position != static_cast<std::size_t>(central_offset) + central_size)
        throw std::runtime_error("ZIP central-directory size does not match its entries");

    return entries;
}

[[nodiscard]] std::string trim(std::string_view value)
{
    std::size_t first = 0;
    while (first < value.size() &&
           std::isspace(static_cast<unsigned char>(value[first])) != 0)
    {
        ++first;
    }

    std::size_t last = value.size();
    while (last > first &&
           std::isspace(static_cast<unsigned char>(value[last - 1U])) != 0)
    {
        --last;
    }

    return std::string(value.substr(first, last - first));
}

[[nodiscard]] std::string read_simple_rockspec_string(
    std::string_view rockspec,
    std::string_view field)
{
    std::istringstream input{std::string(rockspec)};
    std::string line;

    while (std::getline(input, line))
    {
        const std::string stripped = trim(line);
        if (stripped.empty() || stripped.starts_with("--"))
            continue;

        if (!stripped.starts_with(field))
            continue;
        if (stripped.size() > field.size() &&
            (std::isalnum(static_cast<unsigned char>(stripped[field.size()])) != 0 ||
             stripped[field.size()] == '_'))
        {
            continue;
        }

        std::size_t position = field.size();
        while (position < stripped.size() &&
               std::isspace(static_cast<unsigned char>(stripped[position])) != 0)
        {
            ++position;
        }
        if (position >= stripped.size() || stripped[position] != '=')
            continue;
        ++position;

        while (position < stripped.size() &&
               std::isspace(static_cast<unsigned char>(stripped[position])) != 0)
        {
            ++position;
        }

        if (position >= stripped.size() ||
            (stripped[position] != '\'' && stripped[position] != '"'))
        {
            throw std::runtime_error(
                "Rockspec field '" + std::string(field) +
                "' must be a direct quoted string assignment in this installer subset");
        }

        const char quote = stripped[position++];
        std::string value;
        bool closed = false;

        while (position < stripped.size())
        {
            const char character = stripped[position++];
            if (character == quote)
            {
                closed = true;
                break;
            }

            if (character == '\\')
            {
                if (position >= stripped.size())
                    break;
                const char escaped = stripped[position++];
                if (escaped == '\\' || escaped == '\'' || escaped == '"')
                    value.push_back(escaped);
                else
                    throw std::runtime_error("Unsupported escape in rockspec metadata string");
            }
            else
            {
                value.push_back(character);
            }
        }

        if (!closed)
            throw std::runtime_error(
                "Unterminated string in rockspec field '" + std::string(field) + "'");

        const std::string trailing = trim(
            std::string_view(stripped).substr(position));
        if (!trailing.empty() && !trailing.starts_with("--"))
            throw std::runtime_error(
                "Rockspec field '" + std::string(field) +
                "' must be a simple assignment in this installer subset");

        return value;
    }

    throw std::runtime_error(
        "Rockspec is missing the required '" + std::string(field) + "' string assignment");
}

void reject_nonempty_dependencies(std::string_view rockspec)
{
    std::istringstream input{std::string(rockspec)};
    std::string line;

    while (std::getline(input, line))
    {
        const std::string stripped = trim(line);
        constexpr std::string_view Field = "dependencies";
        if (!stripped.starts_with(Field))
            continue;
        if (stripped.size() > Field.size() &&
            (std::isalnum(static_cast<unsigned char>(stripped[Field.size()])) != 0 ||
             stripped[Field.size()] == '_'))
        {
            continue;
        }

        std::size_t position = Field.size();
        while (position < stripped.size() &&
               std::isspace(static_cast<unsigned char>(stripped[position])) != 0)
        {
            ++position;
        }
        if (position >= stripped.size() || stripped[position] != '=')
            continue;
        ++position;

        while (position < stripped.size() &&
               std::isspace(static_cast<unsigned char>(stripped[position])) != 0)
        {
            ++position;
        }

        if (position >= stripped.size() || stripped[position] != '{')
            throw std::runtime_error(
                "Rockspec dependencies must use a static table in this installer subset");
        ++position;

        std::string remainder = stripped.substr(position);
        while (remainder.find('}') == std::string::npos && std::getline(input, line))
        {
            remainder.push_back('\n');
            remainder += line;
        }

        const std::size_t close = remainder.find('}');
        if (close == std::string::npos)
            throw std::runtime_error("Unterminated rockspec dependencies table");

        const std::string body = trim(std::string_view(remainder).substr(0, close));
        if (!body.empty())
            throw std::runtime_error(
                "This installer does not resolve rockspec dependencies yet; "
                "install dependencies separately before installing this .all.rock");
    }
}

void validate_metadata_component(
    std::string_view value,
    std::string_view description,
    bool allow_dot)
{
    if (value.empty() || value == "." || value == "..")
        throw std::runtime_error("Invalid " + std::string(description));

    for (const char character : value)
    {
        const bool accepted =
            (character >= 'A' && character <= 'Z') ||
            (character >= 'a' && character <= 'z') ||
            (character >= '0' && character <= '9') ||
            character == '_' || character == '-' || character == '+' ||
            (allow_dot && character == '.');
        if (!accepted)
            throw std::runtime_error("Invalid " + std::string(description));
    }
}

[[nodiscard]] std::filesystem::path checked_relative_directory(
    std::string_view value,
    std::string_view description)
{
    if (value.empty() || value.find('\\') != std::string_view::npos ||
        value.find(':') != std::string_view::npos)
    {
        throw std::runtime_error(std::string(description) + " must be a non-empty relative path");
    }

    const std::filesystem::path relative{std::string(value)};
    if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory())
        throw std::runtime_error(std::string(description) + " must be relative");

    for (const std::filesystem::path& component : relative)
    {
        if (component.empty() || component == "." || component == "..")
            throw std::runtime_error(std::string(description) + " contains an unsafe component");
    }
    return relative;
}

[[nodiscard]] bool is_within(
    const std::filesystem::path& root,
    const std::filesystem::path& candidate)
{
    auto root_iterator = root.begin();
    auto candidate_iterator = candidate.begin();
    for (; root_iterator != root.end(); ++root_iterator, ++candidate_iterator)
    {
        if (candidate_iterator == candidate.end() || *root_iterator != *candidate_iterator)
            return false;
    }
    return true;
}

void ensure_directories_without_symlinks(
    const std::filesystem::path& canonical_root,
    const std::filesystem::path& relative_directory,
    std::vector<std::filesystem::path>& created_directories)
{
    std::filesystem::path current = canonical_root;

    for (const std::filesystem::path& component : relative_directory)
    {
        current /= component;

        std::error_code error;
        const std::filesystem::file_status status =
            std::filesystem::symlink_status(current, error);

        if (!error && std::filesystem::exists(status))
        {
            if (std::filesystem::is_symlink(status) ||
                !std::filesystem::is_directory(status))
            {
                throw std::runtime_error(
                    "Refusing to install through a non-directory or symlink: " +
                    current.string());
            }
        }
        else
        {
            error.clear();
            if (!std::filesystem::create_directory(current, error) || error)
                throw std::runtime_error(
                    "Unable to create package directory '" + current.string() +
                    "': " + error.message());
            created_directories.push_back(current);
        }

        const std::filesystem::path canonical_current =
            std::filesystem::weakly_canonical(current, error);
        if (error || !is_within(canonical_root, canonical_current))
            throw std::runtime_error("Package installation path escaped its tree");
    }
}

void write_install_file(
    const std::filesystem::path& canonical_root,
    const std::filesystem::path& relative_path,
    const Bytes& contents,
    std::vector<std::filesystem::path>& created_files,
    std::vector<std::filesystem::path>& created_directories)
{
    const std::filesystem::path parent = relative_path.parent_path();
    ensure_directories_without_symlinks(
        canonical_root, parent, created_directories);

    const std::filesystem::path output_path = canonical_root / relative_path;
    std::error_code error;
    const std::filesystem::file_status status =
        std::filesystem::symlink_status(output_path, error);
    if (!error && std::filesystem::exists(status))
        throw std::runtime_error(
            "Package installation would overwrite an existing file: " +
            output_path.string());

    std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
    if (!output)
        throw std::runtime_error("Unable to create package file: " + output_path.string());
    created_files.push_back(output_path);

    if (!contents.empty())
    {
        output.write(
            reinterpret_cast<const char*>(contents.data()),
            static_cast<std::streamsize>(contents.size()));
    }
    output.close();
    if (!output)
        throw std::runtime_error("Failed while writing package file: " + output_path.string());
}

} // namespace

RockInstallResult RockInstaller::install_all_rock(
    const std::filesystem::path& archive,
    const std::filesystem::path& tree,
    std::string_view lua_rocks_version,
    std::string_view lua_module_directory)
{
    if (tree.empty())
        throw std::invalid_argument("Package installation tree cannot be empty");

    const std::string archive_name = archive.filename().string();
    constexpr std::string_view RequiredSuffix = ".all.rock";
    if (archive_name.size() <= RequiredSuffix.size() ||
        archive_name.substr(archive_name.size() - RequiredSuffix.size()) != RequiredSuffix)
    {
        throw std::invalid_argument(
            "Only standard LuaRocks .all.rock archives are supported by this installer");
    }

    if (lua_rocks_version.empty())
        throw std::invalid_argument("LuaRocks version cannot be empty");
    for (const char character : lua_rocks_version)
    {
        if ((character < '0' || character > '9') && character != '.')
            throw std::invalid_argument("LuaRocks version must contain only digits and dots");
    }

    const std::filesystem::path module_directory =
        checked_relative_directory(lua_module_directory, "Lua module directory");

    const std::vector<ArchiveEntry> entries = read_zip_archive(archive);

    const ArchiveEntry* rockspec_entry = nullptr;
    const ArchiveEntry* rock_manifest_entry = nullptr;
    bool found_lua_module = false;

    for (const ArchiveEntry& entry : entries)
    {
        if (entry.directory)
            continue;

        if (entry.name.find('/') == std::string::npos &&
            entry.name.ends_with(".rockspec"))
        {
            if (rockspec_entry != nullptr)
                throw std::runtime_error("Rock archive contains more than one root rockspec");
            rockspec_entry = &entry;
        }
        else if (entry.name == "rock_manifest")
        {
            rock_manifest_entry = &entry;
        }
        else if (entry.name.starts_with("lua/"))
        {
            const std::string_view module_path(entry.name.data() + 4U, entry.name.size() - 4U);
            if (!module_path.empty() && module_path.ends_with(".lua"))
                found_lua_module = true;
            else
                throw std::runtime_error(
                    "This installer supports only .lua modules inside a pure-Lua rock");
        }
        else if (entry.name.starts_with("lib/") || entry.name.starts_with("bin/"))
        {
            throw std::runtime_error(
                "The archive contains native libraries or executables; "
                "only pure-Lua .all.rock contents are supported");
        }
    }

    if (rockspec_entry == nullptr || rock_manifest_entry == nullptr || !found_lua_module)
        throw std::runtime_error(
            "Invalid .all.rock: expected a root rockspec, rock_manifest, and at least one lua/*.lua file");

    if (rock_manifest_entry->contents.empty())
        throw std::runtime_error("Rock archive contains an empty rock_manifest");

    if (rockspec_entry->contents.empty())
        throw std::runtime_error("Rock archive contains an empty rockspec");

    const std::string rockspec(
        reinterpret_cast<const char*>(rockspec_entry->contents.data()),
        rockspec_entry->contents.size());

    const std::string package = read_simple_rockspec_string(rockspec, "package");
    const std::string version = read_simple_rockspec_string(rockspec, "version");
    validate_metadata_component(package, "rockspec package name", false);
    validate_metadata_component(version, "rockspec version", true);
    reject_nonempty_dependencies(rockspec);

    std::filesystem::path absolute_tree = std::filesystem::absolute(tree).lexically_normal();
    if (absolute_tree.empty())
        throw std::invalid_argument("Package installation tree cannot be empty");

    std::error_code error;
    std::filesystem::create_directories(absolute_tree, error);
    if (error)
        throw std::runtime_error(
            "Unable to create package installation tree: " + error.message());

    const std::filesystem::path canonical_root =
        std::filesystem::weakly_canonical(absolute_tree, error);
    if (error)
        throw std::runtime_error(
            "Unable to resolve package installation tree: " + error.message());

    const std::filesystem::path rocks_metadata_relative =
        std::filesystem::path("lib") / "luarocks" /
        ("rocks-" + std::string(lua_rocks_version)) / package / version;
    const std::filesystem::path metadata_directory =
        canonical_root / rocks_metadata_relative;

    if (std::filesystem::exists(metadata_directory, error) && !error)
        throw std::runtime_error(
            "Package is already installed: " + package + " " + version);

    std::vector<std::filesystem::path> created_files;
    std::vector<std::filesystem::path> created_directories;

    try
    {
        for (const ArchiveEntry& entry : entries)
        {
            if (entry.directory)
                continue;

            std::filesystem::path destination;
            if (entry.name.starts_with("lua/"))
            {
                const std::string_view module_path(
                    entry.name.data() + 4U, entry.name.size() - 4U);
                destination = module_directory / std::string(lua_rocks_version) /
                    std::filesystem::path(std::string(module_path));
            }
            else
            {
                destination = rocks_metadata_relative /
                    std::filesystem::path(entry.name);
            }

            write_install_file(
                canonical_root,
                destination,
                entry.contents,
                created_files,
                created_directories);
        }
    }
    catch (...)
    {
        for (auto file = created_files.rbegin(); file != created_files.rend(); ++file)
        {
            std::error_code ignored;
            std::filesystem::remove(*file, ignored);
        }
        for (auto directory = created_directories.rbegin();
             directory != created_directories.rend(); ++directory)
        {
            std::error_code ignored;
            std::filesystem::remove(*directory, ignored);
        }
        throw;
    }

    return RockInstallResult{
        package,
        version,
        created_files.size(),
        canonical_root};
}
} // namespace polylua::runtime::packages
