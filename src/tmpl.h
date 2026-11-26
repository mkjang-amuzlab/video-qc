#pragma once
#include <optional>
#include <string>
#include <string_view>

struct Template {
    std::string name;
    double black_s, freeze_s, silence_s, silence_db;
    int short_scene_frames = 8;     // 4022: cut-to-cut gap of this many frames or fewer is an error
    double mb_area_pct = 0.05;      // 4001: one broken-block region at least this % of the frame
    double center_tol = 0.01;       // 4023: margin difference allowed, fraction of width/height
    double clip_dbfs = -0.1;        // 6001: |sample| at or above this level ...
    int clip_samples = 3;           // ... for this many consecutive samples
    bool black_with_silence = false, freeze_with_silence = false;  // 4002.001/.003 option
};

std::optional<Template> builtin_template(std::string_view name);

// Built-in name, or a flat JSON file (*.json) whose keys override AMUZ_ORIGIN.
// On failure returns nullopt and puts the reason in *err.
std::optional<Template> load_template(const std::string& name_or_path, std::string* err);
