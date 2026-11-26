#pragma once
#include <string>
#include <vector>

#include "event.h"

struct Instance { double start, end; int channel; };
struct ItemResult { std::string id, name; std::vector<Instance> instances; bool truncated = false; };

// Close open intervals at file_end, keep those lasting strictly longer than min_dur_s, sort by start.
std::vector<Instance> judge(std::vector<Interval> raw, double min_dur_s, double file_end);
// Caps instances at 100 (Aurora ErrorUntilOccurences).
ItemResult make_item(std::string id, std::string name, std::vector<Instance> inst);
