#pragma once
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "agent/editor_view.h"
#include "agent/script_ui.h"
#include "script/host.h"

namespace lens {

// Lists the mods with their files and turns them on and off.
class ModView {
public:
    ModView(IRuntime& rt, script::ScriptHost& host, EditorView& editor) : rt_(rt), host_(host), editor_(editor), games_(script::game_names()) {}
    ~ModView();
    ModView(const ModView&) = delete;
    void draw(bool look_only);  // `look_only`: just the list, to be seen during play
    // The mod whose files the user wants to see, if any.
    std::optional<std::string> take_assets() { return std::exchange(assets_, std::nullopt); }

private:
    void toolbar();
    std::filesystem::path new_folder();  // for what the injector program hands over
    void give(const script::Mod& mod);  // asks where to put a zip of a mod
    void given();                       // tells how that went
    void pick();     // asks for the zip of a mod
    void package();  // what is in it, before it is installed
    void row(const script::ScriptInfo& s, bool fits);
    void menu(const script::ScriptInfo& s);

    IRuntime& rt_;
    script::ScriptHost& host_;
    EditorView& editor_;
    const std::vector<std::string> games_;  // what the running game is called
    std::optional<std::string> assets_;
    std::string search_, name_, message_;
    std::map<std::string, int> unfolded_;  // mods whose files are listed, with the number of their assets; -1: not counted yet
    ScriptUi own_{host_};
    double looked_ = -1;
    // What the host answers, which it does from its own thread.
    struct Answer {
        std::mutex mutex;
        std::optional<script::Offer> offer;
        std::optional<std::string> installed;  // the error, or empty
    };
    std::shared_ptr<Answer> answer_;
    void* picking_ = nullptr;           // the program with the dialog
    std::filesystem::path unpacked_;    // where it puts what is in the zip
    std::optional<script::Offer> offer_;
    std::string failed_;                // the error of the installation
    bool installing_ = false;
    void* packing_ = nullptr;           // the program that makes a zip
    std::filesystem::path packed_;      // where it tells how that went
    std::string exported_;              // the name of that mod
    bool nameless_ = false;             // which has no id
};

}  // namespace lens
