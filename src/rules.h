#pragma once
#include <string>
#include <vector>

#include "event.h"

// channel: -1 video/none, -2 all audio channels. pos: byte offset (-1 unknown). note: free text.
struct Instance { double start, end; int channel = -1; long long pos = -1; std::string note; };
// na: item could not be checked (shown as "N/A", e.g. stream missing or undecodable).
struct ItemResult { std::string id, name; std::vector<Instance> instances; bool truncated = false; bool na = false; };
// Free-form report section (101 summary, 102-D diagnosis, ...): ordered key/value rows.
struct Section { std::string id, title; std::vector<std::pair<std::string, std::string>> rows; };

// Close open intervals at file_end, keep those lasting strictly longer than min_dur_s, sort by start.
std::vector<Instance> judge(std::vector<Interval> raw, double min_dur_s, double file_end);
// Caps instances at 100 (Aurora ErrorUntilOccurences).
ItemResult make_item(std::string id, std::string name, std::vector<Instance> inst);
