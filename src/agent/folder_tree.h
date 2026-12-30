#pragma once
#include <cctype>
#include <cstddef>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lens {

// The folders of assets such as /Game/Meshes/Rock.Rock, as rows of a tree. The engine ignores the case of paths.
class FolderTree {
public:
    struct Row {
        std::string key, name;
        int depth = 0;
        std::size_t count = 0;  // assets in it and beneath
        bool children = false, open = false;
    };

    // Compares and sorts paths of folders: a folder comes right before what is in it.
    static std::string key_of(std::string_view folder) {
        std::string key(folder);
        for (char& c : key) c = c == '/' ? '\x01' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return key;
    }
    // The folder of an asset. Without the name; objects inside of others may have more of "/" in theirs.
    static std::string_view folder_of(std::string_view asset) {
        const std::string_view file = asset.substr(0, asset.find_first_of(".:"));
        const std::size_t end = file.rfind('/');
        return end == file.npos ? std::string_view{} : file.substr(0, end);
    }
    // All folders are within "", the key of the whole tree.
    static bool within(std::string_view key, std::string_view outer) { return key.starts_with(outer) && (key.size() == outer.size() || outer.empty() || key[outer.size()] == '\x01'); }

    void clear() {
        folders_.clear();
        list();
    }
    void add(std::string_view folder, std::size_t count = 1) {
        for (std::size_t end = 0; end < folder.size();) {
            end = folder.find('/', end + 1);
            if (end == folder.npos) end = folder.size();
            const std::string_view part = folder.substr(0, end);
            Folder& f = folders_[key_of(part)];
            if (f.name.empty()) f.name = part.substr(part.rfind('/') + 1);
            f.count += count;
        }
    }
    // Makes the rows; call it after the last add().
    void list() {
        rows_.clear();
        std::string closed;
        for (auto it = folders_.begin(); it != folders_.end(); ++it) {
            const auto& [key, folder] = *it;
            if (!closed.empty() && within(key, closed)) continue;
            Row r{key, folder.name, depth(key), folder.count};
            const auto next = std::next(it);
            r.children = next != folders_.end() && within(next->first, key);
            r.open = r.children && is_open(key);
            closed = r.open ? std::string{} : key;
            rows_.push_back(std::move(r));
        }
    }
    void toggle(const std::string& key) {
        if (!toggled_.erase(key)) toggled_.insert(key);
        list();
    }
    // Opens all that a folder is in.
    void reveal(const std::string& key) {
        for (std::size_t end = key.find('\x01', 1); end != key.npos; end = key.find('\x01', end + 1))
            if (const std::string outer = key.substr(0, end); !is_open(outer) && !toggled_.erase(outer)) toggled_.insert(outer);
        list();
    }
    const std::vector<Row>& rows() const { return rows_; }

private:
    struct Folder {
        std::string name;
        std::size_t count = 0;
    };
    static int depth(std::string_view key) {
        int n = -1;
        for (const char c : key) n += c == '\x01';
        return n < 0 ? 0 : n;
    }
    // At first only the game's own folder is open, not those of the engine and its plug-ins.
    bool is_open(const std::string& key) const { return toggled_.contains(key) != (key == "\x01game"); }

    std::map<std::string, Folder> folders_;  // by key
    std::set<std::string> toggled_;          // those that are not as at first
    std::vector<Row> rows_;                  // without what is in closed ones
};

}  // namespace lens
