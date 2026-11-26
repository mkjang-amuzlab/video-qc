#include "rules.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

std::vector<Instance> judge(std::vector<Interval> raw, double min_dur_s, double file_end) {
    std::vector<Instance> out;
    for (const auto& iv : raw) {
        double end = iv.end == kOpen ? file_end : iv.end;
        if (end - iv.start > min_dur_s) out.push_back({iv.start, end, iv.channel, -1, {}});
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

std::vector<Instance> short_scenes(const std::vector<Cut>& cuts, double fps, int max_frames) {
    std::vector<Instance> out;
    for (size_t k = 1; k < cuts.size() && fps > 0; ++k) {
        const Cut &a = cuts[k - 1], &b = cuts[k];
        long frames = std::lround((b.t - a.t) * fps);
        if (frames > max_frames) continue;
        int diff = 0;  // flash: the picture after the short shot is the one before it
        for (size_t i = 0; i < a.before.size(); ++i) diff += std::abs(int(a.before[i]) - int(b.at[i]));
        if (diff <= 10 * int(a.before.size())) continue;
        out.push_back({a.t, b.t, -1, -1, std::to_string(frames) + " frames"});
    }
    return out;
}

std::vector<Instance> not_centered(const Detections& d, double tol) {
    if (d.width <= 0 || d.crop_x1 < 0 || d.crop_x1 > d.crop_x2 || d.crop_y1 > d.crop_y2) return {};
    int l = d.crop_x1, r = d.width - 1 - d.crop_x2, t = d.crop_y1, b = d.height - 1 - d.crop_y2;
    if (std::abs(l - r) <= tol * d.width && std::abs(t - b) <= tol * d.height) return {};
    return {{0, d.duration, -1, -1,
             "left=" + std::to_string(l) + " right=" + std::to_string(r) + " top=" + std::to_string(t) +
                 " bottom=" + std::to_string(b)}};
}

std::vector<Interval> intersect(const std::vector<Interval>& a0, const std::vector<Interval>& b0, double file_end) {
    auto prep = [&](std::vector<Interval> v) {
        for (auto& x : v) if (x.end == kOpen) x.end = file_end;
        std::sort(v.begin(), v.end(), [](const Interval& x, const Interval& y) { return x.start < y.start; });
        return v;
    };
    auto a = prep(a0), b = prep(b0);
    std::vector<Interval> out;
    // ponytail: two-pointer assumes each list is non-overlapping (true per detector / per channel).
    for (size_t i = 0, j = 0; i < a.size() && j < b.size();) {
        double s = std::max(a[i].start, b[j].start), e = std::min(a[i].end, b[j].end);
        if (s < e) out.push_back({s, e});
        (a[i].end < b[j].end ? i : j)++;
    }
    return out;
}

std::vector<Interval> all_silent(const std::vector<Interval>& silence, int channels, double file_end) {
    std::vector<Interval> acc;
    for (int c = 0; c < channels; ++c) {
        std::vector<Interval> ch;
        for (const auto& x : silence) if (x.channel == c) ch.push_back(x);
        acc = c == 0 ? intersect(ch, ch, file_end) : intersect(acc, ch, file_end);
    }
    for (auto& x : acc) x.channel = -2;
    return acc;
}

std::vector<Instance> merge_all_channels(std::vector<Instance> per_ch, const std::vector<Instance>& all) {
    std::vector<Instance> out;
    for (auto& x : per_ch) {
        bool inside = false;
        for (const auto& a : all) inside |= a.start <= x.start + 1e-9 && x.end <= a.end + 1e-9;
        if (!inside) out.push_back(std::move(x));
    }
    out.insert(out.end(), all.begin(), all.end());
    std::stable_sort(out.begin(), out.end(), [](const Instance& a, const Instance& b) { return a.start < b.start; });
    return out;
}
