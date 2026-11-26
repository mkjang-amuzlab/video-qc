#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "rules.h"

// 300 for MPEG-TS: ETSI TR 101 290 priority 1 + 2, ISO 13818-1 PTS/DTS order, stream start after PMT.
// Times are seconds from the first PCR of the first program (byte-position interpolation between PCRs).
struct TsResult {
    std::vector<ItemResult> items;  // 300.1.1 .. 300.3.3, always all of them in fixed order
    Section info;                   // id "300": packet size, CBR, PCR PID, N/A reasons
    int packet_size = 0;            // 188 or 192 (M2TS); 0 = no TS sync found
    bool pat = false;               // a PAT section with valid CRC was seen
    std::vector<int> pmt_missing;   // PIDs listed in the PAT without a valid PMT section
    struct Es { int pid, stream_type; long long packets, scrambled; };
    std::vector<Es> es;             // elementary streams declared in PMTs
};

// max_bytes < 0: whole file. With a limit, end-of-file checks (PID gaps at the end) are skipped.
TsResult ts_check(const std::string& path, long long max_bytes = -1);

// First offset in b[0..n) where 5 sync bytes repeat every 188 or 192 bytes; returns the stride, 0 if none.
int ts_find_sync(const uint8_t* b, size_t n, size_t* offset);
