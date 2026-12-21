#include "animation.h"
#include "bmff_box.h"
#include "extended_image.h"
#include "heif_sequence.h"
#include "heif_view.h"

#include <cstring>
#include <fstream>
#include <future>
#include <utility>

namespace ippview {
namespace {

heif_input::RangeSource fileRanges(const std::filesystem::path& path, std::uint64_t start, std::uint64_t size) {
    if (!size || size > INT64_MAX || start > INT64_MAX - size) return {};
    auto input = std::make_shared<std::ifstream>(path, std::ios::binary);
    if (!*input) return {};
    return {size, [input = std::move(input), start, size](auto offset, auto out) {
        if (offset > size || out.size() > size - offset) return false;
        if (out.empty()) return true;
        input->clear();
        return static_cast<bool>(input->seekg(static_cast<std::streamoff>(start + offset)).read(
            reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size())));
    }};
}

heif_input::RangeSource ranges(const AnimationRequest& request) {
    if (request.archiveData) {
        return {request.archiveData->size(), [bytes = request.archiveData](auto offset, auto out) {
            if (offset > bytes->size() || out.size() > bytes->size() - offset) return false;
            if (!out.empty())
                std::memcpy(out.data(), bytes->data() + static_cast<std::size_t>(offset), out.size());
            return true;
        }};
    }
    return fileRanges(request.path, 0, request.fileBytes);
}

// QuickTime uses a self-contained 'alis' reference and can terminate a
// visual sample entry with four zero bytes after its clean aperture.
// Normalize just those fields in the reader's view, never in the source.
struct MovieHeader {
    struct Field { std::uint64_t offset; std::uint32_t value; };
    std::vector<Field> fields{{8, bmff::type("msf1")}};
    unsigned budget = 4096;

    void inspect(const heif_input::RangeSource& file, bmff::Box parent) {
        using bmff::type;
        auto at = parent.payload;
        if (parent.type == type("dref") || parent.type == type("stsd")) at += 8;
        if (parent.type == type("hvc1") || parent.type == type("hev1")) at += 78;
        while (at < parent.end && budget) {
            --budget;
            const auto box = bmff::nextBox(file.read, at, parent.end);
            if (!box.end) return;
            std::array<std::uint8_t, 4> word{};
            // QuickTime composition offsets are signed even in version zero.
            // Expose those exact offsets as ISO BMFF ctts version one.
            if (parent.type == type("stbl") && box.type == type("ctts") && box.end - box.payload >= 8 &&
                file.read(box.payload, word) && !bmff::bigEndian(word)) {
                fields.push_back({box.payload, 1u << 24});
            } else if (parent.type == type("dref") && box.type == type("alis") && box.end - at == 12 &&
                file.read(box.payload, word) && bmff::bigEndian(word) == 1) {
                fields.push_back({at + 4, type("url ")});
            } else if ((parent.type == type("hvc1") || parent.type == type("hev1")) &&
                       box.type == type("clap") && box.end - at == 40 && parent.end - box.end == 4 &&
                       file.read(box.end, word) && !bmff::bigEndian(word)) {
                fields.push_back({at, 44});
            }
            const auto p = parent.type, t = box.type;
            if ((!p && t == type("moov")) || (p == type("moov") && t == type("trak")) ||
                (p == type("trak") && t == type("mdia")) || (p == type("mdia") && t == type("minf")) ||
                (p == type("minf") && (t == type("dinf") || t == type("stbl"))) ||
                (p == type("dinf") && t == type("dref")) || (p == type("stbl") && t == type("stsd")) ||
                (p == type("stsd") && (t == type("hvc1") || t == type("hev1")))) inspect(file, box);
            at = box.end;
        }
    }

    void apply(std::uint64_t at, std::span<std::uint8_t> out) const {
        for (const auto& [pos, value] : fields) {
            const auto end = std::min(at + out.size(), pos + 4);
            for (auto i = std::max(pos, at); i < end; ++i)
                out[i - at] = static_cast<std::uint8_t>(value >> (8 * (3 - (i - pos))));
        }
    }
};

std::uint64_t nativeDigest(const heif_sequence::Frame& frame, const std::function<bool()>& cancelled) {
    std::uint64_t digest = 14695981039346656037ull;
    const bool wide = frame.picture.bitDepth > 8;
    for (const auto& plane : *frame.planes) {
        for (unsigned y = 0; y < plane.height; ++y) {
            if (cancelled && cancelled()) throw hevc::Cancelled();
            for (const auto sample : std::span(plane.pixels).subspan(static_cast<std::size_t>(y) * plane.width, plane.width)) {
                digest = (digest ^ (sample & 255u)) * 1099511628211ull;
                if (wide) digest = (digest ^ (sample >> 8)) * 1099511628211ull;
            }
        }
    }
    return digest;
}

class IppStillAnimation final : public AnimationDecoder {
public:
    IppStillAnimation(heif_input::RangeSource source, const AnimationRequest& request,
        const std::function<bool()>& cancelled, bool motion = false)
        : sequence_(motion ? source : std::move(source), animationPixelLimit, cancelled),
          embeddedIcc_(request.embeddedIcc), advancedColor_(request.advancedColor),
          captureNativeDigest_(request.captureNativeDigest), motion_(motion) {
        width = sequence_.width();
        height = sequence_.height();
        frameCount = sequence_.frameCount();
        if (motion && std::uint64_t(width) * height > 2 * 1024 * 1024 && frameCount <= 4096)
            indexMotion(std::move(source), cancelled);
    }

    ~IppStillAnimation() override { stopping_ = true; }

    bool setOutputSize(unsigned w, unsigned h) override {
        if (!w || !h || w > width || h > height) return false;
        outputWidth_ = w;
        outputHeight_ = h;
        return true;
    }

    bool canSeek() const override { return !motion_; }
    const wchar_t* backend() const override { return ippStillSequenceBackend; }

    AnimationFrame next(bool copyPixels) override {
        return decodeAt(nextIndex_, copyPixels, {});
    }

    AnimationFrame decodeAt(unsigned index, bool copyPixels, const std::function<bool()>& cancelled) override try {
        if (motion_ && index != nextIndex_) return {};
        // A motion photo plays once, in order. Decode the next picture while
        // converting the current immutable planes. Only one task touches the
        // sequence at a time. The future joins before the sequence is destroyed.
        auto picture = takePicture(index, cancelled);
        const auto& frame = picture.frame;
        index = picture.index;
        AnimationFrame result;
        result.delayMs = frame.delayMs + picture.skippedMs;
#ifdef IPPVIEW_IPPSTILL_AV1
        result.alpha = bool(frame.alpha);
#else
        result.alpha = false;
#endif
        result.index = index;
        if (copyPixels) {
            auto view = heif_view::renderNativeSequence(frame, outputWidth_, outputHeight_, cancelled);
            result.hasEmbeddedIcc = !frame.description->icc.empty();
            result.toneMapped = view.toneMapped;
            if (!view.icc.empty() && embeddedIcc_) {
                DecodeRequest request{{}, outputWidth_, outputHeight_};
                request.exactPreviewSize = true;
                request.advancedColor = advancedColor_;
                Image image;
                if (!copyExternalPixels({view.bgra.data(), outputWidth_, outputHeight_, outputWidth_ * 4,
                                          GUID_WICPixelFormat32bppBGRA, view.icc}, request, image))
                    return {};
                result.pixels = std::move(image.preview);
                result.colorManaged = image.colorManaged;
            } else {
                result.pixels = {outputWidth_, outputHeight_, std::move(view.bgra)};
                result.colorManaged = view.icc.empty();
            }
        }
        if (captureNativeDigest_)
            result.sample = AnimationSample{frame.pts, frame.duration, sequence_.timescale(), nativeDigest(frame, cancelled)};
        if (cancelled && cancelled()) return {};
        nextIndex_ = index + 1 == frameCount ? 0 : index + 1;
        return result;
    } catch (const std::runtime_error&) {
        return {};
    }

private:
    using Clock = std::chrono::steady_clock;
    struct Picture {
        heif_sequence::Frame frame;
        unsigned index{}, skippedMs{};
    };

    // Large phone clips may be too expensive to decode in real time. Only
    // seek on the original track's sync samples and an unedited time base.
    struct Sync { unsigned index, ms; };

    void indexMotion(heif_input::RangeSource source, const std::function<bool()>& cancelled) {
        auto directory = heif_input::readSequenceDirectory({source.size, [&](auto at, auto out) {
            return !(cancelled && cancelled()) && source.read(at, out);
        }});
        if (directory.tracks.size() != 1) return;
        auto& track = directory.tracks.front();
        auto& samples = track.samples;
        if (samples.size() != frameCount || samples.empty() || !track.timescale ||
            (!track.edits.empty() && (track.edits.size() != 1 || track.edits.front().mediaTime != 0))) return;
        std::stable_sort(samples.begin(), samples.end(), [](const auto& a, const auto& b) { return a.pts < b.pts; });
        for (unsigned i = 0; i < frameCount; ++i) {
            if (!samples[i].sync) continue;
            const auto ticks = static_cast<std::uint64_t>(samples[i].pts) - samples.front().pts;
            if (ticks > 60ull * track.timescale) break;
            sync_.push_back({i, static_cast<unsigned>((ticks * 1000 + track.timescale / 2) / track.timescale)});
        }
    }

    Picture takePicture(unsigned index, const std::function<bool()>& cancelled) {
        if (!motion_) return {sequence_.frameAt(index, cancelled), index};
        waiting_ = true;
        auto picture = pending_.valid() ? pending_.get() : Picture{sequence_.frameAt(index, cancelled), index};
        if (!index) start_ = due_ = Clock::now();
        due_ += std::chrono::milliseconds(picture.skippedMs + picture.frame.delayMs);
        if (picture.index + 1 < frameCount && !(cancelled && cancelled())) {
            waiting_ = false;
            pending_ = std::async(std::launch::async, [this, next = picture.index + 1] {
                Picture result{{}, next};
                for (;;) {
                    if (!sync_.empty()) catchUp(result);
                    result.frame = sequence_.frameAt(result.index, [this] { return stopping_.load(); });
                    // Between sync points, keep decoding references even if
                    // colour conversion is behind the presentation clock.
                    const auto elapsed = result.skippedMs + result.frame.delayMs;
                    if (result.index + 1 == frameCount || waiting_ ||
                        due_ + std::chrono::milliseconds(elapsed) > Clock::now()) return result;
                    result.skippedMs = elapsed;
                    ++result.index;
                }
            });
        }
        return picture;
    }

    void catchUp(Picture& result) const {
        using namespace std::chrono;
        const auto elapsed = duration_cast<milliseconds>(Clock::now() - start_).count();
        const auto next = std::ranges::upper_bound(sync_, elapsed, {}, &Sync::ms);
        if (next == sync_.begin()) return;
        const auto& sync = *std::prev(next);
        if (sync.index <= result.index) return;
        const auto delta = start_ + milliseconds(sync.ms) - due_;
        if (delta <= milliseconds(result.skippedMs)) return;
        result.index = sync.index;
        result.skippedMs = static_cast<unsigned>(duration_cast<milliseconds>(delta).count());
    }

    heif_sequence::Sequence sequence_;
    bool embeddedIcc_{}, advancedColor_{}, captureNativeDigest_{};
    unsigned outputWidth_{}, outputHeight_{}, nextIndex_{};
    bool motion_{};
    std::vector<Sync> sync_;
    Clock::time_point start_{}, due_{};
    std::atomic<bool> stopping_{}, waiting_{};
    std::future<Picture> pending_;
};

} // namespace

std::unique_ptr<AnimationDecoder> openIppStillMotion(const std::filesystem::path& path,
    std::uint64_t start, std::uint64_t length, const std::function<bool()>& cancelled) try {
    if (length < 16 || length > animationFileLimit || (cancelled && cancelled())) return {};
    auto movie = fileRanges(path, start, length);
    if (!movie.read) return {};
    // The validated MP4 uses the same timed sample tables as an image sequence.
    // Present the sequence brand only to the reader, even on partial reads.
    MovieHeader header;
    std::array<std::uint8_t, 4> brand{};
    if (!movie.read(8, brand)) return {};
    if (bmff::bigEndian(brand) == bmff::type("qt  ")) header.inspect(movie, {0, length});
    movie.read = [read = std::move(movie.read), header = std::move(header)](std::uint64_t at, std::span<std::uint8_t> out) {
        if (!read(at, out)) return false;
        header.apply(at, out);
        return true;
    };
    return std::make_unique<IppStillAnimation>(std::move(movie), AnimationRequest{}, cancelled, true);
} catch (const std::runtime_error&) {
    return {};
}

std::unique_ptr<AnimationDecoder> openIppStillAnimation(const AnimationRequest& request,
    const std::function<bool()>& cancelled) try {
    if (!request.fileBytes || (cancelled && cancelled())) return {};
    auto source = ranges(request);
    if (!source.read) return {};
    return std::make_unique<IppStillAnimation>(std::move(source), request, cancelled);
} catch (const std::runtime_error&) {
    return {};
}

bool readIppStillAnimationPreview(const DecodeRequest& request, Image& image,
    const std::function<bool()>& cancelled) {
    AnimationRequest open;
    open.path = request.path;
    open.fileBytes = image.fileBytes;
    open.embeddedIcc = request.embeddedIcc;
    open.advancedColor = request.advancedColor;
    open.archiveData = image.archiveData;
    auto decoder = openIppStillAnimation(open, cancelled);
    if (!decoder || !decoder->frameCount ||
        !readAnimationPreview(*decoder, AnimationFormat::Heif, request, image, cancelled)) return false;
    if (decoder->frameCount == 1) image.regionDecoder = RegionDecoder::IppStill;
    return true;
}

} // namespace ippview
