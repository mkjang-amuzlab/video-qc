#pragma once
#include <limits>
#include <vector>

// Raw detector output. end == kOpen: still open at EOF. channel -1: video.
// (Times can be negative: audio may start before the first video frame.)
constexpr double kOpen = std::numeric_limits<double>::infinity();
struct Interval { double start; double end; int channel = -1; };

struct Detections {
    std::vector<Interval> black, freeze, silence;
    double duration = 0;
    double fps = 0;
    int audio_channels = 0;
};
