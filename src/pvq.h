#pragma once
#include <string>
#include <utility>
#include <vector>

#include "rules.h"

// 4024 Perceptual Video Quality: Google UVQ 1.5 (ONNX), one score (1..5) per sampled frame.
struct PvqResult {
    std::vector<std::pair<double, double>> samples;  // (time s from first video frame, score)
    double ms_per_sample = 0;                         // model inference time only
    std::string error;                                // non-empty: reading stopped early, samples cover only part
};

// Samples the first video stream at `fps` with UVQ 1.5's own preprocessing and scores each sample
// with <model_dir>/uvq1p5.onnx. No video stream: empty result. Throws std::runtime_error if the
// file or the model cannot be opened.
PvqResult pvq_scores(const std::string& video, const std::string& model_dir, double fps = 2.0);

// ERROR if more than 5 % of samples score < 3.0 over the whole file (one instance 0..duration),
// else per 10 s window (instances = merged failing windows). note = mean raw score of the span.
// No samples or incomplete read (error set): na, never a partial-file OK.
ItemResult pvq_item(const PvqResult& r, double duration);

// Section "4024": mean/min score and sample count.
Section pvq_section(const PvqResult& r);
