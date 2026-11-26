#include "rules.h"

#include <algorithm>

std::vector<Instance> judge(std::vector<Interval> raw, double min_dur_s, double file_end) {
    std::vector<Instance> out;
    for (const auto& iv : raw) {
        double end = iv.end == kOpen ? file_end : iv.end;
        if (end - iv.start > min_dur_s) out.push_back({iv.start, end, iv.channel});
    }
    std::stable_sort(out.begin(), out.end(), [](const Instance& a, const Instance& b) { return a.start < b.start; });
    return out;
}

ItemResult make_item(std::string id, std::string name, std::vector<Instance> inst) {
    constexpr size_t kMax = 100;
    bool truncated = inst.size() > kMax;
    if (truncated) inst.resize(kMax);
    return {std::move(id), std::move(name), std::move(inst), truncated};
}
