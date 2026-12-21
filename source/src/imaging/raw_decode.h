#pragma once

#include <atomic>
#include <cstdint>

namespace ippview {

struct DecodeRequest;
struct Image;

bool readRawSensor(const DecodeRequest& request, const std::atomic<std::uint64_t>& latest,
                   Image& image, bool fullSize);

} // namespace ippview
