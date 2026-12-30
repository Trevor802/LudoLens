#include "mcp/capture.h"

#define WINRT_NO_SOURCE_LOCATION  // else the program contains the path of this file, and with it the user name
#include <d3d11.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Graphics.DirectX.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "windowscodecs.lib")

namespace lens::mcp {
namespace {

using winrt::check_hresult;
using winrt::com_ptr;
namespace capture = winrt::Windows::Graphics::Capture;
namespace direct = winrt::Windows::Graphics::DirectX;

constexpr UINT kLongestSide = 1280;  // more would only be made smaller by the AI programs

// The part of the window without its frame and title, in pixels of the film.
RECT inside(HWND window, LONG width, LONG height) {
    RECT client{}, frame{};
    POINT corner{};
    if (!GetClientRect(window, &client) || !ClientToScreen(window, &corner) || FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) return {0, 0, width, height};
    RECT r{corner.x - frame.left, corner.y - frame.top, corner.x - frame.left + client.right, corner.y - frame.top + client.bottom};
    r = {std::max(r.left, 0L), std::max(r.top, 0L), std::min(r.right, width), std::min(r.bottom, height)};
    return r.left < r.right && r.top < r.bottom ? r : RECT{0, 0, width, height};
}

std::string jpeg(IWICImagingFactory* wic, const WICPixelFormatGUID& from, const BYTE* pixels, UINT pitch, UINT width, UINT height) {
    com_ptr<IWICBitmap> bitmap;
    check_hresult(wic->CreateBitmapFromMemory(width, height, from, pitch, pitch * height, const_cast<BYTE*>(pixels), bitmap.put()));
    const double scale = std::min(1.0, static_cast<double>(kLongestSide) / std::max(width, height));
    const UINT w = std::max(1u, static_cast<UINT>(std::lround(width * scale))), h = std::max(1u, static_cast<UINT>(std::lround(height * scale)));
    com_ptr<IWICBitmapScaler> scaler;
    check_hresult(wic->CreateBitmapScaler(scaler.put()));
    check_hresult(scaler->Initialize(bitmap.get(), w, h, WICBitmapInterpolationModeFant));
    com_ptr<IWICFormatConverter> converter;
    check_hresult(wic->CreateFormatConverter(converter.put()));
    check_hresult(converter->Initialize(scaler.get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom));

    com_ptr<IStream> stream;
    check_hresult(CreateStreamOnHGlobal(nullptr, TRUE, stream.put()));
    com_ptr<IWICBitmapEncoder> encoder;
    check_hresult(wic->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, encoder.put()));
    check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    com_ptr<IWICBitmapFrameEncode> frame;
    com_ptr<IPropertyBag2> options;
    check_hresult(encoder->CreateNewFrame(frame.put(), options.put()));
    PROPBAG2 name{};
    name.pstrName = const_cast<wchar_t*>(L"ImageQuality");
    VARIANT quality{};
    quality.vt = VT_R4;
    quality.fltVal = 0.85f;
    check_hresult(options->Write(1, &name, &quality));
    check_hresult(frame->Initialize(options.get()));
    check_hresult(frame->SetSize(w, h));
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    check_hresult(frame->SetPixelFormat(&format));
    check_hresult(frame->WriteSource(converter.get(), nullptr));
    check_hresult(frame->Commit());
    check_hresult(encoder->Commit());

    STATSTG info{};
    check_hresult(stream->Stat(&info, STATFLAG_NONAME));
    std::string out(static_cast<std::size_t>(info.cbSize.QuadPart), '\0');
    check_hresult(stream->Seek({}, STREAM_SEEK_SET, nullptr));
    ULONG got = 0;
    check_hresult(stream->Read(out.data(), static_cast<ULONG>(out.size()), &got));
    out.resize(got);
    return out;
}

std::vector<std::string> shoot(HWND window, const std::vector<int>& times, const Area& area, const std::function<void()>& begin, const std::function<bool()>& started) {
    com_ptr<ID3D11Device> device;
    com_ptr<ID3D11DeviceContext> context;
    HRESULT made = E_FAIL;
    for (const D3D_DRIVER_TYPE type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
        if (FAILED(made)) made = D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put());
    check_hresult(made);
    direct::Direct3D11::IDirect3DDevice shared{nullptr};
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(device.as<IDXGIDevice>().get(), reinterpret_cast<IInspectable**>(winrt::put_abi(shared))));

    capture::GraphicsCaptureItem item{nullptr};
    const auto interop = winrt::get_activation_factory<capture::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    check_hresult(interop->CreateForWindow(window, winrt::guid_of<capture::GraphicsCaptureItem>(), winrt::put_abi(item)));
    auto size = item.Size();
    constexpr auto kFormat = direct::DirectXPixelFormat::B8G8R8A8UIntNormalized;
    const auto pool = capture::Direct3D11CaptureFramePool::CreateFreeThreaded(shared, kFormat, 3, size);
    const auto session = pool.CreateCaptureSession(item);
    // Older versions of Windows do not know these.
    try { session.IsCursorCaptureEnabled(false); } catch (const winrt::hresult_error&) {}
    try { session.IsBorderRequired(false); } catch (const winrt::hresult_error&) {}
    session.StartCapture();

    com_ptr<IWICImagingFactory> wic;
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())));

    // A film gets a new picture only when the window shows something new, so the newest one is kept.
    com_ptr<ID3D11Texture2D> newest;
    const auto look = [&] {
        while (const auto frame = pool.TryGetNextFrame()) {
            const auto now = frame.ContentSize();
            if (now != size) {
                size = now;
                frame.Close();
                newest = nullptr;
                pool.Recreate(shared, kFormat, 3, size);
                continue;
            }
            com_ptr<ID3D11Texture2D> texture;
            const auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            check_hresult(access->GetInterface(IID_PPV_ARGS(texture.put())));
            D3D11_TEXTURE2D_DESC desc{};
            texture->GetDesc(&desc);
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = desc.MiscFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (!newest) check_hresult(device->CreateTexture2D(&desc, nullptr, newest.put()));
            context->CopyResource(newest.get(), texture.get());
            frame.Close();
        }
        return newest != nullptr;
    };
    const auto wait = [&] {
        for (const ULONGLONG until = GetTickCount64() + 3000; !look(); Sleep(5))
            if (GetTickCount64() > until) throw std::runtime_error("The window shows no picture. The game may be loading, or hang.");
    };
    wait();
    begin();
    for (; !started(); Sleep(4)) look();
    const ULONGLONG start = GetTickCount64();

    // First all pictures, then the slow work on them, so that none comes late.
    struct Picture {
        std::vector<BYTE> pixels;
        UINT width{}, height{};
    };
    std::vector<Picture> pictures;
    for (const int time : times) {
        while (static_cast<int>(GetTickCount64() - start) < time) {
            look();
            Sleep(4);
        }
        wait();
        const RECT r = inside(window, size.Width, size.Height);
        const double w = r.right - r.left, h = r.bottom - r.top;
        const UINT x = r.left + static_cast<UINT>(w * area.left), y = r.top + static_cast<UINT>(h * area.top);
        Picture p;
        p.width = std::clamp(static_cast<UINT>(w * area.width), 1u, static_cast<UINT>(r.right) - x);
        p.height = std::clamp(static_cast<UINT>(h * area.height), 1u, static_cast<UINT>(r.bottom) - y);
        D3D11_MAPPED_SUBRESOURCE data{};
        check_hresult(context->Map(newest.get(), 0, D3D11_MAP_READ, 0, &data));
        p.pixels.resize(std::size_t{p.width} * p.height * 4);
        for (UINT row = 0; row < p.height; ++row) memcpy(p.pixels.data() + std::size_t{row} * p.width * 4, static_cast<const BYTE*>(data.pData) + std::size_t{y + row} * data.RowPitch + x * 4, std::size_t{p.width} * 4);
        context->Unmap(newest.get(), 0);
        pictures.push_back(std::move(p));
    }
    session.Close();
    pool.Close();
    std::vector<std::string> out;
    for (const auto& p : pictures) out.push_back(jpeg(wic.get(), GUID_WICPixelFormat32bppBGR, p.pixels.data(), p.width * 4, p.width, p.height));
    return out;
}

// For all threads and for good: C++/WinRT keeps objects that must not outlive COM.
void need_com() {
    static const HRESULT ready = [] {
        CO_MTA_USAGE_COOKIE cookie;
        return CoIncrementMTAUsage(&cookie);
    }();
    check_hresult(ready);
}

}  // namespace

std::string jpeg(const std::string& pixels, unsigned width, unsigned height) {
    if (!width || !height || pixels.size() != std::size_t{3} * width * height) throw std::runtime_error("The game gave a broken picture.");
    try {
        need_com();
        com_ptr<IWICImagingFactory> wic;
        check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())));
        return jpeg(wic.get(), GUID_WICPixelFormat24bppBGR, reinterpret_cast<const BYTE*>(pixels.data()), width * 3, width, height);
    } catch (const winrt::hresult_error& e) {
        throw std::runtime_error("Windows could not make the picture: " + winrt::to_string(e.message()));
    }
}

std::vector<std::string> film(HWND window, const std::vector<int>& times, const Area& area, const std::function<void()>& begin, const std::function<bool()>& started) {
    if (!IsWindowVisible(window)) throw std::runtime_error("The window of the game is hidden.");
    if (IsIconic(window)) throw std::runtime_error("The window of the game is minimized, so there is no picture. Ask the user to bring it back; other windows may cover it.");
    try {
        need_com();
        return shoot(window, times, area, begin, started);
    } catch (const winrt::hresult_error& e) {
        throw std::runtime_error("Windows could not take the picture: " + winrt::to_string(e.message()));
    }
}

}  // namespace lens::mcp
