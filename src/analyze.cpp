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
#include "progress.h"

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
// 채널별 풀스케일 근처 샘플의 연속 구간 (6001).
// 동일 기준: 풀스케일 근처뿐 아니라 같은 값이 clip_samples개 이상 연속(평평한 꼭대기)인 경우.
struct Run { int n = 0; double start = 0, last = 0; int eq = 0; bool same = false, over = false; };

// 스트림 하나의 처리 상태: 디코더 + 필터 그래프 + 구간 검출용 "열린 구간" 시작 시각 + 통계 누적값.
// 비디오/오디오 공용이며, video()로 구분한다. 필드 중 비디오 전용/오디오 전용은 아래 주석 참고.
// 하나의 디코드 스트림이 하나의 필터 그래프로 들어간다 (buffer -> filters -> buffersink).
struct Pipe {
    AVStream* st = nullptr;
    AVCodecContext* dec = nullptr;
    AVFilterGraph* graph = nullptr;
    AVFilterContext* src = nullptr;
    AVFilterContext* sink = nullptr;
    AVFilterContext* loud = nullptr;  // 오디오: ebur128 뒤의 두 번째 sink
    // 필터 그래프의 "가운데" 부분 문자열 (analyze()에서 스트림 종류별로 설정). 소스/싱크는 init_graph가 붙인다.
    std::string filters;  // 그래프 중간부, 예: "blackdetect=...,freezedetect=..."
    std::string args;     // 현재 그래프가 만들어질 때 사용한 buffer source 인자
    // 이 값(초)보다 짧은 무음은 바로 버린다. black/freeze "with silence" 옵션이 켜져 있으면 짧은 것도 필요해서 0.
    double silence_min = 0;  // 이보다 짧은 silence는 즉시 버림 (judge에서도 어차피 버려짐)
    // 아직 닫히지 않은(시작만 본) 구간의 시작 시각(초). black/freeze/colorbar/macroblock은 비디오용.
    // silence_open은 채널별. 끝이 오면 구간으로 확정하고, EOF까지 열려 있으면 end=kOpen으로 내보낸다.
    std::optional<double> black_open, freeze_open, colorbar_open, mb_open;
    double freeze_piece_start = 0, freeze_piece_len = 0;  // 병합 전 freezedetect 조각 하나의 시작과 직전 조각 길이
    std::map<int, double> silence_open;  // 채널(이 스트림 내) -> 시작 시각
    // 이 오디오 스트림의 첫 채널이 리포트에서 갖는 번호(여러 스트림에 걸쳐 채널을 연속 번호로 매김).
    int ch_offset = 0;                   // 이 오디오 스트림의 첫 리포트 채널

    // [비디오 전용]
    //  prev_thumb: 직전 프레임의 8x8 썸네일(컷 전후 비교용), ysum/usum/vsum: 샘플링한 Y/U/V 합계(101 평균용),
    //  frames: 처리한 프레임 수, depth: 루마 비트 심도.
    // 비디오
    std::array<uint8_t, 64> prev_thumb{};
    int prev_diff = 0, inner = 0;  // 4022: 직전 프레임의 변화량, 마지막 컷 이후 최대 변화량
    bool post_pending = false;     // 4022: 다음 프레임 변화량을 d.cuts.back().post에 채울 차례
    bool dark_pending = false;     // 4022: d.cuts.back()이 어두운 화면 기준으로 받은 컷(다음 프레임이 안정해야 확정)
    // 짧은 프리즈: 직전 프레임 32x32 루마 샘플, 직전 두 프레임의 움직임, 진행 중인 반복 run, 확정 대기 후보
    std::array<uint8_t, 1024> prev_s{};
    double mot1 = 0, mot2 = 0;
    int rep_run = 0;
    double rep_start = 0, rep_pre = 0, rep_min = 0;  // run 시작 시각, 직전 두 프레임 움직임, run 안 최소 mot
    long rep_last = -1000000;  // 마지막 반복 프레임 번호(주기 반복 제외)
    bool rep_cut = false, rep_tele = false;  // 진행 중 run이 컷 직후 시작 / 주기(텔레시네) 위상에 맞음
    long last_start = -1000000, last_gap = 0, tele_anchor = 0;  // 직전 run 시작 프레임과 그 간격, 주기 위상 기준 프레임
    double streak_t = 0;                                         // 같은 간격 반복이 시작된 시각
    long lp_f[2] = {-1, -1};  // 직전 두 고립 반복 사건의 시작 프레임·시각(긴 주기 자연 반복 판별)
    double lp_t[2] = {0, 0};
    int streak = 0, tele_period = 0;                            // 같은 간격이 이어진 횟수, 학습한 주기(0 = 없음)
    struct Cand { double start, end; long end_frame; double post1; double prev_end = -1; long prev_frame = 0;
                long last_ev = -1, g1 = -1, g2 = -1;  // 후보 뒤 반복 사건(run 병합·약한 반복)의 처음 두 간격
                void ev(long k) { long g = k - (last_ev >= 0 ? last_ev : end_frame); last_ev = k; if (g1 < 0) g1 = g; else if (g2 < 0) g2 = g; }
                bool periodic() const { return g1 >= 0 && g1 == g2; }  // 후보가 뒤따르는 자연 주기 반복과 같은 위상(손실이면 위상이 어긋남)
    };
    std::optional<Cand> cand;
    double ysum = 0, usum = 0, vsum = 0;
    long frames = 0;
    int depth = 8;
    // [4001 매크로블로킹] 직전 프레임의 16x16 블록별 경계 강도 / 면적 임계값(%) / 디코더가 마지막으로
    // 오류 프레임이라고 알린 시각(초). 초기값 -1e9는 "오류 없음".
    std::vector<float> mb_edge;  // 4001: 이전 프레임의 블록 경계 강도
    std::vector<uint8_t> prev_y;  // 4001: 이전 프레임 루마(8비트 환산), 오류 창의 시간 차분 검사용
    double mb_area = 0.05, err_t = -1e9;  // 면적 임계값(%); 디코더가 마지막으로 플래그한 프레임의 시각
    // [오디오 전용] 채널별 클리핑 상태, ebur128이 낸 마지막 라우드니스 값(문자열 그대로 보관).
    //  loud_i: 통합 라우드니스(LUFS), loud_lra: 라우드니스 레인지(LU), true_peak: 선형 true peak.
    // 오디오
    std::vector<Run> runs;
    std::string loud_i, loud_lra, true_peak;
    // [103 디코드 오류] log_mu가 logs를 보호한다(로그 콜백은 디코더 스레드에서 호출됨).
    //  sent_t/sent_pos: 마지막으로 디코더에 보낸 패킷의 시각(초)/파일 내 바이트 위치(위치 추정에 사용).
    // 103: 디코더 로그 라인(어느 디코더 스레드에서든)과 마지막으로 보낸 패킷
    std::mutex log_mu;
    std::vector<std::string> logs;
    std::optional<double> sent_t;
    long long sent_pos = -1;
    // 지금까지 디코딩된 프레임 끝 시각(초). 컨테이너가 길이를 모를 때 duration 대체값으로 사용.
    double last_end = 0;  // 마지막으로 디코드된 프레임의 끝 (duration 대체값)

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
        dec->opaque = this;  // 컨텍스트의 스레드 복사본도 이 값을 유지함: 로그 콜백이 자신을 찾을 수 있게 한다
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
    // 실제 프레임 데이터로 구성; 스트림 도중 포맷/크기/레이아웃이 바뀌면 다시 만든다.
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
// 103: 우리 pipe의 디코더 메시지는 pipe로(어느 스레드든), 나머지는 기본 로거로 보낸다.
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
// 직전 항목과 위치/종류가 같으면 그 항목에 이어 붙인다 (손상된 슬라이스는 줄마다 여러 번 로그됨).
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
// 루마 좌표 (x, y)의 planar YUV 샘플을 8비트로 스케일. planar_yuv() 포맷 전용.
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
// 8x8 루마 썸네일(셀당 4x4 샘플); 101 평균용으로 Y/U/V 합도 구한다.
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
// 막대 영역: SD SMPTE·EBU는 전체 폭, SMPTE RP 219 HD 바는 양옆 1/8이 회색 사이드 바라 가운데 3/4만 씀.
// 4012: 높이 20 %, 50 % 위치의 행들에 걸친 SMPTE(7 bars) 또는 EBU(8 bars) 컬러바.
bool colorbar(const Pix& px, int w, int h) {
    static const int cb[7] = {0, -1, 1, -1, 1, -1, 1}, cr[7] = {0, 1, -1, -1, 1, 1, -1};
    static const struct { int n, l, r; } kLayouts[] = {{7, 0, 8}, {7, 1, 7}, {8, 0, 8}};  // l, r: 폭의 1/8 단위
    for (auto [n, l, r8] : kLayouts) {
        int L = w * l / 8, W = w * (r8 - l) / 8;
        double mean[2][8][3];
        bool ok = true;
        for (int r = 0; r < 2 && ok; ++r) {
            int y = h * (r ? 50 : 20) / 100;
            for (int b = 0; b < n && ok; ++b) {
                int x0 = L + b * W / n, x1 = L + (b + 1) * W / n, m = (x1 - x0) / 5, step = std::max(1, (x1 - x0) / 16);
                int lo = 255, hi = 0, cnt = 0;
                double s[3] = {};
                for (int x = x0 + m; x < x1 - m; x += step, ++cnt)
                    for (int c = 0; c < 3; ++c) {
                        int v = px(c, x, y);
                        s[c] += v;
                        if (!c) lo = std::min(lo, v), hi = std::max(hi, v);
                    }
                ok = cnt > 0 && hi - lo <= 12;  // 바 내부가 평평함
                for (int c = 0; c < 3 && ok; ++c) mean[r][b][c] = s[c] / cnt;
            }
        }
        for (int b = 0; b < n && ok; ++b)  // 두 행에서 같은 바 (세로 바)
            for (int c = 0; c < 3; ++c) ok &= std::fabs(mean[0][b][c] - mean[1][b][c]) <= 8;
        for (int b = 0; b < 7 && ok; ++b) {
            const double* v = mean[0][b];
            if (b) ok &= v[0] <= mean[0][b - 1][0] - 4;  // 루마가 바마다 감소
            double du = v[1] - 128, dv = v[2] - 128;
            ok &= cb[b] ? cb[b] * du > 4 : std::fabs(du) < 8;
            ok &= cr[b] ? cr[b] * dv > 4 : std::fabs(dv) < 8;
        }
        if (n == 8 && ok) ok = mean[0][7][0] <= mean[0][6][0] - 4;  // EBU: 마지막이 검정
        if (ok) return true;
    }
    return false;
}

// 4023(화면 중앙 이탈)용 액티브 픽처 영역 누적. 줄/열의 평균 루마가 24를 넘으면(cropdetect와 같은 기준)
// 그림이 있는 줄로 보고, 지금까지 본 모든 프레임에서의 최소/최대 좌표(합집합)를 d.crop_*에 넓혀 간다.
// 해상도가 바뀌면 초기화. 2픽셀 간격으로만 샘플링한다.
// 4023: 파일 전체에 걸쳐 활성 화면(cropdetect처럼 라인 평균 루마 24 초과)의 합집합을 키운다.
// 현재 합집합 밖의 라인만 스캔하므로, 전체 프레임이 되면 비용이 0으로 떨어진다.
void grow_crop(const Pix& px, int w, int h, Detections& d) {
    if (d.crop_x1 < 0 || d.width != w || d.height != h) d.crop_x1 = w, d.crop_x2 = -1, d.crop_y1 = h, d.crop_y2 = -1;
    auto row = [&](int y) { long s = 0, n = 0; for (int x = 0; x < w; x += 2, ++n) s += px(0, x, y); return s > 24 * n; };
    auto col = [&](int x) { long s = 0, n = 0; for (int y = 0; y < h; y += 2, ++n) s += px(0, x, y); return s > 24 * n; };
    for (int y = 0; y < d.crop_y1; ++y) if (row(y)) { d.crop_y1 = y; break; }
    if (d.crop_y1 == h) return;  // 지금까지 전부 검정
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
// 4001 (잠정; 기준 미확정, docs/research/4001-macroblocking-methods.md 참고): 16x16 루마 블록은 4개 변의 점프가
// 안쪽 픽셀보다 훨씬 크고 한 프레임 전에는 그렇지 않았을 때 깨진 것으로 본다
// (격자 정렬 + 돌발). 4-연결된 깨진 블록이 한 영역을 이루며, 가장 큰 영역의 면적을 반환한다.
// ponytail: 노브는 첫 추정값, 손상된 소재로 보정 필요; 움직임 보상 없음, 컷 프레임은 건너뜀.
constexpr int kMb = 16;
constexpr double kEdgeMin = 10, kEdgeRatio = 3, kEdgeRatioErr = 2, kErrWindowS = 2;

// 16x16 블록 하나의 경계 통계. x0,y0는 블록 좌상단(블록 바깥 1픽셀 이웃을 읽으므로 가장자리 블록은 제외).
// 반환: 4변 바깥 경계 jump의 평균. *inner: 블록 안쪽 한 겹 안의 jump 평균, *sides: 변 단독으로 kEdgeMin 이상인 변 수.
// 블록 4변의 평균 경계 점프; *sides = kEdgeMin에 단독으로 도달하는 변의 수 (텍스트/그래픽 획은
// 보통 블록의 한두 변에만 맞고, 교체된 블록은 네 변 모두에 맞는다).
// px(0, x, y) 대신 임의의 값 v(x, y)도 받음(시간 차분 검사).
template <class V>
double block_edges(V v, int x0, int y0, double* inner, int* sides) {
    auto px = [&](int, int x, int y) { return v(x, y); };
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

// 블록 내부 전체의 평균 이웃 픽셀 차이(가로·세로 평균). 물결처럼 블록 안까지 결이 강한 텍스처를 거르는 데 씀.
double block_texture(const Pix& px, int x0, int y0) {
    int dx = 0, dy = 0;
    for (int y = y0; y < y0 + kMb; ++y)
        for (int x = x0; x < x0 + kMb; ++x) {
            if (x + 1 < x0 + kMb) dx += std::abs(px(0, x, y) - px(0, x + 1, y));
            if (y + 1 < y0 + kMb) dy += std::abs(px(0, x, y) - px(0, x, y + 1));
        }
    return (dx + dy) / (2.0 * kMb * (kMb - 1));
}

// 블록 전체가 Y=U=V≈0(초록 단색)인지. 디코더가 못 받은 CTU를 0으로 남긴 흔적(BSCV QHD_H265)으로, 정상 영상에는
// 나오지 않는 값(블랙은 U=V=128)이라 시간 조건 없이 컷 프레임에서도 깨짐으로 본다. 첫 0이 아닌 샘플에서 바로 빠짐.
bool zero_block(const Pix& px, int x0, int y0) {
    for (int y = y0; y < y0 + kMb; ++y)
        for (int x = x0; x < x0 + kMb; ++x)
            if (px(0, x, y) > 2 || px(1, x, y) > 2 || px(2, x, y) > 2) return false;
    return true;
}

// 한 프레임의 블록 경계를 계산하고, 조건을 만족하는 블록을 "깨진 블록"으로 표시한 뒤 4방향으로 이어진
// 블록 묶음 중 가장 큰 것의 면적을 프레임 대비 %로 반환한다.
// 깨진 블록 조건: 3변 이상이 강한 경계 && 평균 경계 >= kEdgeMin && 경계 >= 비율*(안쪽+2) &&
// 직전 프레임 경계의 2배보다 큼(갑작스러움) && 경계 >= 비율*(블록 내부 전체 텍스처+2)(물결 등 강한 결 제외).
// ponytail: 내부 텍스처 조건은 ducks_take_off 물결(비율 1.9~2.9)과 empty_edit_5s 깨짐(13~18) 기준. skip(컷 프레임)이거나 직전 프레임 정보가 없으면 판정하지 않는다.
// 현재 프레임의 경계 값은 다음 프레임 비교를 위해 p.mb_edge에 저장.
// 디코더 오류 창(err)에서는 직전 프레임과의 차분 d = 현재 - 직전에도 같은 경계 검사를 함: 은닉으로 밀려 들어온
// 블록은 공간 경계가 주변 텍스처와 비슷해도 차분에서는 블록 경계를 따라 계단이 생김(ts_video_drop).
// ponytail: 차분 검사는 정상 소재에서도 물결·MPEG-2 블로킹에 걸림(ducks 최대 60블록, clean_mpeg2 173블록)이라
// 오류 창에서만 씀. 사람이 검수하므로 recall 우선: 비율도 kEdgeRatioErr(2)로 완화.
double macroblock(const Pix& px, int w, int h, bool skip, bool err, Pipe& p) {
    int bw = w / kMb, bh = h / kMb, n = bw * bh;
    std::vector<float> edge(n, 0);
    std::vector<uint8_t> hit(n, 0);
    skip |= p.mb_edge.size() != edge.size();
    auto cur = [&](int x, int y) { return px(0, x, y); };
    auto diff = [&](int x, int y) { return px(0, x, y) - p.prev_y[size_t(y) * w + x]; };
    for (int by = 1; by < bh - 1; ++by)  // 테두리 블록은 바깥 이웃이 없음: 검사하지 않음
        for (int bx = 1; bx < bw - 1; ++bx) {
            int b = by * bw + bx;
            double in;
            int sides;
            edge[b] = float(block_edges(cur, bx * kMb, by * kMb, &in, &sides));
            double ratio = err ? kEdgeRatioErr : kEdgeRatio;
            hit[b] = !skip && sides >= 3 && edge[b] >= kEdgeMin && edge[b] >= ratio * (in + 2) &&
                     p.mb_edge[b] * 2 < edge[b] &&
                     edge[b] >= ratio * (block_texture(px, bx * kMb, by * kMb) + 2);  // 후보 블록만 계산
            if (!hit[b] && !skip && err) {
                double e = block_edges(diff, bx * kMb, by * kMb, &in, &sides);
                hit[b] = sides >= 3 && e >= kEdgeMin && e >= ratio * (in + 2);
            }
            if (!hit[b]) hit[b] = zero_block(px, bx * kMb, by * kMb);  // skip(컷)이어도 검사
        }
    p.mb_edge.swap(edge);
    p.prev_y.resize(size_t(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) p.prev_y[size_t(y) * w + x] = uint8_t(px(0, x, y));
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

// 짧은 프리즈(4002.003 보조): 패킷 손실을 프레임 반복으로 은닉하면 움직이는 화면 속에 1~몇 프레임이 직전 프레임과
// 똑같이 나옴(VQEG HDTV 3 실측: 블록 깨짐 없이 반복만 남아 4001로 못 잡음). 32x32 루마 샘플의 평균 절대 차이(mot)로
//  반복 = mot < kRepMot, 움직임 = mot >= kMoveMot. 반복 run의 최소 mot는 앞뒤 움직임의 kExact 배 이하여야 함.
// 반복 run이 (1) 앞 kIsoFrames 안에 다른 반복이 없고 직전 두 프레임이 움직이며 (2) 직후 두 프레임이 움직일 때 후보.
// 후보 뒤 kIsoFrames 안의 반복 run(kMaxJoinRun 이하, 직후 프레임이 움직임)은 같은 구간으로 이어 붙임(손실 구간의 연속 은닉 = 끊김).
// 반복 없이 kIsoFrames가 지나면 확정, 구간이 kMaxClusterS를 넘으면 버림.
// (1)과 길이 상한은 텔레시네(24p->30p는 5프레임마다, ->60p는 2~3프레임마다 반복)와 저프레임 애니메이션처럼
// 계속되는 주기적 반복 제외, 움직임 조건은 정지 화면에서 인코더가 같은 프레임을 내는 경우 제외.
// 반복 run 바로 뒤(직후 프레임)가 장면 컷이면 편집 중복으로 보고 제외. 바로 앞이 컷이면 컷 앞 움직임을 기준으로
// 1~kMaxCutRun 프레임까지만 인정(컷 직후 첫 프레임 반복). 더 긴 컷 직후 반복은 편집 중복(PlanetEarth)이라 제외.
// 텔레시네: 같은 간격(2~kMaxPeriod)의 반복이 kMaxClusterS 넘게 이어지면 그 간격을 주기로 학습하고, 위상에 맞는 반복은 무시,
// 위상 밖 반복만 위 규칙으로 판정함.
// ponytail: 샘플 격자는 전체 화면 1024점. 일부 슬라이스만 반복되는 은닉은 mot가 커서 놓침.
//           주기 학습에 3 s가 필요해 그 전의 손실 반복(HD3 src04_hrc12는 0.4 s)은 놓침. 단일 간격 주기만 다룸(24p->60p의 2-3 패턴 제외).
//           위상에 정확히 맞거나 위상 반복에 붙은 손실 반복도 놓침. 짧은 규칙적 끊김을 텔레시네로 잘못 학습하지 않도록 3 s를 요구함.
void short_freeze(Pipe& p, const Pix& px, int w, int h, double t, Detections& d) {
    constexpr double kRepMot = 0.25, kMoveMot = 0.75, kMaxClusterS = 3.0;
    constexpr double kExact = 0.02;  // 반복 run의 최소 mot <= kExact x 주변 움직임: 거의 같은 프레임(저속 팬·속도 변화) 제외
    constexpr int kMaxCutRun = 2, kMaxPeriod = 10, kMaxLongPeriod = 25;  // 컷 직후 반복 허용 길이, 인정하는 반복 주기 상한(프레임)
    constexpr int kIsoFrames = 10, kMaxJoinRun = 8;  // 이어 붙이는 run 길이 상한(HD3 끊김 최대 6, 정지 화면 GOP 펄스 사이 run은 더 김)
    // 장면 컷: 이웃 프레임보다 훨씬 큰 변화. 컷 바로 앞뒤 프레임 중복은 편집 결과(PlanetEarth 실측)라 제외.
    auto cut = [](double a, double nb) { return a > 8 && a > 4 * nb; };
    std::array<uint8_t, 1024> s;
    double mot = 0;
    int sh = p.depth - 8;
    for (int j = 0; j < 32; ++j)
        for (int i = 0; i < 32; ++i) {
            int v = px(0, i * w / 32 + w / 64, j * h / 32 + h / 64) >> sh;
            s[j * 32 + i] = uint8_t(v);
            mot += std::abs(v - p.prev_s[j * 32 + i]);
        }
    long k = p.frames;
    mot = k ? mot / 1024 : 0;  // 첫 프레임은 비교 대상 없음: 움직임으로 치지 않음
    bool rep = k > 0 && mot < kRepMot;
    const bool run_start = rep && !p.rep_run;
    if (run_start) {  // 주기 판별: 같은 간격(2~kMaxPeriod)의 반복이 kMaxClusterS 넘게 이어지면 그 간격이 주기(손실 구간의 짧은 규칙적 끊김은 제외). 새 주기를 정하면 진행 중 후보는 주기 반복의 일부라 버림
        if (p.tele_period && k - p.tele_anchor > 4 * p.tele_period) p.tele_period = 0;  // 주기 반복이 끊긴 지 오래됨
        p.rep_tele = p.tele_period && (k - p.tele_anchor) % p.tele_period == 0;
        long g = k - p.last_start;
        if (g == p.last_gap && g >= 2 && g <= kMaxPeriod) ++p.streak;
        else p.streak = 1, p.streak_t = t;
        p.last_gap = g, p.last_start = k;
        if (p.rep_tele) p.tele_anchor = k;
        else if (p.streak >= 3 && t - p.streak_t > kMaxClusterS)
            p.tele_period = int(g), p.tele_anchor = k, p.rep_tele = true, p.cand.reset();
    }
    const bool tele = rep && p.rep_tele;  // 주기 반복 프레임은 정상 콘텐츠로 보고 아래 규칙에서 모두 건너뜀
    if (p.cand && !rep && !p.rep_run && p.mot1 >= kRepMot && p.mot2 >= kMoveMot && mot >= kMoveMot && p.mot1 < 0.08 * p.mot2 && p.mot1 < 0.08 * mot)
        p.cand->ev(k);  // 압축으로 흐려져 반복(kRepMot)에 못 드는 주기 반복: 앞뒤보다 훨씬 약한 프레임
    if (p.cand && !tele) {
        auto& c = *p.cand;
        if (rep ? t - c.start > kMaxClusterS : k == c.end_frame + 1 && (mot < kMoveMot || cut(c.post1, mot)))
        {   // 계속되는 반복은 취소. 직후 정지·컷이면 이어 붙인 run만 버리고 그 앞까지는 유지(자연 반복 군집이 손실 후보를 지우지 않게)
            if (!rep && c.prev_end >= 0 && !c.periodic()) c.end = c.prev_end, c.end_frame = c.prev_frame, c.prev_end = -1;
            else p.cand.reset();
        }
        else if (!rep && !p.rep_run && k >= c.end_frame + kIsoFrames) { if (!c.periodic()) d.short_freeze.push_back({c.start, c.end}); p.cand.reset(); }
    }
    if (rep) {
        if (run_start) {
            p.rep_start = t, p.rep_min = mot, p.rep_cut = cut(p.mot1, p.mot2);
            // 컷 직후 반복은 컷 앞 움직임을 기준으로 삼되 아래에서 1~2프레임만 인정(그 이상은 편집 중복)
            p.rep_pre = p.rep_cut ? 1.0 : k - p.rep_last > kIsoFrames ? std::min(p.mot1, p.mot2) : 0;  // 컷 직후는 컷 앞 움직임·고립 규칙 대신 반복 mot <= kExact(절대값)만 요구(자연 반복은 0.1 안팎, 손실 반복은 0)
        }
        ++p.rep_run, p.rep_min = std::min(p.rep_min, mot);
        if (!tele) p.rep_last = k;
    } else if (p.rep_run) {
        bool nat = false;  // 같은 간격(kIsoFrames 초과~kMaxLongPeriod) 고립 반복 3회 = 자연 주기 반복: 앞서 확정한 두 사건도 취소(후보 확정이 kIsoFrames 뒤라 긴 주기는 Cand::periodic이 못 잡음)
        if (!p.rep_tele && mot >= kMoveMot && p.rep_run <= kMaxCutRun && p.rep_min <= kExact * mot) {
            long s0 = k - p.rep_run, g = s0 - p.lp_f[1];
            nat = p.lp_f[0] >= 0 && g > kIsoFrames && g <= kMaxLongPeriod && g == p.lp_f[1] - p.lp_f[0];
            if (nat) {
                auto in = [&](const Interval& x, double v) { return x.start <= v && v <= x.end; };
                auto& sf = d.short_freeze;
                sf.erase(std::remove_if(sf.begin(), sf.end(), [&](const Interval& x) { return in(x, p.lp_t[0]) || in(x, p.lp_t[1]); }), sf.end());
                p.cand.reset();
            }
            p.lp_f[0] = p.lp_f[1], p.lp_t[0] = p.lp_t[1], p.lp_f[1] = s0, p.lp_t[1] = p.rep_start;
        }
        if (!p.rep_tele && !nat) {
            if (p.cand) {  // 후보 뒤 kIsoFrames 안의 run(취소되지 않았으면): 이어 붙이거나 직후 정지면 버림
                if (mot >= kMoveMot && p.rep_run <= kMaxJoinRun && p.rep_min <= kExact * mot) { if (p.rep_run <= kMaxCutRun) p.cand->ev(k);  /* 긴 run은 자연 반복이 아님 */ p.cand->prev_end = p.cand->end, p.cand->prev_frame = p.cand->end_frame, p.cand->end = t, p.cand->end_frame = k, p.cand->post1 = mot; }
                else p.cand.reset();
            } else if (p.rep_pre >= kMoveMot && mot >= kMoveMot && (!p.rep_cut || p.rep_run <= kMaxCutRun) &&
                       p.rep_min <= kExact * std::min(p.rep_pre, mot))
                p.cand = Pipe::Cand{p.rep_start, t, k, mot};
        }
        p.rep_run = 0;
    }
    p.prev_s = s;
    if (!tele) p.mot2 = p.mot1, p.mot1 = mot;
}

// 비디오 프레임 한 장의 픽셀 검사: 썸네일/컷 기록, 컬러바, 매크로블로킹, 액티브 픽처.
// 컬러바/매크로블로킹은 상태가 바뀌는 시점에 구간을 열고(open) 닫는다(close). 지원하지 않는 픽셀 포맷은 건너뜀.
// t는 필터 출력 time_base 기준 PTS를 초로 환산하고 start를 뺀 값.
// 비디오 프레임 픽셀: 썸네일/컷, 컬러바, 활성 화면, macroblocking.
void inspect_video(Pipe& p, const AVFrame* f, double start, Detections& d) {
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(AVPixelFormat(f->format));
    if (!planar_yuv(desc)) return;  // ponytail: packed/RGB/big-endian 포맷은 픽셀 검사를 건너뜀
    Pix px{f, desc};
    int w = f->width, h = f->height;
    double t = f->pts * av_q2d(av_buffersink_get_time_base(p.sink)) - start;
    p.depth = desc->comp[0].depth;
    auto th = thumb(px, w, h, p);
    int diff = 0, y = 0, py = 0;  // 직전 프레임 대비 썸네일 평균 휘도 변화, 현재/직전 평균 휘도
    for (int i = 0; i < 64; ++i) diff += std::abs(th[i] - p.prev_thumb[i]), y += th[i], py += p.prev_thumb[i];
    diff /= 64;
    // 컷: scdet 점수 >= 10. 어두운 화면은 점수가 밝기에 비례해 작아지므로, 컷 앞뒤 중 밝은 쪽의 블랙(16) 위 평균 휘도
    // Y가 kDarkY(limited range 43 = full range 50) 미만이면 기준을 10*Y/kDarkY(최소 kDarkMin)로 낮춤. 이렇게 받은 컷은 다음 프레임 변화가 kDarkPost 이하일
    // 때만 확정함(노출이 따라오는 컷 직후 프레임이 또 컷으로 잡히는 것 방지).
    // ponytail: PlanetEarth 11편 기준값. 짧은 샷 06편 29787(점수 2.9/5.5, Y 10/19)을 잡고 새 오검출 0건. full range 기준
    // 40이면 놓치고 60이면 오검출 2건. full range(JPEG) 소스는 블랙이 0이라 조금 덜 낮춰짐.
    constexpr double kCutScore = 10, kDarkY = 80, kDarkMin = 2.0;
    constexpr int kDarkPost = 5;
    const char* sc = meta(f, "lavfi.scd.score");
    double score = sc ? std::strtod(sc, nullptr) : 0;
    bool dark = score < kCutScore && score >= std::max(kDarkMin, kCutScore * std::min(1.0, (std::max(y, py) / 64.0 - 16) / kDarkY));
    bool cut = p.frames && (score >= kCutScore || dark);
    if (p.post_pending) {
        d.cuts.back().post = diff, p.post_pending = false;
        if (p.dark_pending && diff > kDarkPost)  // 확정 실패: 컷을 지우고 컷 프레임 변화량을 앞 장면 내부로 되돌림
            p.inner = std::max(d.cuts.back().inner, p.prev_diff), d.cuts.pop_back();
    }
    if (cut) {
        d.cuts.push_back({t, p.prev_thumb, th, p.prev_diff, p.inner, 0, dark});
        p.inner = 0, p.post_pending = true, p.dark_pending = dark;
    } else if (p.frames) {
        p.inner = std::max(p.inner, diff);
    }
    p.prev_diff = diff;
    p.prev_thumb = th;
    short_freeze(p, px, w, h, t, d);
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
// 디코드된 PCM에서 6001, 필터가 샘플을 건드리기 전에 수행.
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

    // d=0이면 freezedetect가 움직이는 프레임에 start와 end를 모두 붙임: freeze가 아니므로 버린다.
    const char* fs = meta(f, "lavfi.freezedetect.freeze_start");
    const char* fe = meta(f, "lavfi.freezedetect.freeze_end");
    if (fe && !fs && p.freeze_open) {
        double e = num(fe, start);
        d.freeze.push_back({*p.freeze_open, e});
        p.freeze_piece_len = e - p.freeze_piece_start;
        p.freeze_open.reset();
    } else if (fs && !fe && !p.freeze_open) {
        p.freeze_open = p.freeze_piece_start = num(fs, start);
        // 인코딩된 정지 화면은 GOP마다 I-frame이 다시 코딩되며 1~몇 프레임만 차이가 -40dB 근처로 튀어 구간이 끊긴다
        // (실측: 1080i25 16 Mbps에서 0.48 s마다 끊김, 간격 0~0.2 s). 직전 구간과 kFreezeGapS 이내이고 그 사이에
        // 장면 컷(scdet)이 없으면 이어 붙인다. 컷이 있으면 서로 다른 정지 화면이므로 합치지 않는다.
        // ponytail: 간격은 고정값, 저비트레이트·다른 인코더 실소재로 재보정할 것.
        // 직전 조각 자체가 kFreezePieceS 이상일 때만 이음: 텔레시네(24p->59.94p) 반복 프레임은 1~2프레임 조각이
        // 간격 0으로 계속 이어져, 이어 붙이면 움직이는 화면이 긴 프리즈가 됨(Meridian 4K60).
        constexpr double kFreezeGapS = 0.25, kFreezePieceS = 0.15;
        if (!d.freeze.empty() && p.freeze_piece_len >= kFreezePieceS &&
            *p.freeze_open - d.freeze.back().end <= kFreezeGapS &&
            (d.cuts.empty() || d.cuts.back().t < d.freeze.back().end - 1e-3)) {
            p.freeze_open = d.freeze.back().start;
            d.freeze.pop_back();
        }
    }

    // silencedetect m=1 키: lavfi.silence_start.N / lavfi.silence_end.N, N = 채널 + 1.
    // 프레임은 채널별로 마지막 start/end만 유지하므로 (d=0은 파형 zero crossing에서도 발생),
    // end에서 닫고, start는 그 end 이후에 온 경우에만 연다. 오차 <= 오디오 프레임 1개.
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
// 디코드된 프레임을 (또는 frame == nullptr이면 flush) 그래프에 밀어 넣는다.
void filter(Pipe& p, AVFrame* frame, AVFrame* out, double start, Detections& d) {
    if (frame) {
        if (frame->best_effort_timestamp == AV_NOPTS_VALUE) return;  // 시각 없음: 위치를 정할 수 없음
        frame->pts = frame->best_effort_timestamp;
        std::string a = p.graph_args(frame);
        if (p.graph && a != p.args) {  // 포맷 변경: flush하고 이전 그래프를 버리며, 열린 구간은 이어진다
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
    // 전송 오류는 보고하고 패킷은 건너뛰되, 프레임은 항상 receive한다: 프레임 스레드에서는 오류로
    // 디코더가 가득 찰 수 있고 receive만이 비운다. EAGAIN: receive 후 한 번 더 send.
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
// 101: 컨테이너와 스트림 설명 (디코딩 불필요).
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

}  // namespace 끝

// 파일 전체를 한 번 읽으며 Detections를 채워 반환한다.
// 1) 파일 열기/스트림 정보 조사 -> 2) 기준 시각(start)과 duration 계산 -> 3) 스트림별 Pipe 구성
// 4) 패킷 읽기/디코딩/필터링 루프 (키프레임 간격 GOP 측정 포함) -> 5) flush 후 열린 구간 마감,
// 평균 Y/C 레벨, 라우드니스 등 101 요약 행 추가.
// 모든 시각은 초, 파일을 열 수 없으면 예외.
Detections analyze(const std::string& path, const Template& t) {
    AVFormatContext* raw = nullptr;
    AVDictionary* opt = nullptr;
    av_dict_set(&opt, "probesize", "50000000", 0);  // 손상 TS: 기본 5 MB로는 시퀀스 헤더를 못 찾음 (probe.cpp와 같은 값)
    av_dict_set(&opt, "analyzeduration", "20000000", 0);  // 20 s
    int oe = avformat_open_input(&raw, path.c_str(), nullptr, &opt);
    av_dict_free(&opt);
    if (oe < 0) throw std::runtime_error(path + ": " + av_err(oe));
    std::unique_ptr<AVFormatContext, void (*)(AVFormatContext*)> fmtc(raw, [](AVFormatContext* c) {
        avformat_close_input(&c);
    });
    if (int e = avformat_find_stream_info(fmtc.get(), nullptr); e < 0)
        throw std::runtime_error(path + ": " + av_err(e));

    Detections d;
    describe(fmtc.get(), d);
    // 시간 기준(start): 첫 비디오 PTS. 이렇게 하면 비디오 프레임 번호가 정확해진다. 없으면 컨테이너 시작 시각.
    // d.duration은 시작 시각 차이를 보정한 길이(초). 오디오가 비디오보다 먼저 시작하면 시각이 음수가 될 수 있다.
    // 시간 원점: 첫 비디오 PTS (프레임 번호가 정확해짐), 없으면 컨테이너 시작.
    double file_start = fmtc->start_time == AV_NOPTS_VALUE ? 0 : double(fmtc->start_time) / AV_TIME_BASE;
    double start = file_start;
    int vi = av_find_best_stream(fmtc.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vi >= 0 && fmtc->streams[vi]->start_time != AV_NOPTS_VALUE)
        start = fmtc->streams[vi]->start_time * av_q2d(fmtc->streams[vi]->time_base);
    if (fmtc->duration != AV_NOPTS_VALUE) d.duration = file_start + double(fmtc->duration) / AV_TIME_BASE - start;

    // 로그 콜백 가드(디코더보다 오래 살아야 함)와 스트림 인덱스 -> Pipe 맵.
    LogGuard log_guard;  // pipe보다 먼저: 디코더보다 오래 산다
    std::map<int, std::unique_ptr<Pipe>> pipes;  // 스트림 인덱스 -> pipe
    if (vi >= 0) {
        auto p = std::make_unique<Pipe>();
        p->st = fmtc->streams[vi];
        // 비디오 필터 그래프:
        //  blackdetect d=0 (최소 길이 제한 없음: 길이 판정은 judge에서), pic_th=0.95 (픽셀의 95% 이상이 검정이면 검정 프레임),
        //                pix_th=t.black_pix_th (기본 0.02: 루마가 최저치+2%(8비트 제한 범위 Y<=20) 이하인 픽셀을 검정으로 인정.
        //                Aurora 기준은 0%지만 인코딩 노이즈(Y 14~18)가 있는 블랙을 놓쳐 recall 우선으로 완화.
        //                대신 어두운 실소재(심해 등)가 블랙으로 잡히므로 템플릿 black_pix_th로 조절)
        //  freezedetect n=-60dB (프레임 간 차이가 -60dB 이하면 같은 화면), d=0 (최소 길이 제한 없음)
        //  scdet: 장면 전환 시각을 lavfi.scd.time 으로 표시 (컷/Short Scene 판정에 사용)
        char bd[96];
        std::snprintf(bd, sizeof bd, "blackdetect=d=0:pic_th=0.95:pix_th=%g,freezedetect=n=-60dB:d=0,scdet", t.black_pix_th);
        p->filters = bd;
        p->mb_area = t.mb_area_pct;
        p->open_decoder();
        d.fps = av_q2d(av_guess_frame_rate(fmtc.get(), p->st, nullptr));
        pipes[vi] = std::move(p);
    }
    // 오디오 스트림마다 Pipe를 만든다. 채널 번호는 스트림에 걸쳐 이어서 매긴다(ch_offset = 이전까지의 채널 수).
    // 모든 오디오 스트림 (MXF는 채널마다 모노 트랙이 하나인 경우가 많음); 채널은 스트림에 걸쳐 번호가 매겨진다.
    // ponytail: 오프셋은 헤더 레이아웃에서 구함; 나중에 채널이 늘어나는 스트림은 다음 스트림과 겹친다.
    // MPTS: 비디오와 같은 프로그램의 오디오만 씀. 프로그램마다 시계가 달라 다른 프로그램 오디오가
    // duration을 늘리고(열린 프리즈 구간이 그만큼 길어짐) 시각을 음수로 만든다.
    const AVProgram* prog = vi >= 0 ? av_find_program_from_stream(fmtc.get(), nullptr, vi) : nullptr;
    auto in_prog = [&](unsigned s) {
        if (!prog) return true;
        for (unsigned k = 0; k < prog->nb_stream_indexes; ++k)
            if (prog->stream_index[k] == s) return true;
        return false;
    };
    for (unsigned ai = 0; ai < fmtc->nb_streams; ++ai) {
        if (fmtc->streams[ai]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO || !in_prog(ai)) continue;
        auto p = std::make_unique<Pipe>();
        p->st = fmtc->streams[ai];
        // 오디오 필터 그래프: asplit으로 두 가지로 나눈다.
        //  [a] silencedetect n=<silence_db>dB (임계 레벨, dB), d=0 (최소 길이 제한 없음), m=1 (채널별 metadata) -> out
        //  [b] ebur128 peak=true (true peak 측정), metadata=1 (프레임 metadata로 출력) -> loud
        // ebur128은 앞에 resampler가 필요함 (지연, 재분할된 프레임): 별도 브랜치로 두어 silence 시각이 정확하게 유지된다.
        // Clipping은 그래프 이전의 raw PCM을 읽는다.
        p->filters = "[in]asplit[a][b];[a]silencedetect=n=" + std::to_string(t.silence_db) +
                     "dB:d=0:m=1[out];[b]ebur128=peak=true:metadata=1[loud]";
        // "with silence" 옵션은 짧은 silence도 필요로 한다.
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
    int gop_min = 0, gop_max = 0, gop_n = -1;  // 비디오 키프레임 사이의 패킷 수; -1: 아직 키프레임 없음
    for (int errors = 0;;) {
        int e = av_read_frame(fmtc.get(), pkt.get());
        if (e == AVERROR_EOF || (e < 0 && fmtc->pb && avio_feof(fmtc->pb))) break;
        if (e < 0) {  // 손상된 데이터에서 demuxer 오류: 재동기화하고 계속, 끝내 복구되지 않으면 중단
            if (++errors > 1000) throw std::runtime_error(path + ": read: " + av_err(e));
            continue;
        }
        errors = 0;
        if (fmtc->pb) report_progress("analyze", avio_tell(fmtc->pb), avio_size(fmtc->pb));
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
        d.duration = std::max(d.duration, p->last_end);  // 컨테이너가 모를 수 있음 (raw ES, pipe)
        filter(*p, nullptr, out.get(), start, d);
        if (p->black_open) d.black.push_back({*p->black_open, kOpen});
        if (p->freeze_open) d.freeze.push_back({*p->freeze_open, kOpen});
        // 짧은 프리즈 후보: 직후 두 프레임까지 움직였으면 파일 끝이 kIsoFrames 전이어도 인정
        if (p->cand && !p->cand->periodic() && p->frames > p->cand->end_frame + 1) d.short_freeze.push_back({p->cand->start, p->cand->end});
        if (p->colorbar_open) d.colorbar.push_back({*p->colorbar_open, kOpen});
        if (p->mb_open) d.macroblock.push_back({*p->mb_open, kOpen});
        for (auto& [ch, s] : p->silence_open) d.silence.push_back({s, kOpen, ch + p->ch_offset});
        for (size_t c = 0; c < p->runs.size(); ++c)
            if (p->runs[c].n >= t.clip_samples)
                d.clips.push_back({p->runs[c].start, kOpen, int(c) + p->ch_offset, p->runs[c].same, p->runs[c].over});

        if (p->video() && p->frames) {
            // 평균은 샘플링한 1024개/프레임 기준(thumb 참조). Y: 16..235 -> 0..700 mV, Cb/Cr: 128 중심 +-350 mV.
            // (평균 - 오프셋) / 범위(219 또는 224) * 700 mV.
            // BT.601/709 비디오 레벨: Y 16..235 -> 0..700 mV, C 16..240 (128 중심) -> +-350 mV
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
