// A clip's MIDI controllers: from what a hand sent to a curve of few points,
// from a curve to messages, what plays between two clips, and the step's
// shape they need. No sound, no device.
#include "ClipControllers.h"
#include "ClipWindow.h"

#include <cydaw/engine/AutomationCurve.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

// ClipWindow.cpp cuts sounds too, on the clock of the whole engine, which is
// not linked here: no sound is cut in this test.
double cydaw::app::AudioTrackController::clipSourceTime(const AudioClip&, const double seconds) { return seconds; }
double cydaw::app::AudioTrackController::eventSourceTime(const AudioEvent&, const double seconds) { return seconds; }

using namespace cydaw;
namespace sent = cydaw::app::clip_controllers;
using sent::LanePoints;
using sent::Sample;
using Curve = app::AudioTrackController::AutomationCurve;

namespace {

int failures = 0;
void check(const bool yes, const std::string& what)
{
    std::cout << (yes ? "ok   " : "FAIL ") << what << '\n';
    failures += yes ? 0 : 1;
}
bool near(const double a, const double b, const double by = 1.0e-6) { return std::abs(a - b) <= by; }

LanePoints points(const std::vector<Sample>& given, const Curve curve = Curve::linear)
{
    LanePoints made;
    for (const auto& one : given) {
        sent::AutomationPoint point;
        point.id = made.size() + 1;
        point.timeSeconds = one.time;
        point.valueDb = static_cast<float>(one.value);
        point.curve = curve;
        made.push_back(point);
    }
    return made;
}
double at(const LanePoints& lane, const double time)
{
    return engine::curveValueAt(
        lane, [](const auto& point) { return engine::CurveKnot { point.timeSeconds, point.valueDb, static_cast<int>(point.curve), point.curveAmount, point.handles }; },
        time);
}

void names()
{
    auto right = true;
    for (auto what = 0; what < midi::controllers::count; ++what)
        right = right && midi::controllers::exists(what) == (what < 120 || what >= 128)
                && (!midi::controllers::exists(what) || sent::sentBy(sent::laneFor(what)) == what);
    check(right, "each controller has a lane of its own, and back");
    right = true;
    for (const auto* other : { "volume", "pan", "cc.", "cc.120", "cc.-1", "cc.01", "cc.1 ", "cc.x", "CC.1", "node.cc.1" })
        right = right && !sent::sentBy(other);
    check(right, "no other lane is taken for one");
    right = true;
    for (auto value = 0; value < 16'384; ++value)
        right = right && midi::controllers::toMessage(128, midi::controllers::fromMessage(128, value)) == value;
    check(right && near(midi::controllers::fromMessage(128, 0), -1.0) && near(midi::controllers::fromMessage(128, 16'383), 1.0)
              && midi::controllers::fromMessage(128, 8'192) == 0.0,
          "a bend goes from -1 to 1 and comes back the same");
}

void steps()
{
    auto lane = points({ { 1.0, 10.0 }, { 2.0, 90.0 }, { 3.0, 30.0 } }, Curve::hold);
    check(near(at(lane, 0.0), 10.0) && near(at(lane, 1.0), 10.0) && near(at(lane, 1.999), 10.0) && near(at(lane, 2.0), 90.0)
              && near(at(lane, 2.5), 90.0) && near(at(lane, 3.0), 30.0) && near(at(lane, 9.0), 30.0),
          "a step holds its value until the next point, which is at once there");
    // Cut in the middle of a step.
    const auto part = app::clip_window::pointsBetween(lane, 1.5, 2.5);
    check(!part.empty() && near(at(part, 0.0), 10.0) && near(at(part, 0.499), 10.0) && near(at(part, 0.5), 90.0) && near(at(part, 1.0), 90.0),
          "cut, the two parts keep it");
}

void recorded()
{
    // A wheel pushed slowly up, then held, then let fall at once.
    std::vector<Sample> wheel;
    for (auto step = 0; step <= 100; ++step)
        wheel.push_back({ step * 0.02, std::round(step * 1.2) });
    wheel.push_back({ 4.0, 20.0 });
    const auto curve = sent::curveThrough(1, wheel, 0.1);
    auto worst = 0.0;
    for (const auto& one : wheel)
        worst = std::max(worst, std::abs(at(curve, one.time) - one.value));
    check(curve.size() <= 5 && worst <= 1.001, "a wheel's hundred values are a few points (" + std::to_string(curve.size()) + ", off by "
                                                 + std::to_string(worst) + ")");
    check(near(at(curve, 3.99), 120.0) && near(at(curve, 4.0), 20.0), "held, then moved: a step, not a line between the two");

    // A curve that is no line.
    std::vector<Sample> swell;
    for (auto step = 0; step <= 400; ++step)
        swell.push_back({ step * 0.01, std::round(64.0 + 60.0 * std::sin(step * 0.01 * 3.0)) });
    const auto wave = sent::curveThrough(11, swell, 0.1);
    worst = 0.0;
    for (const auto& one : swell)
        worst = std::max(worst, std::abs(at(wave, one.time) - one.value));
    check(wave.size() < 60 && worst <= 1.001, "a swell too (" + std::to_string(wave.size()) + " points for 401 values, off by " + std::to_string(worst) + ")");

    // Long: looked at by pieces, none of them lost.
    std::vector<Sample> longOne;
    for (auto step = 0; step < 9'000; ++step)
        longOne.push_back({ step * 0.01, std::round(64.0 + 60.0 * std::sin(step * 0.004)) });
    const auto stretch = sent::curveThrough(11, longOne, 0.1);
    worst = 0.0;
    for (const auto& one : longOne)
        worst = std::max(worst, std::abs(at(stretch, one.time) - one.value));
    auto ordered = true;
    for (std::size_t index = 1; index < stretch.size(); ++index)
        ordered = ordered && stretch[index].timeSeconds > stretch[index - 1].timeSeconds;
    check(worst <= 1.001 && ordered && stretch.size() < 400, "a long one as well (" + std::to_string(stretch.size()) + " points, off by " + std::to_string(worst) + ")");

    // A pedal: down, up; said twice, once is enough.
    const auto pedal = sent::curveThrough(64, { { 0.0, 127 }, { 0.01, 127 }, { 0.02, 0 }, { 1.0, 127 }, { 1.0, 0 } }, 0.1);
    check(std::ranges::all_of(pedal, [](const auto& point) { return point.curve == Curve::hold; }) || pedal.back().curve == Curve::linear,
          "a pedal is steps");
    check(near(at(pedal, 0.015), 127.0) && near(at(pedal, 0.5), 0.0) && near(at(pedal, 1.0), 0.0), "never half down between two of its values");
    const auto late = sent::fromRest(64, sent::curveThrough(64, { { 2.0, 127 }, { 3.0, 0 } }, 0.1));
    check(near(at(late, 1.99), 0.0) && near(at(late, 2.0), 127.0) && sent::fromRest(1, points({ { 2.0, 9.0 } })).size() == 1
              && sent::fromRest(128, points({ { 0.0, 1.0 } })).size() == 1 && sent::fromRest(64, {}).empty(),
          "pressed later, it is up until then");
    check(sent::curveThrough(1, {}, 0.1).empty() && sent::curveThrough(1, { { 2.0, 5.0 } }, 0.1).size() == 1, "nothing, and one value");
}

void overwritten()
{
    const auto ramp = points({ { 0.0, 0.0 }, { 10.0, 100.0 } });
    const auto mixed = sent::replaced(ramp, 4.0, 6.0, points({ { 4.0, 10.0 }, { 6.0, 20.0 } }));
    check(near(at(mixed, 2.0), 20.0, 0.01) && near(at(mixed, 3.99), 40.0, 0.2) && near(at(mixed, 4.0), 10.0) && near(at(mixed, 5.0), 15.0, 0.01)
              && near(at(mixed, 6.0), 60.0, 0.01) && near(at(mixed, 8.0), 80.0, 0.01),
          "recorded over a curve: new inside, as it was outside");
    const auto held = sent::replaced(points({ { 0.0, 30.0 }, { 8.0, 60.0 } }, Curve::hold), 2.0, 4.0, points({ { 3.0, 100.0 } }));
    check(near(at(held, 1.0), 30.0) && near(at(held, 2.5), 30.0) && near(at(held, 3.5), 100.0) && near(at(held, 4.0), 30.0) && near(at(held, 7.9), 30.0)
              && near(at(held, 8.0), 60.0),
          "over steps too");
    check(sent::replaced({}, 1.0, 2.0, points({ { 1.0, 5.0 } })).size() == 1, "over nothing, it is what was recorded");
}

void messages()
{
    const auto ramp = sent::messagesOf(1, points({ { 0.0, 0.0 }, { 1.0, 127.0 }, { 2.0, 127.0 } }), 4.0, 1.0 / 96.0);
    auto rising = true;
    for (std::size_t index = 1; index < ramp.size(); ++index)
        rising = rising && ramp[index].value > ramp[index - 1].value && ramp[index].time > ramp[index - 1].time;
    check(rising && ramp.front().time == 0.0 && ramp.front().value == 0 && ramp.back().value == 127 && ramp.size() > 80 && ramp.size() <= 97,
          "a line's messages: each value once, in order (" + std::to_string(ramp.size()) + ")");
    const auto pedal = sent::messagesOf(64, points({ { 0.5, 127.0 }, { 1.3, 0.0 }, { 90'000.0, 127.0 } }, Curve::hold), 100'000.0, 1.0 / 96.0);
    check(pedal.size() == 3 && near(pedal[1].time, 1.3) && near(pedal[2].time, 90'000.0), "a step's where it is, however far");
    check(sent::messagesOf(1, {}, 4.0, 0.01).empty(), "none from nothing");
    const auto beyond = sent::messagesOf(1, points({ { 0.0, 0.0 }, { 8.0, 80.0 } }), 4.0, 0.01);
    check(beyond.back().time <= 4.0 && std::abs(beyond.back().value - 40) <= 1, "none past the clip's end");
}

void played()
{
    sent::Lane wheel { 1, { { 1.0, 2.0, points({ { 1.0, 40.0 }, { 2.0, 80.0 } }) }, { 5.0, 6.0, points({ { 5.0, 100.0 }, { 6.0, 10.0 } }) } } };
    check(sent::valueAt(wheel, 0.0) == 40 && sent::valueAt(wheel, 1.5) == 60 && sent::valueAt(wheel, 3.0) == 80 && sent::valueAt(wheel, 5.0) == 100
              && sent::valueAt(wheel, 9.0) == 10,
          "a wheel stays between two clips where the last one left it, and before the first where that one starts");
    sent::Lane pedal { 64, { { 1.0, 2.0, points({ { 1.0, 127.0 } }, Curve::hold) } } };
    check(sent::valueAt(pedal, 0.5) == 0 && sent::valueAt(pedal, 1.5) == 127 && sent::valueAt(pedal, 2.0) == 0, "a pedal comes up at the end of its clip");
    sent::Lane bend { 128, { { 1.0, 2.0, points({ { 1.0, 1.0 } }) } } };
    check(sent::valueAt(bend, 0.0) == 8'192 && sent::valueAt(bend, 1.0) == 16'383 && sent::valueAt(bend, 3.0) == 8'192, "a bend goes back to the middle");
    check(sent::valueAt({ 1, {} }, 0.0) == -1, "a lane without any clip says nothing");

    // Where its curve may turn, whatever frame it is asked from.
    constexpr auto rate = 48'000.0;
    std::vector<std::int64_t> turns;
    for (std::int64_t from = 0;;) {
        const auto next = sent::nextTurn(wheel, from, rate);
        if (next == std::numeric_limits<std::int64_t>::max() || turns.size() > 20)
            break;
        turns.push_back(next);
        from = next + 1;
    }
    const std::vector<std::int64_t> wanted { 48'000, 96'000, 240'000, 288'000 };
    check(turns == wanted, "its turns: its points and its clips' ends (" + std::to_string(turns.size()) + ")");
}

} // namespace

int main()
{
    names();
    steps();
    recorded();
    overwritten();
    messages();
    played();
    std::cout << failures << " failure(s)\n";
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
