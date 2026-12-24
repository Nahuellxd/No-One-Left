#include "core/throwpanel.h"
#include <cassert>
#include <set>
#include <string_view>

int main() {
    using namespace coop;
    std::set<ThrowAction> all;
    for (const auto& [name,action]:kThrowPanelActions) {
        assert(ParseThrowAction(name)==action);
        assert(all.insert(action).second);
    }
    assert(all.size()==12);
    assert(!ParseThrowAction("") && !ParseThrowAction("throwid on; flightsync on"));
    assert(!ParseThrowAction("throwid marker") && !ParseThrowAction("flightsync"));
    assert(ThrowActionEnabled(ThrowMode::Off,ThrowAction::Start));
    assert(ThrowActionEnabled(ThrowMode::Off,ThrowAction::Path));
    assert(!ThrowActionEnabled(ThrowMode::Off,ThrowAction::Finish));
    assert(!ThrowActionEnabled(ThrowMode::Off,ThrowAction::Wall));
    assert(ThrowActionEnabled(ThrowMode::Capture,ThrowAction::Wall));
    assert(ThrowActionEnabled(ThrowMode::Capture,ThrowAction::Open));
    assert(ThrowActionEnabled(ThrowMode::Capture,ThrowAction::Finish));
    assert(!ThrowActionEnabled(ThrowMode::Capture,ThrowAction::FlightOn));
    assert(!ThrowActionEnabled(ThrowMode::Capture,ThrowAction::Start));
    assert(ThrowActionEnabled(ThrowMode::Flight,ThrowAction::FlightOff));
    assert(!ThrowActionEnabled(ThrowMode::Flight,ThrowAction::Candidate));
    assert(!ThrowActionEnabled(ThrowMode::Flight,ThrowAction::Start));
    assert(std::string_view(ThrowActionMark(ThrowAction::Wall))=="wall");
    assert(std::string_view(ThrowActionMark(ThrowAction::Open))=="open");
    assert(!ThrowActionMark(ThrowAction::Start));
}
