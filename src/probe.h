#pragma once
#include <string>
#include <vector>

#include "rules.h"

// 102 Quick Scan + 102-D diagnosis: size, magic bytes, container structure (file head/tail), short decode.
// Action: Warn = all checks continue, Partial = some streams/ranges unusable, Stop = skip quality checks.
struct Finding {
    enum Action { Warn, Partial, Stop };
    std::string code, msg;  // code: D01..D62 (D15 = TS last packet truncated)
    long long pos = -1;     // byte offset, -1 unknown
    Action action = Warn;
};
struct ProbeResult {
    std::string format;  // ts, m2ts, mp4, mxf, ps, hls, wav, avi, mkv, or "" (unknown)
    std::vector<Finding> findings;
    bool stop() const;
    bool unsupported() const { return format == "wav" || format == "avi" || format == "mkv"; }
};

// Throws std::runtime_error if the file cannot be opened.
ProbeResult probe(const std::string& path);
ItemResult probe_item(const ProbeResult& r);     // id "102": one instance per Partial/Stop finding
Section probe_section(const ProbeResult& r);     // id "102-D": format, result, one row per finding
