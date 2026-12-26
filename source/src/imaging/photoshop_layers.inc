// PSD layer records and their channel data both run from the bottom of the stack up.
struct PsdBox {
    std::int64_t top{}, left{}, bottom{}, right{};

    bool operator==(const PsdBox&) const = default;

    static PsdBox read(Input& in) {
        const auto coord = [&] { return std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(in.be(4))); };
        return {coord(), coord(), coord(), coord()};
    }
    bool valid() const {
        return bottom >= top && right >= left && bottom - top <= 300000 && right - left <= 300000;
    }
    bool empty() const { return bottom <= top || right <= left; }
    size_t width() const { return static_cast<size_t>(right - left); }
    size_t pixels() const { return empty() ? 0 : width() * static_cast<size_t>(bottom - top); }
    PsdBox intersect(PsdBox other) const {
        return {std::max(top, other.top), std::max(left, other.left),
                std::min(bottom, other.bottom), std::min(right, other.right)};
    }
    void include(PsdBox other) {
        if (other.empty()) return;
        if (empty()) { *this = other; return; }
        *this = {std::min(top, other.top), std::min(left, other.left),
                 std::max(bottom, other.bottom), std::max(right, other.right)};
    }
    size_t index(std::int64_t x, std::int64_t y) const {
        return static_cast<size_t>(y - top) * width() + static_cast<size_t>(x - left);
    }
};

// All layer bounds, clipping and masks share one sampling grid. Translate
// document-space edges by finding the first sample on or beyond each edge.
struct PsdGrid {
    std::vector<unsigned> columns, rows;

    PsdGrid(ImageRegion area, unsigned width, unsigned height) {
        if (width == area.width && height == area.height) return;
        columns.resize(width);
        rows.resize(height);
        for (unsigned i = 0; i < width; ++i) columns[i] = area.x + sampleCenter(i, area.width, width);
        for (unsigned i = 0; i < height; ++i) rows[i] = area.y + sampleCenter(i, area.height, height);
    }

    PsdBox project(PsdBox box) const {
        if (columns.empty()) return box;
        const auto edge = [](const auto& samples, std::int64_t value) {
            return std::lower_bound(samples.begin(), samples.end(), value) - samples.begin();
        };
        return {edge(rows, box.top), edge(columns, box.left), edge(rows, box.bottom), edge(columns, box.right)};
    }
};

struct PsdLayer {
    struct Channel { int id; size_t length; Bytes data; };
    using Planes = std::array<Bytes, 5>; // Mask, alpha, red, green, blue.
    std::vector<Channel> channels;
    PsdBox box, mask, original;
    std::string_view blend;
    Bytes legacyName, unicodeName;
    unsigned opacity{}, divider{}, background{}, maskFlags{};
    bool visible{}, hidden{}, clipped{}, masked{}, unsupported{}, blendClips{true}, needsBackdrop{};
    size_t folder{};

    bool collectPlanes(Planes& planes) const {
        for (const auto& c : channels) {
            if (c.id < -2 || c.id > 2) return false;
            auto& plane = planes[static_cast<size_t>(c.id + 2)];
            if (!plane.empty() || c.data.size() < 2) return false;
            plane = c.data;
        }
        return true;
    }

    bool read(Input& records, unsigned lengthBytes, bool allowShapeCache) {
        box = PsdBox::read(records);
        const auto count = records.be(2);
        if (!box.valid() || count > 56) return false;
        for (unsigned c = 0; c < count; ++c) {
            const auto id = std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(records.be(2)));
            const auto length = records.be(lengthBytes);
            if (length > records.rest.size()) return false;
            channels.push_back({id, static_cast<size_t>(length), {}});
        }
        if (!records.tag("8BIM")) return false;
        blend = text(records.take(4));
        opacity = records.byte();
        const auto clipping = records.byte(), flags = records.byte();
        clipped = clipping == 1;
        records.take(1);
        Input extra{records.take(records.be(4))};
        Input data{extra.take(extra.be(4))};
        const bool hasMask = !data.rest.empty();
        if (hasMask) {
            const auto length = data.rest.size();
            mask = PsdBox::read(data);
            background = data.byte();
            maskFlags = data.byte();
            masked = !(maskFlags & 2);
            if (!data.valid || !mask.valid()) return false;
            const bool generated = allowShapeCache && maskFlags == 8 && !background && mask == box;
            unsupported = masked && (length != 20 || (!generated && (maskFlags & ~7u)) || (background && background != 255));
            if (maskFlags & 1) {
                mask.left += box.left;
                mask.right += box.left;
                mask.top += box.top;
                mask.bottom += box.top;
            }
        }
        Input ranges{extra.take(extra.be(4))};
        if (ranges.rest.size() > 57 * 8 || ranges.rest.size() % 8) return false;
        while (!ranges.rest.empty()) unsupported |= ranges.be(4) != 0x0000ffff;
        const unsigned nameSize = extra.byte();
        legacyName = extra.take(nameSize);
        extra.take(3 - nameSize % 4); // The length byte is included in the four-byte alignment.
        unsigned fill = 255;
        unsigned blocks{};
        bool shapeFill{}, vectorMask{}, shapeOrigin{};
        while (extra.rest.size() >= 12 && extra.valid) {
            if (++blocks > 1024) return false;
            const auto sig = text(extra.take(4)), key = text(extra.take(4));
            if (sig != "8BIM" && sig != "8B64") return false;
            const auto size = extra.be(sig == "8B64" ? 8u : PhotoshopDocument::blockLengthBytes(lengthBytes, key));
            Input block{extra.take(size)};
            extra.take(size & 1);
            if (key == "lsct" || key == "lsdk") {
                divider = static_cast<unsigned>(block.be(4));
                if (divider > 3) return false;
                if (size >= 12) {
                    if (!block.tag("8BIM")) return false;
                    if (divider == 1 || divider == 2) blend = text(block.take(4));
                }
                if (size >= 16) unsupported |= block.be(4) != 0;
            } else if (key == "iOpa") fill = block.byte();
            else if (key == "luni") unicodeName = block.rest;
            else if (key == "clbl") blendClips = block.byte() != 0;
            else if (key == "knko") unsupported |= block.byte() != 0;
            else if (key == "brst") unsupported |= size != 0;
            else if (key == "SoCo" || key == "GdFl") {
                shapeFill = true;
                unsupported |= size < 4 || block.be(4) != 16;
            } else if (key == "vmsk") {
                vectorMask = true;
                unsupported |= size < 8 || block.be(4) != 3 || block.be(4) != 0;
            } else if (key == "vogk") shapeOrigin = true;
            // Only ignore metadata known not to change stored raster appearance. Adjustments,
            // vector masks, styles and unrecognized effects need the document preview instead.
            else if (key != "lnsr" && key != "lyid" && key != "lspf" && key != "lclr" &&
                     key != "shmd" && key != "fxrp" && key != "infx" && key != "sn2P" && key != "lyvr" &&
                     key != "TySh" && key != "tySh" && key != "SoLd" && key != "SoLE" && key != "PlLd" &&
                     key != "plLd" && key != "lnkf" && key != "lnk2" && key != "lnk3") unsupported = true;
            if (!block.valid) return false;
        }
        // The viewer falls back to the embedded composite for vector content.
        // Only the layers tool may use a solid/gradient shape's stored RGBA.
        const bool nonPixel = !divider && (flags & 24) == 24;
        if (nonPixel || shapeFill || vectorMask || shapeOrigin || maskFlags == 8)
            unsupported |= !allowShapeCache || !nonPixel || !shapeFill || !vectorMask || box.empty() ||
                (hasMask && maskFlags != 8) || std::ranges::none_of(channels, [](auto& c) { return c.id == -1; });
        unsupported |= !divider && blend == "pass";
        unsupported |= blend != "norm" && blend != "pass" && blend != "mul " && blend != "scrn";
        for (const auto& c : channels)
            unsupported |= c.id < -2 || c.id > 2 || (c.id == -2 && !hasMask);
        hidden = (flags & 2) != 0;
        visible = !hidden && opacity != 0;
        opacity = (opacity * fill + 127) / 255;
        return records.valid && extra.valid && clipping <= 1 && extra.rest.size() <= 3 &&
            std::ranges::all_of(extra.rest, [](auto b) { return b == 0; });
    }
};

bool psdPlane(Bytes bytes, PsdBox box, PsdBox crop, unsigned countBytes, const PsdGrid& grid,
              std::uint8_t* out, unsigned stride, const auto& cancelled, size_t& planeWork) {
    const auto w = box.width(), h = static_cast<size_t>(box.bottom - box.top);
    Input raw{bytes};
    const auto compression = raw.be(2);
    Input lengths{compression == 1 ? raw.take(h * countBytes) : Bytes{}};
    if (!raw.valid || compression > 3 || (!compression && raw.rest.size() < box.pixels())) return false;
    const auto area = grid.project(box).intersect(crop);
    // Raw and PackBits skip unneeded pixels or rows. A ZIP plane must
    // decompress fully even when one small tile intersects the layer.
    planeWork += compression >= 2 ? box.pixels() : compression == 1 && !area.empty() ?
        w * static_cast<size_t>(area.bottom - area.top) : area.pixels();
    if (planeWork > compatiblePixelLimit * 16) return false;
    PhotoshopRows rows{raw, lengths, static_cast<unsigned>(compression), countBytes, w, false};
    if (!rows.open()) return false;
    if (area.empty()) return rows.finish(h, cancelled);
    for (auto dy = area.top; dy < area.bottom; ++dy) {
        const auto y = grid.rows.empty() ? dy : grid.rows[static_cast<size_t>(dy)];
        const auto row = rows.read(static_cast<size_t>(y - box.top), 8, cancelled);
        if (row.size() != w) return false;
        auto* p = out + crop.index(area.left, dy) * stride;
        if (grid.columns.empty()) {
            const auto* src = row.data() + static_cast<size_t>(area.left - box.left);
            for (size_t x = 0; x < area.width(); ++x) p[stride * x] = src[x];
        } else {
            for (auto x = area.left; x < area.right; ++x, p += stride)
                *p = row[static_cast<size_t>(grid.columns[static_cast<size_t>(x)] - box.left)];
        }
    }
    return rows.finish(h, cancelled);
}

struct PsdSurface {
    PsdBox box;
    std::vector<std::uint8_t> bgra;

    bool draw(const PsdSurface& src, const PsdLayer& layer, bool clipped, const auto& cancelled) {
        const auto area = box.intersect(src.box);
        if (area.empty()) return true;
        const bool multiply = layer.blend == "mul ", screen = layer.blend == "scrn";
        for (auto y = area.top; y < area.bottom; ++y) {
            if (cancelled()) return false;
            auto* d = bgra.data() + 4 * box.index(area.left, y);
            const auto* s = src.bgra.data() + 4 * src.box.index(area.left, y);
            for (auto x = area.left; x < area.right; ++x, s += 4, d += 4) {
                const unsigned a = (s[3] * layer.opacity + 127) / 255;
                if (!a) continue;
                // Blend into the base's straight color before applying its coverage to the stack.
                const unsigned b = clipped ? 255 : d[3];
                const unsigned overlap = a * b, front = a * (255 - b), back = b * (255 - a);
                const unsigned coverage = overlap + front + back;
                for (unsigned c = 0; c < 3; ++c) {
                    unsigned mix = s[c];
                    if (multiply) mix = (mix * d[c] + 127) / 255;
                    if (screen) mix = 255 - ((255 - mix) * (255 - d[c]) + 127) / 255;
                    const unsigned value = front * s[c] + overlap * mix + back * d[c];
                    d[c] = static_cast<std::uint8_t>((value + coverage / 2) / coverage);
                }
                if (!clipped) d[3] = static_cast<std::uint8_t>((coverage + 127) / 255);
            }
        }
        return true;
    }
};

// Each span points into the original document. Keep the records in document
// coordinates so a later visibility change can rebuild group bounds.
bool readLayerRecords(const PhotoshopDocument& doc, std::vector<PsdLayer>& layers, const auto& cancelled,
                      bool allowShapeCache = false) {
    Input records{doc.records};
    layers.resize(doc.info.layers);
    for (auto& layer : layers)
        if (cancelled() || !layer.read(records, doc.lengthBytes(), allowShapeCache)) return false;
    for (auto& layer : layers)
        for (auto& c : layer.channels) c.data = records.take(c.length);
    return records.valid && !cancelled();
}

bool composeLayers(const PhotoshopDocument& doc, std::vector<PsdLayer>& layers, ImageRegion area,
                   unsigned width, unsigned height, bool tile, CompatiblePixels& image, const auto& cancelled) {
    const PsdGrid grid(area, width, height);
    const auto canvas = grid.project({area.y, area.x, area.y + area.height, area.x + area.width});
    if (canvas.pixels() > compatiblePixelLimit || cancelled()) return false;

    // A bounding divider precedes its children. Visibility and blend mode live on the trailing folder.
    std::vector<size_t> groups;
    for (size_t i = 0; i < layers.size(); ++i) {
        auto& layer = layers[i];
        layer.original = layer.box;
        layer.box = grid.project(layer.box);
        if (layer.divider == 3) {
            layer.box = {};
            layer.unsupported = false;
            groups.push_back(i);
            continue;
        }
        if (layer.divider) {
            if (groups.empty()) return false;
            auto& start = layers[groups.back()];
            groups.pop_back();
            start.folder = i;
            layer.box = start.box;
            layer.unsupported |= start.unsupported;
            layer.needsBackdrop = start.needsBackdrop;
        }
        if (!groups.empty() && layer.visible) {
            auto& parent = layers[groups.back()];
            parent.box.include(layer.box.intersect(canvas));
            parent.unsupported |= layer.unsupported;
            parent.needsBackdrop |= layer.blend == "pass" ? layer.needsBackdrop : layer.blend != "norm";
        }
    }
    if (!groups.empty()) return false;

    const unsigned countBytes = doc.lengthBytes() / 2;
    size_t work{}, planeWork{};
    const auto scratchLimit = tile ? webtoonPageByteLimit / 4 : compatiblePixelLimit;
    const auto raster = [&](const PsdLayer& layer, PsdSurface& surface) {
        PsdLayer::Planes planes{};
        if (!layer.collectPlanes(planes)) return false;
        if (!layer.divider) {
            for (unsigned c = 1; c <= 4; ++c) {
                if (c == 1 && planes[c].empty()) continue;
                if (!psdPlane(planes[c], layer.original, surface.box, countBytes, grid,
                              surface.bgra.data() + (4 - c), 4, cancelled, planeWork)) return false;
            }
        }
        if (layer.masked) {
            work += tile ? surface.box.pixels() : layer.mask.pixels();
            if (work > compatiblePixelLimit * 4) return false;
            std::vector<std::uint8_t> mask(surface.box.pixels(), static_cast<std::uint8_t>(layer.background));
            if (!layer.mask.empty() && !psdPlane(planes[0], layer.mask, surface.box, countBytes, grid,
                                                 mask.data(), 1, cancelled, planeWork)) return false;
            for (size_t i = 0; i < mask.size(); ++i) {
                if (!(i & 65535) && cancelled()) return false;
                auto& a = surface.bgra[i * 4 + 3];
                const unsigned m = (layer.maskFlags & 4) ? 255 - mask[i] : mask[i];
                a = static_cast<std::uint8_t>((a * m + 127) / 255);
            }
        }
        return true;
    };

    // Isolate normal groups and clipping chains, charging nested buffers against one scratch budget.
    const auto render = [&](const auto& self, size_t first, size_t end, PsdSurface& dest, size_t live) -> bool {
        for (size_t i = first; i < end;) {
            if (cancelled()) return false;
            const auto folder = layers[i].folder;
            const auto& base = layers[folder ? folder : i];
            if (base.clipped) return false;
            const auto children = i + 1;
            const auto clips = (folder ? folder : i) + 1;
            i = clips;
            while (i < end && !layers[i].divider && layers[i].clipped) ++i;
            if (!base.visible) continue;
            if (base.unsupported || (clips != i && !base.blendClips)) return false;
            if (base.blend == "pass") {
                if (clips != i) return false;
                if (!base.masked && base.opacity == 255) {
                    if (!self(self, children, folder, dest, live)) return false;
                    continue;
                }
                // A pass-through group can be isolated for opacity only if its children
                // do not sample the backdrop outside the group.
                if (base.needsBackdrop) return false;
            }
            PsdSurface src{base.box.intersect(dest.box), {}};
            if (src.box.empty()) continue;
            const auto pixels = src.box.pixels();
            work += tile ? pixels : base.box.pixels();
            if (work > compatiblePixelLimit * 4 || live + pixels > scratchLimit) return false;
            src.bgra.resize(pixels * 4, folder ? 0 : 255);
            if (folder && !self(self, children, folder, src, live + pixels)) return false;
            if (!raster(base, src)) return false;
            for (auto j = clips; j < i; ++j) {
                const auto& clip = layers[j];
                if (!clip.visible) continue;
                if (clip.unsupported) return false;
                PsdSurface overlay{clip.box.intersect(src.box), {}};
                if (overlay.box.empty()) continue;
                work += tile ? overlay.box.pixels() : clip.box.pixels();
                if (work > compatiblePixelLimit * 4 ||
                    live + pixels + overlay.box.pixels() > scratchLimit) return false;
                overlay.bgra.resize(overlay.box.pixels() * 4, 255);
                if (!raster(clip, overlay) || !src.draw(overlay, clip, true, cancelled)) return false;
            }
            if (!dest.draw(src, base, false, cancelled)) return false;
        }
        return true;
    };
    PsdSurface result{canvas, std::vector<std::uint8_t>(canvas.pixels() * 4)};
    if (!render(render, 0, layers.size(), result, 0)) return false;
    image.w = static_cast<unsigned>(canvas.width());
    image.h = static_cast<unsigned>(canvas.bottom - canvas.top);
    image.bgra = std::move(result.bgra);
    return !cancelled();
}

bool photoshopLayers(const PhotoshopDocument& doc, ImageRegion area, CompatiblePixels& image, const auto& cancelled,
                     const DecodeRequest* tile = nullptr) {
    const auto count = doc.info.layers;
    if (doc.info.channels < 3 || doc.info.bits != 8 || doc.info.mode != 3 || !count || count > 256) return false;
    const auto [w, h] = tile ? photoshopTileSize(area, *tile, 8) : std::pair{area.width, area.height};
    std::vector<PsdLayer> layers;
    if (!readLayerRecords(doc, layers, cancelled) ||
        !composeLayers(doc, layers, area, w, h, tile != nullptr, image, cancelled)) return false;
    image.alpha = false;
    for (size_t i = 3; i < image.bgra.size(); i += 4) {
        if ((i & 65535) == 3 && cancelled()) return false;
        if (image.bgra[i] != 255) { image.alpha = true; break; }
    }
    const auto profile = doc.profile;
    if (profile.size() <= 4 * 1024 * 1024) image.icc.assign(profile.begin(), profile.end());
    return !cancelled();
}
