#include "agent/chat_history.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>

#include "common/ai_pipe.h"
#include "common/settings.h"

namespace lens::history {
namespace {

namespace fs = std::filesystem;
using Kind = AiEntry::Kind;
using Outcome = AiEntry::Outcome;

constexpr const char* kKinds[] = {"user", "ai", "tool", "note", "error"};  // in the order of Kind

std::string first_line(const std::string& text) {
    const std::size_t from = text.find_first_not_of(" \r\n\t");
    return from == text.npos ? "" : text.substr(from, text.find_first_of("\r\n", from) - from);
}

}  // namespace

fs::path fresh_file(const fs::path& folder) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[40];
    swprintf_s(name, L"%04d-%02d-%02d %02d-%02d-%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::error_code error;
    fs::path file = folder / (std::wstring(name) + L".json");
    for (int i = 2; fs::exists(file, error); ++i) file = folder / (std::wstring(name) + L" " + std::to_wstring(i) + L".json");
    return file;
}

bool save(const fs::path& file, const std::string& program, const std::vector<AiEntry>& entries) {
    return settings::update(file, [&](Json& json) {
        json.at("program") = Json::of(program);
        Json all;
        all.kind = Json::Kind::List;
        for (const auto& e : entries) {
            if (e.text.empty()) continue;
            Json one;
            one.at("from") = Json::of(kKinds[static_cast<int>(e.kind)]);
            one.at("text") = Json::of(ai::clean(e.text));
            one.put("detail", Json::of(ai::clean(e.detail)));
            if (e.outcome == Outcome::Bad) one.at("failed") = Json::of(true);
            all.items.push_back(std::move(one));
        }
        json.at("messages") = std::move(all);
    });
}

bool load(const fs::path& file, std::vector<AiEntry>& entries) {
    int mistake = 0;
    const Json json = settings::read(file, &mistake);
    const Json* all = json.find("messages");
    if (mistake || !all) return false;
    entries.clear();
    for (const Json& one : all->items) {
        const std::string from = one.text_of("from");
        const auto kind = std::find(std::begin(kKinds), std::end(kKinds), from);
        if (kind == std::end(kKinds)) continue;
        const Json* failed = one.find("failed");
        entries.push_back({static_cast<Kind>(kind - std::begin(kKinds)), one.text_of("text"), one.text_of("detail"), {}, failed && failed->truth ? Outcome::Bad : Outcome::Good});
    }
    return true;
}

std::vector<Chat> list(const fs::path& folder) {
    std::vector<Chat> out;
    std::error_code error;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        if (it->path().extension() != L".json") continue;
        const Json json = settings::read(it->path());
        const Json* all = json.find("messages");
        if (!all) continue;
        Chat chat{it->path(), {}, json.text_of("program"), it->last_write_time(error)};
        for (const Json& one : all->items)
            if (one.text_of("from") == "user" && !(chat.title = first_line(one.text_of("text"))).empty()) break;
        if (!chat.title.empty()) out.push_back(std::move(chat));
    }
    std::sort(out.begin(), out.end(), [](const Chat& a, const Chat& b) { return a.changed != b.changed ? a.changed > b.changed : a.file > b.file; });
    return out;
}

std::string file_of(const std::string& tool, const std::string& detail) {
    if (detail.empty() || detail.find_first_of("\\\r\n:") != detail.npos || detail.find("..") != detail.npos) return {};
    if (tool == "create_mod") return detail.find('/') == detail.npos ? "../mods/" + detail + "/main.lua" : "";
    if (tool != "write_file" && tool != "edit_file" && tool != "read_file" && tool != "set_running") return {};
    if (!detail.ends_with(".lua") && !detail.ends_with(".json") && !detail.ends_with(".txt")) return {};
    constexpr std::string_view kScripts = "scripts/";
    return detail.starts_with("mods/") ? "../" + detail : detail.starts_with(kScripts) ? detail.substr(kScripts.size()) : "";
}

}  // namespace lens::history
