#pragma once
#include "image.h"
#include <wincodec.h>

namespace ippview {
struct ExternalPixels;
std::shared_ptr<const LinearPixels> readLinearProfile(IWICImagingFactory* factory, IWICBitmapSource* source,
                                                      IWICColorContext* context, unsigned orientation,
                                                      const DecodeRequest& request, bool exactSize = false);
std::shared_ptr<const LinearPixels> readLinearProfile(const ExternalPixels& source, const DecodeRequest& request);
} // namespace ippview
