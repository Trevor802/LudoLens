#include "launcher/icons.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace launcher {
namespace {

using Pixel = std::array<std::uint8_t, 4>;  // blue, green, red, alpha

std::vector<Pixel> pixels_of(HBITMAP bitmap, int size) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = size;
    info.bmiHeader.biHeight = -size;  // from the top
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    std::vector<Pixel> out(static_cast<std::size_t>(size) * size);
    const HDC screen = GetDC(nullptr);
    const int lines = GetDIBits(screen, bitmap, 0, size, out.data(), &info, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screen);
    if (lines != size) out.clear();
    return out;
}

std::vector<Pixel> pixels_of(HICON icon, int size) {
    ICONINFO parts{};
    if (!GetIconInfo(icon, &parts)) return {};
    std::vector<Pixel> out;
    if (parts.hbmColor) out = pixels_of(parts.hbmColor, size);
    if (std::all_of(out.begin(), out.end(), [](const Pixel& p) { return !p[3]; })) {  // an old one: the mask is white where nothing is
        const std::vector<Pixel> mask = pixels_of(parts.hbmMask, size);
        for (std::size_t i = 0; i < out.size(); ++i) out[i][3] = i < mask.size() && mask[i][0] ? 0 : 255;
    }
    if (parts.hbmColor) DeleteObject(parts.hbmColor);
    if (parts.hbmMask) DeleteObject(parts.hbmMask);
    return out;
}

// Averages what falls into each pixel, by its opacity, so that edges do not turn dark.
std::vector<Pixel> shrink(const std::vector<Pixel>& from, int big, int size) {
    std::vector<Pixel> out(static_cast<std::size_t>(size) * size);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const int left = x * big / size, right = std::max(left + 1, (x + 1) * big / size), top = y * big / size, bottom = std::max(top + 1, (y + 1) * big / size);
            std::uint32_t sum[3]{}, alpha = 0;
            for (int v = top; v < bottom; ++v)
                for (int u = left; u < right; ++u) {
                    const Pixel& p = from[static_cast<std::size_t>(v) * big + u];
                    for (int c = 0; c < 3; ++c) sum[c] += p[c] * p[3];
                    alpha += p[3];
                }
            Pixel& to = out[static_cast<std::size_t>(y) * size + x];
            for (int c = 0; c < 3; ++c) to[c] = static_cast<std::uint8_t>(alpha ? sum[c] / alpha : 0);
            to[3] = static_cast<std::uint8_t>(alpha / ((right - left) * (bottom - top)));
        }
    return out;
}

}  // namespace

ID3D11ShaderResourceView* Icons::get(const std::filesystem::path& exe, int size) {
    auto it = known_.find(exe);
    if (it == known_.end()) {
        if (busy_) return nullptr;
        busy_ = true;
        it = known_.emplace(exe, load(exe, size)).first;
    }
    return it->second.Get();
}

Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> Icons::load(const std::filesystem::path& exe, int size) const {
    constexpr int kBig = 256;
    HICON icon = nullptr;
    UINT id = 0;
    const UINT found = PrivateExtractIconsW(exe.c_str(), 0, kBig, kBig, &icon, &id, 1, LR_DEFAULTCOLOR);
    if (!found || found == UINT_MAX || !icon) return {};
    std::vector<Pixel> pixels = pixels_of(icon, kBig);
    DestroyIcon(icon);
    if (pixels.empty()) return {};
    pixels = shrink(pixels, kBig, size);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = size;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), static_cast<UINT>(size * sizeof(Pixel)), 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    if (SUCCEEDED(device_->CreateTexture2D(&desc, &data, &texture))) device_->CreateShaderResourceView(texture.Get(), nullptr, &view);
    return view;
}

}  // namespace launcher
