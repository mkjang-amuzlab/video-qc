#pragma once
#include <string>
#include <utility>
#include <vector>

#include "event.h"

// channel: -1 video/none, -2 all audio channels. pos: byte offset (-1 unknown). note: free text.
struct Instance { double start, end; int channel = -1; long long pos = -1; std::string note; };
// na: item could not be checked (shown as "N/A", e.g. stream missing or undecodable).
struct ItemResult { std::string id, name; std::vector<Instance> instances; bool truncated = false; bool na = false; };
// Free-form report section (101 summary, 102-D diagnosis, ...): ordered key/value rows.
struct Section { std::string id, title; std::vector<std::pair<std::string, std::string>> rows; };

// Keep intervals strictly longer than min_dur_s; open ends close at file_end. Sorted by start.
std::vector<Instance> judge(std::vector<Interval> raw, double min_dur_s, double file_end);

// Cap at 100 instances (Aurora ErrorUntilOccurences), flag truncation.
ItemResult make_item(std::string id, std::string name, std::vector<Instance> inst);

// 4022: neighbouring cuts max_frames or fewer apart; a flash (picture returns to the one before) is skipped.
std::vector<Instance> short_scenes(const std::vector<Cut>& cuts, double fps, int max_frames);

// 4023: one whole-file instance when left/right or top/bottom margins differ by more than tol.
std::vector<Instance> not_centered(const Detections& d, double tol);

// Overlap of two interval lists (each sorted, non-overlapping per list is not required). kOpen -> file_end.
std::vector<Interval> intersect(const std::vector<Interval>& a, const std::vector<Interval>& b, double file_end);

// Spans where all channels 0..channels-1 are silent at once, channel -2. Empty if channels == 0.
std::vector<Interval> all_silent(const std::vector<Interval>& silence, int channels, double file_end);

// Drop per-channel instances lying fully inside an "all" instance, then add the "all" ones. Sorted.
std::vector<Instance> merge_all_channels(std::vector<Instance> per_ch, const std::vector<Instance>& all);
