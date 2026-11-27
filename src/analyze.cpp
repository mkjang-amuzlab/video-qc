// analyze.cpp - 파일 하나를 한 번만 디코딩하면서 모든 원시 검출 결과(Detections)를 모으는 분석 단계.
//
// 파이프라인에서의 위치: [analyze()  <- 이 파일] -> 원시 구간/이벤트 -> judge(템플릿 임계값 적용) -> 리포트.
// 여기서는 "판정"을 하지 않고, 시간(초) 단위의 원시 구간만 만든다. 템플릿 값(검출 임계값)은 필터 옵션과
// 일부 사전 필터링(예: 짧은 무음 제거)에만 사용한다.
//
// 구조:
//  - 스트림마다 Pipe 1개 = 디코더 + libavfilter 그래프. 비디오 스트림 1개, 오디오 스트림은 전부 각각 생성.
//  - 필터가 검출 결과를 프레임 metadata(lavfi.*)에 실어 주면 collect()가 읽어서 구간(start/end)으로 변환.
//    * blackdetect -> 4002.001 Black, freezedetect -> 4002.003 Freeze, silencedetect -> 6002 Silence,
//      scdet -> 장면 전환(4022 Short Scene 입력), ebur128 -> 라우드니스/true peak (101 요약).
//  - 필터가 못 하는 검사는 디코딩된 원본 프레임을 직접 본다: 컬러바(4012), 액티브 픽처(4023),
//    매크로블로킹(4001.001), 클리핑(6001).
//  - 디코더 에러(103)는 FFmpeg 로그 콜백과 프레임 플래그로 수집.
//  - 모든 시간은 "기준 시각(start)"을 뺀 초 단위. 종료되지 않은 구간은 end == kOpen(무한대).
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

// FFmpeg 에러 코드(AVERROR)를 문자열로 변환.
std::string av_err(int e) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(e, buf, sizeof buf);
    return buf;
}

// printf 형식 f로 double 값 하나를 std::string으로 포맷 (요약 문자열 생성용).
std::string fmt(const char* f, double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, f, v);
    return buf;
}

// 6001 클리핑 검사용 채널별 상태: 임계값 이상 샘플이 연속되는 구간 하나를 추적.
//  n: 연속된 임계값 이상 샘플 수, start: 구간 시작 시각(초), last: 직전 샘플 값(선형, 풀스케일=1.0),
//  eq: 직전 값과 동일한 값이 연속된 횟수, same: 동일 값이 clip_samples 이상 연속됨(평평한 꼭대기),
//  over: 한 샘플이라도 |x| > 1.0 (디코드 값이 풀스케일 초과).
// Per-channel run of near-full-scale samples (6001).
// same: clip_samples or more identical values in a row (flat top), not just near full scale.
struct Run { int n = 0; double start = 0, last = 0; int eq = 0; bool same = false, over = false; };

// 스트림 하나의 처리 상태: 디코더 + 필터 그래프 + 구간 검출용 "열린 구간" 시작 시각 + 통계 누적값.
// 비디오/오디오 공용이며, video()로 구분한다. 필드 중 비디오 전용/오디오 전용은 아래 주석 참고.
// One decoded stream feeding one filter graph (buffer -> filters -> buffersink).
struct Pipe {
    AVStream* st = nullptr;
    AVCodecContext* dec = nullptr;
    AVFilterGraph* graph = nullptr;
    AVFilterContext* src = nullptr;
    AVFilterContext* sink = nullptr;
    AVFilterContext* loud = nullptr;  // audio: second sink after ebur128
    // 필터 그래프의 "가운데" 부분 문자열 (analyze()에서 스트림 종류별로 설정). 소스/싱크는 init_graph가 붙인다.
    std::string filters;  // middle of the graph, e.g. "blackdetect=...,freezedetect=..."
    std::string args;     // buffer source args the current graph was built with
    // 이 값(초)보다 짧은 무음은 바로 버린다. black/freeze "with silence" 옵션이 켜져 있으면 짧은 것도 필요해서 0.
    double silence_min = 0;  // shorter silences are dropped right away (judge would drop them anyway)
    // 아직 닫히지 않은(시작만 본) 구간의 시작 시각(초). black/freeze/colorbar/macroblock은 비디오용.
    // silence_open은 채널별. 끝이 오면 구간으로 확정하고, EOF까지 열려 있으면 end=kOpen으로 내보낸다.
    std::optional<double> black_open, freeze_open, colorbar_open, mb_open;
    std::map<int, double> silence_open;  // channel (within this stream) -> start
    // 이 오디오 스트림의 첫 채널이 리포트에서 갖는 번호(여러 스트림에 걸쳐 채널을 연속 번호로 매김).
    int ch_offset = 0;                   // first report channel of this audio stream

    // [비디오 전용]
    //  prev_thumb: 직전 프레임의 8x8 썸네일(컷 전후 비교용), ysum/usum/vsum: 샘플링한 Y/U/V 합계(101 평균용),
    //  frames: 처리한 프레임 수, depth: 루마 비트 심도.
    // video
    std::array<uint8_t, 64> prev_thumb{};
    double ysum = 0, usum = 0, vsum = 0;
    long frames = 0;
    int depth = 8;
    // [4001 매크로블로킹] 직전 프레임의 16x16 블록별 경계 강도 / 면적 임계값(%) / 디코더가 마지막으로
    // 오류 프레임이라고 알린 시각(초). 초기값 -1e9는 "오류 없음".
    std::vector<float> mb_edge;  // 4001: previous frame's block edge strength
    double mb_area = 0.05, err_t = -1e9;  // area threshold (%); time of the last frame the decoder flagged
    // [오디오 전용] 채널별 클리핑 상태, ebur128이 낸 마지막 라우드니스 값(문자열 그대로 보관).
    //  loud_i: 통합 라우드니스(LUFS), loud_lra: 라우드니스 레인지(LU), true_peak: 선형 true peak.
    // audio
    std::vector<Run> runs;
    std::string loud_i, loud_lra, true_peak;
    // [103 디코드 오류] log_mu가 logs를 보호한다(로그 콜백은 디코더 스레드에서 호출됨).
    //  sent_t/sent_pos: 마지막으로 디코더에 보낸 패킷의 시각(초)/파일 내 바이트 위치(위치 추정에 사용).
    // 103: decoder log lines (from any decoder thread) and the last packet sent
    std::mutex log_mu;
    std::vector<std::string> logs;
    std::optional<double> sent_t;
    long long sent_pos = -1;
    // 지금까지 디코딩된 프레임 끝 시각(초). 컨테이너가 길이를 모를 때 duration 대체값으로 사용.
    double last_end = 0;  // end of the latest decoded frame (duration fallback)

    ~Pipe() {
        avfilter_graph_free(&graph);
        avcodec_free_context(&dec);
    }

    // 스트림 코덱에 맞는 디코더를 열기. thread_count=0은 FFmpeg가 CPU 수에 맞춰 자동 선택.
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

    // 이 Pipe가 비디오 스트림인가.
    bool video() const { return st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO; }

    // 첫 실제 프레임의 속성으로 buffer/abuffer 소스 인자 문자열을 만든다 (비디오: 크기/픽셀포맷/SAR,
    // 오디오: 샘플레이트/포맷/채널 레이아웃). 이 문자열이 바뀌면 그래프를 다시 만든다.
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

    // 그래프 구성: buffer(src) -> filters -> buffersink(sink). 오디오는 asplit 때문에 싱크가 2개
    // ("out"=무음 검출 가지, "loud"=ebur128 가지). 구성 실패 시 필터 문자열과 함께 예외.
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

// 103: 디코더(AVCodecContext)가 ERROR 이상으로 남긴 로그를 해당 Pipe의 logs에 모은다.
// 디코더 스레드가 여러 개일 수 있으므로 mutex로 보호. 그 외 로그는 기본 로거로 전달.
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

// RAII: 분석 동안만 FFmpeg 로그 콜백을 log_cb로 바꾸고, 끝나면 기본 콜백으로 복원.
struct LogGuard {
    LogGuard() { av_log_set_callback(log_cb); }
    ~LogGuard() { av_log_set_callback(av_log_default_callback); }
};

// 디코드 오류 한 건을 추가. 직전 항목과 시각(t)과 종류(where)가 같으면 새로 만들지 않고 메시지만 덧붙인다
// (최대 약 300자). pos는 파일 내 바이트 위치(모르면 -1).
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

// 디코더 스레드가 쌓아 둔 로그를 꺼내 오류 목록에 반영. 시각/위치는 "마지막으로 보낸 패킷" 기준의
// 추정값이라 where="추정", 보낸 패킷이 없으면 "위치 미확인".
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

// 평면 YUV 프레임에서 루마 좌표 (x,y)의 샘플을 읽는 함수 객체. 반환은 항상 8비트(0..255)로 환산한 값.
// operator()(c, x, y): c=0 Y, 1 U, 2 V. 크로마(c>0)는 서브샘플링 비율만큼 좌표를 줄여 읽는다.
// 9~16비트 포맷은 16비트로 읽어 shift/depth를 적용해 8비트로 내림.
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

// Pix로 읽을 수 있는 포맷인지 검사: 평면(planar), RGB/빅엔디안 아님, 성분 3개 이상, 루마 8~16비트.
bool planar_yuv(const AVPixFmtDescriptor* d) {
    return d && (d->flags & AV_PIX_FMT_FLAG_PLANAR) && !(d->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_BE)) &&
           d->nb_components >= 3 && d->comp[0].depth >= 8 && d->comp[0].depth <= 16;
}

// 프레임을 8x8 셀의 루마 썸네일(64바이트)로 축소. 프레임을 32x32 격자로 샘플링해 셀마다 4x4=16개 평균.
// 동시에 같은 샘플의 Y/U/V를 p.ysum/usum/vsum에 누적한다(프레임당 1024개) -> analyze()의 평균 계산에 사용.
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

// 4012 컬러바 판정. 프레임 높이 20%, 50% 두 줄에서 가로로 n등분(7=SMPTE, 8=EBU)한 막대를 검사한다.
//  1) 막대 안쪽(좌우 1/5 여백 제외)의 루마 변동폭이 12 이하(평평함)
//  2) 두 줄의 막대별 평균 Y/U/V 차이가 8 이하(세로 막대)
//  3) 앞 7개 막대는 루마가 막대마다 4 이상 감소, 색차(U-128, V-128)가 cb/cr 표의 부호와 일치
//     (부호 0인 막대는 |색차| < 8, 아닌 막대는 부호 방향으로 > 4)
//  4) 8막대(EBU)는 마지막 막대가 7번째보다 루마가 4 이상 낮음(검정)
// 값은 8비트 환산 기준이며 모두 경험적 허용치다.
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

// 4023(화면 중앙 이탈)용 액티브 픽처 영역 누적. 줄/열의 평균 루마가 24를 넘으면(cropdetect와 같은 기준)
// 그림이 있는 줄로 보고, 지금까지 본 모든 프레임에서의 최소/최대 좌표(합집합)를 d.crop_*에 넓혀 간다.
// 해상도가 바뀌면 초기화. 2픽셀 간격으로만 샘플링한다.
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

// 필터가 내준 시각 문자열(초)을 숫자로 바꾸고 기준 시각(start)을 뺀다.
double num(const char* s, double start) { return std::strtod(s, nullptr) - start; }

// 프레임 metadata에서 key 값을 문자열로 가져온다 (없으면 nullptr).
const char* meta(const AVFrame* f, const char* key) {
    const AVDictionaryEntry* e = av_dict_get(f->metadata, key, nullptr, 0);
    return e ? e->value : nullptr;
}

// 4001 매크로블로킹 검출 상수. kMb: 블록 크기(픽셀), kEdgeMin: 블록 경계 평균 밝기 차이(8비트 단위) 최소값,
// kEdgeRatio: 경계가 블록 안쪽보다 몇 배 커야 하는지(디코더 오류 직후에는 kEdgeRatioErr로 완화),
// kErrWindowS: 디코더가 오류를 보고한 뒤 완화 기준을 적용하는 시간 창(초).
// 4001 (provisional; criteria open, see docs/research/4001-macroblocking-methods.md): a 16x16 luma block is
// broken when its 4 edges jump much more than the pixels just inside them and did not one frame earlier
// (grid-aligned and sudden). 4-connected broken blocks form one region; the largest region's area is returned.
// ponytail: knobs are first guesses, calibrate on damaged material; no motion compensation, cut frames skipped.
constexpr int kMb = 16;
constexpr double kEdgeMin = 10, kEdgeRatio = 3, kEdgeRatioErr = 2, kErrWindowS = 2;

// 16x16 블록 하나의 경계 통계. x0,y0는 블록 좌상단(블록 바깥 1픽셀 이웃을 읽으므로 가장자리 블록은 제외).
// 반환: 4변 바깥 경계 jump의 평균. *inner: 블록 안쪽 한 겹 안의 jump 평균, *sides: 변 단독으로 kEdgeMin 이상인 변 수.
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

// 한 프레임의 블록 경계를 계산하고, 조건을 만족하는 블록을 "깨진 블록"으로 표시한 뒤 4방향으로 이어진
// 블록 묶음 중 가장 큰 것의 면적을 프레임 대비 %로 반환한다.
// 깨진 블록 조건: 3변 이상이 강한 경계 && 평균 경계 >= kEdgeMin && 경계 >= 비율*(안쪽+2) &&
// 직전 프레임 경계의 2배보다 큼(갑작스러움). skip(컷 프레임)이거나 직전 프레임 정보가 없으면 판정하지 않는다.
// 현재 프레임의 경계 값은 다음 프레임 비교를 위해 p.mb_edge에 저장.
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

// 비디오 프레임 한 장의 픽셀 검사: 썸네일/컷 기록, 컬러바, 매크로블로킹, 액티브 픽처.
// 컬러바/매크로블로킹은 상태가 바뀌는 시점에 구간을 열고(open) 닫는다(close). 지원하지 않는 픽셀 포맷은 건너뜀.
// t는 필터 출력 time_base 기준 PTS를 초로 환산하고 start를 뺀 값.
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

// 오디오 클리핑(6001) 검사: 필터를 거치기 전의 원본 PCM에서 |sample| >= thr(선형, clip_dbfs를 환산)이
// min_n개 이상(clip_samples) 연속된 구간을 찾는다. t0는 프레임 첫 샘플 시각(초). 샘플 포맷은 -1.0..1.0으로 정규화.
// 채널은 스트림 안의 번호 + ch_offset으로 보고. 지원하지 않는 샘플 포맷이면 즉시 반환.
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

// 필터 출력 프레임 한 장의 metadata를 읽어 구간(start/end)으로 변환: black, freeze, silence.
// (비디오이면 먼저 inspect_video로 픽셀 검사.) 시작 시각은 p.*_open에 저장하고, 끝이 오면 d에 기록한다.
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

// 싱크에서 나오는 프레임을 모두 꺼낸다. 메인 싱크는 collect로 구간 검출, "loud" 싱크(오디오)는 ebur128의
// 통합 라우드니스/LRA/true peak 값을 갱신(마지막 값이 최종).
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

// 디코딩된 프레임을 그래프에 넣고 결과를 drain한다. frame == nullptr이면 EOF(flush).
// 타임스탬프가 없는 프레임은 버린다. 해상도/포맷/채널 레이아웃이 바뀌면 그래프를 flush하고 다시 만든다
// (열린 구간 상태는 Pipe에 있으므로 유지됨).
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

// 디코더의 frame->decode_error_flags를 사람이 읽을 수 있는 문자열로 (플래그가 없으면 " corrupt").
std::string error_flags(int f) {
    std::string s;
    if (f & FF_DECODE_ERROR_INVALID_BITSTREAM) s += " invalid_bitstream";
    if (f & FF_DECODE_ERROR_MISSING_REFERENCE) s += " missing_reference";
    if (f & FF_DECODE_ERROR_CONCEALMENT_ACTIVE) s += " concealment";
    if (f & FF_DECODE_ERROR_DECODE_SLICES) s += " decode_slices";
    return s.empty() ? " corrupt" : s;
}

void receive(Pipe& p, AVFrame* frame, AVFrame* out, double start, const Template& tp, Detections& d);

// 패킷 하나(또는 pkt == nullptr이면 flush)를 디코더에 보내고 나오는 프레임을 receive로 처리한다.
// 패킷 시각/위치는 오류 위치 추정용으로 기록. 전송 오류는 기록하고 패킷을 건너뛰며,
// EAGAIN이면 프레임을 받아낸 뒤 한 번 더 보낸다.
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

// 디코더에서 프레임을 모두 받아 처리: 프레임 끝 시각 갱신, 비디오는 오류 플래그/CORRUPT 확인(103),
// 오디오는 클리핑 검사 후, 공통으로 필터 그래프에 넣는다.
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

// 필드 순서를 요약 표시용 문자열로 변환 (progressive / unknown / interlaced).
const char* field_order(AVFieldOrder f) {
    return f == AV_FIELD_PROGRESSIVE ? "progressive" : f == AV_FIELD_UNKNOWN ? "unknown" : "interlaced";
}

// 101 스트림 요약: 컨테이너 포맷, 전체 비트레이트, 스트림별 코덱/프로파일/해상도/fps/픽셀포맷/색공간/필드,
// 오디오는 샘플레이트/채널 레이아웃. 디코딩 없이 헤더 정보만 사용.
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

// 파일 전체를 한 번 읽으며 Detections를 채워 반환한다.
// 1) 파일 열기/스트림 정보 조사 -> 2) 기준 시각(start)과 duration 계산 -> 3) 스트림별 Pipe 구성
// 4) 패킷 읽기/디코딩/필터링 루프 (키프레임 간격 GOP 측정 포함) -> 5) flush 후 열린 구간 마감,
// 평균 Y/C 레벨, 라우드니스 등 101 요약 행 추가.
// 모든 시각은 초, 파일을 열 수 없으면 예외.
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
    // 시간 기준(start): 첫 비디오 PTS. 이렇게 하면 비디오 프레임 번호가 정확해진다. 없으면 컨테이너 시작 시각.
    // d.duration은 시작 시각 차이를 보정한 길이(초). 오디오가 비디오보다 먼저 시작하면 시각이 음수가 될 수 있다.
    // Time origin: first video PTS (so frame numbers are exact), else container start.
    double file_start = fmtc->start_time == AV_NOPTS_VALUE ? 0 : double(fmtc->start_time) / AV_TIME_BASE;
    double start = file_start;
    int vi = av_find_best_stream(fmtc.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vi >= 0 && fmtc->streams[vi]->start_time != AV_NOPTS_VALUE)
        start = fmtc->streams[vi]->start_time * av_q2d(fmtc->streams[vi]->time_base);
    if (fmtc->duration != AV_NOPTS_VALUE) d.duration = file_start + double(fmtc->duration) / AV_TIME_BASE - start;

    // 로그 콜백 가드(디코더보다 오래 살아야 함)와 스트림 인덱스 -> Pipe 맵.
    LogGuard log_guard;  // before the pipes: outlives their decoders
    std::map<int, std::unique_ptr<Pipe>> pipes;  // stream index -> pipe
    if (vi >= 0) {
        auto p = std::make_unique<Pipe>();
        p->st = fmtc->streams[vi];
        // 비디오 필터 그래프:
        //  blackdetect d=0 (최소 길이 제한 없음: 길이 판정은 judge에서), pic_th=0.95 (픽셀의 95% 이상이 검정이면 검정 프레임),
        //                pix_th=0 (루마가 최저치인 픽셀만 검정으로 인정)
        //  freezedetect n=-60dB (프레임 간 차이가 -60dB 이하면 같은 화면), d=0 (최소 길이 제한 없음)
        //  scdet: 장면 전환 시각을 lavfi.scd.time 으로 표시 (컷/Short Scene 판정에 사용)
        p->filters = "blackdetect=d=0:pic_th=0.95:pix_th=0,freezedetect=n=-60dB:d=0,scdet";
        p->mb_area = t.mb_area_pct;
        p->open_decoder();
        d.fps = av_q2d(av_guess_frame_rate(fmtc.get(), p->st, nullptr));
        pipes[vi] = std::move(p);
    }
    // 오디오 스트림마다 Pipe를 만든다. 채널 번호는 스트림에 걸쳐 이어서 매긴다(ch_offset = 이전까지의 채널 수).
    // Every audio stream (MXF often has one mono track per channel); channels are numbered across streams.
    // ponytail: offsets come from the header layout; a stream that later grows channels overlaps the next one.
    for (unsigned ai = 0; ai < fmtc->nb_streams; ++ai) {
        if (fmtc->streams[ai]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        auto p = std::make_unique<Pipe>();
        p->st = fmtc->streams[ai];
        // 오디오 필터 그래프: asplit으로 두 가지로 나눈다.
        //  [a] silencedetect n=<silence_db>dB (임계 레벨, dB), d=0 (최소 길이 제한 없음), m=1 (채널별 metadata) -> out
        //  [b] ebur128 peak=true (true peak 측정), metadata=1 (프레임 metadata로 출력) -> loud
        // ebur128 needs a resampler in front (delay, rechunked frames): own branch, so silence times stay exact.
        // Clipping reads raw PCM before the graph.
        p->filters = "[in]asplit[a][b];[a]silencedetect=n=" + std::to_string(t.silence_db) +
                     "dB:d=0:m=1[out];[b]ebur128=peak=true:metadata=1[loud]";
        // "with silence" options need the short silences too.
        // silence_min(초): 이보다 짧은 무음은 collect에서 즉시 버림. "with silence" 옵션 때는 짧은 무음도 필요해 0.
        p->silence_min = t.black_with_silence || t.freeze_with_silence ? 0 : t.silence_s;
        p->ch_offset = d.audio_channels;
        p->open_decoder();
        d.audio_channels += p->st->codecpar->ch_layout.nb_channels;
        pipes[ai] = std::move(p);
    }

    // 패킷/프레임 버퍼 (RAII 해제).
    std::unique_ptr<AVPacket, void (*)(AVPacket*)> pkt(av_packet_alloc(), [](AVPacket* x) { av_packet_free(&x); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> frame(av_frame_alloc(), [](AVFrame* x) { av_frame_free(&x); });
    std::unique_ptr<AVFrame, void (*)(AVFrame*)> out(av_frame_alloc(), [](AVFrame* x) { av_frame_free(&x); });

    // 메인 루프: 파일 끝까지 패킷을 읽어 해당 스트림 Pipe로 디코딩.
    // gop_*: 비디오 키프레임 사이 패킷 수의 최솟값/최댓값/현재 카운트 (101 gop 행).
    // 읽기 오류는 1000번 연속일 때만 포기.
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
    // flush 후 마무리: 디코더/필터 잔여 프레임 처리, 열려 있는 구간은 end=kOpen으로 확정, 클리핑 진행 중이면 기록.
    // duration은 디코딩된 마지막 프레임 끝 시각과 비교해 더 큰 값을 사용.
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
            // 평균은 샘플링한 1024개/프레임 기준(thumb 참조). Y: 16..235 -> 0..700 mV, Cb/Cr: 128 중심 +-350 mV.
            // (평균 - 오프셋) / 범위(219 또는 224) * 700 mV.
            // BT.601/709 video levels: Y 16..235 -> 0..700 mV, C 16..240 centred at 128 -> +-350 mV
            long n = p->frames * 1024;
            d.summary.push_back({"luma_avg", fmt("%.1f mV", (p->ysum / n - 16) / 219 * 700)});
            d.summary.push_back({"chroma_avg", fmt("Cb %.1f mV", (p->usum / n - 128) / 224 * 700) +
                                                   fmt(", Cr %.1f mV", (p->vsum / n - 128) / 224 * 700)});
            // gop: 키프레임 사이 패킷 수 "최소..최대"
            if (gop_max) d.summary.push_back({"gop", std::to_string(gop_min) + ".." + std::to_string(gop_max)});
        }
        // 오디오 라우드니스 요약: 통합 라우드니스(LUFS), LRA(LU), true peak(선형 -> dBTP = 20*log10).
        // true peak가 0 이하면 -inf로 표기.
        if (!p->video() && !p->loud_i.empty()) {
            double tp = std::strtod(p->true_peak.c_str(), nullptr);
            d.summary.push_back({"loudness " + std::to_string(i),
                                 p->loud_i + " LUFS, LRA " + p->loud_lra + " LU, true peak " +
                                     (tp > 0 ? fmt("%.1f dBTP", 20 * std::log10(tp)) : std::string("-inf dBTP"))});
        }
    }
    return d;
}
