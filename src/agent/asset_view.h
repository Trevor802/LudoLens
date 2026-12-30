#pragma once
#include <d3d11.h>
#include <windows.h>
#include <wrl/client.h>

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "agent/assets.h"
#include "script/host.h"

namespace lens {

// Lists the files in the assets folder, or in that of a mod. What happens with them in the game is up to scripts.
class AssetView {
public:
    // `device` draws the panel; without one there are no small pictures.
    AssetView(const script::ScriptHost& host, ID3D11Device* device) : host_(host), device_(device), games_(script::game_names()) { choose(""); }
    ~AssetView() { if (import_) CloseHandle(import_); }
    AssetView(const AssetView&) = delete;
    void draw(bool look_only);  // `look_only`: just the list, to be seen during play
    void choose(std::string mod);  // shows the files of a mod, or those for all scripts if it is empty

private:
    struct Shown {
        assets::Asset asset;  // the version of the file that this belongs to
        bool ready = false;
        unsigned width = 0, height = 0;
        float small_width = 0, small_height = 0;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    };

    void refresh();
    void toolbar();
    void import();
    // Shows what is in a folder, given by its path, which ends with a slash unless it is empty.
    void folder(const std::string& path);
    void row(const assets::Asset& asset, const char* name);
    void menu(const assets::Asset& asset);

    std::filesystem::path target() const;  // where new files go
    void chooser();

    const script::ScriptHost& host_;
    std::string mod_;  // whose files these are, or empty
    std::filesystem::path folder_;
    ID3D11Device* const device_;
    const std::vector<std::string> games_;  // what the running game is called
    std::vector<assets::Asset> assets_;
    std::map<std::string, Shown> shown_;
    std::string search_, message_, name_, copied_;
    double looked_ = -1, copied_at_ = 0;
    bool bad_ = false;
    HANDLE import_ = nullptr;  // the program that asks for files
    std::unique_ptr<assets::Worker> worker_;
};

}  // namespace lens
