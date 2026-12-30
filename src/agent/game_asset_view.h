#pragma once
#include <d3d11.h>
#include <wrl/client.h>

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "agent/folder_tree.h"
#include "agent/game_assets.h"
#include "agent/main_thread.h"

namespace lens {

// The page with the assets of the game: their kinds, those of one kind, and one of them.
class GameAssetView {
public:
    // `device` draws the panel; without one there are no pictures.
    GameAssetView(IRuntime& rt, ID3D11Device* device) : rt_(rt), device_(device) {}
    GameAssetView(const GameAssetView&) = delete;
    // Returns an object that is to be opened on the page for inspecting, or null.
    ObjectPtr draw();
    ObjectPtr selected() const { return chosen_ >= 0 ? assets_[static_cast<std::size_t>(chosen_)].object : nullptr; }
    std::string label() const;  // of the selected one

private:
    struct Shown {
        bool ready = false, failed = false;
        float shape = 1;
        int drawn = 0;  // the last frame in which it was
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> view;
    };
    struct Loaded {
        GameAsset asset;
        std::string error;
    };

    const AssetKind& kind() const { return source_->kinds()[kind_]; }
    void choose_kind(std::size_t kind);
    void refresh();
    void poll();
    void filter();
    void choose_folder(std::string key);
    void choose(int index);
    void look();  // at the chosen one
    void move_by_keys(int columns, float line);
    void draw_kinds();
    void draw_folders();
    void draw_list();
    void draw_tile(int index, float width, float side);
    void draw_row(int index);
    void draw_chosen(ObjectPtr& follow);
    void menu(int index);
    void copy_code(int index);
    std::string tip(const GameAsset& asset) const;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> upload(const AssetPicture& picture) const;

    IRuntime& rt_;
    ID3D11Device* const device_;
    const std::shared_ptr<GameAssets> source_ = std::make_shared<GameAssets>(rt_);
    std::size_t kind_ = 0;
    std::vector<GameAsset> assets_;  // sorted once all are there
    std::vector<int> matching_;      // those in the folder that the search leaves
    FolderTree folders_;             // of what the search leaves; empty if the engine tells no paths
    std::string folder_;             // key of the chosen one, or "" for all
    std::string wanted_folder_;      // to choose with the next frame, not while its list is being drawn
    bool show_folder_ = false;       // scrolls to it
    std::size_t found_ = 0;          // by the search, in all folders
    std::size_t loaded_ = 0;
    std::string search_, error_, message_;
    bool bad_ = false, begun_ = false, only_loaded_ = false;
    int chosen_ = -1;

    std::unordered_map<const void*, Shown> shown_;  // by identity
    const void* asked_ = nullptr;                   // whose small picture is being made
    ObjectPtr wanted_;                              // the first one in view that has none
    AssetPicture picture_;                          // of the chosen one, without its pixels
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> large_;
    AssetDetails details_;

    Async<AssetPart> list_job_;
    Async<AssetPicture> small_job_, large_job_;
    Async<AssetDetails> details_job_;
    Async<Loaded> load_job_;
};

}  // namespace lens
