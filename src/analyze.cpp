#include "analyze.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/intreadwrite.h>
#include <libavutil/pixdesc.h>
}

namespace {

std::string av_err(int e) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, buf, sizeof buf);
    return buf;
}

std::string fmt(const char* f, double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, f, v);
    return buf;
}

// Per-channel run of near-full-scale samples (6001).
// same: clip_samples or more identical values in a row (flat top), not just near full scale.
struct Run { int n = 0; double start = 0, last = 0; int eq = 0; bool same = false, over = false; };

// One decoded stream feeding one filter graph (buffer -> filters -> buffersink).
struct Pipe {
    AVStream* st = nullptr;
    AVCodecContext* dec = nullptr;
    AVFilterGraph* graph = nullptr;
    AVFilterContext* src = nullptr;
    AVFilterContext* sink = nullptr;
    AVFilterContext* loud = nullptr;  // audio: second sink after ebur128
    std::string filters;  // middle of the graph, e.g. "blackdetect=...,freezedetect=..."
    std::string args;     // buffer source args the current graph was built with
    double silence_min = 0;  // shorter silences are dropped right away (judge would drop them anyway)
    std::optional<double> black_open, freeze_open, colorbar_open, mb_open;
    std::map<int, double> silence_open;  // channel (within this stream) -> start
    int ch_offset = 0;                   // first report channel of this audio stream

    // video
    std::array<uint8_t, 64> prev_thumb{};
    double ysum = 0, usum = 0, vsum = 0;
    long frames = 0;
    int depth = 8;
    std::vector<float> mb_edge;  // 4001: previous frame's block edge strength
    double mb_area = 0.05, err_t = -1e9;  // area threshold (%); time of the last frame the decoder flagged
    // audio
    std::vector<Run> runs;
    std::string loud_i, loud_lra, true_peak;
    // 103: decoder log lines (from any decoder thread) and the last packet sent
    std::mutex log_mu;
    std::vector<std::string> logs;
    std::optional<double> sent_t;
    long long sent_pos = -1;
    double last_end = 0;  // end of the latest decoded frame (duration fallback)

    ~Pipe() {
        avfilter_graph_free(&graph);
        avcodec_free_context(&dec);
    }

    void open_decoder() {
        const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
        if (!codec) throw std::runtime_error("no decoder for stream " + std::to_string(st->index));
        dec = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(dec, st->codecpar);
        dec->pkt_timebase = st->time_base;
        dec->thread_count = 0;
        dec->opaque = this;  // thread copies of the context keep it: lets the log callback find us
        if (int e = avcodec_open2(dec, codec, nullptr); e < 0) throw std::runtime_error("decoder: " + av_err(e));
    }

    bool video() const { return st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO; }

    std::string graph_args(const AVFrame* f) const {
        char args[512];
        if (video()) {
            AVRational sar = f->sample_aspect_ratio.num ? f->sample_aspect_ratio : AVRational{1, 1};
            std::snprintf(args, sizeof args, "video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d",
                          f->width, f->height, f->format, st->time_base.num, st->time_base.den, sar.num, sar.den);
        } else {
            char layout[128];
            av_channel_layout_describe(&f->ch_layout, layout, sizeof layout);
            std::snprintf(args, sizeof args, "time_base=%d/%d:sample_rate=%d:sample_fmt=%s:channel_layout=%s",
                          st->time_base.num, st->time_base.den, f->sample_rate,
                          av_get_sample_fmt_name(AVSampleFormat(f->format)), layout);
        }
        return args;
    }

    // Built from real frame data; rebuilt when the format/size/layout changes mid-stream.
    void init_graph(const std::string& a) {
        args = a;
        graph = avfilter_graph_alloc();
        int e = avfilter_graph_create_filter(&src, avfilter_get_by_name(video() ? "buffer" : "abuffer"), "in",
                                             args.c_str(), nullptr, graph);
        if (e >= 0)
            e = avfilter_graph_create_filter(&sink, avfilter_get_by_name(video() ? "buffersink" : "abuffersink"), "out",
                                             nullptr, nullptr, graph);
        AVFilterInOut* outs = avfilter_inout_alloc();
        AVFilterInOut* ins = avfilter_inout_alloc();
        outs->name = av_strdup("in");
        outs->filter_ctx = src;
        ins->name = av_strdup("out");
        ins->filter_ctx = sink;
        if (e >= 0 && !video()) {
            e = avfilter_graph_create_filter(&loud, avfilter_get_by_name("abuffersink"), "loud", nullptr, nullptr, graph);
            ins->next = avfilter_inout_alloc();
            ins->next->name = av_strdup("loud");
            ins->next->filter_ctx = loud;
        }
        if (e >= 0) e = avfilter_graph_parse_ptr(graph, filters.c_str(), &ins, &outs, nullptr);
        avfilter_inout_free(&ins);
        avfilter_inout_free(&outs);
        if (e >= 0) e = avfilter_graph_config(graph, nullptr);
        if (e < 0) throw std::runtime_error("filter graph '" + filters + "': " + av_err(e));
    }
};

// 103: decoder messages of our pipes go to the pipe (any thread); everything else to the default logger.
void log_cb(void* avcl, int level, const char* f, va_list vl) {
    const AVClass* cls = avcl ? *static_cast<const AVClass**>(avcl) : nullptr;
    if (level <= AV_LOG_ERROR && cls && std::strcmp(cls->class_name, "AVCodecContext") == 0) {
        if (auto* p = static_cast<Pipe*>(static_cast<AVCodecContext*>(avcl)->opaque)) {
            char buf[512];
            std::vsnprintf(buf, sizeof buf, f, vl);
            std::string m = buf;
            while (!m.empty() && (m.back() == '\n' || m.back() == ' ')) m.pop_back();
            std::lock_guard<std::mutex> lk(p->log_mu);
            p->logs.push_back(m);
            return;
        }
    }
    av_log_default_callback(avcl, level, f, vl);
}

struct LogGuard {
    LogGuard() { av_log_set_callback(log_cb); }
    ~LogGuard() { av_log_set_callback(av_log_default_callback); }
};

// Same position and kind as the previous entry: append to it (corrupt slices log many lines each).
void add_error(Detections& d, double t, long long pos, const char* where, const std::string& msg) {
    if (!d.decode_errors.empty()) {
        auto& b = d.decode_errors.back();
        if (b.t == t && b.where == where) {
            if (b.msg.size() < 300) b.msg += "; " + msg;
            return;
        }
    }
    d.decode_errors.push_back({t, pos, where, msg});
}

void drain_logs(Pipe& p, Detections& d) {
    std::vector<std::string> logs;
    {
        std::lock_guard<std::mutex> lk(p.log_mu);
        logs.swap(p.logs);
    }
    for (auto& m : logs)
        add_error(d, p.sent_t.value_or(0), p.sent_t ? p.sent_pos : -1, p.sent_t ? "추정" : "위치 미확인",
                  std::string(p.dec->codec->name) + ": " + m);
}

// Planar YUV sample at luma coordinates (x, y), scaled to 8 bits. Only for planar_yuv() formats.
struct Pix {
    const AVFrame* f;
    const AVPixFmtDescriptor* d;
    int operator()(int c, int x, int y) const {
        const AVComponentDescriptor& k = d->comp[c];
        if (c) x >>= d->log2_chroma_w, y >>= d->log2_chroma_h;
        const uint8_t* q = f->data[k.plane] + y * f->linesize[k.plane] + x * k.step + k.offset;
        int v = k.depth > 8 ? AV_RL16(q) : *q;
        return (v >> k.shift) >> (k.depth - 8);
    }
};

bool planar_yuv(const AVPixFmtDescriptor* d) {
    return d && (d->flags & AV_PIX_FMT_FLAG_PLANAR) && !(d->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_BE)) &&
           d->nb_components >= 3 && d->comp[0].depth >= 8 && d->comp[0].depth <= 16;
}

// 8x8 luma thumbnail (4x4 samples per cell); also sums Y/U/V for the 101 averages.
std::array<uint8_t, 64> thumb(const Pix& px, int w, int h, Pipe& p) {
    std::array<uint8_t, 64> t{};
    for (int cy = 0; cy < 8; ++cy)
        for (int cx = 0; cx < 8; ++cx) {
            int s = 0;
            for (int j = 0; j < 4; ++j)
                for (int i = 0; i < 4; ++i) {
                    int x = (cx * 4 + i) * w / 32 + w / 64, y = (cy * 4 + j) * h / 32 + h / 64;
                    int v = px(0, x, y);
                    s += v;
                    p.ysum += v, p.usum += px(1, x, y), p.vsum += px(2, x, y);
                }
            t[cy * 8 + cx] = uint8_t(s / 16);
        }
    return t;
}

// 4012: SMPTE (7 bars) or EBU (8 bars) colour bars across rows at 20 % and 50 % height.
bool colorbar(const Pix& px, int w, int h) {
    static const int cb[7] = {0, -1, 1, -1, 1, -1, 1}, cr[7] = {0, 1, -1, -1, 1, 1, -1};
    for (int n : {7, 8}) {
        double mean[2][8][3];
        bool ok = true;
        for (int r = 0; r < 2 && ok; ++r) {
            int y = h * (r ? 50 : 20) / 100;
            for (int b = 0; b < n && ok; ++b) {
                int x0 = b * w / n, x1 = (b + 1) * w / n, m = (x1 - x0) / 5, step = std::max(1, (x1 - x0) / 16);
                int lo = 255, hi = 0, cnt = 0;
                double s[3] = {};
                for (int x = x0 + m; x < x1 - m; x += step, ++cnt)
                    for (int c = 0; c < 3; ++c) {
                        int v = px(c, x, y);
                        s[c] += v;
                        if (!c) lo = std::min(lo, v), hi = std::max(hi, v);
                    }
                ok = cnt > 0 && hi - lo <= 12;  // flat inside the bar
                for (int c = 0; c < 3 && ok; ++c) mean[r][b][c] = s[c] / cnt;
            }
        }
        for (int b = 0; b < n && ok; ++b)  // same bars in both rows (vertical bars)
            for (int c = 0; c < 3; ++c) ok &= std::fabs(mean[0][b][c] - mean[1][b][c]) <= 8;
        for (int b = 0; b < 7 && ok; ++b) {
            const double* v = mean[0][b];
            if (b) ok &= v[0] <= mean[0][b - 1][0] - 4;  // luma falls bar by bar
            double du = v[1] - 128, dv = v[2] - 128;
            ok &= cb[b] ? cb[b] * du > 4 : std::fabs(du) < 8;
            ok &= cr[b] ? cr[b] * dv > 4 : std::fabs(dv) < 8;
        }
        if (n == 8 && ok) ok = mean[0][7][0] <= mean[0][6][0] - 4;  // EBU: black last
        if (ok) return true;
    }
    return false;
}

// 4023: grow the union of active picture (line average luma above 24 like cropdetect) over the file.
// Only lines outside the current union are scanned, so the cost drops to zero once it is full frame.
void grow_crop(const Pix& px, int w, int h, Detections& d) {
    if (d.crop_x1 < 0 || d.width != w || d.height != h) d.crop_x1 = w, d.crop_x2 = -1, d.crop_y1 = h, d.crop_y2 = -1;
    auto row = [&](int y) { long s = 0, n = 0; for (int x = 0; x < w; x += 2, ++n) s += px(0, x, y); return s > 24 * n; };
    auto col = [&](int x) { long s = 0, n = 0; for (int y = 0; y < h; y += 2, ++n) s += px(0, x, y); return s > 24 * n; };
    for (int y = 0; y < d.crop_y1; ++y) if (row(y)) { d.crop_y1 = y; break; }
    if (d.crop_y1 == h) return;  // all black so far
    for (int y = h - 1; y > d.crop_y2; --y) if (row(y)) { d.crop_y2 = y; break; }
    for (int x = 0; x < d.crop_x1; ++x) if (col(x)) { d.crop_x1 = x; break; }
    for (int x = w - 1; x > d.crop_x2; --x) if (col(x)) { d.crop_x2 = x; break; }
}

double num(const char* s, double start) { return std::strtod(s, nullptr) - start; }

const char* meta(const AVFrame* f, const char* key) {
    const AVDictionaryEntry* e = av_dict_get(f->metadata, key, nullptr, 0);
    return e ? e->value : nullptr;
}

// 4001 (provisional; criteria open, see docs/research/4001-macroblocking-methods.md): a 16x16 luma block is
// broken when its 4 edges jump much more than the pixels just inside them and did not one frame earlier
// (grid-aligned and sudden). 4-connected broken blocks form one region; the largest region's area is returned.
// ponytail: knobs are first guesses, calibrate on damaged material; no motion compensation, cut frames skipped.
constexpr int kMb = 16;
constexpr double kEdgeMin = 10, kEdgeRatio = 3, kEdgeRatioErr = 2, kErrWindowS = 2;

// Mean edge jump over the 4 block sides; *sides = how many sides alone reach kEdgeMin (text/graphics strokes
// usually line up with only one or two sides of a block, a replaced block with all four).
double block_edges(const Pix& px, int x0, int y0, double* inner, int* sides) {
    int s[4] = {}, in = 0, x1 = x0 + kMb - 1, y1 = y0 + kMb - 1;
    for (int i = 0; i < kMb; ++i) {
        int x = x0 + i, y = y0 + i;
        s[0] += std::abs(px(0, x0 - 1, y) - px(0, x0, y)), s[1] += std::abs(px(0, x1, y) - px(0, x1 + 1, y));
        s[2] += std::abs(px(0, x, y0 - 1) - px(0, x, y0)), s[3] += std::abs(px(0, x, y1) - px(0, x, y1 + 1));
        in += std::abs(px(0, x0, y) - px(0, x0 + 1, y)) + std::abs(px(0, x1 - 1, y) - px(0, x1, y)) +
              std::abs(px(0, x, y0) - px(0, x, y0 + 1)) + std::abs(px(0, x, y1 - 1) - px(0, x, y1));
    }
    *sides = 0;
    for (int v : s) *sides += v >= kEdgeMin * kMb;
    *inner = in / (4.0 * kMb);
    return (s[0] + s[1] + s[2] + s[3]) / (4.0 * kMb);
}

double macroblock(const Pix& px, int w, int h, bool skip, bool err, Pipe& p) {
    int bw = w / kMb, bh = h / kMb, n = bw * bh;
    std::vector<float> edge(n, 0);
    std::vector<uint8_t> hit(n, 0);
    skip |= p.mb_edge.size() != edge.size();
    for (int by = 1; by < bh - 1; ++by)  // border blocks have no outer neighbour: not checked
        for (int bx = 1; bx < bw - 1; ++bx) {
            int b = by * bw + bx;
            double in;
            int sides;
            edge[b] = float(block_edges(px, bx * kMb, by * kMb, &in, &sides));
            hit[b] = !skip && sides >= 3 && edge[b] >= kEdgeMin && edge[b] >= (err ? kEdgeRatioErr : kEdgeRatio) * (in + 2) &&
                     p.mb_edge[b] * 2 < edge[b];
        }
    p.mb_edge.swap(edge);
    int best = 0;
    std::vector<int> todo;
    for (int s = 0; s < n; ++s) {
        if (!hit[s]) continue;
        int size = 0;
        hit[s] = 0, todo.push_back(s);
        while (!todo.empty()) {
            int b = todo.back();
            todo.pop_back(), ++size;
            for (int nb : {b - 1, b + 1, b - bw, b + bw})
                if (nb >= 0 && nb < n && hit[nb] && (nb / bw == b / bw || nb % bw == b % bw)) hit[nb] = 0, todo.push_back(nb);
        }
        best = std::max(best, size);
    }
    return 100.0 * best * kMb * kMb / (double(w) * h);
}

// Video frame pixels: thumbnails/cuts, colour bars, active picture, macroblocking.
void inspect_video(Pipe& p, const AVFrame* f, double start, Detections& d) {
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(AVPixelFormat(f->format));
    if (!planar_yuv(desc)) return;  // ponytail: packed/RGB/big-endian formats skip pixel checks
    Pix px{f, desc};
    int w = f->width, h = f->height;
    double t = f->pts * av_q2d(av_buffersink_get_time_base(p.sink)) - start;
    p.depth = desc->comp[0].depth;
    auto th = thumb(px, w, h, p);
    const char* cut = meta(f, "lavfi.scd.time");
    if (cut && p.frames) d.cuts.push_back({num(cut, start), p.prev_thumb, th});
    p.prev_thumb = th;
    ++p.frames;

    bool bar = colorbar(px, w, h);
    if (bar && !p.colorbar_open) p.colorbar_open = t;
    if (!bar && p.colorbar_open) {
        d.colorbar.push_back({*p.colorbar_open, t});
        p.colorbar_open.reset();
    }
    bool mb = macroblock(px, w, h, cut, t - p.err_t <= kErrWindowS, p) >= p.mb_area;
    if (mb && !p.mb_open) p.mb_open = t;
    if (!mb && p.mb_open) {
        d.macroblock.push_back({*p.mb_open, t});
        p.mb_open.reset();
    }
    grow_crop(px, w, h, d);
    d.width = w, d.height = h;
}

// 6001 on decoded PCM, before any filter touches the samples.
void inspect_audio(Pipe& p, const AVFrame* f, double t0, double thr, int min_n, Detections& d) {
    auto fmt = AVSampleFormat(f->format);
    int chs = f->ch_layout.nb_channels, planar = av_sample_fmt_is_planar(fmt);
    if (int(p.runs.size()) < chs) p.runs.resize(chs);
    for (int c = 0; c < chs; ++c) {
        Run& r = p.runs[c];
        for (int i = 0; i < f->nb_samples; ++i) {
            const uint8_t* b = f->extended_data[planar ? c : 0];
            int k = planar ? i : i * chs + c;
            double x;
            switch (av_get_packed_sample_fmt(fmt)) {
                case AV_SAMPLE_FMT_U8: x = (b[k] - 128) / 128.0; break;
                case AV_SAMPLE_FMT_S16: x = reinterpret_cast<const int16_t*>(b)[k] / 32768.0; break;
                case AV_SAMPLE_FMT_S32: x = reinterpret_cast<const int32_t*>(b)[k] / 2147483648.0; break;
                case AV_SAMPLE_FMT_FLT: x = reinterpret_cast<const float*>(b)[k]; break;
                case AV_SAMPLE_FMT_DBL: x = reinterpret_cast<const double*>(b)[k]; break;
                default: return;
            }
            double t = t0 + double(i) / f->sample_rate;
            if (std::fabs(x) >= thr) {
                if (!r.n) r = {0, t, x, 0, false, false};
                r.eq = x == r.last ? r.eq + 1 : 1;
                r.last = x;
                r.same |= r.eq >= min_n;
                r.over |= std::fabs(x) > 1.0;
                ++r.n;
            } else {
                if (r.n >= min_n) d.clips.push_back({r.start, t, c + p.ch_offset, r.same, r.over});
                r.n = 0;
            }
        }
    }
}

void collect(Pipe& p, const AVFrame* f, double start, Detections& d) {
    if (p.video()) inspect_video(p, f, start, d);

    if (const char* v = meta(f, "lavfi.black_end"); v && p.black_open) {
        d.black.push_back({*p.black_open, num(v, start)});
        p.black_open.reset();
    }
    if (const char* v = meta(f, "lavfi.black_start"); v && !p.black_open) p.black_open = num(v, start);

    // With d=0, freezedetect tags a moving frame with both start and end: not a freeze, drop it.
    const char* fs = meta(f, "lavfi.freezedetect.freeze_start");
    const char* fe = meta(f, "lavfi.freezedetect.freeze_end");
    if (fe && !fs && p.freeze_open) {
        d.freeze.push_back({*p.freeze_open, num(fe, start)});
        p.freeze_open.reset();
    } else if (fs && !fe && !p.freeze_open) {
        p.freeze_open = num(fs, start);
    }

    // silencedetect m=1 keys: lavfi.silence_start.N / lavfi.silence_end.N, N = channel + 1.
    // A frame keeps only the last start/end per channel (d=0 also fires on waveform zero crossings),
    // so: close on end; open on start only if it came after that end. Error <= one audio frame.
    const AVDictionaryEntry* e = nullptr;
    std::map<int, double> ends;
    while ((e = av_dict_get(f->metadata, "lavfi.silence_end.", e, AV_DICT_IGNORE_SUFFIX))) {
        int ch = std::atoi(e->key + std::strlen("lavfi.silence_end.")) - 1;
        ends[ch] = num(e->value, start);
        if (auto it = p.silence_open.find(ch); it != p.silence_open.end()) {
            if (ends[ch] - it->second > p.silence_min) d.silence.push_back({it->second, ends[ch], ch + p.ch_offset});
            p.silence_open.erase(it);
        }
    }
    while ((e = av_dict_get(f->metadata, "lavfi.silence_start.", e, AV_DICT_IGNORE_SUFFIX))) {
        int ch = std::atoi(e->key + std::strlen("lavfi.silence_start.")) - 1;
        double s = num(e->value, start);
        if (auto it = ends.find(ch); it == ends.end() || s > it->second) p.silence_open.emplace(ch, s);
    }
}

void drain(Pipe& p, AVFrame* out, double start, Detections& d) {
    while (av_buffersink_get_frame(p.sink, out) >= 0) {
        collect(p, out, start, d);
        av_frame_unref(out);
    }
    while (p.loud && av_buffersink_get_frame(p.loud, out) >= 0) {
        if (const char* v = meta(out, "lavfi.r128.I")) p.loud_i = v;
        if (const char* v = meta(out, "lavfi.r128.LRA")) p.loud_lra = v;
        if (const char* v = meta(out, "lavfi.r128.true_peak")) p.true_peak = v;
        av_frame_unref(out);
    }
}

// Push decoded frames (or flush with frame == nullptr) through the graph.
void filter(Pipe& p, AVFrame* frame, AVFrame* out, double start, Detections& d) {
    if (frame) {
        if (frame->best_effort_timestamp == AV_NOPTS_VALUE) return;  // no time: cannot place it
        frame->pts = frame->best_effort_timestamp;
        std::string a = p.graph_args(frame);
        if (p.graph && a != p.args) {  // format change: flush and drop the old graph, open intervals carry over
            filter(p, nullptr, out, start, d);
            avfilter_graph_free(&p.graph);
        }
        if (!p.graph) p.init_graph(a);
    }
    if (!p.graph) return;
    if (int e = av_buffersrc_add_frame(p.src, frame); e < 0)  // nullptr = EOF
        throw std::runtime_error("filter input: " + av_err(e));
    drain(p, out, start, d);
}

std::string error_flags(int f) {
    std::string s;
    if (f & FF_DECODE_ERROR_INVALID_BITSTREAM) s += " invalid_bitstream";
    if (f & FF_DECODE_ERROR_MISSING_REFERENCE) s += " missing_reference";
    if (f & FF_DECODE_ERROR_CONCEALMENT_ACTIVE) s += " concealment";
    if (f & FF_DECODE_ERROR_DECODE_SLICES) s += " decode_slices";
    return s.empty() ? " corrupt" : s;
}

void receive(Pipe& p, AVFrame* frame, AVFrame* out, double start, const Template& tp, Detections& d);

void decode(Pipe& p, const AVPacket* pkt, AVFrame* frame, AVFrame* out, double start, const Template& tp,
            Detections& d) {
    double tb = av_q2d(p.st->time_base);
    if (pkt) {
        int64_t ts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
        if (ts != AV_NOPTS_VALUE) p.sent_t = ts * tb - start, p.sent_pos = pkt->pos;
    }
    // A send error is reported and the packet skipped, but frames are always received: with frame threads an
    // error can leave the decoder full, and only receiving empties it. EAGAIN: receive, then send once more.
    for (int tries = 0; tries < 2; ++tries) {
        int e = avcodec_send_packet(p.dec, pkt);
        drain_logs(p, d);
        if (e < 0 && pkt && e != AVERROR(EAGAIN))
            add_error(d, p.sent_t.value_or(0), pkt->pos, p.sent_t ? "확정" : "위치 미확인",
                      std::string(p.dec->codec->name) + ": " + av_err(e));
        receive(p, frame, out, start, tp, d);
        if (e != AVERROR(EAGAIN) || !pkt) break;
    }
}

void receive(Pipe& p, AVFrame* frame, AVFrame* out, double start, const Template& tp, Detections& d) {
    double tb = av_q2d(p.st->time_base);
    while (avcodec_receive_frame(p.dec, frame) >= 0) {
        drain_logs(p, d);
        if (frame->best_effort_timestamp != AV_NOPTS_VALUE)
            p.last_end = std::max(p.last_end, (frame->best_effort_timestamp + frame->duration) * tb - start);
        if (p.video()) {
            if ((frame->decode_error_flags || (frame->flags & AV_FRAME_FLAG_CORRUPT)) &&
                frame->best_effort_timestamp != AV_NOPTS_VALUE) {
                p.err_t = frame->best_effort_timestamp * tb - start;
                add_error(d, frame->best_effort_timestamp * tb - start, -1, "확정",
                          std::string(p.dec->codec->name) + ": frame" + error_flags(frame->decode_error_flags));
            }
        } else if (frame->best_effort_timestamp != AV_NOPTS_VALUE) {
            inspect_audio(p, frame, frame->best_effort_timestamp * tb - start, std::pow(10.0, tp.clip_dbfs / 20),
                          tp.clip_samples, d);
        }
        filter(p, frame, out, start, d);
        av_frame_unref(frame);
    }
}

const char* field_order(AVFieldOrder f) {
    return f == AV_FIELD_PROGRESSIVE ? "progressive" : f == AV_FIELD_UNKNOWN ? "unknown" : "interlaced";
}

// 101: container and stream description (no decoding needed).
void describe(const AVFormatContext* fc, Detections& d) {
    auto& r = d.summary;
    r.push_back({"format", fc->iformat->long_name ? fc->iformat->long_name : fc->iformat->name});
    if (fc->bit_rate > 0) r.push_back({"bit_rate", std::to_string(fc->bit_rate / 1000) + " kb/s"});
    for (unsigned i = 0; i < fc->nb_streams; ++i) {
        const AVStream* s = fc->streams[i];
        const AVCodecParameters* c = s->codecpar;
        std::string v = avcodec_get_name(c->codec_id);
        if (const char* prof = avcodec_profile_name(c->codec_id, c->profile)) v += std::string(" ") + prof;
        if (c->bit_rate > 0) v += ", " + std::to_string(c->bit_rate / 1000) + " kb/s";
        if (c->codec_type == AVMEDIA_TYPE_VIDEO) {
            const char* pf = av_get_pix_fmt_name(AVPixelFormat(c->format));
            v += ", " + std::to_string(c->width) + "x" + std::to_string(c->height) + ", " +
                 fmt("%.3f fps", av_q2d(s->avg_frame_rate)) + ", " + (pf ? pf : "?") + ", " +
                 av_color_primaries_name(c->color_primaries) + "/" + av_color_transfer_name(c->color_trc) + "/" +
                 av_color_space_name(c->color_space) + " " + av_color_range_name(c->color_range) + ", " +
                 field_order(c->field_order);
        } else if (c->codec_type == AVMEDIA_TYPE_AUDIO) {
            char layout[128];
            av_channel_layout_describe(&c->ch_layout, layout, sizeof layout);
            v += ", " + std::to_string(c->sample_rate) + " Hz, " + layout;
        } else {
            v = std::string(av_get_media_type_string(c->codec_type) ? av_get_media_type_string(c->codec_type) : "data") +
                " " + v;
        }
        r.push_back({"stream " + std::to_string(i), v});
    }
}

}  // namespace

Detections analyze(const std::string& path, const Template& t) {
    AVFormatContext* raw = nullptr;
    if (int e = avformat_open_input(&raw, path.c_str(), nullptr, nullptr); e < 0)
        throw std::runtime_error(path + ": " + av_err(e));
    std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> fmtc(raw, [](AVFormatContext* c) {
        avformat_close_input(&c);
    });
    if (int e = avformat_find_stream_info(fmtc.get(), nullptr); e < 0)
        throw std::runtime_error(path + ": " + av_err(e));

    Detections d;
    describe(fmtc.get(), d);
    // Time origin: first video PTS (so frame numbers are exact), else container start.
    double file_start = fmtc->start_time == AV_NOPTS_VALUE ? 0 : double(fmtc->start_time) / AV_TIME_BASE;
    double start = file_start;
    int vi = av_find_best_stream(fmtc.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vi >= 0 && fmtc->streams[vi]->start_time != AV_NOPTS_VALUE)
        start = fmtc->streams[vi]->start_time * av_q2d(fmtc->streams[vi]->time_base);
    if (fmtc->duration != AV_NOPTS_VALUE) d.duration = file_start + double(fmtc->duration) / AV_TIME_BASE - start;

    LogGuard log_guard;  // before the pipes: outlives their decoders
    std::map<int, std::unique_ptr<Pipe>> pipes;  // stream index -> pipe
    if (vi >= 0) {
        auto p = std::make_unique<Pipe>();
        p->st = fmtc->streams[vi];
        p->filters = "blackdetect=d=0:pic_th=0.95:pix_th=0,freezedetect=n=-60dB:d=0,scdet";
        p->open_decoder();
        d.fps = av_q2d(av_guess_frame_rate(fmtc.get(), p->st, nullptr));
        pipes[vi] = std::move(p);
    }
    // Every audio stream (MXF often has one mono track per channel); channels are numbered across streams.
    // ponytail: offsets come from the header layout; a stream that later grows channels overlaps the next one.
    for (unsigned ai = 0; ai < fmtc->nb_streams; ++ai) {
        if (fmtc->streams[ai]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        auto p = std::make_unique<Pipe>();
        p->st = fmtc->streams[ai];
        // ebur128 needs a resampler in front (delay, rechunked frames): own branch, so silence times stay exact.
        // Clipping reads raw PCM before the graph.
        p->filters = "[in]asplit[a][b];[a]silencedetect=n=" + std::to_string(t.silence_db) +
                     "dB:d=0:m=1[out];[b]ebur128=peak=true:metadata=1[loud]";
        // "with silence" options need the short silences too.
        p->mb_area = t.mb_area_pct;
        p->silence_min = t.black_with_silence || t.freeze_with_silence ? 0 : t.silence_s;
        p->ch_offset = d.audio_channels;
        p->open_decoder();
        d.audio_channels += p->st->codecpar->ch_layout.nb_channels;
        pipes[ai] = std::move(p);
    }

    std::unique_ptr<AVPacket, void (*)(AVPacket*)> pkt(av_packet_alloc(), [](AVPacket* x) { av_packet_free(&x); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> frame(av_frame_alloc(), [](AVFrame* x) { av_frame_free(&x); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> out(av_frame_alloc(), [](AVFrame* x) { av_frame_free(&x); });

    int gop_min = 0, gop_max = 0, gop_n = -1;  // packets between video keyframes; -1: no keyframe yet
    for (int errors = 0;;) {
        int e = av_read_frame(fmtc.get(), pkt.get());
        if (e == AVERROR_EOF || (e < 0 && fmtc->pb && avio_feof(fmtc->pb))) break;
        if (e < 0) {  // demuxer hiccup on damaged data: resync and go on, unless it never recovers
            if (++errors > 1000) throw std::runtime_error(path + ": read: " + av_err(e));
            continue;
        }
        errors = 0;
        if (pkt->stream_index == vi) {
            if ((pkt->flags & AV_PKT_FLAG_KEY) && gop_n > 0) {
                gop_min = gop_min ? std::min(gop_min, gop_n) : gop_n;
                gop_max = std::max(gop_max, gop_n);
            }
            if (pkt->flags & AV_PKT_FLAG_KEY) gop_n = 0;
            if (gop_n >= 0) ++gop_n;
        }
        if (auto it = pipes.find(pkt->stream_index); it != pipes.end())
            decode(*it->second, pkt.get(), frame.get(), out.get(), start, t, d);
        av_packet_unref(pkt.get());
    }
    for (auto& [i, p] : pipes) {
        decode(*p, nullptr, frame.get(), out.get(), start, t, d);
        drain_logs(*p, d);
        d.duration = std::max(d.duration, p->last_end);  // container may not know it (raw ES, pipes)
        filter(*p, nullptr, out.get(), start, d);
        if (p->black_open) d.black.push_back({*p->black_open, kOpen});
        if (p->freeze_open) d.freeze.push_back({*p->freeze_open, kOpen});
        if (p->colorbar_open) d.colorbar.push_back({*p->colorbar_open, kOpen});
        if (p->mb_open) d.macroblock.push_back({*p->mb_open, kOpen});
        for (auto& [ch, s] : p->silence_open) d.silence.push_back({s, kOpen, ch + p->ch_offset});
        for (size_t c = 0; c < p->runs.size(); ++c)
            if (p->runs[c].n >= t.clip_samples)
                d.clips.push_back({p->runs[c].start, kOpen, int(c) + p->ch_offset, p->runs[c].same, p->runs[c].over});

        if (p->video() && p->frames) {
            // BT.601/709 video levels: Y 16..235 -> 0..700 mV, C 16..240 centred at 128 -> +-350 mV
            long n = p->frames * 1024;
            d.summary.push_back({"luma_avg", fmt("%.1f mV", (p->ysum / n - 16) / 219 * 700)});
            d.summary.push_back({"chroma_avg", fmt("Cb %.1f mV", (p->usum / n - 128) / 224 * 700) +
                                                   fmt(", Cr %.1f mV", (p->vsum / n - 128) / 224 * 700)});
            if (gop_max) d.summary.push_back({"gop", std::to_string(gop_min) + ".." + std::to_string(gop_max)});
        }
        if (!p->video() && !p->loud_i.empty()) {
            double tp = std::strtod(p->true_peak.c_str(), nullptr);
            d.summary.push_back({"loudness " + std::to_string(i),
                                 p->loud_i + " LUFS, LRA " + p->loud_lra + " LU, true peak " +
                                     (tp > 0 ? fmt("%.1f dBTP", 20 * std::log10(tp)) : std::string("-inf dBTP"))});
        }
    }
    return d;
}
