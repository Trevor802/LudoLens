#include "agent/pins.h"

#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string_view>

namespace lens {
namespace {

constexpr std::size_t kMaxText = 300;  // of a long string, in the history

std::string cut(std::string text) {
    if (text.size() <= kMaxText) return text;
    std::size_t end = kMaxText;
    while (end && (text[end] & 0xC0) == 0x80) --end;  // not inside a UTF-8 sequence
    return text.substr(0, end) + "…";
}

bool same_source(const Pin::Source& a, const Pin::Source& b) {
    if ((a.object ? a.object->identity() : nullptr) != (b.object ? b.object->identity() : nullptr) || a.property.has_value() != b.property.has_value()) return false;
    if (a.property) return a.property->getter == b.property->getter;
    return a.field.handle == b.field.handle && a.field.offset == b.field.offset;
}

}  // namespace

bool numbers_in(const std::string& text, float (&out)[Pin::kSeries], std::size_t& count) {
    count = 0;
    if (text == "true" || text == "false") {
        out[count++] = text == "true";
        return true;
    }
    std::string_view s = text;
    const bool group = s.size() > 2 && s.front() == '(' && s.back() == ')';
    if (group) s = s.substr(1, s.size() - 2);
    for (;;) {
        double v = 0;
        const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
        if (r.ec != std::errc{} || !std::isfinite(v) || count == Pin::kSeries) return false;
        s.remove_prefix(static_cast<std::size_t>(r.ptr - s.data()));
        out[count++] = static_cast<float>(v);
        if (s.empty()) return true;
        if (!group) return s.front() == ' ';  // the name of an enum's member follows
        if (!s.starts_with(", ")) return false;
        s.remove_prefix(2);
    }
}

const Pin* Pins::find(const Pin::Source& source) const {
    for (const auto& p : pins_)
        // A new object may get the identity of one that is gone.
        if (same_source(p.source, source) && p.now.alive) return &p;
    return nullptr;
}

void Pins::add(std::string owner, Pin::Source source, std::vector<Link> chain) {
    if (find(source)) return;
    Pin p;
    p.id = next_id_++;
    p.owner = std::move(owner);
    p.source = std::move(source);
    if (p.source.object) p.chain = std::move(chain);
    p.now.alive = true;
    pins_.push_back(std::move(p));
}

void Pins::remove(std::uint64_t id) {
    std::erase_if(pins_, [id](const Pin& p) { return p.id == id; });
}

void Pins::clear_records() {
    for (auto& p : pins_) {
        p.history.clear();
        p.points.clear();
        p.changes = 0;
    }
}

std::vector<Pin::Request> Pins::requests() const {
    std::vector<Pin::Request> out;
    for (const auto& p : pins_)
        if (p.now.alive || p.origin) out.push_back({p.id, p.source, p.chain, p.origin, !p.now.alive});
    return out;
}

void Pins::update(std::vector<Pin::Reading> readings) {
    for (auto& r : readings) {
        const auto at = std::find_if(pins_.begin(), pins_.end(), [&](const Pin& p) { return p.id == r.id; });
        if (at == pins_.end()) continue;  // removed meanwhile
        Pin& p = *at;
        if (r.located) {
            p.origin = r.origin;
            p.chain.clear();
        }
        bool moved = r.found != nullptr;
        if (moved) p.source.object = r.found;
        if (!r.alive || !r.error.empty()) {  // keep the last value
            p.now.alive = r.alive;
            if (r.searched) p.now.rivals = r.rivals;
            p.now.error = std::move(r.error);
            continue;
        }
        if (!p.started) p.started = r.time;
        const auto identity = [](const Row& row) { return row.ref ? row.ref->identity() : nullptr; };
        const bool differs = p.now.row.text != r.row.text || (!moved && identity(p.now.row) != identity(r.row));
        if (p.read && (differs || moved)) {
            p.changes += differs;
            p.history.push_back({r.time, cut(p.now.row.text), cut(r.row.text), moved});
            if (p.history.size() > kChanges) p.history.pop_front();
        }
        Pin::Point point{p.seconds(r.time), {}};
        std::size_t count = 0;
        if (p.source.field.type != "System.String" && !r.row.ref && numbers_in(r.row.text, point.value, count)) {
            p.series = std::max(p.series, count);
            const auto same = [&](const Pin::Point& q) { return std::equal(std::begin(q.value), std::end(q.value), std::begin(point.value)); };
            if (p.points.size() >= 2 && same(p.points.back()) && same(p.points[p.points.size() - 2])) p.points.back().time = point.time;
            else p.points.push_back(point);
            // The last point before the range stays: the line starts there.
            while (p.points.size() > 2 && p.points[1].time < point.time - kSeconds) p.points.pop_front();
        }
        p.now = std::move(r);
        p.read = true;
    }
}

bool PinReader::there(const ObjectPtr& object) {
    const Life life = rt_.life_of(object);
    return life == Life::Plain || life == Life::Unity;
}

// Starts at the last Unity object on the way, which can be recognised by its name and place.
std::shared_ptr<const Origin> PinReader::locate(const std::vector<Link>& chain) {
    auto out = std::make_shared<Origin>();
    for (std::size_t i = chain.size(); i-- > 0;) {
        const Life life = rt_.life_of(chain[i].object);
        const Handle cls = rt_.class_of(chain[i].object);
        if (life == Life::Gone || life == Life::Destroyed) return nullptr;
        if (life == Life::Unity) {
            out->root = chain[i].object;
            out->root_class = cls;
            out->label = rt_.text_of(out->root);
            out->place = place_(out->root);
            return out;
        }
        const auto& from = chain[i].from;
        // Properties that are not harmless would run the game's code.
        if (!from || (from->property && !from->property->automatic) || (i == 0 && !from->field.is_static)) return nullptr;
        out->steps.insert(out->steps.begin(), *from);
        out->steps.front().cls = cls;
        if (from->field.is_static) return out;
    }
    return nullptr;
}

std::shared_ptr<const Origin> PinReader::find_root(const Origin& old, Listed& listed, std::size_t& rivals) {
    auto at = std::find_if(listed.begin(), listed.end(), [&](const auto& l) { return l.first == old.root_class; });
    if (at == listed.end()) {
        ClassInfo cls;
        cls.handle = old.root_class;
        std::string ignored;
        listed.emplace_back(old.root_class, rt_.instances(cls, ignored));
        at = std::prev(listed.end());
    }
    std::vector<ObjectPtr> named, placed;
    for (const auto& i : at->second)
        if (i.cls == old.root_class && i.label == old.label && there(i.object)) named.push_back(i.object);
    if (named.size() <= 100)
        for (const auto& o : named)
            if (place_(o) == old.place) placed.push_back(o);
    // A wrong guess would mislead, so only take one that stands out.
    const auto& best = placed.empty() ? named : placed;
    if (best.size() != 1) {
        rivals = best.size();
        return nullptr;
    }
    auto out = std::make_shared<Origin>(old);
    out->root = best[0];
    return out;
}

ObjectPtr PinReader::follow(const Origin& origin) {
    ObjectPtr at = origin.root;
    for (const auto& step : origin.steps) {
        std::string error;
        const Row row = step.property ? rt_.read_property(at, *step.property).row : rt_.read_field(at, step.field, error);
        at = row.ref;
        // Fields are read by their position, so it has to be the very same class.
        if (!at || !there(at) || rt_.class_of(at) != step.cls) return nullptr;
    }
    return at;
}

std::vector<Pin::Reading> PinReader::read(const std::vector<Pin::Request>& requests) {
    FILETIME now;
    GetSystemTimePreciseAsFileTime(&now);
    std::vector<Pin::Reading> out;
    Listed listed;
    const auto began = Clock::now();
    const bool may_search = began >= next_search_;
    bool searched = false;
    for (const auto& q : requests) {
        Pin::Reading r;
        r.id = q.id;
        r.time = (static_cast<std::uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
        r.origin = q.origin;
        if (!q.chain.empty()) {
            r.origin = locate(q.chain);
            r.located = true;
        }
        Pin::Source source = q.source;
        r.alive = !source.object || (!q.lost && there(source.object) && (!r.origin || !r.origin->root || there(r.origin->root)));
        if (!r.alive && r.origin && may_search) {
            searched = r.searched = true;
            const auto origin = r.origin->root ? find_root(*r.origin, listed, r.rivals) : r.origin;
            if (ObjectPtr found = origin ? follow(*origin) : nullptr) {
                source.object = r.found = std::move(found);
                r.origin = origin;
                r.located = r.alive = true;
            }
        }
        if (r.alive && source.property) {
            Property p = rt_.read_property(source.object, *source.property);
            if (p.failed) r.error = p.row.text;
            r.row = std::move(p.row);
        } else if (r.alive) {
            r.row = rt_.read_field(source.object, source.field, r.error);
        }
        out.push_back(std::move(r));
    }
    // Listing all objects takes a while in large scenes: spend one percent of the time on it at most.
    if (searched) {
        const auto end = Clock::now();
        next_search_ = end + std::max<Clock::duration>(std::chrono::seconds(1), (end - began) * 100);
    }
    rt_.collect();
    return out;
}

}  // namespace lens
