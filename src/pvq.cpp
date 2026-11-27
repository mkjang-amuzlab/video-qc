// pvq.cpp: 항목 4024 (Perceptual Video Quality) 구현.
// 처리 흐름:
//   1) FFmpeg 로 첫 비디오 스트림을 디코딩한다.
//   2) libavfilter 체인(bwdif -> fps -> scale -> format=rgb24)으로 디인터레이스, 샘플링(기본 2fps),
//      1920x1080 리사이즈, RGB24 변환을 한 번에 수행한다.
//   3) 각 샘플을 [-1, 1] 범위의 planar CHW float 텐서로 바꿔 ONNX Runtime 으로 UVQ 1.5 모델에 넣고
//      프레임당 점수(1~5)를 얻는다.
//   4) pvq_item() 이 점수열을 템플릿 기준(점수 < 3.0 인 샘플이 5% 초과)으로 판정한다.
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

// 판정 상수. kBad: 이 점수 미만이면 "나쁜" 샘플(점수 척도 1~5), kWindow: 구간 판정 윈도우 길이(초).
// kW/kH: UVQ 1.5 모델의 고정 입력 해상도(픽셀). 입력 영상은 항상 이 크기로 리사이즈된다.
constexpr double kBad = 3.0, kWindow = 10.0;  // template: score < 3, > 5 %, 10 s window
constexpr int kW = 1920, kH = 1080;            // UVQ 1.5 input size

// FFmpeg 오류 코드를 사람이 읽을 수 있는 문자열로 변환.
std::string av_err(int e) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, buf, sizeof buf);
    return buf;
}

// 소수 3자리 문자열 (점수 표시용).
std::string fmt3(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.3f", v);
    return b;
}

// 나쁜 샘플 비율이 5%를 "초과"하는지. bad/n > 0.05 를 정수 연산(bad*20 > n)으로 계산해 부동소수 오차가 없다.
// 정확히 5%이면 false (초과가 아님).
bool over_5pct(int bad, int n) { return n > 0 && bad * 20 > n; }  // bad/n > 5 %, exact

// 샘플 인덱스 구간 [a, b) 의 점수 평균. 구간이 비어 있으면 0.
double mean(const std::vector<std::pair<double, double>>& s, size_t a, size_t b) {
    double sum = 0;
    for (size_t i = a; i < b; ++i) sum += s[i].second;
    return b > a ? sum / double(b - a) : 0;
}

// UVQ 1.5 ONNX 모델 래퍼. 세션과 입력 버퍼(3*1920*1080 float)를 한 번만 만들어 모든 샘플에서 재사용한다.
// ms 는 session.Run() 에 걸린 누적 시간(밀리초)이며 전처리 시간은 포함하지 않는다.
struct Uvq {
    Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "vqa-pvq"};
    Ort::Session session{nullptr};
    std::vector<float> in = std::vector<float>(3 * kW * kH);
    double ms = 0;

    // 모델 파일을 로드한다. 그래프 최적화는 최대 수준(ORT_ENABLE_ALL). 실패 시 Ort::Exception.
    explicit Uvq(const std::string& path) {
        Ort::SessionOptions so;
        so.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        session = Ort::Session(env, path.c_str(), so);
    }

    // rgb24 1920x1080 -> planar CHW float in [-1, 1], exactly as UVQ's video_reader (x * 2/255 - 1).
    // 한국어: 입력은 rgb24 1920x1080 프레임(f->data[0], 한 행의 바이트 수는 linesize[0]이며 패딩 포함 가능).
    // 각 픽셀 채널 값을 v*2/255-1 로 [-1, 1] 에 정규화하고, 인터리브(RGBRGB...) 순서를 채널 우선 planar
    // (R 전체, G 전체, B 전체) 로 재배열해 in[c*W*H + y*W + x] 에 저장한다. 텐서 shape 은 NCHW = {1, 3, H, W}.
    // 모델 입출력 이름은 "frame" -> "score". 반환값은 이 프레임의 품질 점수(1~5 척도).
    double score(const AVFrame* f) {
        for (int y = 0; y < kH; ++y) {
            const uint8_t* p = f->data[0] + size_t(y) * f->linesize[0];
            for (int x = 0; x < kW; ++x)
                for (int c = 0; c < 3; ++c) in[size_t(c) * kW * kH + size_t(y) * kW + x] = p[3 * x + c] * (2.f / 255.f) - 1.f;
        }
        // 버퍼를 복사하지 않고 in 을 그대로 감싸는 텐서를 만든다 (in 은 Run 이 끝날 때까지 유효).
        const int64_t shape[] = {1, 3, kH, kW};
        auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value t = Ort::Value::CreateTensor<float>(mem, in.data(), in.size(), shape, 4);
        const char* names_in[] = {"frame"};
        const char* names_out[] = {"score"};
        // 추론 시간만 측정해 ms 에 누적 (ms_per_sample 계산용).
        auto t0 = std::chrono::steady_clock::now();
        auto out = session.Run(Ort::RunOptions{nullptr}, names_in, &t, 1, names_out, 1);
        ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return out[0].GetTensorData<float>()[0];
    }
};

}  // namespace

// 한국어: 영상을 fps 로 샘플링해 샘플별 UVQ 점수를 계산한다 (선언부 주석 참고).
// 샘플 시각은 첫 비디오 프레임의 PTS 를 0 으로 둔 초 단위 시간이다.
PvqResult pvq_scores(const std::string& video, const std::string& model_dir, double fps) {
    // 모델 파일 존재 확인 후 로드. 없거나 로드 실패 시 runtime_error.
    std::string model = model_dir + "/uvq1p5.onnx";
    if (!std::ifstream(model)) throw std::runtime_error("PVQ model not found: " + model);
    std::unique_ptr<Uvq> uvq;
    try {
        uvq = std::make_unique<Uvq>(model);
    } catch (const Ort::Exception& e) {
        throw std::runtime_error(model + ": " + e.what());
    }

    // 입력 파일 열기 (unique_ptr 로 자동 close). 비디오 스트림이 없으면 빈 PvqResult 를 반환한다.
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
    // 한국어: 시간 원점(origin)은 스트림 start_time, 없으면 컨테이너 start_time(스트림 time_base로 환산), 둘 다 없으면 0.
    // Time origin = first video PTS (same as analyze()), so sample times line up with frame numbers.
    int64_t origin = st->start_time != AV_NOPTS_VALUE ? st->start_time
                     : fmt->start_time != AV_NOPTS_VALUE ? av_rescale_q(fmt->start_time, AV_TIME_BASE_Q, st->time_base)
                                                         : 0;

    // 디코더 준비. thread_count = 0 은 FFmpeg 가 코어 수에 맞춰 스레드 수를 자동 결정하게 한다.
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) throw std::runtime_error("no decoder for video stream");
    std::unique_ptr<AVCodecContext, void (*)(AVCodecContext*)> dec(avcodec_alloc_context3(codec),
                                                                   [](AVCodecContext* c) { avcodec_free_context(&c); });
    avcodec_parameters_to_context(dec.get(), st->codecpar);
    dec->pkt_timebase = st->time_base;
    dec->thread_count = 0;
    if (int e = avcodec_open2(dec.get(), codec, nullptr); e < 0) throw std::runtime_error("decoder: " + av_err(e));

    // 한국어: 필터 체인 설명.
    //   bwdif: 인터레이스 표시된 프레임만 디인터레이스(send_frame = 프레임당 1장 출력), 프로그레시브는 통과.
    //   fps:   fps 값으로 샘플링 (start_time=0, round=up: UVQ 원본과 동일한 타임스탬프 반올림).
    //   scale: 1920x1080 bicubic 리사이즈.  format=rgb24: 모델 입력용 RGB 8비트 인터리브.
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
    // 필터 그래프는 첫 프레임을 받을 때(입력 포맷을 알게 된 후) 지연 생성한다. graph_args 는 현재 그래프를
    // 만든 입력 속성의 키이며, 달라지면 그래프를 다시 만든다.
    AVFilterContext *src = nullptr, *sink = nullptr;
    std::string graph_args;

    PvqResult r;
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> frame(av_frame_alloc(), [](AVFrame* f) { av_frame_free(&f); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> out(av_frame_alloc(), [](AVFrame* f) { av_frame_free(&f); });

    // drain: 싱크에 나온 샘플 프레임을 전부 꺼내 점수를 매긴다. 샘플 시각 = 프레임 pts * 싱크 time_base (초).
    // 추론 예외는 runtime_error 로 변환해 상위로 전파한다.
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
    // push: 디코딩된 프레임을 필터 그래프에 넣는다. 타임스탬프가 없는 프레임은 버린다.
    // pts 를 origin 기준 상대값으로 바꾸고, 입력 속성(크기/픽셀포맷/색공간 등)이 바뀌었으면 그래프를 (재)구성한다.
    // nullptr 이면 EOF 로 간주해 그래프를 flush 한다 (남은 샘플 배출).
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
    // decode: 패킷을 디코더에 넣고 나오는 프레임을 모두 push 한다. pkt == nullptr 이면 디코더 flush.
    // 손상된 패킷(send 실패)은 건너뛴다.
    auto decode = [&](const AVPacket* pkt) {
        if (avcodec_send_packet(dec.get(), pkt) < 0 && pkt) return;  // corrupt packet: skip
        while (avcodec_receive_frame(dec.get(), frame.get()) >= 0) {
            push(frame.get());
            av_frame_unref(frame.get());
        }
    };

    // 메인 읽기 루프: EOF 면 종료, 일시적 읽기 오류는 계속 진행(재동기화)하되 연속 1000회를 넘으면
    // r.error 를 설정하고 중단한다 (이 경우 샘플은 파일 일부만 포함 -> pvq_item 은 N/A 처리).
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
    // 종료 처리: 디코더 flush -> 필터 flush -> 샘플당 평균 추론 시간(ms) 계산.
    av_packet_free(&pkt);
    decode(nullptr);
    push(nullptr);
    if (!r.samples.empty()) r.ms_per_sample = uvq->ms / double(r.samples.size());
    return r;
}

// 한국어: 항목 4024 판정 (선언부 주석 참고). 판정 기준은 템플릿 값 "점수 < 3.0 인 샘플이 5% 초과, 10초 윈도우".
// duration: 초 단위 파일 길이. instance 의 start/end 는 초, note 는 해당 구간의 평균 점수(소수 3자리).
ItemResult pvq_item(const PvqResult& r, double duration) {
    const auto& s = r.samples;
    ItemResult item = make_item("4024", "Perceptual Video Quality", {});
    if (s.empty() || !r.error.empty()) {
        item.na = true;
        return item;
    }
    // 1단계: 파일 전체 기준. 초과하면 [0, duration] 전체를 하나의 instance 로 보고 note 에 전체 평균 점수를 넣는다.
    int bad = 0;
    for (auto& p : s) bad += p.second < kBad;
    if (over_5pct(bad, int(s.size()))) return make_item("4024", item.name, {{0, duration, -1, -1, fmt3(mean(s, 0, s.size()))}});

    // 2단계: 전체로는 통과했지만 국소적으로 나쁜 구간을 찾는다. 각 샘플 시각 a 에서 시작하는 [a, a+10s) 윈도우마다
    // 그 안의 샘플 수 n 과 나쁜 샘플 수 nb 를 세어 5% 초과이면 실패 윈도우로 본다. 파일 끝을 넘는 윈도우는 검사하지 않는다
    // (루프 조건; 1e-9 는 부동소수 오차 허용). 실패 윈도우가 겹치거나 맞닿으면 하나로 병합한다.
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
    // 병합된 각 구간의 [start, end) 에 속한 샘플(시간순 정렬되어 있으므로 lower_bound 로 범위 탐색)의 평균 점수를 note 로 기록.
    for (auto& w : inst) {
        auto lo = std::lower_bound(s.begin(), s.end(), std::make_pair(w.start, -1e9));
        auto hi = std::lower_bound(s.begin(), s.end(), std::make_pair(w.end, -1e9));
        w.note = fmt3(mean(s, lo - s.begin(), hi - s.begin()));
    }
    return make_item("4024", item.name, inst);
}

// 한국어: 리포트 요약 표. mn 은 최솟값 계산용 초기값 5 (점수 상한)에서 시작한다.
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
