#pragma once
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// The files in the assets folder. LudoLens only keeps them; scripts load them with functions of the engine.
namespace lens::assets {

struct Asset {
    std::string file;  // the path within the folder, with slashes: "Supraland/wall.png"
    std::uintmax_t bytes = 0;
    std::filesystem::file_time_type time{};
    bool operator==(const Asset&) const = default;
};

std::vector<Asset> list(const std::filesystem::path& root);  // sorted
bool is_picture(const std::string& file);                    // by its name
std::string size_text(std::uintmax_t bytes);
// What to write in a script for the path of the file.
std::string code(const std::string& file);
// Gives a file another name in the same folder; it keeps its extension. Returns the error, or an empty string.
std::string rename(const std::filesystem::path& root, const std::string& file, const std::string& name);
// The part of a file's name before the extension.
std::string stem(const std::string& file);

struct Picture {
    Asset asset;
    unsigned width = 0, height = 0;    // of the file; 0 if it cannot be read
    unsigned small_width = 0, small_height = 0;
    std::vector<std::uint8_t> pixels;  // of the small one: RGBA
};
Picture read_picture(const std::filesystem::path& path, unsigned most);  // needs COM

// Does what takes a moment on its own thread, so that the panel stays smooth.
class Worker {
public:
    explicit Worker(std::filesystem::path root) : root_(std::move(root)), thread_([this] { work(); }) {}
    ~Worker();
    Worker(const Worker&) = delete;
    void make_small(const Asset& asset) { add({asset, false}); }
    void remove(const std::string& file) { add({{file}, true}); }  // moves it to the recycle bin
    std::vector<Picture> take_pictures();
    std::string take_failed();  // a file that could not be removed

private:
    struct Job { Asset asset; bool remove; };
    void add(Job job);
    void work();

    const std::filesystem::path root_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> jobs_;
    std::vector<Picture> pictures_;
    std::string failed_;
    bool ending_ = false;
    std::thread thread_;
};

}  // namespace lens::assets
