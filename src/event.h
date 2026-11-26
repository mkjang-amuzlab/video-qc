#pragma once
#include <array>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// Raw detector output. end == kOpen: still open at EOF. channel -1: video.
// (Times can be negative: audio may start before the first video frame.)
constexpr double kOpen = std::numeric_limits<double>::infinity();

struct Interval { double start; double end; int channel = -1; };

// Scene cut at t, with 8x8 luma thumbnails of the frame before the cut and of the cut frame.
struct Cut { double t; std::array<uint8_t, 64> before, at; };

struct Clip { double start, end; int channel; bool same_value, over_one; };

// where: "확정" (tied to a packet/frame), "추정" (decoder log, last packet sent), "위치 미확인".
struct DecodeError { double t; long long pos; std::string where, msg; };

struct Detections {
    std::vector<Interval> black, freeze, silence, colorbar, macroblock;
    std::vector<Cut> cuts;
    std::vector<Clip> clips;
    std::vector<DecodeError> decode_errors;
    double duration = 0;
    double fps = 0;
    int audio_channels = 0;
    int width = 0, height = 0;
    int crop_x1 = -1, crop_x2 = -1, crop_y1 = -1, crop_y2 = -1;  // union of active picture over the file
    std::vector<std::pair<std::string, std::string>> summary;     // 101 rows
};
