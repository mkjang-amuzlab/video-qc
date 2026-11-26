#pragma once
#include <vector>

// Raw detector output. end < 0: still open at EOF. channel -1: video.
struct Interval { double start; double end; int channel = -1; };

struct Detections {
    std::vector<Interval> black, freeze, silence;
    double duration = 0;
    double fps = 0;
    int audio_channels = 0;
};
