// At this point the four staging bytes contain inverted CMYK, Lab + padding,
// or replicated gray. Finish the conversion before reusing byte 3 for alpha.
bool photoshopColor(CompatiblePixels& image, unsigned mode, Bytes profile, const auto& cancelled) {
    const bool cmyk = mode == 4, lab = mode == 9;
#ifdef IPPVIEW_LCMS
    using Profile = std::unique_ptr<void, decltype(&cmsCloseProfile)>;
    Profile input(profile.empty() ? nullptr : cmsOpenProfileFromMem(profile.data(), static_cast<cmsUInt32Number>(profile.size())),
                  cmsCloseProfile);
    const auto space = cmyk ? cmsSigCmykData : lab ? cmsSigLabData : cmsSigGrayData;
    if (input && cmsGetColorSpace(input.get()) != space) input.reset();
    if (!input && lab) input.reset(cmsCreateLab4Profile(nullptr));
    if (input) {
        const Profile output(cmsCreate_sRGBProfile(), cmsCloseProfile);
        const auto format = cmyk ? TYPE_CMYK_8_REV : lab ? (TYPE_Lab_8 | EXTRA_SH(1)) : (TYPE_GRAY_8 | EXTRA_SH(3));
        const std::unique_ptr<void, decltype(&cmsDeleteTransform)> transform(
            output ? cmsCreateTransform(input.get(), format, output.get(), TYPE_BGR_8,
                                        INTENT_RELATIVE_COLORIMETRIC, 0) : nullptr, cmsDeleteTransform);
        if (transform) {
            std::vector<std::uint8_t> row(image.w * 3);
            for (unsigned y = 0; y < image.h; ++y) {
                if (cancelled()) return false;
                auto* p = image.bgra.data() + static_cast<size_t>(y) * image.w * 4;
                cmsDoTransform(transform.get(), p, row.data(), image.w);
                for (unsigned x = 0; x < image.w; ++x, p += 4) {
                    std::memcpy(p, row.data() + x * 3, 3);
                    p[3] = 255;
                }
            }
            image.managed = true;
            return true;
        }
    }
#else
    (void)profile;
#endif
    if (lab) return false;
    if (!cmyk) return true;
    for (unsigned y = 0; y < image.h; ++y) {
        if (cancelled()) return false;
        auto* p = image.bgra.data() + static_cast<size_t>(y) * image.w * 4;
        for (unsigned x = 0; x < image.w; ++x, p += 4) {
            const auto convert = [black = p[3]](unsigned ink) {
                return static_cast<std::uint8_t>((ink * black + 127) / 255);
            };
            const auto red = convert(p[0]);
            p[0] = convert(p[2]);
            p[1] = convert(p[1]);
            p[2] = red;
            p[3] = 255;
        }
    }
    return true;
}

void photoshopUndoPrediction(std::span<std::uint8_t> row, unsigned depth) {
    if (depth == 16) {
        unsigned previous = 0;
        for (size_t x = 0; x < row.size(); x += 2) {
            previous += (static_cast<unsigned>(row[x]) << 8) | row[x + 1];
            row[x] = static_cast<std::uint8_t>(previous >> 8);
            row[x + 1] = static_cast<std::uint8_t>(previous);
        }
    } else {
        for (size_t x = 1; x < row.size(); ++x)
            row[x] = static_cast<std::uint8_t>(row[x] + row[x - 1]);
    }
}

bool photoshop(PhotoshopDocument& doc, ImageRegion area, const DecodeRequest& request, CompatiblePixels& image,
               bool full, const auto& cancelled, std::optional<bool> knownMatte = {}) {
    Input in{doc.composite};
    const auto version = doc.info.version;
    const std::uint64_t channels = doc.info.channels;
    const unsigned w = doc.width, h = doc.height, depth = doc.info.bits, mode = doc.info.mode;
    const bool indexed = mode == 2, bitmap = mode == 0, gray = mode == 1, cmyk = mode == 4, lab = mode == 9;
    const unsigned baseChannels = cmyk ? 4 : (mode == 3 || lab) ? 3 : 1;
    if ((mode > 4 && !lab) ||
        (bitmap ? depth != 1 : indexed ? depth != 8 :
         (depth != 8 && depth != 16 && (depth != 32 || cmyk || lab))) ||
        channels < baseChannels || channels > 56) return false;

    const auto pixelLimit = depth == 32 ? 24'000'000ull : compatiblePixelLimit;
    // The encoded planes use document coordinates. Only materialize the requested
    // rectangle, even when the complete PSB exceeds the full-frame pixel budget.
    const bool sample = static_cast<std::uint64_t>(area.width) * area.height > pixelLimit;
    unsigned width = area.width, height = area.height;
    if (sample) {
        if (full || !request.maxWidth || !request.maxHeight) return false;
        const auto size = request.exactPreviewSize ? std::pair{request.maxWidth, request.maxHeight} :
                          previewSize(area.width, area.height, request.maxWidth, request.maxHeight);
        width = size.first;
        height = size.second;
        const auto limit = request.exactPreviewSize ? nativeRegionByteLimit : previewByteLimit;
        if (width > area.width || height > area.height || static_cast<std::uint64_t>(width) * height > limit / 4)
            return false;
    }
    const auto palette = doc.palette;
    if (indexed && palette.size() < 768) return false;
    const auto transparentIndex = indexed && doc.transparency.size() == 2 ? Input{doc.transparency}.be(2) : 256;
    const bool mergedAlpha = channels > baseChannels && doc.mergedAlpha;
    // Photoshop mattes merged RGB against white. Some writers instead store
    // straight RGB. A sample below the white contribution rules out a matte.
    bool whiteMatte = knownMatte.value_or(mergedAlpha && mode == 3 && depth != 32);
    bool partial = false;
    const auto compression = doc.info.compression;
    if (!in.valid || compression > 3 || (compression == 3 && bitmap) || cancelled()) return false;
    const bool rle = compression == 1, zip = compression >= 2;
    const unsigned rowSize = bitmap ? (w + 7) / 8 : w * (depth / 8);
    const unsigned countSize = version == 1 ? 2 : 4;
    Input lengths{rle ? in.take(channels * h * countSize) : Bytes{}};
    // Raw rows are views. PackBits is seekable, ZIP must inflate every plane.
    // Bound work independently of file size and of the preview allocation.
    constexpr std::uint64_t workLimit = 2ull << 30;
    const auto rawSize = channels * h * rowSize;
    if (!in.valid || (!compression && rawSize > in.rest.size()) ||
        (rle && (channels * h * 2 > in.rest.size() ||
                 static_cast<std::uint64_t>(height) * rowSize * (baseChannels + mergedAlpha) > workLimit)) ||
        (zip && (rawSize > workLimit || in.rest.empty() || in.rest.size() > workLimit))) return false;
#ifdef IPPVIEW_STREAM_CODECS
    PhotoshopZip compressed;
    if (zip && !compressed.open(in.rest)) return false;
#else
    if (zip) return false;
#endif
    if (!image.resize(width, height)) return false;
    auto profile = doc.profile;
    image.hasEmbeddedIcc = !profile.empty();
    if (profile.size() > 4 * 1024 * 1024) profile = {};
    // Preserve the viewer's existing profiled CMYK path when all four bytes
    // are available for inks. Merged alpha needs conversion to BGRA here.
    const bool directCmyk = cmyk && !mergedAlpha && request.embeddedIcc && profile.size() >= 128 &&
                            text(profile.subspan(16, 4)) == "CMYK" && text(profile.subspan(36, 4)) == "acsp";
    if (directCmyk) image.format = GUID_WICPixelFormat32bppCMYK;
    if (depth != 32 && (mode == 3 || indexed || directCmyk) && !profile.empty())
        image.icc.assign(profile.begin(), profile.end());

    std::vector<std::uint8_t> expanded(compression ? rowSize : 0);
    std::vector<float> floating;
    if (depth == 32) floating.resize(static_cast<size_t>(width) * height * 4, 1);
    std::vector<unsigned> columns(sample ? width : 0);
    for (unsigned x = 0; x < columns.size(); ++x) columns[x] = area.x + sampleCenter(x, area.width, width);
    for (unsigned c = 0; c < channels; ++c) {
        const bool alphaChannel = c == baseChannels && mergedAlpha;
        unsigned dy = 0;
        for (unsigned y = 0; y < h; ++y) {
            if (cancelled()) return false;
            const auto encoded = zip ? Bytes{} : in.take(rle ? lengths.be(countSize) : rowSize);
            if (!in.valid || !lengths.valid || (rle && (encoded.size() < 2 || encoded.size() > 2 * rowSize + 4096)))
                return false;
#ifdef IPPVIEW_STREAM_CODECS
            if (zip && !compressed.row(expanded)) return false;
#endif
            if ((c >= baseChannels && !alphaChannel) || dy == height ||
                y != area.y + (sample ? sampleCenter(dy, area.height, height) : dy)) continue;
            if (rle && !unpackBits({encoded}, expanded)) return false;
            if (compression == 3) photoshopUndoPrediction(expanded, depth);
            const Bytes row = compression ? Bytes{expanded} : encoded;
            const auto start = static_cast<size_t>(dy++) * width;
            auto* out = image.bgra.data() + start * 4;
            for (unsigned dx = 0; dx < width; ++dx, out += 4) {
                const unsigned x = sample ? columns[dx] : area.x + dx;
                if (depth == 32) {
                    // ZIP prediction groups equal-significance bytes within each row.
                    unsigned bits = 0;
                    for (unsigned k = 0; k < 4; ++k)
                        bits = (bits << 8) | row[compression == 3 ? k * w + x : x * 4 + k];
                    const auto value = std::bit_cast<float>(bits);
                    auto* p = floating.data() + (start + dx) * 4;
                    if (alphaChannel) p[3] = value;
                    else if (gray) p[0] = p[1] = p[2] = value;
                    else p[c] = value;
                    continue;
                }
                const unsigned v = bitmap ? ((row[x / 8] & (128u >> (x % 8))) ? 0 : 255) :
                    depth == 16 ? scaleByte((row[x * 2] << 8) | row[x * 2 + 1], 65535) : row[x];
                const auto value = static_cast<std::uint8_t>(v);
                if (alphaChannel) {
                    if (whiteMatte && value != 255) {
                        partial |= value != 0;
                        if (!knownMatte) whiteMatte = std::min({out[0], out[1], out[2]}) >= 255 - value;
                    }
                    if (out[3]) out[3] = value;
                    image.alpha |= out[3] != 255;
                } else if (gray || bitmap) out[0] = out[1] = out[2] = value;
                else if (indexed) {
                    out[0] = palette[512 + v];
                    out[1] = palette[256 + v];
                    out[2] = palette[v];
                    if (v == transparentIndex) { out[3] = 0; image.alpha = true; }
                } else if (directCmyk) out[c] = static_cast<std::uint8_t>(255 - value);
                else if (cmyk || lab) out[c] = value;
                else out[2 - c] = value;
            }
        }
        if (c + 1 == baseChannels && ((cmyk && !directCmyk) || lab || (gray && depth != 32 && !profile.empty())) &&
            !photoshopColor(image, mode, request.embeddedIcc ? profile : Bytes{}, cancelled)) return false;
    }
#ifdef IPPVIEW_STREAM_CODECS
    if (zip && !compressed.finish()) return false;
#endif
    doc.info.whiteMatte = whiteMatte;
    if (whiteMatte && partial) {
        for (unsigned y = 0; y < height; ++y) {
            if (cancelled()) return false;
            auto* p = image.bgra.data() + static_cast<size_t>(y) * width * 4;
            for (unsigned x = 0; x < width; ++x, p += 4) {
                const unsigned alpha = p[3];
                if (!alpha || alpha == 255) continue;
                for (unsigned c = 0; c < 3; ++c) {
                    const auto color = std::max<unsigned>(p[c], 255 - alpha) - (255 - alpha);
                    p[c] = static_cast<std::uint8_t>((color * 255 + alpha / 2) / alpha);
                }
            }
        }
    }
    if (!floating.empty()) {
        const auto byte = [](float value) {
            return std::isfinite(value) ? static_cast<unsigned>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255)) : 0u;
        };
        for (unsigned y = 0; y < height; ++y) {
            if (cancelled()) return false;
            for (unsigned x = 0; x < width; ++x) {
                const auto i = static_cast<size_t>(y) * width + x;
                const auto* p = floating.data() + 4 * i;
                std::uint8_t rgb[3];
                SdrColorTransform::sceneLinear(p[0], p[1], p[2], rgb);
                image.put(i, rgb[0], rgb[1], rgb[2], byte(p[3]));
            }
        }
        // HDR samples are linear. Applying a nonlinear working profile here would double-encode them.
        if (profile.empty()) image.linear = makeLinearPreview(width, height, 1, request, true, [&](unsigned x, unsigned y) {
            const auto* p = floating.data() + (static_cast<size_t>(y) * width + x) * 4;
            constexpr float scale = 203.f / 80;
            return std::array{p[0] * scale, p[1] * scale, p[2] * scale, p[3]};
        });
        image.hdr = image.managed = true;
    }
    return !cancelled();
}
