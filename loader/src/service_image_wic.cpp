// WebP and JPEG through the Windows decoders (service_image_wic.h). The reader has checked the file's lengths and its size
// against the limits before this runs.
#include <windows.h>
#include <wincodec.h>
#include <algorithm>
#include <cubays/service_image.h>
#include "service_image_wic.h"

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace cucu::image {

namespace {

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
};

// The decoder of Windows for one kind of file, on the bytes of one.
struct Decoder {
    struct Apartment {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~Apartment() { if (SUCCEEDED(hr)) CoUninitialize(); }
    } apartment;
    Com<IWICImagingFactory> wic;
    Com<IWICStream> stream;
    Com<IWICBitmapDecoder> dec;

    bool open(REFGUID container, const char* kind, const uint8_t* data, size_t size, UINT frames, Failure& why)
    {
        const HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic.p));
        if (FAILED(hr) || FAILED(wic->CreateDecoder(container, &GUID_VendorMicrosoft, &dec.p))) {
            why = failure(CU_IMAGE_ERR_NO_CODEC, "This Windows has no decoder for %s pictures.", kind);
            return false;
        }
        UINT count = 0;
        if (FAILED(wic->CreateStream(&stream.p)) || FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(data), (DWORD)size)) ||
            FAILED(dec->Initialize(stream.p, WICDecodeMetadataCacheOnDemand)) || FAILED(dec->GetFrameCount(&count)) || count != frames)
            return refused(kind, why);
        return true;
    }
    static bool refused(const char* kind, Failure& why)
    {
        why = failure(CU_IMAGE_ERR_DAMAGED, "The file is damaged: the %s decoder of Windows refuses it.", kind);
        return false;
    }
    // Frame i, w x h, as premultiplied BGRA.
    bool frame(UINT i, uint32_t w, uint32_t h, Com<IWICBitmapFrameDecode>& frame, Com<IWICFormatConverter>& conv)
    {
        UINT fw = 0, fh = 0;
        return SUCCEEDED(dec->GetFrame(i, &frame.p)) && SUCCEEDED(frame->GetSize(&fw, &fh)) && fw == w && fh == h &&
               SUCCEEDED(wic->CreateFormatConverter(&conv.p)) &&
               SUCCEEDED(conv->Initialize(frame.p, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));
    }
};

} // namespace

bool webpFrames(const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t frames,
                const std::function<uint32_t*(uint32_t)>& target, const std::atomic<bool>* cancel, Failure& why)
{
    Decoder d;
    if (!d.open(GUID_ContainerFormatWebp, "WebP", data, size, frames, why)) return false;
    for (UINT i = 0; i < frames; ++i) {
        if (cancel && *cancel) { why.cancelled = true; return false; }
        uint32_t* const px = target(i);
        if (!px) return true;
        Com<IWICBitmapFrameDecode> frame;
        Com<IWICFormatConverter> conv;
        if (!d.frame(i, w, h, frame, conv) || FAILED(conv->CopyPixels(nullptr, w * 4, w * h * 4, reinterpret_cast<BYTE*>(px))))
            return Decoder::refused("WebP", why);
    }
    return true;
}

bool jpegRows(const uint8_t* data, size_t size, uint32_t w, uint32_t h, uint32_t* strip, uint32_t rows,
              const std::function<void(uint32_t, uint32_t)>& got, const std::atomic<bool>* cancel, Failure& why)
{
    Decoder d;
    Com<IWICBitmapFrameDecode> frame;
    Com<IWICFormatConverter> conv;
    if (!d.open(GUID_ContainerFormatJpeg, "JPEG", data, size, 1, why)) return false;
    if (!d.frame(0, w, h, frame, conv)) return Decoder::refused("JPEG", why);
    for (uint32_t y = 0; y < h; y += rows) {
        if (cancel && *cancel) { why.cancelled = true; return false; }
        const WICRect part = { 0, (INT)y, (INT)w, (INT)(std::min)(rows, h - y) };
        if (FAILED(conv->CopyPixels(&part, w * 4, w * 4 * part.Height, reinterpret_cast<BYTE*>(strip))))
            return Decoder::refused("JPEG", why);
        got(y, (uint32_t)part.Height);
    }
    return true;
}

} // namespace cucu::image
