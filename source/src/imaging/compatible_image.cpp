#include "compatible_image.h"
#include "compatible_input.h"
#include "photoshop.h"
#include "compatible_pixels.h"
#include "sdr_color.h"
#include "linear_color.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <ranges>
#include <string_view>
#include <unordered_map>

namespace ippview {
namespace {

using namespace compatible;

bool qoi(Bytes bytes, bool map, CompatiblePixels& image) {
    Input in{bytes};
    if (!in.tag("qoif")) return false;
    const auto w = static_cast<unsigned>(in.be(4)), h = static_cast<unsigned>(in.be(4));
    const auto channels = in.byte(), space = in.byte();
    if (!in.valid || (channels != 3 && channels != 4) || space > 1 || !image.resize(w, h)) return false;
    using Pixel = std::array<std::uint8_t, 4>;
    std::array<Pixel, 64> index{};
    Pixel p{0, 0, 0, 255};
    const bool linear = map && space == 1;
    SdrColorTransform color;
    if (linear) color.configure(1, 8);
    const size_t pixels = static_cast<size_t>(w) * h;
    size_t out = 0;
    while (out < pixels && in.valid) {
        const unsigned op = in.byte();
        unsigned run = 1;
        const auto delta = [&](unsigned channel, int difference) {
            p[channel] = static_cast<std::uint8_t>(p[channel] + difference);
        };
        if (op == 254 || op == 255) {
            for (unsigned c = 0; c < op - 251; ++c) p[c] = static_cast<std::uint8_t>(in.byte());
        } else if (op < 64) {
            p = index[op];
        } else if (op < 128) {
            delta(0, static_cast<int>((op >> 4) & 3) - 2);
            delta(1, static_cast<int>((op >> 2) & 3) - 2);
            delta(2, static_cast<int>(op & 3) - 2);
        } else if (op < 192) {
            const unsigned extra = in.byte();
            const int green = static_cast<int>(op & 63) - 32;
            delta(0, green + static_cast<int>(extra >> 4) - 8);
            delta(1, green);
            delta(2, green + static_cast<int>(extra & 15) - 8);
        } else {
            run = (op & 63) + 1;
        }
        if (!in.valid || run > pixels - out) return false;
        index[(p[0] * 3u + p[1] * 5u + p[2] * 7u + p[3] * 11u) & 63] = p;
        std::uint8_t rgb[3]{p[0], p[1], p[2]};
        if (linear) color.pixel(p[0], p[1], p[2], 255, rgb);
        for (unsigned n = 0; n < run; ++n) image.put(out++, rgb[0], rgb[1], rgb[2], p[3]);
    }
    constexpr std::array<std::uint8_t, 8> end{0, 0, 0, 0, 0, 0, 0, 1};
    image.managed = linear;
    return std::ranges::equal(in.rest, end);
}

bool space(unsigned c) { return c == ' ' || (c >= '\t' && c <= '\r'); }

std::string_view nextToken(Input& in) {
    while (!in.rest.empty()) {
        if (space(in.rest.front())) {
            in.take(1);
        } else if (in.rest.front() == '#') {
            const auto end = std::find(in.rest.begin(), in.rest.end(), '\n');
            in.take(static_cast<size_t>(end - in.rest.begin()));
        } else {
            break;
        }
    }
    const auto end = std::find_if(in.rest.begin(), in.rest.end(), [](auto c) { return space(c) || c == '#'; });
    const auto token = in.take(static_cast<size_t>(end - in.rest.begin()));
    return token.empty() ? std::string_view{} :
        std::string_view(reinterpret_cast<const char*>(token.data()), token.size());
}

unsigned number(Input& in) {
    const auto token = nextToken(in);
    unsigned value = 0;
    if (token.empty() || token.size() > 9) in.valid = false;
    if (!in.valid) return 0;
    for (const auto c : token) {
        if (c < '0' || c > '9') {
            in.valid = false;
            return 0;
        }
        value = value * 10 + static_cast<unsigned>(c - '0');
    }
    return value;
}

bool endHeader(Input& in) {
    if (!in.rest.empty() && in.rest.front() == '#')
        in.take(static_cast<size_t>(std::find(in.rest.begin(), in.rest.end(), '\n') - in.rest.begin()));
    const auto c = in.byte();
    if (c == '\r' && !in.rest.empty() && in.rest.front() == '\n') in.take(1);
    return in.valid && space(c);
}

bool netpbm(Bytes bytes, CompatiblePixels& image) {
    Input in{bytes};
    if (in.byte() != 'P') return false;
    const unsigned kind = in.byte() - '0';
    if (kind < 1 || kind > 7 || in.rest.empty() || !space(in.rest.front())) return false;
    unsigned width{}, height{}, depth{}, maximum{};
    std::string_view tuple;
    if (kind == 7) {
        for (unsigned i = 0; i < 32; ++i) {
            const auto key = nextToken(in);
            if (key == "ENDHDR") break;
            if (key == "WIDTH") width = number(in);
            else if (key == "HEIGHT") height = number(in);
            else if (key == "DEPTH") depth = number(in);
            else if (key == "MAXVAL") maximum = number(in);
            else if (key == "TUPLTYPE") tuple = nextToken(in);
            else return false;
            if (!in.valid || i == 31) return false;
        }
        if (depth == 1 && !tuple.empty() && tuple != "GRAYSCALE" && tuple != "BLACKANDWHITE") return false;
        if (depth == 2 && !tuple.empty() && tuple != "GRAYSCALE_ALPHA" && tuple != "BLACKANDWHITE_ALPHA") return false;
        if (depth == 3 && !tuple.empty() && tuple != "RGB") return false;
        if (depth == 4 && !tuple.empty() && tuple != "RGB_ALPHA") return false;
    } else {
        width = number(in);
        height = number(in);
        maximum = (kind == 1 || kind == 4) ? 1 : number(in);
        depth = (kind == 3 || kind == 6) ? 3 : 1;
    }
    if (!in.valid || !depth || depth > 4 || !maximum || maximum > 65535 ||
        (kind >= 4 && !endHeader(in)) || !image.resize(width, height)) return false;
    const unsigned sampleBytes = maximum > 255 ? 2 : 1;
    if (kind >= 4) {
        const auto rowSize = kind == 4 ? (width + 7u) / 8u : static_cast<std::uint64_t>(width) * depth * sampleBytes;
        if (rowSize * height > in.rest.size()) return false;
    }
    for (unsigned y = 0; y < height; ++y) {
        unsigned mask = 0, packed = 0;
        for (unsigned x = 0; x < width; ++x) {
            const auto i = static_cast<size_t>(y) * width + x;
            if (kind == 4) {
                if (!mask) { packed = in.byte(); mask = 128; }
                const unsigned gray = packed & mask ? 0 : 255;
                image.put(i, gray, gray, gray);
                mask >>= 1;
                continue;
            }
            std::array<unsigned, 4> p{0, 0, 0, 255};
            for (unsigned c = 0; c < depth; ++c) {
                const unsigned value = kind < 4 ? number(in) : static_cast<unsigned>(in.be(sampleBytes));
                if (value > maximum || !in.valid) return false;
                p[c] = kind == 1 ? (value ? 0 : 255) : scaleByte(value, maximum);
            }
            if (depth < 3) image.put(i, p[0], p[0], p[0], depth == 2 ? p[1] : 255);
            else image.put(i, p[0], p[1], p[2], p[3]);
        }
    }
    return in.valid;
}

unsigned le16(Bytes bytes, size_t at) { return bytes[at] | (bytes[at + 1] << 8); }
unsigned le32(Bytes bytes, size_t at) { return le16(bytes, at) | (le16(bytes, at + 2) << 16); }

bool pcx(Bytes bytes, CompatiblePixels& image) {
    if (bytes.size() < 128 || bytes[0] != 10 || bytes[2] > 1) return false;
    const unsigned bits = bytes[3], planes = bytes[65], stride = le16(bytes, 66);
    const auto left = le16(bytes, 4), top = le16(bytes, 6);
    const auto right = le16(bytes, 8), bottom = le16(bytes, 10);
    if (right < left || bottom < top || !planes || planes > 4 ||
        (bits != 1 && bits != 2 && bits != 4 && bits != 8)) return false;
    const unsigned w = right - left + 1, h = bottom - top + 1;
    if (stride * 8 < w * bits || (bits == 8 ? (planes != 1 && planes != 3) : planes * bits > 4)) return false;
    const bool indexed256 = bits == 8 && planes == 1;
    if (indexed256 && (bytes.size() < 897 || bytes[bytes.size() - 769] != 12)) return false;
    if (!image.resize(w, h)) return false;
    const Bytes palette = indexed256 ? bytes.last(768) : bytes.subspan(16, 48);
    Input in{bytes.subspan(128, bytes.size() - 128 - (indexed256 ? 769 : 0))};
    std::vector<std::uint8_t> row(static_cast<size_t>(stride) * planes);
    for (unsigned y = 0; y < h; ++y) {
        size_t at = 0;
        while (at < row.size() && in.valid) {
            auto v = in.byte();
            unsigned run = 1;
            if (bytes[2] == 1 && v >= 192) {
                run = v & 63;
                v = in.byte();
            }
            if (!run || run > row.size() - at) return false;
            std::fill_n(row.begin() + at, run, static_cast<std::uint8_t>(v));
            at += run;
        }
        if (!in.valid) return false;
        for (unsigned x = 0; x < w; ++x) {
            const auto i = static_cast<size_t>(y) * w + x;
            if (planes == 3 && bits == 8) {
                image.put(i, row[x], row[stride + x], row[2 * stride + x]);
                continue;
            }
            unsigned index = 0;
            for (unsigned p = 0; p < planes; ++p)
                index |= ((row[p * stride + x * bits / 8] >> (8 - bits - x * bits % 8)) &
                          ((1u << bits) - 1)) << (p * bits);
            if (bits == 1 && planes == 1) {
                const unsigned gray = index ? 255 : 0;
                image.put(i, gray, gray, gray);
            } else {
                image.put(i, palette[index * 3], palette[index * 3 + 1], palette[index * 3 + 2]);
            }
        }
    }
    return true;
}

bool dcx(Bytes bytes, unsigned page, CompatiblePixels& image) {
    constexpr unsigned tableEnd = 4 + 1024 * 4;
    if (bytes.size() < tableEnd || le32(bytes, 0) != 0x3ade68b1) return false;
    std::array<unsigned, 1024> offsets{};
    unsigned count = 0;
    for (; count < offsets.size(); ++count) {
        const auto offset = le32(bytes, 4 + count * 4);
        if (!offset) break;
        if (offset < tableEnd || offset >= bytes.size() || (count && offset <= offsets[count - 1])) return false;
        offsets[count] = offset;
    }
    if (page >= count) return false;
    const size_t end = page + 1 < count ? offsets[page + 1] : bytes.size();
    image.pages = count;
    return pcx(bytes.subspan(offsets[page], end - offsets[page]), image);
}

bool sgi(Bytes bytes, CompatiblePixels& image) {
    if (bytes.size() < 512) return false;
    Input header{bytes};
    if (header.be(2) != 474) return false;
    const unsigned storage = header.byte(), precision = header.byte();
    const auto dimensions = header.be(2);
    const auto w = static_cast<unsigned>(header.be(2)), h = static_cast<unsigned>(header.be(2));
    const auto channels = static_cast<unsigned>(header.be(2));
    header.take(92); // Minimum, maximum, reserved word and the 80-byte image name.
    if (storage > 1 || (precision != 1 && precision != 2) || dimensions < 1 || dimensions > 3 ||
        !channels || channels > 4 || header.be(4) != 0 || !image.resize(w, h)) return false;
    Input data{bytes.subspan(512)};
    const size_t tableBytes = static_cast<size_t>(h) * channels * 4;
    Input offsets{storage ? data.take(tableBytes) : Bytes{}};
    Input lengths{storage ? data.take(tableBytes) : Bytes{}};
    if (!data.valid) return false;
    for (unsigned c = 0; c < channels; ++c) {
        const bool alphaChannel = (channels == 2 && c == 1) || c == 3;
        for (unsigned y = 0; y < h; ++y) {
            Input row{};
            if (storage) {
                const auto off = offsets.be(4), len = lengths.be(4);
                if (off < 512 + 2 * tableBytes || off > bytes.size() || len > bytes.size() - off) return false;
                row.rest = bytes.subspan(static_cast<size_t>(off), static_cast<size_t>(len));
            } else {
                row.rest = data.take(w * precision);
                if (!data.valid) return false;
            }
            auto* pixel = image.bgra.data() + static_cast<size_t>(h - 1 - y) * w * 4;
            unsigned x = 0;
            while (x < w && row.valid) {
                const auto control = storage ? row.be(precision) : 129;
                const auto run = static_cast<unsigned>(control & 127);
                if (!run || run > w - x) return false;
                const bool literal = (control & 128) != 0;
                auto sample = literal ? 0 : row.be(precision);
                for (unsigned j = 0; j < run; ++j, ++x, pixel += 4) {
                    if (literal) sample = row.be(precision);
                    const auto value = static_cast<std::uint8_t>(precision == 1 ? sample : (sample + 128) / 257);
                    if (alphaChannel) { pixel[3] = value; image.alpha |= value != 255; }
                    else if (channels <= 2) pixel[0] = pixel[1] = pixel[2] = value;
                    else pixel[2 - c] = value;
                }
            }
            if (!row.valid || (storage && (row.be(precision) != 0 || !row.valid))) return false;
        }
    }
    return true;
}

bool sunRaster(Bytes bytes, CompatiblePixels& image) {
    Input in{bytes};
    if (in.be(4) != 0x59a66a95) return false;
    const auto w = static_cast<unsigned>(in.be(4)), h = static_cast<unsigned>(in.be(4));
    const auto depth = static_cast<unsigned>(in.be(4));
    const auto length = in.be(4), type = in.be(4);
    const auto mapType = in.be(4), mapLength = in.be(4);
    if (!in.valid || type > 3 || (depth != 1 && depth != 8 && depth != 24 && depth != 32) ||
        mapType > 1 || mapLength > 768 || mapLength % 3 || (!mapType && mapLength) ||
        (mapType && (!mapLength || depth > 8)) || !image.resize(w, h)) return false;
    const auto palette = in.take(mapLength);
    if (!in.valid || (length && length > in.rest.size())) return false;
    if (length) in.rest = in.rest.first(static_cast<size_t>(length));
    const unsigned entries = static_cast<unsigned>(palette.size() / 3);
    const size_t stride = static_cast<size_t>(((static_cast<std::uint64_t>(w) * depth + 15) / 16) * 2);
    std::vector<std::uint8_t> row(type == 2 ? stride : 0);
    unsigned run = 0, value = 0;
    for (unsigned y = 0; y < h; ++y) {
        Bytes pixels;
        if (type == 2) {
            for (auto& p : row) {
                if (!run) {
                    value = in.byte();
                    run = 1;
                    if (value == 128) {
                        const auto extra = in.byte();
                        if (extra) { run += extra; value = in.byte(); }
                    }
                }
                p = static_cast<std::uint8_t>(value);
                --run;
            }
            pixels = row;
        } else {
            pixels = in.take(stride);
        }
        if (!in.valid) return false;
        for (unsigned x = 0; x < w; ++x) {
            const auto i = static_cast<size_t>(y) * w + x;
            if (depth > 8) {
                const auto* p = pixels.data() + x * (depth / 8) + (depth == 32 ? 1 : 0);
                image.put(i, p[type == 3 ? 0 : 2], p[1], p[type == 3 ? 2 : 0]);
            } else {
                const unsigned index = depth == 8 ? pixels[x] : (pixels[x / 8] >> (7 - x % 8)) & 1;
                if (entries && index >= entries) return false;
                if (entries) image.put(i, palette[index], palette[index + entries], palette[index + 2 * entries]);
                else {
                    const unsigned gray = depth == 8 ? index : index ? 0 : 255;
                    image.put(i, gray, gray, gray);
                }
            }
        }
    }
    return run == 0;
}

bool macIcon(Bytes bytes, const DecodeRequest& request, Image& image) {
    Input in{bytes};
    if (!in.tag("icns") || in.be(4) != bytes.size()) return false;
    constexpr std::array<std::uint8_t, 8> png{137, 80, 78, 71, 13, 10, 26, 10};
    Bytes best;
    std::uint64_t area = 0;
    while (!in.rest.empty() && in.valid) {
        in.take(4);
        const auto size = in.be(4);
        if (size < 8) return false;
        auto data = in.take(size - 8);
        if (data.size() < 24 || !std::ranges::equal(data.first(8), png)) continue;
        Input dimensions{data.subspan(16)};
        const auto w = dimensions.be(4), h = dimensions.be(4);
        if (w > 2048 || h > 2048 || w * h <= area) continue;
        area = w * h;
        best = data;
    }
    if (!in.valid || best.empty() || !readEmbeddedPng(best, request, image)) return false;
    image.alpha = true;
    image.backend = L"IppView ICNS (PNG)";
    return true;
}

std::string_view trim(std::string_view value) {
    while (!value.empty() && space(static_cast<unsigned char>(value.front()))) value.remove_prefix(1);
    while (!value.empty() && space(static_cast<unsigned char>(value.back()))) value.remove_suffix(1);
    return value;
}

bool xBitmap(Bytes bytes, CompatiblePixels& image) {
    const auto source = text(bytes);
    const auto widthAt = source.find("_width"), heightAt = source.find("_height"), bitsAt = source.find("_bits");
    if (widthAt == source.npos || heightAt == source.npos || bitsAt == source.npos) return false;
    auto brace = source.find('{', bitsAt);
    if (brace == source.npos) return false;
    const auto dimension = [&](size_t at, size_t length, unsigned& number) {
        const auto end = source.find('\n', at);
        if (end == source.npos) return false;
        const auto digits = trim(source.substr(at + length, end - at - length));
        return std::from_chars(digits.data(), digits.data() + digits.size(), number).ec == std::errc{};
    };
    unsigned w{}, h{};
    if (!dimension(widthAt, 6, w) || !dimension(heightAt, 7, h) || !image.resize(w, h)) return false;
    auto data = source.substr(brace + 1);
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; x += 8) {
            data = trim(data);
            if (data.starts_with(',')) data = trim(data.substr(1));
            if (!data.starts_with("0x") && !data.starts_with("0X")) return false;
            unsigned packed{};
            const auto number = std::from_chars(data.data() + 2, data.data() + data.size(), packed, 16);
            if (number.ec != std::errc{} || packed > 255) return false;
            data.remove_prefix(static_cast<size_t>(number.ptr - data.data()));
            for (unsigned i = 0; i < 8 && x + i < w; ++i) {
                const unsigned v = (packed & (1u << i)) ? 0 : 255;
                image.put(static_cast<size_t>(y) * w + x + i, v, v, v);
            }
        }
    }
    data = trim(data);
    return data.starts_with('}') || (data.starts_with(',') && trim(data.substr(1)).starts_with('}'));
}

bool xpmColor(std::string_view color, std::array<unsigned, 4>& rgba) {
    rgba = {0, 0, 0, 255};
    if (color.starts_with('#')) {
        color.remove_prefix(1);
        if (color.size() < 3 || color.size() > 12 || color.size() % 3) return false;
        const auto size = color.size() / 3;
        for (unsigned i = 0; i < 3; ++i) {
            const auto* first = color.data() + i * size;
            unsigned value{};
            const auto number = std::from_chars(first, first + size, value, 16);
            if (number.ec != std::errc{} || number.ptr != first + size) return false;
            rgba[i] = scaleByte(value, (1u << (4 * size)) - 1);
        }
        return true;
    }
    if (color == "None" || color == "none") rgba[3] = 0;
    else if (color == "white") rgba[0] = rgba[1] = rgba[2] = 255;
    else if (color == "red") rgba[0] = 255;
    else if (color == "green") rgba[1] = 255;
    else if (color == "blue") rgba[2] = 255;
    else if (color != "black") return false;
    return true;
}

bool xPixmap(Bytes bytes, CompatiblePixels& image) {
    auto source = text(bytes);
    if (!source.starts_with("/* XPM */")) return false;
    const auto string = [&] {
        const auto start = source.find('"');
        if (start == source.npos) return std::string_view{};
        source.remove_prefix(start + 1);
        const auto end = source.find('"');
        if (end == source.npos) return std::string_view{};
        const auto item = source.substr(0, end);
        source.remove_prefix(end + 1);
        return item;
    };
    const auto header = string();
    Input input{{reinterpret_cast<const std::uint8_t*>(header.data()), header.size()}};
    const auto w = number(input), h = number(input), count = number(input), keyLength = number(input);
    if (!input.valid || !count || count > 65536 || !keyLength || keyLength > 8 || !image.resize(w, h)) return false;
    std::unordered_map<std::string_view, std::array<unsigned, 4>> colors;
    colors.reserve(count);
    for (unsigned c = 0; c < count; ++c) {
        const auto row = string();
        if (row.size() <= keyLength) return false;
        const auto fields = trim(row.substr(keyLength));
        if (!fields.starts_with('c') || fields.size() < 3 || !space(static_cast<unsigned char>(fields[1]))) return false;
        std::array<unsigned, 4> rgba{};
        if (!xpmColor(trim(fields.substr(2)), rgba) || !colors.emplace(row.substr(0, keyLength), rgba).second)
            return false;
    }
    for (unsigned y = 0; y < h; ++y) {
        const auto row = string();
        if (row.size() != static_cast<size_t>(w) * keyLength) return false;
        for (unsigned x = 0; x < w; ++x) {
            const auto found = colors.find(row.substr(static_cast<size_t>(x) * keyLength, keyLength));
            if (found == colors.end()) return false;
            const auto& p = found->second;
            image.put(static_cast<size_t>(y) * w + x, p[0], p[1], p[2], p[3]);
        }
    }
    return true;
}

bool fits(Bytes bytes, unsigned page, CompatiblePixels& image) {
    constexpr size_t card = 80, block = 2880;
    if (bytes.size() < block || !text(bytes.first(10)).starts_with("SIMPLE  =")) return false;
    unsigned width{}, height{}, pages = 1;
    int axes{}, bits{};
    std::int64_t blank{};
    double scale = 1, zero = 0, declaredLow = 0, declaredHigh = 0;
    bool blankValid = false, lowValid = false, highValid = false;
    size_t at = 0;
    for (; at + card <= std::min(bytes.size(), size_t{1} << 20); at += card) {
        const auto record = text(bytes.subspan(at, card));
        const auto name = trim(record.substr(0, 8));
        if (name == "END") break;
        if (record[8] != '=') continue;
        auto field = record.substr(10);
        field = trim(field.substr(0, field.find('/')));
        if (field.starts_with('+')) field.remove_prefix(1);
        const auto integer = [&](auto& value) {
            return std::from_chars(field.data(), field.data() + field.size(), value).ec == std::errc{};
        };
        const auto real = [&](double& value) {
            if (field.size() >= 70) return false;
            std::array<char, 70> number{};
            std::ranges::copy(field, number.begin());
            std::ranges::replace(number, 'D', 'E');
            return std::from_chars(number.data(), number.data() + field.size(), value).ec == std::errc{} &&
                   std::isfinite(value);
        };
        if (name == "BITPIX" && !integer(bits)) return false;
        if (name == "NAXIS" && !integer(axes)) return false;
        if (name == "NAXIS1" && !integer(width)) return false;
        if (name == "NAXIS2" && !integer(height)) return false;
        if (name == "NAXIS3" && !integer(pages)) return false;
        if (name == "BSCALE" && !real(scale)) return false;
        if (name == "BZERO" && !real(zero)) return false;
        if (name == "DATAMIN") lowValid = real(declaredLow);
        if (name == "DATAMAX") highValid = real(declaredHigh);
        if (name == "BLANK") blankValid = integer(blank);
    }
    if (at + card > bytes.size() || text(bytes.subspan(at, 3)) != "END" || (axes != 2 && axes != 3) ||
        (bits != 8 && bits != 16 && bits != 32 && bits != 64 && bits != -32 && bits != -64)) return false;
    if (axes == 2) pages = 1;
    const unsigned sampleBytes = static_cast<unsigned>(std::abs(bits)) / 8;
    const auto count = static_cast<std::uint64_t>(width) * height;
    if (!count || count > compatiblePixelLimit || page >= pages) return false;
    const auto frame = count * sampleBytes;
    const size_t offset = (at / block + 1) * block;
    if (offset > bytes.size() || frame > bytes.size() - offset ||
        pages > (bytes.size() - offset) / frame || !image.resize(width, height)) return false;
    const auto raw = bytes.subspan(static_cast<size_t>(offset + frame * page), static_cast<size_t>(frame));
    const auto readSample = [&](Input& in) {
        const auto v = in.be(sampleBytes);
        if (bits == -32) return std::bit_cast<float>(static_cast<std::uint32_t>(v)) * scale + zero;
        if (bits == -64) return std::bit_cast<double>(v) * scale + zero;
        std::int64_t value = bits == 8 ? static_cast<std::uint8_t>(v) :
            bits == 16 ? std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(v)) :
            bits == 32 ? std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(v)) : std::bit_cast<std::int64_t>(v);
        if (blankValid && value == blank) return std::numeric_limits<double>::quiet_NaN();
        return static_cast<double>(value) * scale + zero;
    };
    double low = declaredLow, high = declaredHigh;
    if (!lowValid || !highValid || high <= low) {
        low = std::numeric_limits<double>::infinity();
        high = -low;
        Input samples{raw};
        while (!samples.rest.empty()) {
            const double sample = readSample(samples);
            if (std::isfinite(sample)) { low = std::min(low, sample); high = std::max(high, sample); }
        }
    }
    const double span = high - low;
    Input samples{raw};
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const double sample = readSample(samples);
            const double level = std::isfinite(sample) && std::isfinite(span) && span > 0 ? (sample - low) / span : 0;
            const auto gray = static_cast<unsigned>(std::lround(std::clamp(level, 0.0, 1.0) * 255));
            image.put(static_cast<size_t>(height - 1 - y) * width + x, gray, gray, gray);
        }
    }
    image.pages = pages;
    return true;
}

bool portableFloatMap(Bytes bytes, const DecodeRequest& request, CompatiblePixels& image) {
    Input in{bytes};
    const auto kind = nextToken(in);
    if (kind != "PF" && kind != "Pf") return false;
    const unsigned w = number(in), h = number(in);
    const unsigned channels = kind == "PF" ? 3 : 1;
    const auto token = nextToken(in);
    if (token.empty()) return false;
    float scale{};
    const auto value = std::from_chars(token.data(), token.data() + token.size(), scale);
    const auto count = static_cast<std::uint64_t>(w) * h;
    if (!in.valid || value.ec != std::errc{} || value.ptr != token.data() + token.size() ||
        !std::isfinite(scale) || scale == 0 || !endHeader(in) || count > compatiblePixelLimit ||
        count * channels * 4 > in.rest.size() || !image.resize(w, h)) return false;
    const bool little = scale < 0;
    scale = std::abs(scale);
    const auto raster = in.rest;
    const auto decode = [little, scale](Bytes word) {
        const auto bits = little ? le32(word, 0) : static_cast<unsigned>(Input{word}.be(4));
        const float v = std::bit_cast<float>(bits) * scale;
        return std::isfinite(v) ? v : 0.0f;
    };
    const auto sample = [&] {
        return decode(in.take(4));
    };
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; ++x) {
            const float r = sample(), g = channels == 1 ? r : sample(), b = channels == 1 ? r : sample();
            std::uint8_t rgb[3];
            if (request.embeddedIcc) SdrColorTransform::sceneLinear(r, g, b, rgb);
            else {
                const auto byte = [](float v) { return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
                rgb[0] = byte(r); rgb[1] = byte(g); rgb[2] = byte(b);
            }
            image.put(static_cast<size_t>(h - 1 - y) * w + x, rgb[0], rgb[1], rgb[2]);
        }
    }
    if (request.embeddedIcc) image.linear = makeLinearPreview(w, h, 1, request, true, [&](unsigned x, unsigned y) {
        const auto at = (static_cast<size_t>(h - 1 - y) * w + x) * channels * 4;
        const float r = decode(raster.subspan(at, 4));
        const float g = channels == 1 ? r : decode(raster.subspan(at + 4, 4));
        const float b = channels == 1 ? r : decode(raster.subspan(at + 8, 4));
        constexpr float gain = 203.f / 80;
        return std::array{r * gain, g * gain, b * gain, 1.f};
    });
    image.managed = image.hdr = request.embeddedIcc;
    return true;
}

} // namespace

std::vector<std::uint8_t> readImageFile(const std::filesystem::path& file, size_t limit) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    const auto length = static_cast<std::streamoff>(input.tellg());
    if (length <= 0 || static_cast<std::uint64_t>(length) > limit) return {};
    std::vector<std::uint8_t> data(static_cast<size_t>(length));
    if (!input.seekg(0).read(reinterpret_cast<char*>(data.data()), length)) return {};
    return data;
}

std::span<const std::wstring_view> compatibleImageExtensions() {
    static constexpr std::wstring_view extensions[]{
        L".qoi", L".pbm", L".pgm", L".ppm", L".pnm", L".pam", L".pfm", L".psd", L".psb", L".pcx", L".dcx",
        L".sgi", L".rgb", L".rgba", L".bw", L".ras", L".sun", L".icns", L".xbm", L".xpm", L".fits", L".fit", L".fts",
        L".jng", L".mng",
#ifdef IPPVIEW_EXTRA_CODECS
        L".jp2", L".jpf", L".j2k", L".j2c", L".jpc", L".hdr", L".rgbe", L".exr",
#endif
    };
    return extensions;
}

bool readCompatiblePicture(std::wstring_view extension, const DecodeRequest& request,
                           const std::atomic<std::uint64_t>& latest, DecodeResult& result,
                           std::span<const std::uint8_t> memory, std::optional<PixelAlpha> full) {
    auto& image = result.image;
    if (extension == L".psd" || extension == L".psb")
        return readPhotoshop(request, latest, image, memory, full);
    const auto file = memory.empty() ? readImageFile(request.path, extendedFileLimit) : std::vector<std::uint8_t>{};
    const auto bytes = memory.empty() ? std::span<const std::uint8_t>(file) : memory;
    if (bytes.empty() || latest.load(std::memory_order_relaxed) != request.generation) return false;
    if (extension == L".icns") return macIcon(bytes, request, image);
    if (extension == L".jng" || extension == L".mng")
        return readNetworkPreview(bytes, extension == L".mng", request, image);
    CompatiblePixels pixels;
    const wchar_t* backend = nullptr;
    if (extension == L".qoi" && qoi(bytes, request.embeddedIcc, pixels)) backend = L"IppView QOI";
    else if (extension == L".pcx" && pcx(bytes, pixels)) backend = L"IppView PCX";
    else if (extension == L".dcx" && dcx(bytes, request.page, pixels)) backend = L"IppView DCX";
    else if ((extension == L".sgi" || extension == L".rgb" || extension == L".rgba" || extension == L".bw") &&
             sgi(bytes, pixels)) backend = L"IppView SGI";
    else if ((extension == L".ras" || extension == L".sun") && sunRaster(bytes, pixels)) backend = L"IppView Sun Raster";
    else if (extension == L".xbm" && xBitmap(bytes, pixels)) backend = L"IppView XBM";
    else if (extension == L".xpm" && xPixmap(bytes, pixels)) backend = L"IppView XPM";
    else if ((extension == L".fits" || extension == L".fit" || extension == L".fts") &&
             fits(bytes, request.page, pixels)) backend = L"IppView FITS";
    else if (extension == L".pfm" && portableFloatMap(bytes, request, pixels)) backend = L"IppView PFM";
    else if ((extension == L".pbm" || extension == L".pgm" || extension == L".ppm" ||
              extension == L".pnm" || extension == L".pam") && netpbm(bytes, pixels)) backend = L"IppView Netpbm";
#ifdef IPPVIEW_EXTRA_CODECS
    else if (isJpeg2000Extension(extension)) {
        if (extension == L".jpf" && bytes.size() >= 24 && std::memcmp(bytes.data() + 16, "ftypjp2 ", 8) == 0)
            image.detectedExtension = L".jp2";
        if (!readJpeg2000(bytes, pixels, result.error)) return false;
        backend = L"OpenJPEG";
    }
    else if ((extension == L".hdr" || extension == L".rgbe" || extension == L".exr") &&
             readFloatImage(bytes, extension == L".exr", request, pixels))
        backend = extension == L".exr" ? L"TinyEXR" : L"stb_image HDR";
#endif
    return backend && latest.load(std::memory_order_relaxed) == request.generation &&
           finishCompatiblePicture(pixels, request, image, full, backend);
}

bool finishCompatiblePicture(CompatiblePixels& pixels, const DecodeRequest& request, Image& image,
                             std::optional<PixelAlpha> full, const wchar_t* backend) {
    if (!copyExternalPixels({pixels.bgra.data(), pixels.w, pixels.h, pixels.w * 4,
                             pixels.format, pixels.icc}, request, image, full)) return false;
    image.hasEmbeddedIcc |= pixels.hasEmbeddedIcc;
    image.pages = pixels.pages;
    if (pixels.linear) image.preview.linear = std::move(pixels.linear);
    image.alpha = pixels.alpha;
    image.colorManaged |= pixels.managed;
    image.toneMapped = pixels.hdr;
    image.backend = backend;
    return true;
}

} // namespace ippview
