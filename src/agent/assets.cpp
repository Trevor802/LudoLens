#include "agent/assets.h"

#include <windows.h>

#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <system_error>
#include <utility>

#include "common/language.h"
#include "script/files.h"
#include "script/folders.h"

namespace lens::assets {
namespace {

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

std::string extension(const std::string& file) {
    const std::size_t dot = file.rfind('.'), slash = file.rfind('/');
    return dot == file.npos || (slash != file.npos && dot < slash) ? "" : file.substr(dot);
}

}  // namespace

std::vector<Asset> list(const fs::path& root) {
    std::vector<Asset> out;
    std::error_code error;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
        std::error_code failed;
        if (!it->is_regular_file(failed) || failed) continue;
        const DWORD attributes = GetFileAttributesW(it->path().c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || attributes & FILE_ATTRIBUTE_HIDDEN) continue;  // Thumbs.db and the like
        Asset asset;
        asset.time = it->last_write_time(failed);
        if (failed) continue;
        asset.bytes = it->file_size(failed);
        if (failed) continue;
        asset.file = script::utf8(it->path().lexically_relative(root));
        std::replace(asset.file.begin(), asset.file.end(), '\\', '/');
        out.push_back(std::move(asset));
    }
    std::sort(out.begin(), out.end(), [](const Asset& a, const Asset& b) { return a.file < b.file; });
    return out;
}

bool is_picture(const std::string& file) {
    const std::string end = extension(file);
    for (const char* known : {".png", ".jpg", ".jpeg", ".bmp"})
        if (_stricmp(end.c_str(), known) == 0) return true;
    return false;
}

std::string size_text(std::uintmax_t bytes) {
    char text[32];
    if (bytes < 1024) std::snprintf(text, sizeof(text), "%u B", static_cast<unsigned>(bytes));
    else if (bytes < 1024 * 1024) std::snprintf(text, sizeof(text), "%.0f KB", bytes / 1024.0);
    else std::snprintf(text, sizeof(text), "%.1f MB", bytes / 1024.0 / 1024.0);
    return text;
}

std::string code(const std::string& file) {
    std::string out = "Lens.assets .. '/";
    for (const char c : file) {
        if (c == '\'') out += '\\';
        out += c;
    }
    return out + "'";
}

std::string stem(const std::string& file) {
    const std::size_t slash = file.rfind('/');
    const std::string name = slash == file.npos ? file : file.substr(slash + 1);
    return name.substr(0, name.size() - extension(name).size());
}

std::string rename(const fs::path& root, const std::string& file, const std::string& name) {
    if (!script::is_file_name(name + extension(file)) || name.empty()) return tr("Windows does not allow this name", "Windows 不允许这个名字");
    const fs::path from = root / script::from_utf8(file), to = from.parent_path() / script::from_utf8(name + extension(file));
    if (from == to) return {};
    // Unlike rename() of the standard library this never replaces another file, and it can change the case alone.
    if (MoveFileExW(from.c_str(), to.c_str(), 0)) return {};
    const DWORD error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS) return tr("There is a file with this name", "已经有同名的文件");
    return tr("Cannot rename the file: ", "无法改名：") + std::string("win32 ") + std::to_string(error);
}

Picture read_picture(const fs::path& path, unsigned most) {
    Picture out;
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    UINT width = 0, height = 0;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&width, &height)) || !width || !height) return out;
    const double scale = std::min(1.0, static_cast<double>(most) / std::max(width, height));
    const UINT w = std::max(1u, static_cast<UINT>(width * scale)), h = std::max(1u, static_cast<UINT>(height * scale));
    std::vector<std::uint8_t> pixels(std::size_t{4} * w * h);
    if (FAILED(factory->CreateFormatConverter(&converter)) || FAILED(factory->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), w, h, WICBitmapInterpolationModeFant)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||  // last: the scaler may change the order of colours
        FAILED(converter->CopyPixels(nullptr, 4 * w, static_cast<UINT>(pixels.size()), pixels.data()))) return out;
    out.width = width;
    out.height = height;
    out.small_width = w;
    out.small_height = h;
    out.pixels = std::move(pixels);
    return out;
}

Worker::~Worker() {
    {
        std::lock_guard lock(mutex_);
        ending_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

std::vector<Picture> Worker::take_pictures() {
    std::lock_guard lock(mutex_);
    return std::exchange(pictures_, {});
}

std::string Worker::take_failed() {
    std::lock_guard lock(mutex_);
    return std::exchange(failed_, {});
}

void Worker::add(Job job) {
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    wake_.notify_all();
}

void Worker::work() {
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    std::unique_lock lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return ending_ || !jobs_.empty(); });
        if (ending_) break;
        const Job job = std::move(jobs_.front());
        jobs_.pop_front();
        lock.unlock();
        const fs::path path = root_ / script::from_utf8(job.asset.file);
        const bool kept = job.remove && !script::recycle(path);
        Picture picture = job.remove ? Picture{} : read_picture(path, 128);
        picture.asset = job.asset;
        lock.lock();
        if (kept) failed_ = job.asset.file;
        if (!job.remove) pictures_.push_back(std::move(picture));
    }
    lock.unlock();
    if (com) CoUninitialize();
}

}  // namespace lens::assets
