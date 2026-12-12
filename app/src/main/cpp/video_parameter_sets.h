#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace fireplay {

class VideoParameterSets {
public:
    bool observe(const uint8_t *data, int length, bool hevc) {
        if (!data || length < 4) return false;
        const auto *end = data + length;
        auto prefix = find_prefix(data, end);
        bool idr = false;
        bool changed = false;
        while (prefix.header != end) {
            const auto next = find_prefix(prefix.header, end);
            auto *nal_end = next.begin;
            while (nal_end > prefix.header && nal_end[-1] == 0) --nal_end;
            const auto size = nal_end - prefix.header;
            if (size > (hevc ? 2 : 1)) {
                const int type = hevc ? (*prefix.header >> 1) & 0x3f : *prefix.header & 0x1f;
                idr |= hevc ? type == 19 || type == 20 : type == 5;
                const int slot = hevc ? type - 32 : type - 6;
                if (slot >= (hevc ? 0 : 1) && slot < 3 && size <= UINT16_MAX) {
                    auto &parameter = parameters_[slot];
                    if (parameter.size() != static_cast<size_t>(size) ||
                        std::memcmp(parameter.data(), prefix.header, parameter.size()) != 0) {
                        parameter.assign(prefix.header, nal_end);
                        changed = true;
                    }
                }
            }
            prefix = next;
        }
        if (changed) rebuild(hevc);
        return idr;
    }

    const std::vector<uint8_t> &csd() const { return csd_; }

    void clear() {
        for (auto &parameter : parameters_) parameter.clear();
        csd_.clear();
    }

private:
    struct Prefix {
        const uint8_t *begin;
        const uint8_t *header;
    };

    static Prefix find_prefix(const uint8_t *from, const uint8_t *end) {
        if (end - from < 3) return {end, end};
        for (auto *current = from + 2; current < end;) {
            const auto *one = static_cast<const uint8_t *>(std::memchr(current, 1, end - current));
            if (!one) break;
            current = one + 1;
            if (one[-2] == 0 && one[-1] == 0) return {one - 2, current};
        }
        return {end, end};
    }

    void rebuild(bool hevc) {
        csd_.clear();
        const size_t first = hevc ? 0 : 1;
        for (size_t i = first; i < parameters_.size(); ++i) {
            if (parameters_[i].empty()) return;
        }
        static constexpr uint8_t start[] = {0, 0, 0, 1};
        for (size_t i = first; i < parameters_.size(); ++i) {
            const auto &parameter = parameters_[i];
            csd_.insert(csd_.end(), start, start + sizeof(start));
            csd_.insert(csd_.end(), parameter.begin(), parameter.end());
        }
    }

    // The mirroring transport supplies one VPS, SPS and PPS per configuration.
    // AVC uses only the last two slots.
    std::array<std::vector<uint8_t>, 3> parameters_;
    std::vector<uint8_t> csd_;
};

} // namespace fireplay
