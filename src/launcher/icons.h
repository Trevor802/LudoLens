#pragma once
#include <d3d11.h>
#include <wrl/client.h>

#include <filesystem>
#include <map>

namespace launcher {

// The icons of programs as textures. They are read when they are first asked for, one per frame.
class Icons {
public:
    explicit Icons(ID3D11Device* device) : device_(device) {}

    void new_frame() { busy_ = false; }
    // `size` is in pixels. Null if the program has no icon, or not yet.
    ID3D11ShaderResourceView* get(const std::filesystem::path& exe, int size);

private:
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> load(const std::filesystem::path& exe, int size) const;

    ID3D11Device* const device_;
    std::map<std::filesystem::path, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> known_;
    bool busy_ = false;
};

}  // namespace launcher
