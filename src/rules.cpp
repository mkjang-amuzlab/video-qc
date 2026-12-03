// [rules.cpp] 원시 검출 결과를 템플릿 기준으로 판정하는 함수들의 구현(선언/계약은 rules.h 참고).
// 모두 상태 없는 순수 함수이며, 시간은 초 단위, kOpen 구간은 file_end로 닫아서 처리한다.
#include "rules.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

std::vector<Instance> judge(std::vector<Interval> raw, double min_dur_s, double file_end) {
    std::vector<Instance> out;
    for (const auto& iv : raw) {
        // 열린 끝(kOpen)은 파일 끝으로 닫은 뒤, 길이가 임계값 "이상"인 구간을 오류로 채택(recall 우선: 정확히 2.0 s 프리즈도 검출).
        // 1e-6은 타임스탬프 부동소수 오차 허용. 임계값 0(매크로블록·컬러바)은 길이 0 구간을 빼려고 "초과" 유지.
        double end = iv.end == kOpen ? file_end : iv.end, len = end - iv.start;
        if (min_dur_s > 0 ? len >= min_dur_s - 1e-6 : len > 0) out.push_back({iv.start, end, iv.channel, -1, {}});
    }
    // 채널이 섞여 있어도 시작 시각 순으로 정렬(동률은 입력 순서 유지)
    std::stable_sort(out.begin(), out.end(), [](const Instance& a, const Instance& b) { return a.start < b.start; });
    return out;
}

ItemResult make_item(std::string id, std::string name, std::vector<Instance> inst) {
    // 항목당 최대 인스턴스 수(Aurora 동작에 맞춤). 초과분은 버리고 truncated 표시
    constexpr size_t kMax = 100;
    bool truncated = inst.size() > kMax;
    if (truncated) inst.resize(kMax);
    return {std::move(id), std::move(name), std::move(inst), truncated};
}

std::vector<Instance> short_scenes(const std::vector<Cut>& cuts, double fps, int max_frames) {
    std::vector<Instance> out;
    for (size_t k = 1; k < cuts.size() && fps > 0; ++k) {
        // 인접한 컷 a(짧은 샷의 시작), b(끝) 사이 길이를 프레임 수로 환산해 max_frames 초과면 정상
        const Cut &a = cuts[k - 1], &b = cuts[k];
        long frames = std::lround((b.t - a.t) * fps);
        if (frames > max_frames) continue;
        // 어두운 기준으로 받은 컷은 실제 컷 직후 프레임의 점수 잔향(1프레임 간격)과 구분이 안 되므로 1프레임 샷은 제외.
        if (frames < 2 && (a.dark || b.dark)) continue;
        // 구조 상관: 8x8 휘도에서 평균을 뺀 두 화면의 상관(평탄한 화면은 0).
        auto corr = [](const std::array<uint8_t, 64>& p, const std::array<uint8_t, 64>& q) {
            double mp = 0, mq = 0, spq = 0, spp = 0, sqq = 0, n = p.size();
            for (size_t i = 0; i < p.size(); ++i) mp += p[i] / n, mq += q[i] / n;
            for (size_t i = 0; i < p.size(); ++i) {
                double x = p[i] - mp, y = q[i] - mq;
                spq += x * y, spp += x * x, sqq += y * y;
            }
            return spq / std::sqrt(spp * sqq + 1e-9);
        };
        // 어두운 기준으로 받은 컷은 짧은 샷 앞뒤 화면의 구조가 같으면 번개·조명 깜박임 같은 노출 변화로 보고 제외.
        // 생성 샘플의 짧은 샷은 0.61 이하, PlanetEarth 오검출은 0.87, 0.97.
        if ((a.dark || b.dark) && corr(a.before, a.at) > 0.8) continue;
        // 짧은 샷 첫 화면과 그 뒤 첫 화면의 구조가 같으면 같은 장면이 이어지는 것(실제 컷 직후 움직임이 만든 두 번째 컷)으로 제외.
        // 생성 샘플 0.60 이하, 실제 짧은 샷 -0.12, PlanetEarth 오검출 0.75, 0.89, 0.95.
        if (corr(a.at, b.at) > 0.7) continue;
        // 플래시 제외: 짧은 샷 이전 화면(a.before)과 짧은 샷 이후 첫 화면(b.at)의 8x8 휘도 차이 합이
        // 픽셀당 평균 10 이하이면 "원래 화면으로 복귀"한 것으로 보고 오류에서 뺀다.
        // 어두운 화면은 화면 간 차이도 밝기에 비례해 작아지므로 기준을 블랙(16) 위 평균 휘도/64(최대 1)만큼 낮춤(최소 1.5).
        int diff = 0, sum = 0;  // flash: 짧은 샷 뒤의 화면이 그 앞의 화면과 같음
        for (size_t i = 0; i < a.before.size(); ++i)
            diff += std::abs(int(a.before[i]) - int(b.at[i])), sum += a.before[i] + b.at[i];
        double lum = std::clamp(sum / (2.0 * a.before.size()) - 16, 0.0, 64.0) / 64;
        if (diff <= std::max(1.5, 10 * lum) * int(a.before.size())) continue;
        // 움직임·조명 변화 제외: 앞 장면 끝(a.pre), 짧은 샷 내부(b.inner), 뒤 장면 시작(b.post)이 모두
        // 안정적이어야 함. 빠른 움직임·번개 등은 컷이 몰려 나오지만 이 구간들의 프레임 변화가 큼.
        // ponytail: PlanetEarth 11편 기준 임계값 12. 어두운 화면의 짧은 샷은 scdet 단계에서 놓침.
        if (std::max({a.pre, b.inner, b.post}) > 12) continue;
        out.push_back({a.t, b.t, -1, -1, std::to_string(frames) + " frames"});
    }
    return out;
}

std::vector<Instance> not_centered(const Detections& d, double tol) {
    // 활성 영역이 검출되지 않았거나(-1) 값이 뒤집혀 있으면 판단 불가 -> 오류 없음
    if (d.width <= 0 || d.crop_x1 < 0 || d.crop_x1 > d.crop_x2 || d.crop_y1 > d.crop_y2) return {};
    // l/r/t/b: 활성 화면 바깥의 좌/우/상/하 여백(픽셀). crop_x2/y2는 포함(inclusive) 좌표라 -1 보정
    int l = d.crop_x1, r = d.width - 1 - d.crop_x2, t = d.crop_y1, b = d.height - 1 - d.crop_y2;
    // 좌우 차이가 width*tol 이하 그리고 상하 차이가 height*tol 이하이면 중앙 정렬로 인정
    if (std::abs(l - r) <= tol * d.width && std::abs(t - b) <= tol * d.height) return {};
    return {{0, d.duration, -1, -1,
             "left=" + std::to_string(l) + " right=" + std::to_string(r) + " top=" + std::to_string(t) +
                 " bottom=" + std::to_string(b)}};
}

std::vector<Interval> intersect(const std::vector<Interval>& a0, const std::vector<Interval>& b0, double file_end) {
    // 전처리: 복사본에서 kOpen을 file_end로 닫고 start 순으로 정렬
    auto prep = [&](std::vector<Interval> v) {
        for (auto& x : v) if (x.end == kOpen) x.end = file_end;
        std::sort(v.begin(), v.end(), [](const Interval& x, const Interval& y) { return x.start < y.start; });
        return v;
    };
    auto a = prep(a0), b = prep(b0);
    std::vector<Interval> out;
    // ponytail: two-pointer는 각 목록이 겹치지 않는다고 가정 (검출기별/채널별로 성립).
    for (size_t i = 0, j = 0; i < a.size() && j < b.size();) {
        double s = std::max(a[i].start, b[j].start), e = std::min(a[i].end, b[j].end);
        if (s < e) out.push_back({s, e});
        // 먼저 끝나는 쪽 포인터를 전진
        (a[i].end < b[j].end ? i : j)++;
    }
    return out;
}

std::vector<Interval> all_silent(const std::vector<Interval>& silence, int channels, double file_end) {
    std::vector<Interval> acc;
    for (int c = 0; c < channels; ++c) {
        // 채널 c의 무음 구간만 추려서, 지금까지 누적한 교집합과 다시 교집합을 취한다.
        // 첫 채널은 자기 자신과의 교집합으로 kOpen 치환/정렬만 수행(정규화).
        std::vector<Interval> ch;
        for (const auto& x : silence) if (x.channel == c) ch.push_back(x);
        acc = c == 0 ? intersect(ch, ch, file_end) : intersect(acc, ch, file_end);
    }
    // 결과는 "모든 채널 동시 무음"을 뜻하는 channel -2로 표시. 무음이 전혀 없는 채널이 있으면 결과는 비게 된다.
    for (auto& x : acc) x.channel = -2;
    return acc;
}

std::vector<Instance> merge_all_channels(std::vector<Instance> per_ch, const std::vector<Instance>& all) {
    std::vector<Instance> out;
    // 채널별 인스턴스 x가 어떤 "전 채널" 인스턴스에 완전히 포함되면 중복이므로 버린다(1e-9초 허용 오차).
    for (auto& x : per_ch) {
        bool inside = false;
        for (const auto& a : all) inside |= a.start <= x.start + 1e-9 && x.end <= a.end + 1e-9;
        if (!inside) out.push_back(std::move(x));
    }
    out.insert(out.end(), all.begin(), all.end());
    std::stable_sort(out.begin(), out.end(), [](const Instance& a, const Instance& b) { return a.start < b.start; });
    return out;
}
