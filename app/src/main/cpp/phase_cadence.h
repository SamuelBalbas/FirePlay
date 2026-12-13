#pragma once

#include "playout_clock.h"

namespace fireplay {

struct CadenceSample {
    int64_t target;
    int64_t period;
    uint32_t empty_slots;
    bool first;
    bool extra;
    bool changed;
};

class PhaseCadence {
public:
    CadenceSample target(int64_t source, int64_t marked) {
        bool changed = false;
        if (source <= 0 || (last_source_ && (source < last_source_ || source - last_source_ > 110 * kMs))) {
            changed = grid_.period != 0;
            clear_fit();
        }
        if (source > 0 && source != last_source_) {
            remember(source);
            if (source - last_fit_ >= 250 * kMs) {
                last_fit_ = source;
                changed |= update_grid();
            }
        }
        last_source_ = source;
        bool first = false, extra = false;
        uint32_t empty = 0;
        int64_t correction = 0;
        if (grid_.period && source > 0) {
            const auto slot = slot_at(source, grid_.origin, grid_.period);
            extra = has_slot_ && slot <= last_slot_;
            first = !extra;
            if (first) {
                if (has_slot_ && !changed) empty = static_cast<uint32_t>(std::max<int64_t>(0, slot - last_slot_ - 1));
                last_slot_ = slot;
                has_slot_ = true;
            }
            const auto boundary = grid_.origin + slot * grid_.period;
            correction = boundary - source + grid_.delay + (extra ? grid_.period / 2 : 0);
        }
        if (changed) transition_ = std::clamp(last_correction_ - correction, -25 * kMs, 25 * kMs);
        correction = std::clamp(correction + transition_, -39 * kMs, 39 * kMs);
        transition_ -= std::clamp<int64_t>(transition_, -1250000, 1250000);
        auto desired = marked + correction;
        if (last_target_) desired = std::max(last_target_ + kMs, desired);
        last_target_ = desired;
        last_correction_ = desired - marked;
        return {desired, grid_.period, empty, first, extra, changed};
    }

    void reset() { *this = {}; }

private:
    struct Grid {
        int64_t period = 0;
        int64_t origin = 0;
        int64_t delay = 0;
        int gaps = 0;
        int64_t spread = 0;
    };

    static int64_t slot_at(int64_t time, int64_t origin, int64_t period) {
        auto difference = time - origin;
        return difference >= 0 ? difference / period : (difference + 1) / period - 1;
    }

    int64_t stamp(size_t i) const {
        return stamps_[(begin_ + i) % stamps_.size()];
    }

    void remember(int64_t value) {
        while (count_ && (count_ == stamps_.size() || value - stamp(0) > 2500 * kMs)) {
            begin_ = (begin_ + 1) % stamps_.size();
            --count_;
        }
        stamps_[(begin_ + count_) % stamps_.size()] = value;
        ++count_;
    }

    // Reject arbitrary VFR. Stamps can come directly from the source clock
    // or from a discrete capture grid emitting every second (or third) tick.
    bool discrete_input() const {
        constexpr int64_t steps[] = {16683333, 16666667, 20000000, 33366667, 33333333,
                                     40000000, 41708333, 41666667};
        for (auto step : steps) {
            size_t matching = 0;
            for (size_t i = 1; i < count_; ++i) {
                const auto interval = stamp(i) - stamp(i - 1);
                const auto multiples = (interval + step / 2) / step;
                if (multiples && std::abs(interval - multiples * step) <= 2500000) ++matching;
            }
            if (matching * 10 >= (count_ - 1) * 9) return true;
        }
        return false;
    }

    Grid fit(int64_t period) const {
        Grid best{};
        const auto first_stamp = stamp(0);
        for (int phase = 0; phase < 48; ++phase) {
            const auto origin = first_stamp - period * phase / 48;
            auto slot = int64_t{-1};
            auto low = period;
            int64_t high = 0, sum = 0, samples = 0;
            int gaps = 0;
            for (size_t i = 0; i < count_; ++i) {
                const auto time = stamp(i);
                const auto next = slot_at(time, origin, period);
                if (next == slot) continue;
                if (slot >= 0) gaps += static_cast<int>(next - slot - 1);
                if (gaps > 1) break;
                const auto late = time - origin - next * period;
                low = std::min(low, late);
                high = std::max(high, late);
                sum += late;
                ++samples;
                slot = next;
            }
            if (gaps <= 1 && samples && (!best.period || gaps < best.gaps ||
                (gaps == best.gaps && high - low < best.spread))) {
                best = {period, origin, sum / samples, gaps, high - low};
            }
        }
        return best;
    }

    bool update_grid() {
        if (count_ < 3 || stamp(count_ - 1) - stamp(0) < 2250 * kMs) return false;
        constexpr int64_t periods[] = {16683333, 20000000, 33366667, 33333333,
                                       40000000, 41708333, 41666667};
        Grid selected{}, current{};
        if (discrete_input()) {
            for (auto period : periods) {
                auto trial = fit(period);
                if (period == grid_.period) current = trial;
                if (trial.period && (!selected.period || trial.gaps < selected.gaps)) selected = trial;
            }
        }
        const bool same_family = selected.period && grid_.period &&
                                 std::abs(selected.period - grid_.period) < 100000;
        if (same_family && current.period) selected = current;
        if (selected.period && current.period && selected.period < grid_.period && !same_family) {
            // Every fit already covers 2.25 s. Confirm a faster fit again
            // before switching away from a still-usable slower grid.
            if (challenger_ != selected.period) {
                challenger_ = selected.period;
                selected = current;
            }
        } else {
            challenger_ = 0;
        }
        if (grid_.period != selected.period) {
            grid_ = selected;
            has_slot_ = false;
            return true;
        }
        if (selected.period) {
            auto shift = (selected.origin - grid_.origin) % grid_.period;
            if (shift > grid_.period / 2) shift -= grid_.period;
            if (shift < -grid_.period / 2) shift += grid_.period;
            grid_.origin += std::clamp<int64_t>(shift, -400000, 400000);
            grid_.delay += std::clamp<int64_t>(selected.delay - grid_.delay, -400000, 400000);
        }
        return false;
    }

    void clear_fit() {
        begin_ = count_ = 0;
        last_fit_ = challenger_ = 0;
        has_slot_ = false;
        grid_ = {};
    }

    std::array<int64_t, 192> stamps_{};
    size_t begin_ = 0, count_ = 0;
    Grid grid_;
    int64_t last_fit_ = 0, last_source_ = 0, last_slot_ = 0;
    int64_t challenger_ = 0, transition_ = 0, last_target_ = 0, last_correction_ = 0;
    bool has_slot_ = false;
};

} // namespace fireplay
