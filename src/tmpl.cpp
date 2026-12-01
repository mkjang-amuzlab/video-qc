// [tmpl.cpp] 템플릿 구현: 내장 템플릿 테이블 + 평면 JSON 템플릿 파서.
// 외부 JSON 라이브러리 없이 필요한 최소한만 직접 파싱한다(중첩/이스케이프 미지원).
#include "tmpl.h"

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>

// 내장 템플릿 테이블. Template 초기화 순서: {name, black_s, freeze_s, silence_s, silence_db}.
// 나머지 필드(short_scene_frames 등)는 tmpl.h의 기본값을 따른다.
//   AMUZ_ORIGIN     : 원본 소재용, 느슨한 기준 (black 4s / freeze 6s / silence 6s / -70 dB)
//   AMUZ_TRANSCODED : 트랜스코딩 결과물용, 엄격한 기준 (black 0.2s / freeze 2s / silence 1s / -70 dB)
std::optional<Template> builtin_template(std::string_view name) {
    if (name == "AMUZ_ORIGIN") return Template{"AMUZ_ORIGIN", 4.0, 6.0, 6.0, -70.0};
    if (name == "AMUZ_TRANSCODED") return Template{"AMUZ_TRANSCODED", 0.2, 2.0, 1.0, -70.0};
    return std::nullopt;
}

namespace {

// 최소 flat 객체 리더: {"key": number | "string" | true | false, ...}. 중첩 없음, 이스케이프 없음.
// j: 파싱 대상 JSON 텍스트(참조, 수명은 호출자 책임), i: 현재 읽기 위치(바이트 오프셋).
// 에러 메시지의 "near byte N"에 이 i 값이 쓰인다.
struct Reader {
    const std::string& j;
    size_t i = 0;
    // 공백 건너뛰기
    void ws() { while (i < j.size() && std::isspace((unsigned char)j[i])) ++i; }
    // 공백을 건너뛴 뒤 다음 글자가 c이면 소비하고 true, 아니면 위치를 유지하고 false
    bool eat(char c) { ws(); if (i < j.size() && j[i] == c) { ++i; return true; } return false; }
    // "..." 문자열 읽기. 닫는 따옴표가 없거나 내부에 역슬래시(이스케이프)가 있으면 false.
    bool str(std::string& out) {
        if (!eat('"')) return false;
        size_t e = j.find('"', i);
        if (e == std::string::npos || j.find('\\', i) < e) return false;
        out = j.substr(i, e - i);
        i = e + 1;
        return true;
    }
    // 영숫자와 - + . 로 이루어진 연속 토큰을 그대로 잘라 반환(의미 해석은 호출자가 함). 비어 있으면 실패.
    std::string token() {  // number / true / false
        ws();
        size_t b = i;
        while (i < j.size() && (std::isalnum((unsigned char)j[i]) || j[i] == '-' || j[i] == '+' || j[i] == '.')) ++i;
        return j.substr(b, i - b);
    }
};

// 문자열 전체가 숫자일 때만 true(strtod가 끝까지 소비해야 함). 빈 문자열은 false.
bool num(const std::string& s, double& out) {
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return !s.empty() && *end == '\0';
}

}  // namespace 끝

// 템플릿 로드. 처리 순서:
//   1) s가 내장 템플릿 이름이면 그대로 반환.
//   2) 아니면 ".json"으로 끝나는 파일 경로여야 함(아니면 "unknown template" 에러).
//   3) 파일을 읽고 AMUZ_ORIGIN을 기본값으로 시작해, JSON에 적힌 키만 덮어쓴다.
//      name을 지정하지 않으면 파일명(디렉터리와 ".json" 제외)이 템플릿 이름이 된다.
// 허용 키와 타입(그 외 키/타입 불일치는 에러):
//   name(문자열), black_s, freeze_s, silence_s, silence_db, center_tol, mb_area_pct, black_pix_th, clip_dbfs (숫자),
//   short_scene_frames, clip_samples (숫자, int로 절삭), black_with_silence, freeze_with_silence (true/false)
// 실패 시 nullopt를 반환하고 *err(널 허용)에 사유를 넣는다. 값 범위 검증은 하지 않는다.
std::optional<Template> load_template(const std::string& s, std::string* err) {
    if (auto b = builtin_template(s)) return b;
    auto fail = [&](const std::string& m) -> std::optional<Template> {
        if (err) *err = m;
        return std::nullopt;
    };
    if (s.size() < 5 || s.compare(s.size() - 5, 5, ".json") != 0) return fail("unknown template '" + s + "'");
    std::ifstream f(s, std::ios::binary);
    if (!f) return fail("cannot read template " + s);
    std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    Template t = *builtin_template("AMUZ_ORIGIN");
    t.name = s.substr(s.find_last_of("/\\") + 1);
    t.name.resize(t.name.size() - 5);
    Reader r{text};
    if (!r.eat('{')) return fail(s + ": expected '{'");
    // 빈 객체 {} 는 바로 통과. 아니면 "key": value 쌍을 쉼표 단위로 반복해서 읽는다.
    if (!r.eat('}')) {
        do {
            std::string key, sv;
            if (!r.str(key) || !r.eat(':')) return fail(s + ": bad key near byte " + std::to_string(r.i));
            r.ws();
            bool is_str = r.i < text.size() && text[r.i] == '"';
            if (is_str ? !r.str(sv) : (sv = r.token()).empty()) return fail(s + ": bad value for " + key);
            double v = 0;
            bool is_num = !is_str && num(sv, v), is_bool = !is_str && (sv == "true" || sv == "false");
            if (key == "name" && is_str) t.name = sv;
            else if (key == "black_s" && is_num) t.black_s = v;
            else if (key == "freeze_s" && is_num) t.freeze_s = v;
            else if (key == "silence_s" && is_num) t.silence_s = v;
            else if (key == "silence_db" && is_num) t.silence_db = v;
            else if (key == "short_scene_frames" && is_num) t.short_scene_frames = int(v);
            else if (key == "center_tol" && is_num) t.center_tol = v;
            else if (key == "black_pix_th" && is_num) t.black_pix_th = v;
            else if (key == "mb_area_pct" && is_num) t.mb_area_pct = v;
            else if (key == "clip_dbfs" && is_num) t.clip_dbfs = v;
            else if (key == "clip_samples" && is_num) t.clip_samples = int(v);
            else if (key == "black_with_silence" && is_bool) t.black_with_silence = sv == "true";
            else if (key == "freeze_with_silence" && is_bool) t.freeze_with_silence = sv == "true";
            else return fail(s + ": unknown key or wrong type: " + key);
        } while (r.eat(','));
        if (!r.eat('}')) return fail(s + ": expected '}' near byte " + std::to_string(r.i));
    }
    // 닫는 } 뒤에 공백 외의 내용이 남아 있으면 에러
    r.ws();
    if (r.i != text.size()) return fail(s + ": trailing data");
    return t;
}
