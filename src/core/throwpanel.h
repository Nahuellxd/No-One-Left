#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

namespace coop {
enum class ThrowAction : uint8_t { Start,Finish,Wall,Open,Aim,Bottle,Brick,Mark,FlightOn,FlightOff,Path,Candidate };
enum class ThrowMode : uint8_t { Off,Capture,Flight };
inline constexpr std::array kThrowPanelActions{
    std::pair{std::string_view("throwid on"),ThrowAction::Start},
    std::pair{std::string_view("throwid off"),ThrowAction::Finish},
    std::pair{std::string_view("throwid mark wall"),ThrowAction::Wall},
    std::pair{std::string_view("throwid mark open"),ThrowAction::Open},
    std::pair{std::string_view("throwid mark aim"),ThrowAction::Aim},
    std::pair{std::string_view("throwid mark bottle"),ThrowAction::Bottle},
    std::pair{std::string_view("throwid mark brick"),ThrowAction::Brick},
    std::pair{std::string_view("throwid mark"),ThrowAction::Mark},
    std::pair{std::string_view("flightsync on"),ThrowAction::FlightOn},
    std::pair{std::string_view("flightsync off"),ThrowAction::FlightOff},
    std::pair{std::string_view("throwid path"),ThrowAction::Path},
    std::pair{std::string_view("throwid candidate"),ThrowAction::Candidate}
};
inline std::optional<ThrowAction> ParseThrowAction(std::string_view line) {
    for (const auto& [name,a]:kThrowPanelActions) if (line==name) return a;
    return {};
}
inline bool ThrowActionEnabled(ThrowMode mode,ThrowAction a) {
    switch(a){
    case ThrowAction::Start:case ThrowAction::FlightOn:case ThrowAction::Path:case ThrowAction::Candidate:
        return mode==ThrowMode::Off;
    case ThrowAction::FlightOff: return mode==ThrowMode::Flight;
    default:return mode==ThrowMode::Capture;
    }
}
inline const char* ThrowActionMark(ThrowAction a) {
    switch(a) {
    case ThrowAction::Wall:return "wall";
    case ThrowAction::Open:return "open";
    case ThrowAction::Aim:return "aim";
    case ThrowAction::Bottle:return "bottle";
    case ThrowAction::Brick:return "brick";
    case ThrowAction::Mark:return "none";
    default:return nullptr;
    }
}
} // namespace coop
