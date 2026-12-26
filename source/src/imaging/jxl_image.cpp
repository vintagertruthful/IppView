#include "extended_image.h"
#include "animation.h"
#include "codec_loader.h"
#include "large_decode.h"
#include "native_rows.h"
#include "sdr_color.h"
#include "linear_color.h"

#include <jxl/decode.h>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <thread>

namespace ippview {

struct JxlTimeline {
    unsigned width{}, height{}, frames{};
    bool autoExif{};
    std::optional<FileRevision> revision;
};

namespace {

// A separate allocator is used only for the oversize still-image pass.
// The normal path keeps libjxl's allocator and startup cost unchanged.
struct JxlBudget {
    struct alignas(std::max_align_t) Block { size_t bytes; };
    std::atomic<size_t> remaining;
    static void* allocate(void* opaque, size_t bytes) {
        auto& budget = *static_cast<JxlBudget*>(opaque);
        if (bytes > SIZE_MAX - sizeof(Block)) return nullptr;
        bytes += sizeof(Block);
        auto available = budget.remaining.load();
        do {
            if (bytes > available) return nullptr;
        } while (!budget.remaining.compare_exchange_weak(available, available - bytes));
        auto* block = static_cast<Block*>(std::malloc(bytes));
        if (!block) {
            budget.remaining += bytes;
            return nullptr;
        }
        block->bytes = bytes;
        return block + 1;
    }
    static void release(void* opaque, void* pointer) {
        if (!pointer) return;
        auto* block = static_cast<Block*>(pointer) - 1;
        auto& budget = *static_cast<JxlBudget*>(opaque);
        const auto bytes = block->bytes;
        std::free(block);
        budget.remaining += bytes;
    }
    JxlMemoryManager manager{this, allocate, release};
};

// A runner invocation owns its workers until all groups have joined. Each
// worker has its own libjxl scratch index, including the calling thread.
struct GroupRun {
    void* decoder;
    JxlParallelRunFunction decode;
    const std::atomic<std::uint64_t>& latest;
    std::uint64_t generation;
    std::atomic<std::uint64_t> next;
    std::uint32_t end;
    std::atomic<unsigned> worker{};
    std::atomic<bool> failed{};

    static void CALLBACK run(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept {
        auto& job = *static_cast<GroupRun*>(context);
        const auto id = job.worker.fetch_add(1);
        try {
            while (!job.failed && job.latest.load(std::memory_order_relaxed) == job.generation) {
                const auto group = job.next.fetch_add(1);
                if (group >= job.end) return;
                job.decode(job.decoder, static_cast<std::uint32_t>(group), id);
            }
        } catch (...) {
            job.failed = true;
        }
    }
};

struct JxlGroups {
    const std::atomic<std::uint64_t>& latest;
    std::uint64_t generation;
    unsigned limit = std::clamp(std::thread::hardware_concurrency(), 1u, 12u);

    static int dispatch(void* opaque, void* decoder, JxlParallelRunInit init, JxlParallelRunFunction decode,
                        std::uint32_t first, std::uint32_t end) {
        const auto& groups = *static_cast<JxlGroups*>(opaque);
        if (end < first || groups.latest.load() != groups.generation) return JXL_PARALLEL_RET_RUNNER_ERROR;
        const auto count = std::clamp(end - first, 1u, groups.limit);
        if (const int status = init(decoder, count)) return status;
        GroupRun job{decoder, decode, groups.latest, groups.generation, first, end};
        auto work = count > 1 ? CreateThreadpoolWork(GroupRun::run, &job, nullptr) : nullptr;
        if (work) for (unsigned i = 1; i < count; ++i) SubmitThreadpoolWork(work);
        GroupRun::run(nullptr, &job, nullptr);
        if (work) {
            WaitForThreadpoolWorkCallbacks(work, FALSE);
            CloseThreadpoolWork(work);
        }
        return job.failed || groups.latest.load() != groups.generation ? JXL_PARALLEL_RET_RUNNER_ERROR : 0;
    }
};

class JxlStream {
public:
    JxlStream(const DecodeRequest& request, int events, const JxlMemoryManager* manager = nullptr)
        : decoder_(JxlDecoderCreate(manager), JxlDecoderDestroy), file_(request.path, std::ios::binary) {
        valid_ = decoder_ && file_ && JxlDecoderSubscribeEvents(get(), events) == JXL_DEC_SUCCESS &&
            JxlDecoderSetKeepOrientation(get(), request.autoExif ? JXL_FALSE : JXL_TRUE) == JXL_DEC_SUCCESS &&
            JxlDecoderSetUnpremultiplyAlpha(get(), JXL_TRUE) == JXL_DEC_SUCCESS;
    }

    JxlDecoder* get() const { return decoder_.get(); }

    // Supplying all sections together lets the decoder finish every pass
    // of a tile while its coefficients are still in worker-local storage.
    bool feedStill(size_t bytes, JxlGroups& groups) {
        if (!valid_ || !bytes || bytes > extendedFileLimit ||
            JxlDecoderSetParallelRunner(get(), JxlGroups::dispatch, &groups) != JXL_DEC_SUCCESS) return false;
        still_ = std::make_unique_for_overwrite<std::uint8_t[]>(bytes);
        if (!file_.read(reinterpret_cast<char*>(still_.get()), static_cast<std::streamsize>(bytes)) ||
            JxlDecoderSetInput(get(), still_.get(), bytes) != JXL_DEC_SUCCESS) return false;
        JxlDecoderCloseInput(get());
        eof_ = true;
        return true;
    }
    JxlDecoderStatus process(const auto& cancelled) {
        while (valid_ && !cancelled()) {
            const auto status = JxlDecoderProcessInput(get());
            if (status != JXL_DEC_NEED_MORE_INPUT) return status;
            if (eof_ || cancelled()) break;
            const size_t tail = JxlDecoderReleaseInput(get());
            if (tail > available_ || tail >= input_.size()) break;
            std::memmove(input_.data(), input_.data() + available_ - tail, tail);
            file_.read(reinterpret_cast<char*>(input_.data() + tail), static_cast<std::streamsize>(input_.size() - tail));
            available_ = tail + static_cast<size_t>(file_.gcount());
            if (file_.bad() || JxlDecoderSetInput(get(), input_.data(), available_) != JXL_DEC_SUCCESS) break;
            if ((eof_ = file_.eof())) JxlDecoderCloseInput(get());
        }
        valid_ = false;
        return JXL_DEC_ERROR;
    }

private:
    std::unique_ptr<std::uint8_t[]> still_;
    std::unique_ptr<JxlDecoder, decltype(&JxlDecoderDestroy)> decoder_;
    std::ifstream file_;
    std::array<std::uint8_t, 128 * 1024> input_{};
    size_t available_{};
    bool valid_{}, eof_{};
};

// Stripes can arrive out of raster order. Each source pixel belongs to
// exactly one destination bin. No full-size RGBA canvas is retained.
struct JxlOutput {
    struct Sum { std::uint32_t r{}, g{}, b{}, a{}; };
    struct RgbSum { std::uint16_t r{}, g{}, b{}; };
    unsigned width{}, height{}, w{}, h{};
    std::vector<Sum> sums;
    std::vector<RgbSum> opaque;
    std::vector<unsigned> ends;
    // Different group edges can contribute to the same reduced pixel.
    std::array<std::mutex, 64> stripes;
    std::atomic<std::uint64_t> received{};
    std::atomic<bool> invalid{};

    // Reduce kernel calls by assembling a few contiguous rows per write.
    // Out-of-order callbacks can populate several bands concurrently.
    static constexpr size_t bandHeight = 8;
    struct Band {
        std::unique_ptr<std::uint8_t[]> data;
        unsigned count{};
    };
    HANDLE file{};
    std::vector<Band> bands;
    // Recycle completed bands instead of allocating an entire image's
    // worth of short-lived heap blocks. Only band boundaries touch the pool.
    std::mutex poolLock;
    std::vector<std::unique_ptr<std::uint8_t[]>> spare;
    size_t allocated{};
    std::atomic<bool> writeFailed{};

    bool store(size_t x, size_t y, size_t count, const void* rgba) {
        const size_t index = y / bandHeight;
        const size_t top = index * bandHeight;
        const size_t pixels = std::min(bandHeight, height - top) * width;
        std::unique_lock lock(stripes[index % stripes.size()]);
        auto& band = bands[index];
        if (count > pixels - band.count) return false;
        if (!band.count && count != pixels) {
            const size_t budget = (w ? 24ull : 48ull) << 20;
            const size_t bytes = width * 4 * bandHeight;
            std::lock_guard pool(poolLock);
            if (!spare.empty()) {
                band.data = std::move(spare.back());
                spare.pop_back();
            } else if (allocated < budget / bytes) {
                band.data.reset(new (std::nothrow) std::uint8_t[bytes]);
                if (band.data) ++allocated;
            }
            // Never issue a flood of small writes for an optional cache.
            if (w && !band.data) return false;
        }
        band.count += static_cast<unsigned>(count);
        std::unique_ptr<std::uint8_t[]> completed;
        if (band.data) {
            std::memcpy(band.data.get() + ((y - top) * width + x) * 4, rgba, count * 4);
            if (band.count < pixels) return true;
            completed = std::move(band.data);
            rgba = completed.get();
            y = top;
            x = 0;
            count = pixels;
        }
        // No other callback can add to a completed band. Do not block a
        // preview accumulator sharing this stripe on filesystem latency.
        lock.unlock();
        OVERLAPPED offset{};
        offset.Offset = static_cast<DWORD>((y * width + x) * 4);
        DWORD written{};
        const auto bytes = static_cast<DWORD>(count * 4);
        const bool ok = WriteFile(file, rgba, bytes, &written, &offset) && written == bytes;
        if (completed) {
            std::lock_guard pool(poolLock);
            spare.push_back(std::move(completed));
        }
        return ok;
    }

    bool stored() const {
        if (writeFailed || spare.size() != allocated) return false;
        for (size_t i = 0; i < bands.size(); ++i)
            if (bands[i].count != std::min(bandHeight, height - i * bandHeight) * width) return false;
        return true;
    }

    void prepareBands() {
        bands.resize((height + bandHeight - 1) / bandHeight);
        // No allocation may throw across the libjxl output callback.
        spare.reserve(std::min(bands.size(), size_t{48 << 20} / (width * 4 * bandHeight)));
    }

    bool init(const JxlBasicInfo& info, const DecodeRequest& request, const NativeRows* rows) {
        width = info.xsize;
        height = info.ysize;
        if (file) {
            prepareBands();
            return true;
        }
        std::tie(w, h) = previewSize(width, height, request.maxWidth, request.maxHeight);
        const auto maxSamples = std::uint64_t{(width + w - 1) / w} * ((height + h - 1) / h);
        if (maxSamples > UINT32_MAX / (255 * 255)) return false;
        if (!info.alpha_bits && maxSamples <= UINT16_MAX / 255) {
            // Alpha is constant. Each 16-bit channel holds the exact sum of
            // up to 257 samples. The saved space pays for the write buffers.
            opaque.resize(size_t{w} * h);
            ends.resize(w);
            for (size_t i = 0; i < w; ++i) ends[i] = static_cast<unsigned>(((i + 1) * width + w - 1) / w);
            if (rows && request.retainJxlRows) {
                try {
                    prepareBands();
                    file = beginJxlCache(*rows);
                } catch (const std::bad_alloc&) {
                    // The full-resolution rows are optional during preview.
                }
            }
        } else {
            sums.resize(size_t{w} * h);
        }
        return true;
    }

    static void write(void* context, size_t x, size_t y, size_t count, const void* rgba) {
        auto& p = *static_cast<JxlOutput*>(context);
        if (!rgba || y >= p.height || x > p.width || count > p.width - x) {
            p.invalid = true;
            return;
        }
        p.received.fetch_add(count, std::memory_order_relaxed);
        if (p.file && !p.writeFailed && count && !p.store(x, y, count, rgba)) p.writeFailed = true;
        if (!p.w) return;
        const size_t dy = y * p.h / p.height;
        std::lock_guard lock(p.stripes[dy % p.stripes.size()]);
        const auto* src = static_cast<const std::uint8_t*>(rgba);
        if (!p.opaque.empty()) {
            auto* row = p.opaque.data() + dy * p.w;
            const size_t last = x + count;
            for (size_t dx = x * p.w / p.width; x < last; ++dx) {
                const auto stop = std::min<size_t>(last, p.ends[dx]);
                unsigned r{}, g{}, b{};
                for (; x < stop; ++x, src += 4) {
                    r += src[0];
                    g += src[1];
                    b += src[2];
                }
                row[dx].r += static_cast<std::uint16_t>(r);
                row[dx].g += static_cast<std::uint16_t>(g);
                row[dx].b += static_cast<std::uint16_t>(b);
            }
            return;
        }
        auto* row = p.sums.data() + dy * p.w;
        for (size_t i = 0; i < count; ++i, src += 4) {
            auto& sum = row[(x + i) * p.w / p.width];
            sum.r += src[0] * src[3];
            sum.g += src[1] * src[3];
            sum.b += src[2] * src[3];
            sum.a += src[3];
        }
    }

    bool finish(const DecodeRequest& request, Image& image, std::span<const std::uint8_t> profile) {
        if (invalid || received != std::uint64_t{width} * height) return false;
        if (!w) return stored();
        const auto edge = [](size_t i, unsigned source, unsigned target) { return (i * source + target - 1) / target; };
        std::vector<std::uint8_t> rgba(size_t{w} * h * 4);
        for (unsigned y = 0; y < h; ++y) {
            const auto dy = edge(y + 1, height, h) - edge(y, height, h);
            for (unsigned x = 0; x < w; ++x) {
                const auto n = dy * (edge(x + 1, width, w) - edge(x, width, w));
                const auto pos = size_t{y} * w + x;
                auto* dst = rgba.data() + 4 * pos;
                if (!opaque.empty()) {
                    const auto& s = opaque[pos];
                    dst[0] = static_cast<std::uint8_t>((s.r + n / 2) / n);
                    dst[1] = static_cast<std::uint8_t>((s.g + n / 2) / n);
                    dst[2] = static_cast<std::uint8_t>((s.b + n / 2) / n);
                    dst[3] = 255;
                    continue;
                }
                const auto& s = sums[pos];
                if (!s.a) continue;
                const auto straight = [&](size_t channel) { return static_cast<std::uint8_t>((channel + s.a / 2) / s.a); };
                dst[0] = straight(s.r);
                dst[1] = straight(s.g);
                dst[2] = straight(s.b);
                dst[3] = static_cast<std::uint8_t>((s.a + n / 2) / n);
            }
        }
        std::vector<Sum>().swap(sums);
        std::vector<RgbSum>().swap(opaque);
        if (!copyExternalPixels({rgba.data(), w, h, w * 4, GUID_WICPixelFormat32bppRGBA, profile}, request, image))
            return false;
        image.width = width;
        image.height = height;
        image.scaledOnly = !image.nativeRows;
        if (image.nativeRows) image.regionDecoder = RegionDecoder::Rows;
        image.backend = L"libjxl (streamed preview)";
        return true;
    }
};

// The ordinary decoder stops at BASIC_INFO. Reopen only the exceptional
// large still, with a bounded decoder and a parallel group runner.
bool readLargeJxl(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest,
                  JxlBasicInfo expected, Image& image, HANDLE file = nullptr,
                  std::vector<std::uint8_t>* nativeProfile = nullptr) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    constexpr std::uint64_t maxPixels = 256'000'000;
    if (!expected.xsize || !expected.ysize || expected.have_animation ||
        std::uint64_t{expected.xsize} * expected.ysize > maxPixels) return false;
    if (request.speculative || !image.fileBytes || image.fileBytes > extendedFileLimit) return false;
    const auto lock = lockLargeDecode(cancelled);
    MEMORYSTATUSEX memory{sizeof(memory)};
    if (!lock || cancelled() || !GlobalMemoryStatusEx(&memory)) return false;
    const auto available = std::min({1152ull << 20, memory.ullAvailPhys * 2 / 3, memory.ullAvailPageFile / 2});
    if (available <= image.fileBytes + 5 * previewByteLimit) return false;
    JxlBudget budget{available - image.fileBytes - 5 * previewByteLimit};
    JxlGroups groups{latest, request.generation};
    // Do not allocate worker scratch for processors outside the process mask.
    // The lazy full-size pass leaves one core for input and includes the caller.
    DWORD_PTR affinity{}, system{};
    if (GetProcessAffinityMask(GetCurrentProcess(), &affinity, &system) && affinity)
        groups.limit = std::min(groups.limit, static_cast<unsigned>(std::popcount(affinity)));
    if (file) groups.limit = std::clamp(groups.limit - 1, 1u, 3u);
    JxlOutput preview;
    preview.file = file;
    JxlStream stream(request, JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FULL_IMAGE, &budget.manager);
    if (!stream.feedStill(image.fileBytes, groups)) return false;
    auto* decoder = stream.get();
    std::vector<std::uint8_t> profile;
    const JxlPixelFormat format{4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    while (!cancelled()) {
        switch (stream.process(cancelled)) {
        case JXL_DEC_BASIC_INFO: {
            JxlBasicInfo info{};
            if (JxlDecoderGetBasicInfo(decoder, &info) != JXL_DEC_SUCCESS || info.have_animation ||
                info.xsize != expected.xsize || info.ysize != expected.ysize ||
                !preview.init(info, request, image.nativeRows.get())) return false;
            expected = info;
            image.alpha = info.alpha_bits != 0;
            break;
        }
        case JXL_DEC_COLOR_ENCODING: {
            JxlColorEncoding target{.color_space = expected.num_color_channels == 1 ? JXL_COLOR_SPACE_GRAY : JXL_COLOR_SPACE_RGB,
                .white_point = JXL_WHITE_POINT_D65, .primaries = JXL_PRIMARIES_SRGB,
                .transfer_function = JXL_TRANSFER_FUNCTION_SRGB, .rendering_intent = JXL_RENDERING_INTENT_RELATIVE};
            if (!expected.uses_original_profile && JxlDecoderSetPreferredColorProfile(decoder, &target) != JXL_DEC_SUCCESS)
                return false;
            size_t size{};
            if (request.embeddedIcc && expected.num_color_channels != 1 &&
                JxlDecoderGetICCProfileSize(decoder, JXL_COLOR_PROFILE_TARGET_DATA, &size) == JXL_DEC_SUCCESS && size) {
                if (size > (4u << 20)) return false;
                profile.resize(size);
                if (JxlDecoderGetColorAsICCProfile(decoder, JXL_COLOR_PROFILE_TARGET_DATA, profile.data(), size) != JXL_DEC_SUCCESS)
                    return false;
            }
            break;
        }
        case JXL_DEC_NEED_IMAGE_OUT_BUFFER:
            if (JxlDecoderSetImageOutCallback(decoder, &format, JxlOutput::write, &preview) != JXL_DEC_SUCCESS)
                return false;
            break;
        case JXL_DEC_FULL_IMAGE:
            if (cancelled() || !preview.finish(request, image, profile)) return false;
            if (!file && preview.file) {
                if (!expected.uses_original_profile) profile.clear();
                finishJxlCache(*image.nativeRows, preview.stored(), std::move(profile));
            }
            if (nativeProfile && expected.uses_original_profile) *nativeProfile = std::move(profile);
            return !cancelled();
        default: return false;
        }
    }
    return false;
}

std::atomic<unsigned> timelineScans{};

JxlTimeline readTimeline(const DecodeRequest& request, const std::optional<FileRevision>& revision,
                         const auto& cancelled) {
    ++timelineScans;
    JxlStream stream(request, JXL_DEC_BASIC_INFO | JXL_DEC_FRAME);
    JxlTimeline result{.autoExif = request.autoExif, .revision = revision};
    while (!cancelled()) {
        switch (stream.process(cancelled)) {
        case JXL_DEC_BASIC_INFO: {
            JxlBasicInfo info{};
            if (JxlDecoderGetBasicInfo(stream.get(), &info) != JXL_DEC_SUCCESS || !info.have_animation ||
                !info.xsize || !info.ysize || static_cast<std::uint64_t>(info.xsize) * info.ysize > animationPixelLimit)
                return {};
            result.width = info.xsize;
            result.height = info.ysize;
            break;
        }
        case JXL_DEC_FRAME:
            if (++result.frames > 65536) return {};
            break;
        case JXL_DEC_SUCCESS: return result;
        default: return {};
        }
    }
    return {};
}

class JxlFrames {
public:
    explicit JxlFrames(const DecodeRequest& request)
        : stream_(request, JXL_DEC_BASIC_INFO | JXL_DEC_COLOR_ENCODING | JXL_DEC_FRAME | JXL_DEC_FULL_IMAGE) {}
    bool read(const DecodeRequest& request, const auto& cancelled, Image& image, bool copyPixels = true,
              std::optional<PixelAlpha> full = {});
    const JxlBasicInfo& info() const { return info_; }
    bool storeRows(HANDLE file, const auto& cancelled, std::vector<std::uint8_t>* profile) {
        if (info_.have_animation || pixels_.size() != std::uint64_t{info_.xsize} * info_.ysize * 4) return false;
        constexpr size_t batch = 4u << 20;
        for (size_t offset = 0; offset < pixels_.size(); offset += batch) {
            const auto bytes = static_cast<DWORD>(std::min(batch, pixels_.size() - offset));
            DWORD written{};
            if (cancelled() || !WriteFile(file, pixels_.data() + offset, bytes, &written, nullptr) || written != bytes)
                return false;
        }
        if (profile) *profile = std::move(icc_);
        return true;
    }

    unsigned delayMs() const {
        if (!info_.animation.tps_numerator) return 100;
        return static_cast<unsigned>(std::clamp(std::round(
            1000.0 * duration_ * info_.animation.tps_denominator / info_.animation.tps_numerator), 1.0, 600000.0));
    }

private:
    JxlStream stream_;
    JxlBasicInfo info_{};
    unsigned duration_{};
    JxlPixelFormat rgba_{4, JXL_TYPE_UINT8, JXL_NATIVE_ENDIAN, 0};
    std::vector<std::uint8_t> pixels_, icc_;
    std::vector<std::uint16_t> highPrecision_;
    std::unique_ptr<SdrColorTransform> color_;
};

bool JxlFrames::read(const DecodeRequest& request, const auto& cancelled, Image& image, bool copyPixels,
                     std::optional<PixelAlpha> full) {
    auto* jxl = stream_.get();
    auto& info = info_;
    auto& rgba = rgba_;
    auto& pixels = pixels_;
    auto& icc = icc_;
    auto& highPrecision = highPrecision_;
    auto& color = color_;
    while (!cancelled()) {
        switch (stream_.process(cancelled)) {
        case JXL_DEC_BASIC_INFO:
            if (JxlDecoderGetBasicInfo(jxl, &info) != JXL_DEC_SUCCESS ||
                !info.xsize || !info.ysize || (full && info.have_animation) ||
                std::uint64_t{info.xsize} * info.ysize > (full ? fullPictureByteLimit / 4 : extendedPixelLimit)) return false;
            break;
        case JXL_DEC_FRAME: {
            JxlFrameHeader frame{};
            if (JxlDecoderGetFrameHeader(jxl, &frame) != JXL_DEC_SUCCESS) return false;
            duration_ = frame.duration;
            break;
        }
        case JXL_DEC_COLOR_ENCODING: {
            const JxlColorEncoding srgb{
                .color_space = info.num_color_channels == 1 ? JXL_COLOR_SPACE_GRAY : JXL_COLOR_SPACE_RGB,
                .white_point = JXL_WHITE_POINT_D65,
                .primaries = JXL_PRIMARIES_SRGB,
                .transfer_function = JXL_TRANSFER_FUNCTION_SRGB,
                .rendering_intent = JXL_RENDERING_INTENT_RELATIVE,
            };
            JxlColorEncoding original{};
            if (request.embeddedIcc &&
                JxlDecoderGetColorAsEncodedProfile(jxl, JXL_COLOR_PROFILE_TARGET_ORIGINAL, &original) == JXL_DEC_SUCCESS &&
                original.white_point == JXL_WHITE_POINT_D65 &&
                (original.transfer_function == JXL_TRANSFER_FUNCTION_PQ ||
                 original.transfer_function == JXL_TRANSFER_FUNCTION_HLG ||
                 (request.advancedColor && (original.primaries == JXL_PRIMARIES_P3 ||
                                            original.primaries == JXL_PRIMARIES_2100))) &&
                (info.uses_original_profile || JxlDecoderSetPreferredColorProfile(jxl, &original) == JXL_DEC_SUCCESS)) {
                JxlColorEncoding data{};
                // Preferred output is a request. Verify the actual encoded samples before interpreting them.
                if (JxlDecoderGetColorAsEncodedProfile(jxl, JXL_COLOR_PROFILE_TARGET_DATA, &data) == JXL_DEC_SUCCESS &&
                    data.white_point == JXL_WHITE_POINT_D65 && data.color_space == original.color_space &&
                    (data.color_space == JXL_COLOR_SPACE_GRAY ||
                     (data.color_space == JXL_COLOR_SPACE_RGB && data.primaries == original.primaries)) &&
                    data.transfer_function == original.transfer_function) {
                    const auto primaries = data.color_space == JXL_COLOR_SPACE_GRAY ? 1 :
                        data.primaries == JXL_PRIMARIES_P3 ? 12 : static_cast<unsigned>(data.primaries);
                    color = std::make_unique<SdrColorTransform>();
                    if (!color->configure(primaries, data.transfer_function)) color.reset();
                }
            }
            if (color) {
                rgba.data_type = JXL_TYPE_UINT16;
                break;
            }
            // Partial animation frames must blend in their original color space.
            // Convert the composited canvas using its actual data profile below.
            if (!info.have_animation && !info.uses_original_profile) JxlDecoderSetPreferredColorProfile(jxl, &srgb);
            size_t size{};
            if (JxlDecoderGetICCProfileSize(jxl, JXL_COLOR_PROFILE_TARGET_DATA, &size) == JXL_DEC_SUCCESS &&
                size && size <= 4 * 1024 * 1024 && info.num_color_channels != 1) {
                icc.resize(size);
                if (JxlDecoderGetColorAsICCProfile(jxl, JXL_COLOR_PROFILE_TARGET_DATA, icc.data(), size) != JXL_DEC_SUCCESS)
                    icc.clear();
            }
            break;
        }
        case JXL_DEC_NEED_IMAGE_OUT_BUFFER: {
            size_t bytes{};
            if (JxlDecoderImageOutBufferSize(jxl, &rgba, &bytes) != JXL_DEC_SUCCESS ||
                bytes != static_cast<std::uint64_t>(info.xsize) * info.ysize * (color ? 8 : 4)) return false;
            void* output{};
            if (color) {
                const auto maxBytes = 384u << 20;
                if (bytes > maxBytes) return false;
                highPrecision.resize(bytes / 2);
                output = highPrecision.data();
            } else {
                pixels.resize(bytes);
                output = pixels.data();
            }
            if (JxlDecoderSetImageOutBuffer(jxl, &rgba, output, bytes) != JXL_DEC_SUCCESS) return false;
            break;
        }
        case JXL_DEC_FULL_IMAGE: {
            if (cancelled()) return false;
            if (!copyPixels) return true;
            std::shared_ptr<const LinearPixels> linear;
            if (color && !highPrecision.empty()) {
                // The fixed CICP conversion assumes integer code values and the BT.2100 reference peaks.
                const bool standardHdr = !info.have_animation && !info.exponent_bits_per_sample &&
                    ((color->hdrTransfer() == 16 && info.intensity_target == 10000) ||
                     (color->hdrTransfer() == 18 && info.intensity_target == 1000));
                image.hdrScaleUnknown = color->hdr() && !standardHdr;
                if (!full) linear = makeLinearPreview(info.xsize, info.ysize, 1, request, color->hdr(),
                    [&](unsigned x, unsigned y) {
                        const auto* p = highPrecision.data() + (static_cast<size_t>(y) * info.xsize + x) * 4;
                        return nativeCicp(*color, p[0], p[1], p[2], p[3], 65535);
                    }, false, standardHdr ? color->hdrTransfer() : 0);
                pixels.resize(highPrecision.size());
                for (size_t i = 0; i < pixels.size(); i += 4) {
                    if (!(i & 0xffff) && cancelled()) return false;
                    color->pixel(highPrecision[i], highPrecision[i + 1], highPrecision[i + 2], 65535, pixels.data() + i);
                    pixels[i + 3] = static_cast<std::uint8_t>((highPrecision[i + 3] + 128) / 257);
                }
                if (!info.have_animation) std::vector<std::uint16_t>().swap(highPrecision);
            }
            if (pixels.empty()) return false;
            image.alpha = info.alpha_bits != 0;
            image.backend = L"libjxl";
            if (!copyExternalPixels({pixels.data(), info.xsize, info.ysize, info.xsize * 4,
                                       GUID_WICPixelFormat32bppRGBA, icc}, request, image, full)) return false;
            if (linear) image.preview.linear = std::move(linear);
            image.toneMapped = color && color->hdr();
            image.colorManaged |= color != nullptr;
            return true;
        }
        default: return false;
        }
    }
    return false;
}

class JxlAnimation final : public AnimationDecoder {
public:
    JxlAnimation(DecodeRequest decode, const JxlTimeline& timeline)
        : request_(std::move(decode)), revision_(timeline.revision) {
        width = timeline.width;
        height = timeline.height;
        frameCount = timeline.frames;
    }

    bool setOutputSize(unsigned w, unsigned h) override {
        request_.maxWidth = w;
        request_.maxHeight = h;
        request_.exactPreviewSize = true;
        frames_.reset();
        index_ = 0;
        return w && h && w <= width && h <= height;
    }

    AnimationFrame next(bool copyPixels) override {
        return decodeAt(index_, copyPixels, {});
    }

    AnimationFrame decodeAt(unsigned, bool copyPixels, const std::function<bool()>& stop) override {
        const auto cancelled = [&] { return stop && stop(); };
        if (cancelled()) return {};
        if (!frames_ || index_ == frameCount) {
            if (revision_ && fileRevision(request_.path) != revision_) return {};
            frames_ = std::make_unique<JxlFrames>(request_);
            index_ = 0;
        }
        Image image;
        if (!frames_->read(request_, cancelled, image, copyPixels) || cancelled()) return {};
        ++index_;
        return {std::move(image.preview), frames_->delayMs(), image.alpha, image.colorManaged,
                0, image.hasEmbeddedIcc, image.toneMapped};
    }

private:
    DecodeRequest request_;
    std::optional<FileRevision> revision_;
    std::unique_ptr<JxlFrames> frames_;
    unsigned index_{};
};
} // namespace

unsigned jxlTimelineScans() { return timelineScans.load(); }

bool storeJxlRows(const RegionRequest& region, const std::atomic<std::uint64_t>& latest,
                  bool autoExif, HANDLE file, std::vector<std::uint8_t>& profile) {
    if (!prepareExtendedCodecs()) return false;
    DecodeRequest request{region.path};
    request.autoExif = autoExif;
    request.embeddedIcc = region.embeddedIcc;
    request.generation = region.generation;
    Image image;
    image.fileBytes = region.fileBytes;
    // Ordinary modular images can require more decoder scratch than a large
    // VarDCT still. Use the same bounded canvas as preview, without a WIC copy.
    if (std::uint64_t{region.width} * region.height <= extendedPixelLimit) {
        const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != region.generation; };
        auto frames = std::make_unique<JxlFrames>(request);
        return frames->read(request, cancelled, image, false) && frames->info().xsize == region.width &&
               frames->info().ysize == region.height &&
               frames->storeRows(file, cancelled, request.embeddedIcc ? &profile : nullptr);
    }
    JxlBasicInfo expected{};
    expected.xsize = region.width;
    expected.ysize = region.height;
    return readLargeJxl(request, latest, expected, image, file, &profile);
}

PixelBuffer readJxlPicture(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, PixelAlpha alpha) {
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    const auto revision = fileRevision(request.path);
    if (!revision || !revision->bytes || revision->bytes > extendedFileLimit || cancelled() || !prepareExtendedCodecs())
        return {};
    Image image;
    auto frames = std::make_unique<JxlFrames>(request);
    if (!frames->read(request, cancelled, image, true, alpha) || cancelled() || fileRevision(request.path) != revision)
        return {};
    return std::move(image.preview);
}

bool readJxlPreview(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest, DecodeResult& result) {
    auto& image = result.image;
    if (image.fileBytes > extendedFileLimit) result.error = L"此 JPEG XL 文件超过读取大小上限。";
    if (!image.fileBytes || !result.error.empty()) return false;
    const auto cancelled = [&] { return latest.load(std::memory_order_relaxed) != request.generation; };
    const auto revision = request.archive ? std::nullopt : fileRevision(request.path);
    auto frames = std::make_unique<JxlFrames>(request);
    if (!frames->read(request, cancelled, image)) {
        const auto& info = frames->info();
        if (!cancelled() && static_cast<std::uint64_t>(info.xsize) * info.ysize > extendedPixelLimit) {
            const auto header = info;
            frames.reset();
            if (revision && !request.speculative)
                image.nativeRows = makeJxlRows(header.xsize, header.ysize, request.autoExif, *revision);
            if (readLargeJxl(request, latest, header, image) &&
                (!revision || fileRevision(request.path) == revision)) return true;
            image.nativeRows.reset();
            image.preview = {};
            if (!cancelled()) result.error = L"无法在内存预算内生成此 JPEG XL 图片的缩小预览。";
        }
        return false;
    }
    if (frames->info().have_animation && image.fileBytes <= animationFileLimit) {
        const unsigned delay = frames->delayMs();
        frames.reset();
        const auto timeline = readTimeline(request, revision, cancelled);
        if (cancelled() || (revision && fileRevision(request.path) != revision)) {
            image.preview = {};
            return false;
        }
        if (timeline.frames > 1) {
            image.animation = AnimationFormat::Jxl;
            image.animationFrames = timeline.frames;
            image.animationFirstDelay = delay;
            if (revision) image.jxlTimeline = std::make_shared<JxlTimeline>(timeline);
        }
    }
    return !cancelled();
}

std::unique_ptr<AnimationDecoder> openJxlAnimation(const AnimationRequest& request,
                                                   const std::function<bool()>& cancelled) {
    if (!request.fileBytes || request.fileBytes > animationFileLimit || !prepareExtendedCodecs()) return {};
    DecodeRequest decode{request.path, request.width, request.height};
    decode.autoExif = request.autoExif;
    decode.embeddedIcc = request.embeddedIcc;
    decode.advancedColor = request.advancedColor;
    const auto revision = fileRevision(request.path);
    if (request.jxlTimeline) {
        const auto& timeline = *request.jxlTimeline;
        if (timeline.autoExif != request.autoExif || timeline.revision != revision) return {};
        return std::make_unique<JxlAnimation>(std::move(decode), timeline);
    }
    const auto timeline = readTimeline(decode, revision, cancelled);
    if (timeline.frames < 2 || cancelled()) return {};
    return std::make_unique<JxlAnimation>(std::move(decode), timeline);
}

} // namespace ippview
