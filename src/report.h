#pragma once
#include <string>
#include <vector>

#include "event.h"
#include "rules.h"
#include "tmpl.h"

std::string to_json(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections = {});

// Same content as to_json as one self-contained HTML page (no scripts, no external files).
std::string to_html(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections = {});
