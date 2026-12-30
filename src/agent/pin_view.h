#pragma once
#include <string>
#include <vector>

#include "agent/main_thread.h"
#include "agent/pins.h"
#include "imgui.h"

namespace lens {

// The values that the user follows: what they are, a curve of each, and a record of every change.
class PinView {
public:
    PinView(IRuntime& rt, PinReader::Place place) : reader_(std::make_shared<PinReader>(rt, std::move(place))) {}

    void update();  // takes the latest values and asks for the next ones; also while nothing is drawn
    // Returns an object the user wants to inspect, or null.
    ObjectPtr draw(bool look_only);  // `look_only`: without the buttons, to be seen during play
    std::size_t count() const { return pins_.all().size(); }
    // A checkbox that pins or unpins a value. True if it was pinned just now. `chain`: see Pins::add().
    bool box(const std::string& owner, const Pin::Source& source, const std::vector<Link>& chain);
    bool following() const { return !pins_.all().empty() && !paused_; }

private:
    void toolbar();
    void draw_list();
    void draw_curve(const Pin& pin, ImVec2 size, bool large) const;
    void draw_changes(const Pin& pin) const;

    std::shared_ptr<PinReader> reader_;
    Pins pins_;
    Async<std::vector<Pin::Reading>> job_;
    std::uint64_t selected_ = 0;
    std::uint64_t now_ = 0;  // when the values were read, FILETIME
    int range_ = 1;          // index of the time range
    bool paused_ = false;
};

}  // namespace lens
