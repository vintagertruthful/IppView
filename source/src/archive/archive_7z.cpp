#include "archive_7z.h"
#include "archive_common.h"

#include <bcrypt.h>
#define LZMA_API_STATIC
#include "xz-5.8.1/lzma.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>

namespace ippview {
namespace {

using Byte = std::uint8_t;
using Bytes = std::span<const Byte>;
using Size = std::uint64_t;
using Crc = std::optional<std::uint32_t>;
constexpr Size MiB = 1024 * 1024;
constexpr Size maxHeader = 16 * MiB;
constexpr Size maxItems = 60'000;
constexpr Size maxCache = 8 * MiB;
constexpr Size chunkSize = 64 * 1024;

void require(bool condition, ArchiveStatus failure = ArchiveStatus::Invalid) {
    if (!condition) throw failure;
}

struct Task {
    const std::atomic<Size>& latest;
    Size generation;
    void check() const {
        require(latest.load(std::memory_order_relaxed) == generation, ArchiveStatus::Cancelled);
    }
};

void readExact(HANDLE input, Size offset, std::span<Byte> output, Task task) {
    LARGE_INTEGER start{};
    start.QuadPart = static_cast<LONGLONG>(offset);
    require(SetFilePointerEx(input, start, nullptr, FILE_BEGIN) != FALSE);
    while (!output.empty()) {
        task.check();
        DWORD done{};
        const auto n = static_cast<DWORD>(std::min(output.size(), chunkSize));
        require(ReadFile(input, output.data(), n, &done, nullptr) && done == n);
        output = output.subspan(done);
    }
}

// 7zFormat.txt (18.06). Each property is decoded inside its own bounded span.
struct Cursor {
    Bytes data;
    Bytes take(Size n) {
        require(n <= data.size());
        const auto part = data.first(n);
        data = data.subspan(n);
        return part;
    }
    Byte byte() { return take(1).front(); }
    void expect(Byte id) { require(byte() == id); }
    bool accept(Byte id) {
        if (data.empty() || data.front() != id) return false;
        byte();
        return true;
    }
    template<typename T> T little() {
        T result;
        std::memcpy(&result, take(sizeof(T)).data(), sizeof(T));
        return result;
    }
    Size number() {
        const unsigned first = byte();
        Size value = 0;
        for (unsigned i = 0, mask = 128; mask; mask >>= 1, ++i) {
            if (!(first & mask)) return value | (Size(first & (mask - 1)) << (8 * i));
            value |= Size(byte()) << (8 * i);
        }
        return value;
    }
    Size count(Size bound = maxItems) {
        const auto n = number();
        require(n <= bound, ArchiveStatus::TooLarge);
        return n;
    }
    Bytes property() { return take(number()); }
};

bool bit(Bytes flags, size_t i) {
    return (flags[i / 8] & (0x80 >> (i % 8))) != 0;
}

std::vector<Crc> digests(Cursor& in, size_t count) {
    std::vector<Crc> values(count);
    if (in.accept(0x0a)) {
        const auto flags = in.byte() ? Bytes{} : in.take((count + 7) / 8);
        for (size_t i = 0; i < count; ++i)
            if (flags.empty() || bit(flags, i)) values[i] = in.little<std::uint32_t>();
    }
    return values;
}

constexpr Size aes = 0x06f10701;
constexpr Size lzma1 = 0x030101;
constexpr Size lzma2 = 0x21;
struct Coder {
    Size id{}, output{};
    ArchiveData properties;
};

struct Folder {
    Size offset{}, packed{}, unpacked{};
    Crc packedCrc, crc;
    std::vector<Coder> coders;
    size_t first{}, count{1};
    bool encrypted() const { return coders.front().id == aes; }
    Size inputSize() const { return encrypted() ? coders.front().output : packed; }
    ArchiveStatus failure() const { return encrypted() ? ArchiveStatus::WrongPassword : ArchiveStatus::Invalid; }
};

struct Part {
    size_t folder;
    Size size;
    Crc crc;
    bool image{};
};

struct Streams {
    std::vector<Folder> folders;
    std::vector<Part> parts;
};

// Only a single packed stream and a linear, single-input decoder chain are supported.
void readCoders(Cursor& in, Folder& folder) {
    const auto n = in.number();
    require(n && n <= LZMA_FILTERS_MAX + 1, ArchiveStatus::Unsupported);
    folder.coders.resize(n);
    for (auto& coder : folder.coders) {
        const unsigned flags = in.byte();
        require((flags & 0xd0) == 0 && (flags & 15) <= 8, ArchiveStatus::Unsupported);
        for (Byte b : in.take(flags & 15)) coder.id = (coder.id << 8) | b;
        if (flags & 0x20) {
            const auto props = in.take(in.count(64));
            coder.properties.assign(props.begin(), props.end());
        }
    }
    unsigned links{};
    for (Size i = 1; i < n; ++i) {
        const auto input = in.number();
        require(input && input < n && in.number() == input - 1, ArchiveStatus::Unsupported);
        require(!(links & (1u << input)));
        links |= 1u << input;
    }
}

void readParts(Cursor& in, Streams& streams) {
    const bool explicitParts = in.accept(0x08);
    const bool counts = explicitParts && in.accept(0x0d);
    size_t total{}, crcCount{};
    for (auto& folder : streams.folders) {
        folder.first = total;
        if (counts) folder.count = in.count(maxItems - total);
        total += folder.count;
        if (folder.count != 1 || !folder.crc) crcCount += folder.count;
    }
    streams.parts.reserve(total);
    const bool sizes = explicitParts && in.accept(0x09);
    for (size_t i = 0; i < streams.folders.size(); ++i) {
        const auto& f = streams.folders[i];
        require(sizes || f.count <= 1);
        Size remaining = f.unpacked;
        for (size_t j = 0; j < f.count; ++j) {
            const Size size = (j + 1 == f.count) ? remaining : in.number();
            require(size <= remaining);
            remaining -= size;
            streams.parts.push_back({i, size, f.count == 1 ? f.crc : Crc{}});
        }
    }
    if (explicitParts) {
        const auto values = digests(in, crcCount);
        size_t k{};
        for (auto& part : streams.parts)
            if (!part.crc) part.crc = values[k++];
        in.expect(0);
    }
}

Streams readStreams(Cursor& in, Size end, Task task) {
    Streams result;
    in.expect(0x06);
    Size offset = in.number();
    require(end >= 32 && offset <= end - 32);
    offset += 32;
    result.folders.resize(in.count());
    in.expect(0x09);
    for (auto& folder : result.folders) {
        folder.offset = offset;
        folder.packed = in.number();
        require(folder.packed <= end - offset);
        offset += folder.packed;
    }
    const auto packed = digests(in, result.folders.size());
    in.expect(0);
    in.expect(0x07);
    in.expect(0x0b);
    require(in.number() == result.folders.size(), ArchiveStatus::Unsupported);
    in.expect(0);
    for (auto& folder : result.folders) {
        task.check();
        readCoders(in, folder);
    }
    in.expect(0x0c);
    for (auto& folder : result.folders) {
        for (auto& coder : folder.coders) coder.output = in.number();
        folder.unpacked = folder.coders.back().output;
        if (folder.encrypted())
            require(!(folder.packed % 16) && folder.inputSize() <= folder.packed &&
                    folder.packed - folder.inputSize() < 16);
    }
    const auto unpacked = digests(in, result.folders.size());
    for (size_t i = 0; i < result.folders.size(); ++i) {
        result.folders[i].crc = unpacked[i];
        result.folders[i].packedCrc = packed[i];
    }
    in.expect(0);
    readParts(in, result);
    in.expect(0);
    return result;
}

void readFiles(Cursor& in, Streams& streams, PictureArchive& archive, Task task) {
    const auto n = in.count();
    Bytes empty;
    Cursor names{};
    while (!in.accept(0)) {
        const auto id = in.number();
        Cursor props{in.property()};
        if (id == 0x0e) {
            require(props.data.size() == (n + 7) / 8);
            empty = props.data;
        } else if (id == 0x11) {
            require(props.byte() == 0, ArchiveStatus::Unsupported);
            require(props.data.size() <= 2 * (4 * MiB + n), ArchiveStatus::TooLarge);
            names = props;
        }
    }
    size_t partIndex{}, nameChars{};
    for (size_t i = 0; i < n; ++i) {
        task.check();
        std::wstring name;
        while (const auto ch = names.little<wchar_t>()) name.push_back(ch == L'\\' ? L'/' : ch);
        nameChars += name.size();
        require(nameChars <= 4 * MiB, ArchiveStatus::TooLarge);
        if (!empty.empty() && bit(empty, i)) continue;
        require(partIndex < streams.parts.size());
        auto& part = streams.parts[partIndex++];
        if (!part.size || !archiveImageName(name)) continue;
        part.image = true;
        archive.solid |= streams.folders[part.folder].count > 1;
        // The original stream ordinal survives duplicate names and every display sort.
        const auto status = archiveSizeStatus(name, part.size, true);
        archive.images.push_back({std::move(name), static_cast<std::int64_t>(partIndex - 1), part.size,
                                  part.crc.value_or(0), status, true, part.folder});
    }
    require(names.data.empty() && partIndex == streams.parts.size());
}

// 7z AES uses CBC with zero padding. Properties supply salt and IV separately.
// Cache the key handle per password and KDF parameters, never the expanded hash input.
struct Algorithm {
    BCRYPT_ALG_HANDLE handle{};
    explicit Algorithm(LPCWSTR name) { require(BCryptOpenAlgorithmProvider(&handle, name, nullptr, 0) >= 0); }
    ~Algorithm() { BCryptCloseAlgorithmProvider(handle, 0); }
};

struct Hash {
    BCRYPT_HASH_HANDLE handle{};
    ~Hash() { if (handle) BCryptDestroyHash(handle); }
};

template<size_t N> struct SecretBytes {
    std::array<Byte, N> value{};
    ~SecretBytes() { SecureZeroMemory(value.data(), N); }
};

using Iv = std::array<Byte, 16>;

struct AesKey {
    Algorithm algorithm{BCRYPT_AES_ALGORITHM};
    BCRYPT_KEY_HANDLE handle{};
    ArchiveData salt;
    unsigned power{};

    ~AesKey() { clear(); }
    void clear() {
        if (handle) BCryptDestroyKey(std::exchange(handle, nullptr));
    }

    Iv prepare(Bytes properties, std::wstring_view password, Task task) {
        Cursor in{properties};
        const unsigned flags = in.byte();
        const auto cost = flags & 63;
        const unsigned sizes = flags & 0xc0 ? in.byte() : 0;
        const auto s = in.take((flags >> 7) + (sizes >> 4));
        const auto nonce = in.take(((flags >> 6) & 1) + (sizes & 15));
        require(in.data.empty());
        Iv iv{};
        std::ranges::copy(nonce, iv.begin());
        if (handle && power == cost && std::ranges::equal(salt, s)) return iv;

        clear();
        power = cost;
        salt.assign(s.begin(), s.end());
        SecretBytes<32> key;
        const auto length = password.size() * sizeof(wchar_t);
        if (cost == 63) {
            std::ranges::copy(s, key.value.begin());
            std::memcpy(key.value.data() + s.size(), password.data(), std::min(length, 32 - s.size()));
        } else {
            const size_t stride = s.size() + length + sizeof(Size);
            require(cost <= 24 && stride <= 4096 && (stride << cost) <= 512 * MiB, ArchiveStatus::TooLarge);
            Algorithm sha{BCRYPT_SHA256_ALGORITHM};
            Hash hash;
            require(BCryptCreateHash(sha.handle, &hash.handle, nullptr, 0, nullptr, 0, 0) >= 0);
            SecretBytes<16384> buffer;
            const Size rounds = Size{1} << cost;
            const Size batch = std::min(rounds, buffer.value.size() / stride);
            for (Size k = 0; k < batch; ++k) {
                auto dest = buffer.value.data() + k * stride;
                std::ranges::copy(s, dest);
                std::memcpy(dest + s.size(), password.data(), length);
            }
            for (Size i = 0; i < rounds;) {
                task.check();
                const Size count = std::min(batch, rounds - i);
                for (Size k = 1; k <= count; ++k, ++i)
                    std::memcpy(buffer.value.data() + k * stride - sizeof(i), &i, sizeof(i));
                require(BCryptHashData(hash.handle, buffer.value.data(), static_cast<ULONG>(count * stride), 0) >= 0);
            }
            require(BCryptFinishHash(hash.handle, key.value.data(), 32, 0) >= 0);
        }
        require(BCryptSetProperty(algorithm.handle, BCRYPT_CHAINING_MODE,
            reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_CBC)), sizeof(BCRYPT_CHAIN_MODE_CBC), 0) >= 0);
        require(BCryptGenerateSymmetricKey(algorithm.handle, &handle, nullptr, 0, key.value.data(), 32, 0) >= 0);
        return iv;
    }
};

struct FilterList {
    lzma_filter filters[LZMA_FILTERS_MAX + 1]{};
    ~FilterList() { lzma_filters_free(filters, nullptr); }

    void init(const Folder& folder, lzma_stream& stream) {
        const auto n = folder.coders.size() - folder.encrypted();
        filters[LZMA_FILTERS_MAX].id = LZMA_VLI_UNKNOWN;
        require(n <= LZMA_FILTERS_MAX, ArchiveStatus::Unsupported);
        filters[n].id = LZMA_VLI_UNKNOWN;
        for (size_t i = 0; i < n; ++i) {
            const auto& coder = folder.coders[folder.coders.size() - 1 - i];
            require(coder.output == folder.unpacked, ArchiveStatus::Unsupported);
            auto& filter = filters[i];
            switch (coder.id) {
            case lzma1: filter.id = LZMA_FILTER_LZMA1EXT; break;
            case lzma2: filter.id = LZMA_FILTER_LZMA2; break;
            case 0x03030103: filter.id = LZMA_FILTER_X86; break;
            case 3: filter.id = LZMA_FILTER_DELTA; break;
            default: throw ArchiveStatus::Unsupported;
            }
            const auto& props = coder.properties;
            require(lzma_properties_decode(&filter, nullptr, props.data(), props.size()) == LZMA_OK,
                    ArchiveStatus::Unsupported);
            if (coder.id == lzma1 || coder.id == lzma2) {
                auto& options = *static_cast<lzma_options_lzma*>(filter.options);
                // A short stream cannot reference history beyond its own beginning.
                options.dict_size = static_cast<std::uint32_t>(std::max<Size>(4096,
                    std::min<Size>(options.dict_size, folder.unpacked)));
                require(options.dict_size <= 128 * MiB, ArchiveStatus::TooLarge);
                if (coder.id == lzma1) {
                    options.ext_flags = LZMA_LZMA1EXT_ALLOW_EOPM;
                    lzma_set_ext_size(options, folder.unpacked);
                }
            }
        }
        require(lzma_raw_decoder(&stream, filters) == LZMA_OK, ArchiveStatus::Unsupported);
    }
};

// One cursor per archive. It owns no file handle or caller cancellation pointer
// between requests. It can resume at an arbitrary substream boundary in a solid folder.
struct Decoder {
    const Folder& folder;
    size_t next;
    ArchiveData buffer = ArchiveData(chunkSize);
    Size packedRead{};
    std::uint32_t packedCrc{}, folderCrc{};
    lzma_stream stream = LZMA_STREAM_INIT;
    Iv iv{};
    BCRYPT_KEY_HANDLE key{};
    bool compressed{}, ended{};

    explicit Decoder(const Folder& f) : folder(f), next(f.first) {}
    ~Decoder() { lzma_end(&stream); }

    void start(AesKey& aesKey, const ArchiveSecret& password, Task task) {
        if (folder.encrypted()) {
            iv = aesKey.prepare(folder.coders.front().properties, password->wide(), task);
            key = aesKey.handle;
        }
        compressed = folder.coders.size() > size_t(folder.encrypted()) && folder.coders.back().id != 0;
        if (compressed) FilterList{}.init(folder, stream);
        else require(folder.inputSize() == folder.unpacked &&
                     folder.coders.size() <= size_t(folder.encrypted()) + 1, ArchiveStatus::Unsupported);
    }

    void refill(HANDLE input, Task task) {
        const auto n = static_cast<ULONG>(std::min(chunkSize, folder.packed - packedRead));
        readExact(input, folder.offset + packedRead, std::span(buffer).first(n), task);
        if (folder.packedCrc) packedCrc = lzma_crc32(buffer.data(), n, packedCrc);
        if (key) {
            ULONG written{};
            require(BCryptDecrypt(key, buffer.data(), n, nullptr, iv.data(), 16,
                                  buffer.data(), n, &written, 0) >= 0 && written == n);
        }
        stream.next_in = buffer.data();
        stream.avail_in = std::min<Size>(n, folder.inputSize() - packedRead);
        packedRead += n;
    }

    size_t step(HANDLE input, std::span<Byte> out, Task task) {
        task.check();
        if (!stream.avail_in && packedRead < folder.packed) refill(input, task);
        const auto available = stream.avail_in;
        if (!compressed) {
            const auto n = std::min(available, out.size());
            require(n != 0);
            std::memcpy(out.data(), stream.next_in, n);
            stream.next_in += n;
            stream.avail_in -= n;
            return n;
        }
        stream.next_out = out.data();
        stream.avail_out = out.size();
        const auto result = lzma_code(&stream, LZMA_RUN);
        ended = result == LZMA_STREAM_END;
        const auto done = out.size() - stream.avail_out;
        stream.next_out = nullptr;
        stream.avail_out = 0;
        require(ended || (result == LZMA_OK && (done || available != stream.avail_in)), folder.failure());
        return done;
    }

    void decode(HANDLE file, Size size, Byte* dest, Crc crc, Task task) {
        std::uint32_t actual{};
        ArchiveData scratch(dest ? 0 : chunkSize);
        while (size) {
            require(!ended, folder.failure());
            auto output = dest ? dest : scratch.data();
            const auto done = step(file, {output, std::min(size, chunkSize)}, task);
            if (crc) actual = lzma_crc32(output, done, actual);
            if (folder.crc) folderCrc = lzma_crc32(output, done, folderCrc);
            if (dest) dest += done;
            size -= done;
        }
        require(!crc || actual == *crc, folder.failure());
        if (++next != folder.first + folder.count) return;
        Byte extra{};
        while (compressed && !ended) require(!step(file, {&extra, 1}, task), folder.failure());
        require(packedRead == folder.packed && !stream.avail_in, folder.failure());
        require(!folder.packedCrc || packedCrc == *folder.packedCrc);
        require(!folder.crc || folderCrc == *folder.crc, folder.failure());
    }
};

ArchiveData readHeader(HANDLE file, const PictureArchive& archive, Size& end,
                       AesKey& key, const ArchiveSecret& password, Task task) {
    std::array<Byte, 32> bytes{};
    readExact(file, 0, bytes, task);
    Cursor start{bytes};
    constexpr Byte magic[]{0x37, 0x7a, 0xbc, 0xaf, 0x27, 0x1c, 0};
    require(std::ranges::equal(start.take(sizeof(magic)), magic));
    start.byte();
    require(start.little<std::uint32_t>() == lzma_crc32(bytes.data() + 12, 20, 0));
    const Size length = (Size(archive.revision.nFileSizeHigh) << 32) | archive.revision.nFileSizeLow;
    const Size offset = start.little<Size>();
    const Size size = start.little<Size>();
    require(length >= 32 && offset <= length - 32 && size <= length - 32 - offset);
    require(size <= maxHeader, ArchiveStatus::TooLarge);
    end = offset + 32;
    ArchiveData header(size);
    readExact(file, end, header, task);
    require(start.little<std::uint32_t>() == lzma_crc32(header.data(), size, 0));
    Cursor in{header};
    if (!in.accept(0x17)) return header;

    auto streams = readStreams(in, end, task);
    require(in.data.empty() && streams.folders.size() == 1 && streams.parts.size() == 1);
    const auto& folder = streams.folders.front();
    end = folder.offset;
    require(!folder.encrypted() || folder.crc || streams.parts.front().crc, ArchiveStatus::Unsupported);
    require(folder.unpacked <= maxHeader && folder.packed <= maxHeader + 16, ArchiveStatus::TooLarge);
    ArchiveData decoded(folder.unpacked);
    Decoder decoder(folder);
    decoder.start(key, password, task);
    decoder.decode(file, folder.unpacked, decoded.data(), streams.parts.front().crc, task);
    require(!decoded.empty() && decoded.front() == 1, folder.failure());
    return decoded;
}

} // namespace

struct EncryptedSevenZip {
    Streams streams;
    std::timed_mutex mutex;
    std::weak_ptr<const ArchivePassword> password;
    AesKey key;
    std::unique_ptr<Decoder> cursor;
    struct Cached {
        size_t part;
        std::shared_ptr<const ArchiveData> data;
    };
    std::deque<Cached> cache;
    Size cachedBytes{};

    void bind(const ArchiveSecret& secret) {
        if (password.lock() == secret) return;
        cursor.reset();
        key.clear();
        cache.clear();
        cachedBytes = 0;
        password = secret;
    }

    void remember(size_t index, const std::shared_ptr<ArchiveData>& data) {
        if (!data || data->size() > maxCache) return;
        while (!cache.empty() && (cache.size() >= 256 || cachedBytes + data->size() > maxCache)) {
            cachedBytes -= cache.front().data->size();
            cache.pop_front();
        }
        cache.push_back({index, data});
        cachedBytes += data->size();
    }

    std::shared_ptr<const ArchiveData> read(const ArchiveImage& entry, Task task) {
        std::unique_lock lock(mutex, std::defer_lock);
        while (!lock.try_lock_for(std::chrono::milliseconds(10))) task.check();
        task.check();
        bind(entry.password);
        const auto wanted = static_cast<size_t>(entry.item().position);
        require(wanted < streams.parts.size());
        for (const auto& hit : cache)
            if (hit.part == wanted) return hit.data;

        const auto file = openArchiveHandle(entry.archive->path);
        BY_HANDLE_FILE_INFORMATION current{};
        require(file && GetFileInformationByHandle(file.get(), &current) &&
                archiveRevisionMatches(current, entry.archive->revision), ArchiveStatus::Changed);
        const auto& part = streams.parts[wanted];
        const auto& folder = streams.folders[part.folder];
        require(part.crc || folder.crc, ArchiveStatus::Unsupported);
        auto result = allocateArchiveData(part.size);
        if (!result) {
            cache.clear();
            cachedBytes = 0;
            result = allocateArchiveData(part.size);
            require(bool(result), ArchiveStatus::TooLarge);
        }

        // Move the cursor out so cancellation or a CRC failure cannot publish partial state.
        auto decoder = std::move(cursor);
        if (!decoder || &decoder->folder != &folder || decoder->next > wanted) {
            decoder.reset();
            decoder = std::make_unique<Decoder>(folder);
            decoder->start(key, entry.password, task);
        }
        const size_t stop = part.crc ? wanted + 1 : folder.first + folder.count;
        while (decoder->next < stop) {
            task.check();
            const auto index = decoder->next;
            const auto& currentPart = streams.parts[index];
            std::shared_ptr<ArchiveData> output;
            if (index == wanted) output = result;
            else if (currentPart.image && currentPart.crc && currentPart.size <= maxCache)
                output = allocateArchiveData(currentPart.size);
            decoder->decode(file.get(), currentPart.size, output ? output->data() : nullptr, currentPart.crc, task);
            if (index != wanted) remember(index, output);
        }
        if (stop < folder.first + folder.count) cursor = std::move(decoder);
        remember(wanted, result);
        return result;
    }
};

ArchiveScanResult scanEncryptedSevenZip(const ArchiveScanRequest& request,
                                       const std::atomic<std::uint64_t>& latest) try {
    const Task task{latest, request.generation};
    task.check();
    require(request.password && !request.password->wide().empty(), ArchiveStatus::Encrypted);
    auto archive = std::make_shared<PictureArchive>();
    archive->path = request.path;
    const auto file = openArchiveHandle(request.path);
    require(file && GetFileInformationByHandle(file.get(), &archive->revision));
    auto session = std::make_shared<EncryptedSevenZip>();
    session->bind(request.password);
    Size end{};
    const auto header = readHeader(file.get(), *archive, end, session->key, request.password, task);
    Cursor in{header};
    in.expect(1);
    if (in.accept(2)) {
        while (!in.accept(0)) {
            in.number();
            in.property();
        }
    }
    require(!in.accept(3), ArchiveStatus::Unsupported);
    if (in.accept(4)) session->streams = readStreams(in, end, task);
    if (in.accept(5)) readFiles(in, session->streams, *archive, task);
    in.expect(0);
    require(in.data.empty());
    require(!archive->images.empty(), ArchiveStatus::Empty);
    sortArchiveItems(archive->images);
    archive->encryptedSevenZip = std::move(session);
    task.check();
    require(archiveUnchanged(*archive), ArchiveStatus::Changed);
    return {std::move(archive), ArchiveStatus::Ok};
} catch (ArchiveStatus status) {
    return {{}, status};
} catch (const std::bad_alloc&) {
    return {{}, ArchiveStatus::TooLarge};
}

ArchiveBytes readEncryptedSevenZip(const ArchiveImage& entry, const std::atomic<std::uint64_t>& latest,
                                  std::uint64_t generation, std::uint64_t limit) try {
    const Task task{latest, generation};
    task.check();
    require(entry && entry.archive->encryptedSevenZip);
    require(entry.item().status == ArchiveStatus::Ok, entry.item().status);
    require(entry.item().size && entry.item().size <= limit, ArchiveStatus::TooLarge);
    require(entry.password && !entry.password->wide().empty(), ArchiveStatus::Encrypted);
    auto data = entry.archive->encryptedSevenZip->read(entry, task);
    task.check();
    require(archiveUnchanged(*entry.archive), ArchiveStatus::Changed);
    return {std::move(data), ArchiveStatus::Ok};
} catch (ArchiveStatus status) {
    return {{}, status};
} catch (const std::bad_alloc&) {
    return {{}, ArchiveStatus::TooLarge};
}

} // namespace ippview
