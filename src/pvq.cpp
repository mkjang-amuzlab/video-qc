#include "pvq.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <stdexcept>

#include <onnxruntime_cxx_api.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
}

namespace {

constexpr double kBad = 3.0, kWindow = 10.0;  // template: score < 3, > 5 %, 10 s window
constexpr int kW = 1920, kH = 1080;            // UVQ 1.5 input size

std::string av_err(int e) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, buf, sizeof buf);
    return buf;
}

std::string fmt3(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3f", v);
    return b;
}

bool over_5pct(int bad, int n) { return n > 0 && bad * 20 > n; }  // bad/n > 5 %, exact

double mean(const std::vector<std::pair<double, double>>& s, size_t a, size_t b) {
    double sum = 0;
    for (size_t i = a; i < b; ++i) sum += s[i].second;
    return b > a ? sum / double(b - a) : 0;
}

struct Uvq {
    Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "vqa-pvq"};
    Ort::Session session{nullptr};
    std::vector<float> in = std::vector<float>(3 * kW * kH);
    double ms = 0;

    explicit Uvq(const std::string& path) {
        Ort::SessionOptions so;
        so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        session = Ort::Session(env, path.c_str(), so);
    }

    // rgb24 1920x1080 -> planar CHW float in [-1, 1], exactly as UVQ's video_reader (x * 2/255 - 1).
    double score(const AVFrame* f) {
        for (int y = 0; y < kH; ++y) {
            const uint8_t* p = f->data[0] + size_t(y) * f->linesize[0];
            for (int x = 0; x < kW; ++x)
                for (int c = 0; c < 3; ++c) in[size_t(c) * kW * kH + size_t(y) * kW + x] = p[3 * x + c] * (2.f / 255.f) - 1.f;
        }
        const int64_t shape[] = {1, 3, kH, kW};
        auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value t = Ort::Value::CreateTensor<float>(mem, in.data(), in.size(), shape, 4);
        const char* names_in[] = {"frame"};
        const char* names_out[] = {"score"};
        auto t0 = std::chrono::steady_clock::now();
        auto out = session.Run(Ort::RunOptions{nullptr}, names_in, &t, 1, names_out, 1);
        ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return out[0].GetTensorData<float>()[0];
    }
};

}  // namespace

PvqResult pvq_scores(const std::string& video, const std::string& model_dir, double fps) {
    std::string model = model_dir + "/uvq1p5.onnx";
    if (!std::ifstream(model)) throw std::runtime_error("PVQ model not found: " + model);
    std::unique_ptr<Uvq> uvq;
    try {
        uvq = std::make_unique<Uvq>(model);
    } catch (const Ort::Exception& e) {
        throw std::runtime_error(model + ": " + e.what());
    }

    AVFormatContext* raw = nullptr;
    if (int e = avformat_open_input(&raw, video.c_str(), nullptr, nullptr); e < 0)
        throw std::runtime_error(video + ": " + av_err(e));
    std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> fmt(raw, [](AVFormatContext* c) {
        avformat_close_input(&c);
    });
    if (int e = avformat_find_stream_info(fmt.get(), nullptr); e < 0) throw std::runtime_error(video + ": " + av_err(e));
    int vi = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vi < 0) return {};
    AVStream* st = fmt->streams[vi];
    // Time origin = first video PTS (same as analyze()), so sample times line up with frame numbers.
    int64_t origin = st->start_time != AV_NOPTS_VALUE ? st->start_time
                     : fmt->start_time != AV_NOPTS_VALUE ? av_rescale_q(fmt->start_time, AV_TIME_BASE_Q, st->time_base)
                                                         : 0;

    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) throw std::runtime_error("no decoder for video stream");
    std::unique_ptr<AVCodecContext, void (*)(AVCodecContext*)> dec(avcodec_alloc_context3(codec),
                                                                   [](AVCodecContext* c) { avcodec_free_context(&c); });
    avcodec_parameters_to_context(dec.get(), st->codecpar);
    dec->pkt_timebase = st->time_base;
    dec->thread_count = 0;
    if (int e = avcodec_open2(dec.get(), codec, nullptr); e < 0) throw std::runtime_error("decoder: " + av_err(e));

    // UVQ's utils/video_reader.py (_video_1p5_command) filter string, plus bwdif in front: frames flagged interlaced
    // (1080i broadcast) are deinterlaced before sampling so field combing is not scored; progressive passes through.
    char chain[192];
    std::snprintf(chain, sizeof chain,
                  "bwdif=mode=send_frame:deint=interlaced,fps=%g:start_time=0:round=up,scale=w=%d:h=%d:flags=bicubic,"
                  "format=rgb24",
                  fps, kW, kH);
    std::unique_ptr<AVFilterGraph, void (*)(AVFilterGraph*)> graph(nullptr, [](AVFilterGraph* g) {
        avfilter_graph_free(&g);
    });
    AVFilterContext *src = nullptr, *sink = nullptr;
    std::string graph_args;

    PvqResult r;
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> frame(av_frame_alloc(), [](AVFrame* f) { av_frame_free(&f); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> out(av_frame_alloc(), [](AVFrame* f) { av_frame_free(&f); });

    auto drain = [&] {
        AVRational tb = av_buffersink_get_time_base(sink);
        while (av_buffersink_get_frame(sink, out.get()) >= 0) {
            try {
                r.samples.push_back({out->pts * av_q2d(tb), uvq->score(out.get())});
            } catch (const Ort::Exception& e) {
                throw std::runtime_error(std::string("PVQ inference: ") + e.what());
            }
            av_frame_unref(out.get());
        }
    };
    auto push = [&](AVFrame* f) {  // f == nullptr: EOF
        if (f) {
            if (f->best_effort_timestamp == AV_NOPTS_VALUE) return;
            f->pts = f->best_effort_timestamp - origin;
            char a[256];
            AVRational sar = f->sample_aspect_ratio.num ? f->sample_aspect_ratio : AVRational{1, 1};
            std::snprintf(a, sizeof a, "video_size=%dx%d:pix_fmt=%d:time_base=%d/%d:pixel_aspect=%d/%d", f->width,
                          f->height, f->format, st->time_base.num, st->time_base.den, sar.num, sar.den);
            std::string key = std::string(a) + ":" + std::to_string(f->colorspace) + ":" +
                              std::to_string(f->color_range) + ":" + std::to_string(f->chroma_location);
            // ponytail: a mid-stream format change rebuilds the graph without flushing; may lose one sample.
            if (!graph || graph_args != key) {
                graph_args = key;
                graph.reset(avfilter_graph_alloc());
                // Colour properties go in too (as the ffmpeg CLI does) so YUV->RGB uses the stream's matrix/range.
                src = avfilter_graph_alloc_filter(graph.get(), avfilter_get_by_name("buffer"), "in");
                AVBufferSrcParameters* par = av_buffersrc_parameters_alloc();
                par->color_space = f->colorspace;
                par->color_range = f->color_range;
                par->chroma_location = f->chroma_location;
                int e = src ? av_buffersrc_parameters_set(src, par) : AVERROR(ENOMEM);
                av_free(par);
                if (e >= 0) e = avfilter_init_str(src, a);
                if (e >= 0)
                    e = avfilter_graph_create_filter(&sink, avfilter_get_by_name("buffersink"), "out", nullptr, nullptr,
                                                     graph.get());
                AVFilterInOut* outs = avfilter_inout_alloc();
                AVFilterInOut* ins = avfilter_inout_alloc();
                outs->name = av_strdup("in");
                outs->filter_ctx = src;
                ins->name = av_strdup("out");
                ins->filter_ctx = sink;
                if (e >= 0) e = avfilter_graph_parse_ptr(graph.get(), chain, &ins, &outs, nullptr);
                avfilter_inout_free(&ins);
                avfilter_inout_free(&outs);
                if (e >= 0) e = avfilter_graph_config(graph.get(), nullptr);
                if (e < 0) throw std::runtime_error(std::string("PVQ filter graph: ") + av_err(e));
            }
        }
        if (!graph) return;
        if (int e = av_buffersrc_add_frame(src, f); e < 0) throw std::runtime_error("PVQ filter input: " + av_err(e));
        drain();
    };
    auto decode = [&](const AVPacket* pkt) {
        if (avcodec_send_packet(dec.get(), pkt) < 0 && pkt) return;  // corrupt packet: skip
        while (avcodec_receive_frame(dec.get(), frame.get()) >= 0) {
            push(frame.get());
            av_frame_unref(frame.get());
        }
    };

    AVPacket* pkt = av_packet_alloc();
    for (int errors = 0;;) {  // same EOF / resync rule as analyze()
        int e = av_read_frame(fmt.get(), pkt);
        if (e == AVERROR_EOF || (e < 0 && fmt->pb && avio_feof(fmt->pb))) break;
        if (e < 0) {
            if (++errors > 1000) {
                r.error = "read: " + av_err(e);
                break;
            }
            continue;
        }
        errors = 0;
        if (pkt->stream_index == vi) decode(pkt);
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    decode(nullptr);
    push(nullptr);
    if (!r.samples.empty()) r.ms_per_sample = uvq->ms / double(r.samples.size());
    return r;
}

ItemResult pvq_item(const PvqResult& r, double duration) {
    const auto& s = r.samples;
    ItemResult item = make_item("4024", "Perceptual Video Quality", {});
    if (s.empty() || !r.error.empty()) {
        item.na = true;
        return item;
    }
    int bad = 0;
    for (auto& p : s) bad += p.second < kBad;
    if (over_5pct(bad, int(s.size()))) return make_item("4024", item.name, {{0, duration, -1, -1, fmt3(mean(s, 0, s.size()))}});

    // 10 s windows starting at each sample; denominator = samples in the window; no partial windows past EOF.
    std::vector<Instance> inst;
    for (size_t i = 0; i < s.size() && s[i].first + kWindow <= duration + 1e-9; ++i) {
        double a = s[i].first, b = a + kWindow;
        int n = 0, nb = 0;
        for (size_t j = i; j < s.size() && s[j].first < b; ++j) ++n, nb += s[j].second < kBad;
        if (!over_5pct(nb, n)) continue;
        if (!inst.empty() && a <= inst.back().end) inst.back().end = b;  // merge overlapping/touching windows
        else inst.push_back({a, b, -1, -1, {}});
    }
    for (auto& w : inst) {
        auto lo = std::lower_bound(s.begin(), s.end(), std::make_pair(w.start, -1e9));
        auto hi = std::lower_bound(s.begin(), s.end(), std::make_pair(w.end, -1e9));
        w.note = fmt3(mean(s, lo - s.begin(), hi - s.begin()));
    }
    return make_item("4024", item.name, inst);
}

Section pvq_section(const PvqResult& r) {
    Section sec{"4024", "Perceptual Video Quality (UVQ 1.5)", {}};
    sec.rows.push_back({"samples", std::to_string(r.samples.size())});
    if (!r.error.empty()) sec.rows.push_back({"status", "미완료 (" + r.error + ")"});
    if (r.samples.empty()) return sec;
    double mn = 5;
    for (auto& p : r.samples) mn = std::min(mn, p.second);
    sec.rows.push_back({"mean_score", fmt3(mean(r.samples, 0, r.samples.size()))});
    sec.rows.push_back({"min_score", fmt3(mn)});
    return sec;
}
