#include "clock.hpp"
#include "host.hpp"
#include "time.hpp"

#include <chrono>
#include <cstdio>

int main() {
    using namespace std::chrono_literals;
    using namespace qilin::host;
    // The computer asleep for ten seconds between two of the clock thread's
    // looks: all but a moment of it left out, once, whoever reads first; a
    // look a second later finds nothing more; in a pause it's the pause's.
    {
        const auto t = clock::now();
        if (game_clock_slept(t + 1h) != 0ns) return 10;  // (no look yet)
        game_clock_look(t - 10s);
        if (game_clock_stopped(t) != 9950ms || game_clock_slept(t) != 9950ms) return 11;
        game_clock_look(t + 1s);
        if (game_clock_slept(t + 1s) != 9950ms) return 12;
        game_clock_pause(true);
        game_clock_look(t + 20s);
        game_clock_pause(false);
        if (game_clock_slept(t + 20s) != 9950ms) return 13;
        // How often it slept: the gap above where the steady clock runs on in
        // a sleep (not the pause's); on Linux the other clock tells, once for each.
#if defined(__linux__)
        if (times_slept(t + 20s) != 0) return 14;
#else
        if (times_slept(t + 20s) != 1) return 14;
#endif
        game_clock_look(t + 21s, 100s);
        const auto from_here = times_slept(t + 21s);
        game_clock_look(t + 22s, 100s + 5ms);
        if (times_slept(t + 22s) != from_here) return 15;
        game_clock_look(t + 23s, 8h);
        game_clock_look(t + 24s, 8h);
        if (times_slept(t + 24s) != from_here + 1 || game_clock_slept(t + 24s) != 9950ms) return 16;
    }
    // The player's time zone from a system that only says its offset at a
    // moment (time.hpp), 2026's rules: the changes found, standard time the
    // smaller offset, south of the equator too; none, or more than two, the
    // offset now.
    {
        namespace t = qilin::host::time;
        using namespace std::chrono;
        const auto at = [](year_month_day day, int64_t second) { return int64_t(sys_seconds(sys_days(day)).time_since_epoch().count()) + second; };
        const int64_t summer = at(2026y / July / 1, 0), winter = at(2026y / December / 22, 0);
        const auto between = [](int64_t from, int64_t to, int32_t inside, int32_t outside) {
            return [=](int64_t when) { return when >= from && when < to ? inside : outside; };
        };
        // London: the last Sundays of March and October, 01:00 UTC.
        const auto london = between(at(2026y / March / 29, 3600), at(2026y / October / 25, 3600), 3600, 0);
        const t::Zone uk{0, 0, -60, {10, 5, 0, 2}, {3, 5, 0, 1}};
        if (!(t::zone_from_offsets(london, summer) == uk) || !(t::zone_from_offsets(london, winter) == uk)) return 20;
        // New York: the second Sunday of March and the first of November, 02:00 local.
        const auto york = between(at(2026y / March / 8, 7 * 3600), at(2026y / November / 1, 6 * 3600), -4 * 3600, -5 * 3600);
        if (!(t::zone_from_offsets(york, winter) == t::Zone{300, 0, -60, {11, 1, 0, 2}, {3, 2, 0, 2}})) return 21;
        // Sydney: daylight saving over the new year.
        const auto sydney = between(at(2026y / April / 4, 16 * 3600), at(2026y / October / 3, 16 * 3600), 10 * 3600, 11 * 3600);
        if (!(t::zone_from_offsets(sydney, winter) == t::Zone{-600, 0, -60, {4, 1, 0, 3}, {10, 1, 0, 2}})) return 22;
        // India: no change, and a half hour; a year of many changes: the offset now.
        if (!(t::zone_from_offsets([](int64_t) { return 19800; }, summer) == t::Zone{-330, 0, 0, {}, {}})) return 23;
        const auto many = [](int64_t when) { return (when / 86400 / 80) % 2 ? 3600 : 0; };
        if (!(t::zone_from_offsets(many, summer).standard == t::ZoneDate{})) return 24;
        if (!(t::zone_date(2026y / February / 28, 1) == t::ZoneDate{2, 5, 6, 1})) return 25;
    }
    clock::use_virtual();
    clock::spend(1ms);
    game_clock_pause(true);
    clock::spend(2ms);
    if (tsc_now() != 0) return 1;
    clock::spend(1ms);
    if (tsc_now() != 0) return 2;
    game_clock_pause(false);
    if (tsc_now() != 0) return 3;
    clock::spend(1ms);
    if (tsc_now() != 733333) return 4;
    const auto before = tsc_now();
    if (qilin::rt::rdtsc(0) <= before || qilin::rt::rdtsc(0) <= before + 14) return 5;
    std::puts("tsc_test: passed");
}
