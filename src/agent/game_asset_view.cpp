#include "agent/game_asset_view.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <utility>

#include "agent/style.h"
#include "agent/thumbtack.h"
#include "common/language.h"
#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"

namespace lens {
namespace {

constexpr unsigned kSmall = 96, kLarge = 512;  // pixels
constexpr std::size_t kMostSmall = 800;        // pictures to keep; those out of view go first

ImTextureRef texture(ID3D11ShaderResourceView* view) { return ImTextureRef(static_cast<ImTextureID>(reinterpret_cast<std::intptr_t>(view))); }

// Behind pictures, to tell what is transparent.
void chequer(ImDrawList* draw, ImVec2 from, ImVec2 to, float cell) {
    draw->AddRectFilled(from, to, IM_COL32(70, 70, 74, 255));
    int row = 0;
    for (float y = from.y; y < to.y; y += cell, ++row)
        for (float x = from.x + (row % 2 ? cell : 0); x < to.x; x += cell * 2) draw->AddRectFilled(ImVec2(x, y), ImVec2(std::min(x + cell, to.x), std::min(y + cell, to.y)), IM_COL32(100, 100, 105, 255));
}

// Text that ends in "…" if there is no room for all of it. Names may contain anything, also ImGui's "##".
void cut_text(ImDrawList* draw, ImVec2 at, float room, ImU32 color, const std::string& text) {
    const auto width = [](const char* from, const char* to) { return ImGui::CalcTextSize(from, to, false).x; };
    const char *const begin = text.c_str(), *end = begin + text.size();
    if (width(begin, end) <= room) return draw->AddText(at, color, begin, end);
    const float dots = width("…", nullptr);
    while (end > begin && width(begin, end) + dots > room) {
        --end;
        while (end > begin && (static_cast<unsigned char>(*end) & 0xC0) == 0x80) --end;
    }
    draw->AddText(at, color, begin, end);
    draw->AddText(ImVec2(at.x + width(begin, end), at.y), color, "…");
}

}  // namespace

ObjectPtr GameAssetView::draw() {
    if (!begun_) choose_kind(0);
    poll();
    if (!wanted_folder_.empty()) {
        folders_.reveal(wanted_folder_);
        choose_folder(std::exchange(wanted_folder_, {}));
        show_folder_ = true;
    }
    const float font = ImGui::GetFontSize(), width = ImGui::GetContentRegionAvail().x;
    if (rt_.features().actors) {
        // Unreal knows the folders of its assets.
        ImGui::SetNextWindowSizeConstraints(ImVec2(font * 7.5f, 0), ImVec2(std::max(font * 7.5f, width * 0.4f), FLT_MAX));
        ImGui::BeginChild("folders", ImVec2(font * 14, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
        draw_kinds();
        ImGui::Separator();
        draw_folders();
    } else {
        ImGui::BeginChild("kinds", ImVec2(font * 7.5f, 0), ImGuiChildFlags_Borders);
        draw_kinds();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    const float rest = ImGui::GetContentRegionAvail().x;
    ImGui::SetNextWindowSizeConstraints(ImVec2(font * 8, 0), ImVec2(std::max(font * 8, width * 0.75f), FLT_MAX));
    ImGui::BeginChild("list", ImVec2(rest * 0.6f, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
    draw_list();
    ImGui::EndChild();
    ImGui::SameLine();
    ObjectPtr follow;
    ImGui::BeginChild("asset", ImVec2(0, 0), ImGuiChildFlags_Borders);
    draw_chosen(follow);
    ImGui::EndChild();
    return follow;
}

std::string GameAssetView::label() const {
    if (chosen_ < 0) return {};
    const GameAsset& a = assets_[static_cast<std::size_t>(chosen_)];
    return a.name + " : " + a.type;
}

void GameAssetView::choose_kind(std::size_t kind) {
    kind_ = kind;
    refresh();
}

void GameAssetView::refresh() {
    begun_ = true;
    assets_.clear();
    matching_.clear();
    folders_.clear();
    found_ = 0;
    loaded_ = 0;
    error_.clear();
    message_.clear();
    choose(-1);
    // Another object may have got the place of one that is gone.
    shown_.clear();
    small_job_.cancel();
    load_job_.cancel();
    asked_ = nullptr;
    wanted_ = nullptr;
    list_job_.start([source = source_, kind = kind_] { return source->list(kind, true); });
}

void GameAssetView::choose_folder(std::string key) {
    folder_ = std::move(key);
    filter();
}

void GameAssetView::choose(int index) {
    chosen_ = index;
    message_.clear();
    look();
}

void GameAssetView::look() {
    large_.Reset();
    picture_ = {};
    details_ = {};
    large_job_.cancel();
    details_job_.cancel();
    const ObjectPtr object = selected();
    if (!object) return;
    details_job_.start([source = source_, object] { return source->details(object); });
    if (kind().pictures) large_job_.start([source = source_, object] { return source->picture(object, kLarge, false); });
}

void GameAssetView::filter() {
    matching_.clear();
    folders_.clear();
    found_ = 0;
    for (std::size_t i = 0; i < assets_.size(); ++i) {
        const GameAsset& a = assets_[i];
        if (only_loaded_ && !a.object) continue;
        if (!contains(a.path.empty() ? a.name : a.path, search_)) continue;
        ++found_;
        const std::string_view folder = FolderTree::folder_of(a.path);
        folders_.add(folder);
        if (FolderTree::within(FolderTree::key_of(folder), folder_)) matching_.push_back(static_cast<int>(i));
    }
    folders_.list();
}

void GameAssetView::poll() {
    if (AssetPart part; list_job_.take(part)) {
        for (const auto& a : part.assets) loaded_ += a.object != nullptr;
        assets_.insert(assets_.end(), std::make_move_iterator(part.assets.begin()), std::make_move_iterator(part.assets.end()));
        if (error_.empty()) error_ = part.error;
        if (!part.done) {
            list_job_.start([source = source_, kind = kind_] { return source->list(kind, false); });
        } else {
            // Nothing can be chosen before this, so no index changes under it.
            std::stable_sort(assets_.begin(), assets_.end(), [](const GameAsset& a, const GameAsset& b) {
                if (const int order = _stricmp(a.name.c_str(), b.name.c_str())) return order < 0;
                return a.path < b.path;
            });
            filter();
            // Another kind may have nothing in the folder that was chosen for the last one.
            if (matching_.empty() && !folder_.empty()) choose_folder({});
        }
    }
    if (AssetPicture p; small_job_.take(p)) {
        Shown& s = shown_[asked_];
        s.ready = true;
        s.shape = p.shape;
        s.view = upload(p);
        s.failed = !s.view;
        s.drawn = ImGui::GetFrameCount();
        asked_ = nullptr;
    }
    // One at a time, so that the game stays smooth.
    if (wanted_ && !small_job_.pending() && !list_job_.pending() && !large_job_.pending()) {
        asked_ = wanted_->identity();
        small_job_.start([source = source_, object = wanted_] { return source->picture(object, kSmall, true); });
    }
    wanted_ = nullptr;
    if (shown_.size() > kMostSmall) {
        const int now = ImGui::GetFrameCount();
        std::erase_if(shown_, [&](const auto& s) { return s.second.drawn < now - 1; });
    }
    if (large_job_.take(picture_)) {
        large_ = upload(picture_);
        picture_.pixels = {};
    }
    details_job_.take(details_);
    if (Loaded l; load_job_.take(l) && chosen_ >= 0) {
        GameAsset& a = assets_[static_cast<std::size_t>(chosen_)];
        bad_ = !l.error.empty();
        message_ = std::move(l.error);
        if (!bad_ && a.path == l.asset.path) {
            loaded_ += !a.object;
            a = std::move(l.asset);
            look();
        }
    }
}

Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> GameAssetView::upload(const AssetPicture& p) const {
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> out;
    if (!device_ || p.pixels.empty()) return out;
    std::vector<std::uint8_t> solid;
    const bool empty = all_clear(p);
    if (empty) {
        solid = p.pixels;
        for (std::size_t i = 3; i < solid.size(); i += 4) solid[i] = 255;
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = p.width;
    desc.Height = p.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data{empty ? solid.data() : p.pixels.data(), 4 * p.width, 0};
    Microsoft::WRL::ComPtr<ID3D11Texture2D> made;
    if (SUCCEEDED(device_->CreateTexture2D(&desc, &data, &made))) device_->CreateShaderResourceView(made.Get(), nullptr, &out);
    return out;
}

void GameAssetView::draw_kinds() {
    const auto& kinds = source_->kinds();
    for (std::size_t i = 0; i < kinds.size(); ++i)
        if (ImGui::Selectable(tr(kinds[i].english, kinds[i].chinese), i == kind_) && i != kind_) choose_kind(i);
}

void GameAssetView::draw_folders() {
    ImGui::BeginChild("tree", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    const auto count = [](std::size_t n) {
        ImGui::SameLine();
        ImGui::TextColored(kDim, "%zu", n);
    };
    if (list_job_.pending()) return ImGui::EndChild();
    if (ImGui::Selectable(tr("All folders###all", "所有文件夹###all"), folder_.empty(), ImGuiSelectableFlags_None, ImVec2(ImGui::CalcTextSize(tr("All folders", "所有文件夹")).x, 0)) && !folder_.empty()) choose_folder({});
    count(found_);
    const auto& rows = folders_.rows();
    std::string toggled, chosen;
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()));
    if (show_folder_)
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].key == folder_) clipper.IncludeItemByIndex(static_cast<int>(i));
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const FolderTree::Row& r = rows[static_cast<std::size_t>(i)];
            const float indent = static_cast<float>(r.depth) * ImGui::GetFontSize() * 0.8f;
            if (indent > 0) ImGui::Indent(indent);
            ImGui::PushID(r.key.c_str());
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
            if (!r.children) flags |= ImGuiTreeNodeFlags_Leaf;
            if (r.key == folder_) flags |= ImGuiTreeNodeFlags_Selected;
            ImGui::SetNextItemOpen(r.open);
            ImGui::TreeNodeEx("##folder", flags, "%s", r.name.c_str());
            if (ImGui::IsItemToggledOpen()) toggled = r.key;
            else if (ImGui::IsItemClicked()) chosen = r.key;
            if (show_folder_ && r.key == folder_) {
                ImGui::SetScrollHereY();
                show_folder_ = false;
            }
            count(r.count);
            ImGui::PopID();
            if (indent > 0) ImGui::Unindent(indent);
        }
    show_folder_ = false;
    // Both make new rows.
    if (!toggled.empty()) folders_.toggle(toggled);
    else if (!chosen.empty() && chosen != folder_) choose_folder(std::move(chosen));
    ImGui::EndChild();
}

void GameAssetView::draw_list() {
    if (ImGui::Button(tr("Refresh###again", "刷新###again"))) refresh();
    ImGui::SetItemTooltip("%s", tr("Looks again for what the game has loaded", "重新查找游戏已加载的资源"));
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (list_job_.pending()) ImGui::TextColored(kDim, tr("Searching… %zu", "查找中… %zu"), assets_.size());
    else if (matching_.size() != assets_.size()) ImGui::TextColored(kDim, tr("%zu of %zu", "%zu / %zu 个"), matching_.size(), assets_.size());
    else if (loaded_ != assets_.size()) ImGui::TextColored(kDim, tr("%zu, of which %zu are loaded", "%zu 个，已加载 %zu 个"), assets_.size(), loaded_);
    else ImGui::TextColored(kDim, tr("%zu loaded", "已加载 %zu 个"), assets_.size());
    if (loaded_ != assets_.size()) {
        ImGui::SameLine();
        if (ImGui::Checkbox(tr("Only loaded###only", "只看已加载###only"), &only_loaded_)) filter();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##search", tr("Search…", "搜索…"), &search_) && !list_job_.pending()) filter();
    if (!error_.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kBad, "%s", error_.c_str());
        ImGui::PopTextWrapPos();
    }
    ImGui::BeginChild("assets");
    if (!list_job_.pending() && matching_.empty() && found_) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kDim, tr("Nothing in this folder, but %zu in others", "这个文件夹里没有，其他文件夹里有 %zu 个"), found_);
        ImGui::PopTextWrapPos();
    }
    if (!list_job_.pending() && assets_.empty() && error_.empty()) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextColored(kDim, "%s", tr("The game has loaded none of these. Try again in a level.", "游戏现在没有加载这类资源，可以进入关卡后再刷新。"));
        ImGui::PopTextWrapPos();
    }
    const ImGuiStyle& style = ImGui::GetStyle();
    const int count = static_cast<int>(matching_.size());
    if (kind().pictures && device_) {
        const float room = ImGui::GetContentRegionAvail().x, least = ImGui::GetFontSize() * 5.5f;
        const int columns = std::max(1, static_cast<int>((room + style.ItemSpacing.x) / (least + style.ItemSpacing.x)));
        const float width = std::floor((room - style.ItemSpacing.x * static_cast<float>(columns - 1)) / static_cast<float>(columns)), side = std::min(width, least * 1.3f), line = side + ImGui::GetTextLineHeight() + style.ItemSpacing.y * 2;
        move_by_keys(columns, line);
        ImGuiListClipper clipper;
        clipper.Begin((count + columns - 1) / columns, line);
        while (clipper.Step())
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
                for (int i = row * columns; i < std::min(count, (row + 1) * columns); ++i) {
                    if (i % columns) ImGui::SameLine();
                    draw_tile(matching_[static_cast<std::size_t>(i)], width, side);
                }
    } else {
        const float line = ImGui::GetTextLineHeightWithSpacing();
        move_by_keys(1, line);
        ImGuiListClipper clipper;
        clipper.Begin(count, line);
        while (clipper.Step())
            for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) draw_row(matching_[static_cast<std::size_t>(i)]);
    }
    ImGui::EndChild();
}

void GameAssetView::move_by_keys(int columns, float line) {
    if (matching_.empty() || !ImGui::IsWindowFocused() || ImGui::GetIO().WantTextInput) return;
    int step = columns * (static_cast<int>(ImGui::IsKeyPressed(ImGuiKey_DownArrow)) - static_cast<int>(ImGui::IsKeyPressed(ImGuiKey_UpArrow)));
    if (columns > 1) step += static_cast<int>(ImGui::IsKeyPressed(ImGuiKey_RightArrow)) - static_cast<int>(ImGui::IsKeyPressed(ImGuiKey_LeftArrow));
    if (!step) return;
    const auto it = std::find(matching_.begin(), matching_.end(), chosen_);
    const int next = it == matching_.end() ? 0 : static_cast<int>(it - matching_.begin()) + step;
    if (next < 0 || next >= static_cast<int>(matching_.size())) return;
    choose(matching_[static_cast<std::size_t>(next)]);
    const float top = static_cast<float>(next / columns) * line, height = ImGui::GetWindowHeight();
    if (top < ImGui::GetScrollY()) ImGui::SetScrollY(top);
    else if (top + line > ImGui::GetScrollY() + height) ImGui::SetScrollY(top + line - height);
}

std::string GameAssetView::tip(const GameAsset& a) const { return (a.path.empty() ? a.name : a.path) + "\n" + (a.object ? a.type : tr("Not loaded", "未加载")); }

void GameAssetView::draw_tile(int index, float width, float side) {
    const GameAsset& a = assets_[static_cast<std::size_t>(index)];
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::PushID(index);
    const ImVec2 at = ImGui::GetCursorScreenPos(), size(width, side + style.ItemSpacing.y + ImGui::GetTextLineHeight());
    if (ImGui::Selectable("##asset", chosen_ == index, ImGuiSelectableFlags_None, size)) choose(index);
    const bool visible = ImGui::IsItemVisible();
    menu(index);
    if (visible) {
        ImGui::SetItemTooltip("%s", tip(a).c_str());
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float pad = 2, box = side - pad * 2;
        const ImVec2 middle(at.x + width / 2, at.y + side / 2);
        Shown* s = nullptr;
        if (a.object) {
            s = &shown_[a.object->identity()];
            s->drawn = ImGui::GetFrameCount();
            if (!s->ready && !wanted_ && asked_ != a.object->identity()) wanted_ = a.object;
        }
        if (s && s->view) {
            const float w = box * std::min(1.0f, s->shape), h = box * std::min(1.0f, 1 / s->shape);
            const ImVec2 from(middle.x - w / 2, middle.y - h / 2), to(middle.x + w / 2, middle.y + h / 2);
            chequer(draw, from, to, ImGui::GetFontSize() / 2);
            draw->AddImage(texture(s->view.Get()), from, to);
        } else {
            draw->AddRect(ImVec2(middle.x - box / 2, middle.y - box / 2), ImVec2(middle.x + box / 2, middle.y + box / 2), ImGui::GetColorU32(ImGuiCol_Border));
            const char* text = !a.object ? tr("not loaded", "未加载") : s->failed ? tr("no picture", "无预览") : "";
            const ImVec2 room = ImGui::CalcTextSize(text);
            draw->AddText(ImVec2(middle.x - room.x / 2, middle.y - room.y / 2), ImGui::GetColorU32(ImGuiCol_TextDisabled), text);
        }
        cut_text(draw, ImVec2(at.x + pad, at.y + side), width - pad * 2, ImGui::GetColorU32(a.object ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : kDim), a.name.empty() ? tr("(no name)", "（无名称）") : a.name);
    }
    ImGui::PopID();
}

void GameAssetView::draw_row(int index) {
    const GameAsset& a = assets_[static_cast<std::size_t>(index)];
    ImGui::PushID(index);
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float room = ImGui::GetContentRegionAvail().x, name = room * 0.7f;
    if (ImGui::Selectable("##asset", chosen_ == index)) choose(index);
    menu(index);
    ImGui::SetItemTooltip("%s", tip(a).c_str());
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImU32 dim = ImGui::GetColorU32(kDim);
    cut_text(draw, at, name - ImGui::GetStyle().ItemSpacing.x, a.object ? ImGui::GetColorU32(ImGuiCol_Text) : dim, a.name.empty() ? tr("(no name)", "（无名称）") : a.name);
    cut_text(draw, ImVec2(at.x + name, at.y), room - name, dim, a.object ? a.type : tr("not loaded", "未加载"));
    ImGui::PopID();
}

// Right-click menu of the item just drawn.
void GameAssetView::menu(int index) {
    if (!ImGui::BeginPopupContextItem("##menu")) return;
    const GameAsset& a = assets_[static_cast<std::size_t>(index)];
    if (ImGui::MenuItem(tr("Copy path", "复制路径"))) copy_code(index);
    ImGui::SetItemTooltip("%s", tr("Lua that gives this asset. Paste it into a script or the console", "一段能取得这个资源的 Lua，可以直接粘贴到脚本或控制台"));
    if (ImGui::MenuItem(tr("Copy name", "复制名字"))) ImGui::SetClipboardText(a.name.c_str());
    if (!a.path.empty() && ImGui::MenuItem(tr("Copy path as text", "复制纯路径"))) ImGui::SetClipboardText(a.path.c_str());
    if (!a.path.empty() && ImGui::MenuItem(tr("Show its folder", "转到所在文件夹"))) wanted_folder_ = FolderTree::key_of(FolderTree::folder_of(a.path));
    ImGui::EndPopup();
}

void GameAssetView::copy_code(int index) {
    if (index != chosen_) choose(index);
    const GameAsset& a = assets_[static_cast<std::size_t>(index)];
    const std::string code = lua_code(a);
    ImGui::SetClipboardText(code.c_str());
    message_ = tr("Copied: ", "已复制：") + code;
    bad_ = false;
    if (!a.path.empty()) return;
    const auto same = std::count_if(assets_.begin(), assets_.end(), [&](const GameAsset& b) { return b.name == a.name && b.cls == a.cls; });
    if (same > 1) message_ += "\n" + std::to_string(same) + tr(" assets have this name; the script gets one of them. all() instead of find() gives every one", " 个资源同名，脚本会得到其中一个；把 find 换成 all 可以得到全部");
}

void GameAssetView::draw_chosen(ObjectPtr& follow) {
    ImGui::PushTextWrapPos(0);
    if (chosen_ < 0) {
        ImGui::TextColored(kDim, "%s", tr("Select an asset", "选择一个资源"));
        if (!rt_.features().actors) ImGui::TextColored(kDim, "%s", tr("The list has what the game has loaded by now. Others appear when the game needs them, for example in another level.", "列表里是游戏目前已加载的资源。其他的要等游戏用到才会出现，例如换一个关卡。"));
        ImGui::PopTextWrapPos();
        return;
    }
    const GameAsset a = assets_[static_cast<std::size_t>(chosen_)];
    ImGui::TextUnformatted(a.name.empty() ? tr("(no name)", "（无名称）") : a.name.c_str());
    if (!a.type.empty()) ImGui::TextColored(kDim, "%s", a.type.c_str());
    if (!a.path.empty()) ImGui::TextColored(kDim, "%s", a.path.c_str());
    const bool gone = a.object && !details_job_.pending() && !details_.alive;
    if (a.object && !gone) {
        if (ImGui::Button(tr("Inspect###inspect", "查看字段###inspect"))) follow = a.object;
        ImGui::SetItemTooltip("%s", tr("Shows its fields and methods. In scripts, Lens.selected() is the selected asset", "查看它的字段和方法。脚本里可以用 Lens.selected() 得到选中的资源"));
        ImGui::SameLine();
    } else if (!a.path.empty()) {
        ImGui::BeginDisabled(load_job_.pending());
        if (ImGui::Button(tr("Load###load", "加载###load")))
            load_job_.start([source = source_, path = a.path] {
                Loaded l;
                l.asset = source->load(path, l.error);
                return l;
            });
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("%s", tr("Has the game load it from its files. It may stop for a moment", "让游戏从文件里加载它，可能会卡顿一下"));
        ImGui::SameLine();
    }
    if (ImGui::Button(tr("Copy path###copy", "复制路径###copy"))) copy_code(chosen_);
    ImGui::SetItemTooltip("%s", tr("Lua that gives this asset. Paste it into a script or the console", "一段能取得这个资源的 Lua，可以直接粘贴到脚本或控制台"));
    if (!message_.empty()) ImGui::TextColored(bad_ ? kBad : kGood, "%s", message_.c_str());
    if (gone) ImGui::TextColored(kWarn, "%s", tr("The game has unloaded it", "游戏已经卸载了它"));

    if (large_) {
        const float room = ImGui::GetContentRegionAvail().x, most = std::max(ImGui::GetFontSize() * 6, ImGui::GetContentRegionAvail().y * 0.6f);
        const float width = std::min(room, most * picture_.shape), height = width / picture_.shape;
        const ImVec2 at = ImGui::GetCursorScreenPos();
        chequer(ImGui::GetWindowDrawList(), at, ImVec2(at.x + width, at.y + height), ImGui::GetFontSize() / 2);
        ImGui::Image(texture(large_.Get()), ImVec2(width, height));
    } else if (!picture_.error.empty() && !gone) ImGui::TextColored(kDim, "%s", picture_.error.c_str());
    if (!picture_.from.empty()) ImGui::TextColored(kDim, "%s%s", tr("Texture: ", "贴图："), picture_.from.c_str());
    ImGui::PopTextWrapPos();

    if (!details_.facts.empty() && ImGui::BeginTable("facts", 2, ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
        for (const auto& [name, value] : details_.facts) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(kDim, "%s", name.c_str());
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", value.c_str());
        }
        ImGui::EndTable();
    }
    if (!details_.text.empty()) {
        ImGui::Separator();
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(details_.text.c_str());
        ImGui::PopTextWrapPos();
    }
}

}  // namespace lens
