#include "agent/actor_tree.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <set>
#include <utility>

#include "agent/style.h"
#include "common/language.h"

namespace lens {
namespace {

constexpr double kStep = 2;  // milliseconds of work per frame
constexpr std::size_t kMostMatches = 1000;

double now() {
    LARGE_INTEGER t, hz;
    QueryPerformanceCounter(&t);
    QueryPerformanceFrequency(&hz);
    return 1000.0 * static_cast<double>(t.QuadPart) / static_cast<double>(hz.QuadPart);
}

// "Door_9" comes before "Door_10".
int compare(const std::string& a, const std::string& b) {
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    std::size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (digit(a[i]) && digit(b[j])) {
            const auto end = [&](const std::string& s, std::size_t& at) {
                while (at < s.size() && s[at] == '0') ++at;
                std::size_t to = at;
                while (to < s.size() && digit(s[to])) ++to;
                return to;
            };
            const std::size_t x = end(a, i), y = end(b, j);
            if (x - i != y - j) return x - i < y - j ? -1 : 1;
            if (const int order = a.compare(i, x - i, b, j, y - j)) return order;
            i = x, j = y;
            continue;
        }
        const int x = std::tolower(static_cast<unsigned char>(a[i++])), y = std::tolower(static_cast<unsigned char>(b[j++]));
        if (x != y) return x < y ? -1 : 1;
    }
    if (a.size() - i != b.size() - j) return a.size() - i < b.size() - j ? -1 : 1;
    return a.compare(b);
}

}  // namespace

void ActorTree::end_scan() {
    scanning_ = false;
    sorting_ = true;
    sorted_ = run_ = 0;
    // Repeat this only as often as it costs next to nothing.
    due_ = now() + std::max(1000.0, cost_ * 100);
}

// Large levels have tens of thousands of actors, so putting them in order and linking them is done in pieces of well under a millisecond.
constexpr std::size_t kPiece = 1000;

bool ActorTree::sort_some() {
    constexpr std::size_t kRun = 256;
    const auto before = [](const Placed& a, const Placed& b) { return compare(a.name, b.name) < 0; };
    const std::size_t n = found_.size();
    const auto upto = [n](std::size_t i) { return std::min(i, n); };
    if (!run_) {
        const auto at = [&](std::size_t i) { return found_.begin() + static_cast<std::ptrdiff_t>(upto(i)); };
        std::sort(at(sorted_), at(sorted_ + kRun), before);
        sorted_ += kRun;
        if (sorted_ >= n) run_ = kRun, sorted_ = left_ = 0, right_ = kRun;
        return true;
    }
    if (run_ >= n) return false;
    if (merged_.empty()) merged_.reserve(n);
    const std::size_t middle = upto(sorted_ + run_), end = upto(sorted_ + 2 * run_);
    for (std::size_t i = 0; i < kPiece && (left_ < middle || right_ < end); ++i) {
        const bool right = left_ >= middle || (right_ < end && before(found_[right_], found_[left_]));
        merged_.push_back(std::move(found_[right ? right_++ : left_++]));
    }
    if (left_ < middle || right_ < end) return true;
    sorted_ = end;
    if (sorted_ >= n) {
        found_.swap(merged_);
        merged_.clear();
        run_ *= 2, sorted_ = 0;
    }
    left_ = sorted_, right_ = upto(sorted_ + run_);
    return true;
}

bool ActorTree::build_some() {
    switch (building_) {
        case Build::No:
            levels_.clear();
            level_places_.clear();
            building_ = Build::Clear;
            return true;
        case Build::Clear:
            for (std::size_t i = 0; i < kPiece && !nodes_.empty(); ++i) nodes_.pop_back();
            if (!nodes_.empty()) return true;
            nodes_.reserve(found_.size());
            known_.reserve(found_.size());
            building_ = Build::Nodes, built_ = 0;
            return true;
        case Build::Nodes:
            for (std::size_t i = 0; i < kPiece && built_ < found_.size(); ++i, ++built_) {
                Placed& a = found_[built_];
                // The game went on during the scan, and may have put a new actor in the place of another.
                if (known_.try_emplace(a.object->identity(), nodes_.size()).second) nodes_.push_back({std::move(a), {}});
            }
            if (built_ < found_.size()) return true;
            found_.clear();
            building_ = Build::Links, built_ = 0;
            return true;
        case Build::Links:
            for (std::size_t n = 0; n < kPiece && built_ < nodes_.size(); ++n) {
                const std::size_t i = built_++;
                const Placed& a = nodes_[i].actor;
                if (const auto parent = known_.find(a.parent); a.parent && parent != known_.end() && parent->second != i) {
                    nodes_[parent->second].children.push_back(i);
                    continue;
                }
                const auto [level, fresh] = level_places_.try_emplace(a.level, levels_.size());
                if (fresh) levels_.push_back({a.level_name, a.main_level, {}});
                levels_[level->second].roots.push_back(i);
            }
            if (built_ < nodes_.size()) return true;
            std::sort(levels_.begin(), levels_.end(), [](const Level& a, const Level& b) { return a.main != b.main ? a.main : compare(a.name, b.name) < 0; });
            building_ = Build::Forget;
            return true;
        case Build::Forget:
            for (std::size_t i = 0; i < kPiece && !known_.empty(); ++i) known_.erase(known_.begin());
            if (!known_.empty()) return true;
            building_ = Build::No;
    }
    return false;
}

bool ActorTree::list_one(const SceneRequest& q) {
    const bool searching = !q.search.empty();
    auto& rows = tree_.rows;
    if (searching && matches_ >= kMostMatches && !tree_.cut) {
        tree_.cut = true;
        level_ = levels_.size();
        for (auto& o : stack_) o.next = o.actors->size();
    }
    if (stack_.empty()) {
        if (level_ >= levels_.size()) return false;
        const Level& level = levels_[level_++];
        SceneRow head;
        head.name = level.name;
        head.children = static_cast<int>(level.roots.size());
        head.open = searching || !q.folded.contains(level.name);
        head.active = true;
        rows.push_back(std::move(head));
        if (rows.back().open) stack_.push_back({&level.roots, 0, rows.size() - 1});
        return true;
    }
    Open& top = stack_.back();
    if (top.next == top.actors->size()) {
        // Drop what neither matches nor contains a match.
        if (searching && top.row + 1 == rows.size() && !rows[top.row].match) rows.pop_back();
        stack_.pop_back();
        return true;
    }
    const Node& node = nodes_[(*top.actors)[top.next++]];
    if (rt_.life_of(node.actor.object) != Life::Unity) return true;  // destroyed since the scan
    SceneRow row;
    row.object = node.actor.object;
    row.name = node.actor.name;
    row.depth = static_cast<int>(stack_.size());
    row.children = static_cast<int>(node.children.size());
    row.active = !node.actor.hidden;
    row.match = searching && contains(row.name, q.search);
    matches_ += row.match;
    row.open = row.children && (searching || q.open.contains(row.object->identity()));
    const bool look = row.open;
    if (searching && !look && !row.match) return true;
    rows.push_back(std::move(row));
    if (look) stack_.push_back({&node.children, 0, rows.size() - 1});  // invalidates `top`
    return true;
}

SceneTree ActorTree::walk(const SceneRequest& q) {
    const double from = now();
    if (!walking_ || revision_ != q.revision) {
        walking_ = true;
        revision_ = q.revision;
        tree_ = {};
        stack_.clear();
        level_ = matches_ = 0;
        // One that is under way goes on, or folding something every now and then would keep it from ending.
        if (!scanning_ && !sorting_ && (q.rescan || !q.search.empty() || from >= due_)) {
            scanning_ = true;
            found_.clear();
            at_ = 0;
            cost_ = 0;
        }
    }
    while (now() - from < kStep) {
        if (scanning_) {
            const double start = now();
            const bool more = rt_.placed(at_, 200, found_);
            cost_ += now() - start;
            if (!more) end_scan();
        } else if (sorting_) {
            if (building_ == Build::No && sort_some()) continue;
            if (!build_some()) sorting_ = false;
        } else if (!list_one(q)) {
            walking_ = false;
            tree_.done = true;
            tree_.objects = nodes_.size();
            return std::move(tree_);
        }
    }
    return {};
}

std::vector<ObjectPtr> ActorTree::path_to(const ObjectPtr& object) {
    std::vector<ObjectPtr> out;
    for (ObjectPtr at = rt_.placed_as(object); at && out.size() < 1000; at = rt_.placed_under(at)) out.push_back(at);
    std::reverse(out.begin(), out.end());
    return out;
}

}  // namespace lens
