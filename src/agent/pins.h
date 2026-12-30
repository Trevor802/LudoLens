#pragma once
#include <cstdint>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "runtime/runtime.h"

namespace lens {

// How the panel got from one object to the next: through this field, array element or property.
struct Step {
    FieldInfo field;
    std::optional<Property> property;
    Handle cls{};  // of the object it led to
};
struct Link {
    ObjectPtr object;
    std::optional<Step> from;  // the previous object, or none for a static field; not set if it was chosen in some other way
};

// Where an object was, to find the one that takes its place once it is gone, for instance after a change of scene.
struct Origin {
    ObjectPtr root;  // a Unity object; null if the way starts at a static field
    Handle root_class{};
    std::string label, place;  // its name, and those of its parents
    std::vector<Step> steps;   // from there to the object
};

// A field, array element or harmless property whose value is followed while the game runs.
struct Pin {
    struct Source {
        ObjectPtr object;  // null for static fields; weak, so watching does not keep the object alive
        FieldInfo field;
        std::optional<Property> property;
    };
    struct Reading {
        std::uint64_t id{}, time{};  // FILETIME, UTC
        bool alive{};
        Row row;
        std::string error;
        bool located{};  // `origin` is news
        std::shared_ptr<const Origin> origin;
        ObjectPtr found;       // the object that took the place of the previous one
        bool searched{};       // for that one
        std::size_t rivals{};  // how many might be it, if that is not clear
    };
    struct Request {
        std::uint64_t id{};
        Source source;
        std::vector<Link> chain;  // until it was turned into an origin
        std::shared_ptr<const Origin> origin;
        bool lost{};
    };
    struct Change {
        std::uint64_t time{};
        std::string before, after;
        bool moved{};  // the value is that of another object from here on
    };
    static constexpr std::size_t kSeries = 4;
    struct Point {
        double time{};  // seconds since the pin was made
        float value[kSeries]{};
    };

    std::uint64_t id{};
    std::string owner;  // the object, or the class of a static field
    Source source;
    std::vector<Link> chain;
    std::shared_ptr<const Origin> origin;  // null if there is no way to find the object again
    Reading now;
    bool read{};                 // `now` holds a value
    std::size_t series{};        // numbers in the value: 0 if it cannot be drawn, more than one for vectors
    std::uint64_t started{};
    std::uint64_t changes{};     // since the last clear, also those `history` has dropped
    std::deque<Change> history;  // oldest first
    std::deque<Point> points;    // where nothing changed, only the ends of the line are kept

    std::string name() const { return source.field.name; }
    double seconds(std::uint64_t time) const { return static_cast<double>(static_cast<std::int64_t>(time - started)) / 1e7; }
};

// The pinned values and what became of them. Belongs to one thread; only PinReader runs on the game's.
class Pins {
public:
    static constexpr double kSeconds = 120;  // how much of the curves is kept
    static constexpr std::size_t kChanges = 1000;

    const std::deque<Pin>& all() const { return pins_; }
    const Pin* find(const Pin::Source& source) const;
    // `chain`: how the object was reached, ending with the object itself.
    void add(std::string owner, Pin::Source source, std::vector<Link> chain = {});
    void remove(std::uint64_t id);
    void clear_records();
    void clear() { pins_.clear(); }

    std::vector<Pin::Request> requests() const;  // without those that are gone for good
    void update(std::vector<Pin::Reading> readings);

private:
    std::deque<Pin> pins_;
    std::uint64_t next_id_ = 1;
};

// Reads the values, and looks for objects that take the place of those that are gone. Lives on the game's main thread.
class PinReader {
public:
    using Place = std::function<std::string(const ObjectPtr&)>;  // the names of an object's parents
    PinReader(IRuntime& rt, Place place) : rt_(rt), place_(std::move(place)) {}
    std::vector<Pin::Reading> read(const std::vector<Pin::Request>& requests);

private:
    using Clock = std::chrono::steady_clock;
    using Listed = std::vector<std::pair<Handle, std::vector<Instance>>>;  // by class, for one read()
    std::shared_ptr<const Origin> locate(const std::vector<Link>& chain);
    std::shared_ptr<const Origin> find_root(const Origin& old, Listed& listed, std::size_t& rivals);
    ObjectPtr follow(const Origin& origin);
    bool there(const ObjectPtr& object);

    IRuntime& rt_;
    Place place_;
    Clock::time_point next_search_{};
};

// The numbers in a value as the panel shows it: "12", "true", "7 Angry" or "(1, 2.5)". False if it is something else, or has too many.
bool numbers_in(const std::string& text, float (&out)[Pin::kSeries], std::size_t& count);

}  // namespace lens
