#include "analyze.h"

#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
}

namespace {

std::string av_err(int e) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, buf, sizeof buf);
    return buf;
}

// One decoded stream feeding one filter graph (buffer -> filters -> buffersink).
struct Pipe {
    AVStream* st = nullptr;
    AVCodecContext* dec = nullptr;
    AVFilterGraph* graph = nullptr;
    AVFilterContext* src = nullptr;
    AVFilterContext* sink = nullptr;
    std::string filters;  // middle of the graph, e.g. "blackdetect=...,freezedetect=..."
    std::string args;     // buffer source args the current graph was built with
    double silence_min = 0;  // shorter silences are dropped right away (judge would drop them anyway)
    std::optional<double> black_open, freeze_open;
    std::map<int, double> silence_open;  // channel (within this stream) -> start
    int ch_offset = 0;                   // first report channel of this audio stream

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
        if (e >= 0) e = avfilter_graph_parse_ptr(graph, filters.c_str(), &ins, &outs, nullptr);
        avfilter_inout_free(&ins);
        avfilter_inout_free(&outs);
        if (e >= 0) e = avfilter_graph_config(graph, nullptr);
        if (e < 0) throw std::runtime_error("filter graph '" + filters + "': " + av_err(e));
    }
};

double num(const char* s, double start) { return std::strtod(s, nullptr) - start; }

const char* meta(const AVFrame* f, const char* key) {
    const AVDictionaryEntry* e = av_dict_get(f->metadata, key, nullptr, 0);
    return e ? e->value : nullptr;
}

void collect(Pipe& p, const AVFrame* f, double start, Detections& d) {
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

void decode(Pipe& p, const AVPacket* pkt, AVFrame* frame, AVFrame* out, double start, Detections& d) {
    if (avcodec_send_packet(p.dec, pkt) < 0 && pkt) return;  // corrupt packet: skip, keep going
    while (avcodec_receive_frame(p.dec, frame) >= 0) {
        filter(p, frame, out, start, d);
        av_frame_unref(frame);
    }
}

}  // namespace

Detections analyze(const std::string& path, const Template& t) {
    AVFormatContext* raw = nullptr;
    if (int e = avformat_open_input(&raw, path.c_str(), nullptr, nullptr); e < 0)
        throw std::runtime_error(path + ": " + av_err(e));
    std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> fmt(raw, [](AVFormatContext* c) {
        avformat_close_input(&c);
    });
    if (int e = avformat_find_stream_info(fmt.get(), nullptr); e < 0)
        throw std::runtime_error(path + ": " + av_err(e));

    Detections d;
    // Time origin: first video PTS (so frame numbers are exact), else container start.
    double file_start = fmt->start_time == AV_NOPTS_VALUE ? 0 : double(fmt->start_time) / AV_TIME_BASE;
    double start = file_start;
    int vi = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vi >= 0 && fmt->streams[vi]->start_time != AV_NOPTS_VALUE)
        start = fmt->streams[vi]->start_time * av_q2d(fmt->streams[vi]->time_base);
    if (fmt->duration != AV_NOPTS_VALUE) d.duration = file_start + double(fmt->duration) / AV_TIME_BASE - start;

    std::map<int, std::unique_ptr<Pipe>> pipes;  // stream index -> pipe
    if (vi >= 0) {
        auto p = std::make_unique<Pipe>();
        p->st = fmt->streams[vi];
        p->filters = "blackdetect=d=0:pic_th=0.95:pix_th=0,freezedetect=n=-60dB:d=0";
        p->open_decoder();
        d.fps = av_q2d(av_guess_frame_rate(fmt.get(), p->st, nullptr));
        pipes[vi] = std::move(p);
    }
    // Every audio stream (MXF often has one mono track per channel); channels are numbered across streams.
    // ponytail: offsets come from the header layout; a stream that later grows channels overlaps the next one.
    for (unsigned ai = 0; ai < fmt->nb_streams; ++ai) {
        if (fmt->streams[ai]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        auto p = std::make_unique<Pipe>();
        p->st = fmt->streams[ai];
        p->filters = "silencedetect=n=" + std::to_string(t.silence_db) + "dB:d=0:m=1";
        p->silence_min = t.silence_s;
        p->ch_offset = d.audio_channels;
        p->open_decoder();
        d.audio_channels += p->st->codecpar->ch_layout.nb_channels;
        pipes[ai] = std::move(p);
    }

    std::unique_ptr<AVPacket, void (*)(AVPacket*)> pkt(av_packet_alloc(), [](AVPacket* x) { av_packet_free(&x); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> frame(av_frame_alloc(), [](AVFrame* x) { av_frame_free(&x); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> out(av_frame_alloc(), [](AVFrame* x) { av_frame_free(&x); });

    for (int errors = 0;;) {
        int e = av_read_frame(fmt.get(), pkt.get());
        if (e == AVERROR_EOF || (e < 0 && fmt->pb && avio_feof(fmt->pb))) break;
        if (e < 0) {  // demuxer hiccup on damaged data: resync and go on, unless it never recovers
            if (++errors > 1000) throw std::runtime_error(path + ": read: " + av_err(e));
            continue;
        }
        errors = 0;
        if (auto it = pipes.find(pkt->stream_index); it != pipes.end())
            decode(*it->second, pkt.get(), frame.get(), out.get(), start, d);
        av_packet_unref(pkt.get());
    }
    for (auto& [i, p] : pipes) {
        decode(*p, nullptr, frame.get(), out.get(), start, d);
        filter(*p, nullptr, out.get(), start, d);
        if (p->black_open) d.black.push_back({*p->black_open, kOpen});
        if (p->freeze_open) d.freeze.push_back({*p->freeze_open, kOpen});
        for (auto& [ch, s] : p->silence_open) d.silence.push_back({s, kOpen, ch + p->ch_offset});
    }
    return d;
}
