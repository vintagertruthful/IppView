#pragma once

#include <wincodec.h>
#include <wrl/client.h>

namespace ippview {

bool applyColor(IWICImagingFactory* factory, Microsoft::WRL::ComPtr<IWICBitmapSource>& source,
                IWICColorContext* profile, REFGUID format = GUID_WICPixelFormat32bppPBGRA);
bool applyOrientation(IWICImagingFactory* factory, Microsoft::WRL::ComPtr<IWICBitmapSource>& source,
                      unsigned orient);

}
