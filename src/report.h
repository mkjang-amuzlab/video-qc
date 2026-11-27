#pragma once
#include <string>
#include <vector>

#include "event.h"
#include "pvq.h"
#include "rules.h"
#include "tmpl.h"

std::string to_json(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections = {});

// Job facts only the caller knows (HTML header) and PVQ samples for the score chart.
struct JobInfo {
    std::string started, ended;  // local time "YYYY-MM-DD HH:MM:SS"
    double elapsed_s = 0;
    const PvqResult* pvq = nullptr;
};

// Aurora-style job report as one self-contained HTML page (no scripts, no external files):
// status, test summary, stream summary, PVQ chart, analysis summary/details, template information.
std::string to_html(const std::string& file, const Template& t, const Detections& d,
                    const std::vector<ItemResult>& items, const std::vector<Section>& sections = {},
                    const JobInfo& job = {});
