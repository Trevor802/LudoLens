#include "injector/fbx.h"

#include <windows.h>

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>

namespace lens {
namespace {

using Microsoft::WRL::ComPtr;

struct Pixels {
    unsigned width = 0, height = 0;
    std::vector<std::uint8_t> bgra;
};

// Windows has no reader for TGA files, and they have no mark at the start. Many models for games come with them.
bool read_tga(const std::string& file, Pixels& out) {
    const auto* d = reinterpret_cast<const std::uint8_t*>(file.data());
    if (file.size() < 18) return false;
    const unsigned colours = d[1], kind = d[2] & 7, width = d[12] | d[13] << 8, height = d[14] | d[15] << 8, bits = d[16];
    const bool packed = d[2] & 8;
    if (colours || (kind != 2 && kind != 3) || (d[2] & ~11) || !width || !height || width > 16384 || height > 16384) return false;
    if (kind == 2 ? bits != 24 && bits != 32 : bits != 8) return false;
    const std::size_t each = bits / 8, count = std::size_t{width} * height;
    std::size_t at = 18 + std::size_t{d[0]};
    if (!packed && file.size() < at + count * each) return false;
    if (count / 128 > file.size()) return false;  // more than packing can do
    out.width = width;
    out.height = height;
    out.bgra.resize(count * 4);
    const bool from_top = d[17] & 0x20, from_right = d[17] & 0x10, alpha = bits == 32 && (d[17] & 15);
    std::size_t left = 0;
    bool same = false;
    for (std::size_t i = 0; i < count; ++i) {
        if (packed && !left) {
            if (at >= file.size()) return false;
            left = (d[at] & 127) + 1u;
            same = d[at++] & 128;
        } else if (packed && same) at -= each;
        if (at + each > file.size()) return false;
        const std::size_t x = i % width, y = i / width;
        std::uint8_t* to = &out.bgra[((from_top ? y : height - 1 - y) * width + (from_right ? width - 1 - x : x)) * 4];
        for (int c = 0; c < 3; ++c) to[c] = d[at + (each == 1 ? 0 : c)];
        to[3] = alpha ? d[at + 3] : 255;
        at += each;
        if (packed) --left;
    }
    return true;
}

bool read_any(IWICImagingFactory* factory, std::string& file, Pixels& out) {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapSource> source;
    if (FAILED(factory->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(file.data()), static_cast<DWORD>(file.size()))) ||
        FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) || FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppBGRA, frame.Get(), &source)) || FAILED(source->GetSize(&out.width, &out.height)) ||
        !out.width || !out.height || out.width > 16384 || out.height > 16384) return false;
    out.bgra.resize(std::size_t{4} * out.width * out.height);
    return SUCCEEDED(source->CopyPixels(nullptr, out.width * 4, static_cast<UINT>(out.bgra.size()), out.bgra.data()));
}

std::string write_png(IWICImagingFactory* factory, Pixels& pixels) {
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) || FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(pixels.width, pixels.height)) || FAILED(frame->SetPixelFormat(&format)) || format != GUID_WICPixelFormat32bppBGRA ||
        FAILED(frame->WritePixels(pixels.height, pixels.width * 4, static_cast<UINT>(pixels.bgra.size()), pixels.bgra.data())) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) return {};
    STATSTG about{};
    LARGE_INTEGER start{};
    if (FAILED(stream->Stat(&about, STATFLAG_NONAME)) || FAILED(stream->Seek(start, STREAM_SEEK_SET, nullptr))) return {};
    std::string out(static_cast<std::size_t>(about.cbSize.QuadPart), 0);
    ULONG got = 0;
    if (FAILED(stream->Read(out.data(), static_cast<ULONG>(out.size()), &got)) || got != out.size()) return {};
    return out;
}

}  // namespace

std::string png_or_jpg(std::string bytes) {
    if (bytes.starts_with("\x89PNG") || bytes.starts_with("\xFF\xD8")) return bytes;
    ComPtr<IWICImagingFactory> factory;
    if (bytes.empty() || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) return {};
    Pixels pixels;
    return read_any(factory.Get(), bytes, pixels) || read_tga(bytes, pixels) ? write_png(factory.Get(), pixels) : std::string{};
}

}  // namespace lens
