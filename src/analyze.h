#pragma once
#include <string>

#include "event.h"
#include "tmpl.h"

// One decode pass; raw black/freeze/silence intervals in seconds from file start.
// Throws std::runtime_error (path + FFmpeg error) if the file cannot be opened.
Detections analyze(const std::string& path, const Template& t);
