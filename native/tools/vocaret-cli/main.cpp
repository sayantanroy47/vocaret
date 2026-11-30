// vocaret-cli: drives a session from WAV files (benchmark harness tool), or
// one live session from stdin (`stream`, used by @vocaret/node and apps/playground).
#include "vocaret.h"
#ifndef VOCARET_CLI_NO_DEBUG
// The engine's internals, for `langid` and `cleanup` (not available through the dispatch loader).
#include "cleanup.h"
#include "debug.h"
#include "text.h"
#endif
#include "wav.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <shellapi.h> // CommandLineToArgvW (left out by WIN32_LEAN_AND_MEAN)
#endif

namespace {

const char *kUsage =
    "usage:\n"
    "  vocaret-cli info\n"
    "  vocaret-cli transcribe --model <path|fake:...> [options] file.wav...\n"
    "  vocaret-cli stream --model <path|fake:...> [options] [--rate 16000]   (framed audio on stdin)\n"
    "  vocaret-cli langid --model <path> [--lang en,de] [--slice-ms 3000] [--ctx N] [--threads N] file.wav...\n"
    "  vocaret-cli cleanup [--lang en] [--cleanup <list>] [file.txt...]   (one utterance per line, or stdin)\n"
    "\n"
    "options:\n"
    "  --model <path|fake:...>    model for commits and finals (or a FakeBackend spec, see README)\n"
    "  --partial-model <path>     separate, smaller model for partials (draft and polish)\n"
    "  --vad-model <path>         Silero VAD ggml model (enables --vad silero/auto)\n"
    "  --lang <codes>             language allow-list, e.g. en or en,de (default en)\n"
    "  --initial-lang <code>      prior for the first utterance (default: first of --lang)\n"
    "  --threads <n>              compute threads per decode (default physical cores, 1..8)\n"
    "  --parallel <n>             decode workers (default 1)\n"
    "  --chunk-ms <ms>            push chunk size (default 100)\n"
    "  --realtime                 pace pushes at 1x wall clock\n"
    "  --speed <x>                pace pushes at x times real time (default: as fast as possible)\n"
    "  --quality fast|balanced|accurate   (default balanced)\n"
    "  --vad auto|energy|silero|off       (default auto)\n"
    "  --vad-threshold <p>        speech probability threshold (default 0.5)\n"
    "  --endpoint-ms <ms>         trailing silence that ends an utterance (default 650)\n"
    "  --max-utterance-ms <ms>    forced cut (default 24000)\n"
    "  --partial-interval <ms>    minimum gap between partial decodes (default 300)\n"
    "  --vocab <a,b,c>            context vocabulary terms\n"
    "  --vocab-file <file>        context vocabulary, one term per line\n"
    "  --boost <x>                vocabulary logit boost (0 = default, <0 = prompt only)\n"
    "  --context <text>           preceding text (the draft before the caret)\n"
    "  --no-partials              finals only\n"
    "  --commit-pause <ms>        enable phrase commits: a pause this long (e.g. 300) commits the\n"
    "                             phrase before it while speaking (default: off)\n"
    "  --commit-min-speech <ms>   speech needed before a pause may commit (default 2000)\n"
    "  --no-commits               no pause commits (the default; kept for scripts)\n"
    "  --words                    word details on finals\n"
    "  --no-guard                 disable the hallucination guard\n"
    "  --endpoint-open-ms <ms|off> endpoint silence while the text is mid-sentence (default 1000)\n"
    "  --cleanup <list>           cleanup stage: default | off | comma list of fillers, repeats,\n"
    "                             hygiene, self, symbols, commands, punct, numbers\n"
    "                             (default: fillers,repeats,hygiene,self,symbols,commands)\n"
    "  --warmup                   run a dummy decode after loading\n"
    "  --json                     one JSON object per event and a summary per file (stdout)\n"
    "  --log-level off|error|warn|info|debug   library log level, to stderr (default warn)\n"
    "\n"
    "exit status: 0 ok, 1 bad usage, 2 the engine or a session failed, 3 an input file could not\n"
    "be read, 4 a decode reported an error (the text may be incomplete)\n";

// Whole-string numbers only: "--threads x" is an error, not 0.
bool parse_u32(const char *s, uint32_t &out) {
    if (!s || !*s || *s == '-' || *s == '+' || *s == ' ') return false;
    char *end = nullptr;
    errno = 0;
    const unsigned long long v = std::strtoull(s, &end, 10);
    if (errno || *end || v > 0xFFFFFFFFull) return false;
    out = static_cast<uint32_t>(v);
    return true;
}

bool parse_real(const char *s, double &out) {
    if (!s || !*s || *s == ' ') return false;
    char *end = nullptr;
    errno = 0;
    const double v = std::strtod(s, &end);
    if (errno || *end || !std::isfinite(v)) return false;
    out = v;
    return true;
}

double now_ms() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string json_escape(const char *s) {
    std::string o;
    for (const unsigned char *p = reinterpret_cast<const unsigned char *>(s); *p; ++p) {
        switch (*p) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (*p < 0x20) {
                char b[8];
                std::snprintf(b, sizeof(b), "\\u%04x", *p);
                o += b;
            } else {
                o += static_cast<char>(*p);
            }
        }
    }
    return o;
}

const char *kind_name(int k) {
    switch (k) {
    case VOCARET_EVENT_SPEECH_START: return "speech_start";
    case VOCARET_EVENT_PARTIAL: return "partial";
    case VOCARET_EVENT_SPEECH_END: return "speech_end";
    case VOCARET_EVENT_FINAL: return "final";
    case VOCARET_EVENT_FINISHED: return "finished";
    case VOCARET_EVENT_CANCELLED: return "cancelled";
    case VOCARET_EVENT_OVERRUN: return "overrun";
    case VOCARET_EVENT_ERROR: return "error";
    case VOCARET_EVENT_FLUSHED: return "flushed";
    default: return "unknown";
    }
}

int log_level_from(const std::string &s) {
    if (s == "off") return VOCARET_LOG_OFF;
    if (s == "error") return VOCARET_LOG_ERROR;
    if (s == "warn") return VOCARET_LOG_WARN;
    if (s == "info") return VOCARET_LOG_INFO;
    if (s == "debug") return VOCARET_LOG_DEBUG;
    return -1;
}

void log_to_stderr(void *, vocaret_log_level level, const char *msg) {
    static const char *names[] = {"off", "error", "warn", "info", "debug"};
    std::fprintf(stderr, "[%s] %s\n", names[level >= 0 && level <= 4 ? level : 0], msg);
}

// "--cleanup" value -> VOCARET_CLEANUP_* bits; 0 = the library default.
bool parse_cleanup_list(const std::string &c, uint32_t &out) {
    if (c == "default") {
        out = 0;
        return true;
    }
    if (c == "off") {
        out = VOCARET_CLEANUP_OFF;
        return true;
    }
    out = 0;
    size_t p0 = 0;
    while (p0 <= c.size()) {
        size_t p1 = c.find(',', p0);
        if (p1 == std::string::npos) p1 = c.size();
        const std::string k = c.substr(p0, p1 - p0);
        if (k == "fillers") out |= VOCARET_CLEANUP_FILLERS;
        else if (k == "repeats") out |= VOCARET_CLEANUP_REPEATS;
        else if (k == "hygiene") out |= VOCARET_CLEANUP_HYGIENE;
        else if (k == "self") out |= VOCARET_CLEANUP_SELF_CORRECTION;
        else if (k == "punct") out |= VOCARET_CLEANUP_SPOKEN_PUNCTUATION;
        else if (k == "numbers") out |= VOCARET_CLEANUP_NUMBERS;
        else if (k == "symbols") out |= VOCARET_CLEANUP_SPOKEN_SYMBOLS;
        else if (k == "commands") out |= VOCARET_CLEANUP_COMMANDS;
        else {
            std::fprintf(stderr, "--cleanup: unknown rule '%s'\n", k.c_str());
            return false;
        }
        p0 = p1 + 1;
    }
    if (out == 0) out = VOCARET_CLEANUP_OFF;
    return true;
}

struct Options {
    uint32_t endpoint_open = 0; // 0 = library default
    uint32_t cleanup = 0; // 0 = library default
    std::string model;
    std::string partial_model;
    std::string vad_model;
    uint32_t commit_pause = 0;
    uint32_t commit_min_speech = 0;
    std::string lang = "en";
    std::string initial_lang;
    unsigned threads = 0;
    unsigned parallel = 1;
    unsigned chunk_ms = 100;
    double speed = 0; // 0 = as fast as possible
    int quality = VOCARET_QUALITY_BALANCED;
    int vad = VOCARET_VAD_AUTO;
    float vad_threshold = 0;
    unsigned endpoint_ms = 0;
    unsigned max_utt_ms = 0;
    unsigned partial_interval = 0;
    std::vector<std::string> vocab;
    float boost = 0;
    std::string context;
    bool partials = true;
    bool words = false;
    bool guard = true;
    unsigned rate = 16000; // stream: input sample rate
    bool warmup = false;
    bool json = false;
    int log_level = VOCARET_LOG_WARN;
    std::vector<std::string> files;
};

bool parse_args(int argc, char **argv, Options &o, std::string &err, bool need_files) {
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto val = [&](const char *name) -> const char * {
            if (i + 1 >= argc) {
                err = std::string(name) + " needs a value";
                return nullptr;
            }
            return argv[++i];
        };
        auto num = [&](const char *name, uint32_t &dst) -> bool {
            const char *x = val(name);
            if (!x) return false;
            if (!parse_u32(x, dst)) {
                err = std::string(name) + ": '" + x + "' is not a whole number";
                return false;
            }
            return true;
        };
        auto real = [&](const char *name, double &dst) -> bool {
            const char *x = val(name);
            if (!x) return false;
            if (!parse_real(x, dst)) {
                err = std::string(name) + ": '" + x + "' is not a number";
                return false;
            }
            return true;
        };
        const char *v = nullptr;
        if (a == "--model") { if (!(v = val("--model"))) return false; o.model = v; }
        else if (a == "--partial-model") { if (!(v = val("--partial-model"))) return false; o.partial_model = v; }
        else if (a == "--commit-pause") { if (!num("--commit-pause", o.commit_pause)) return false; }
        else if (a == "--commit-min-speech") { if (!num("--commit-min-speech", o.commit_min_speech)) return false; }
        else if (a == "--no-commits") { o.commit_pause = VOCARET_COMMIT_OFF; }
        else if (a == "--vad-model") { if (!(v = val("--vad-model"))) return false; o.vad_model = v; }
        else if (a == "--lang") { if (!(v = val("--lang"))) return false; o.lang = v; }
        else if (a == "--initial-lang") { if (!(v = val("--initial-lang"))) return false; o.initial_lang = v; }
        else if (a == "--threads") { if (!num("--threads", o.threads)) return false; }
        else if (a == "--parallel") { if (!num("--parallel", o.parallel)) return false; }
        else if (a == "--chunk-ms") { if (!num("--chunk-ms", o.chunk_ms)) return false; }
        else if (a == "--realtime") { o.speed = 1.0; }
        else if (a == "--speed") { if (!real("--speed", o.speed)) return false; }
        else if (a == "--quality") {
            if (!(v = val("--quality"))) return false;
            std::string q = v;
            if (q == "fast") o.quality = VOCARET_QUALITY_FAST;
            else if (q == "balanced") o.quality = VOCARET_QUALITY_BALANCED;
            else if (q == "accurate") o.quality = VOCARET_QUALITY_ACCURATE;
            else { err = "bad --quality '" + q + "'"; return false; }
        } else if (a == "--vad") {
            if (!(v = val("--vad"))) return false;
            std::string q = v;
            if (q == "auto") o.vad = VOCARET_VAD_AUTO;
            else if (q == "energy") o.vad = VOCARET_VAD_ENERGY;
            else if (q == "silero") o.vad = VOCARET_VAD_SILERO;
            else if (q == "off") o.vad = VOCARET_VAD_OFF;
            else { err = "bad --vad '" + q + "'"; return false; }
        } else if (a == "--vad-threshold") { double x = 0; if (!real("--vad-threshold", x)) return false; o.vad_threshold = float(x); }
        else if (a == "--endpoint-ms") { if (!num("--endpoint-ms", o.endpoint_ms)) return false; }
        else if (a == "--max-utterance-ms") { if (!num("--max-utterance-ms", o.max_utt_ms)) return false; }
        else if (a == "--partial-interval") { if (!num("--partial-interval", o.partial_interval)) return false; }
        else if (a == "--vocab") {
            if (!(v = val("--vocab"))) return false;
            std::string s = v;
            size_t p = 0;
            while (p <= s.size()) {
                size_t q = s.find(',', p);
                if (q == std::string::npos) q = s.size();
                if (q > p) o.vocab.push_back(s.substr(p, q - p));
                p = q + 1;
            }
        } else if (a == "--vocab-file") {
            if (!(v = val("--vocab-file"))) return false;
            std::ifstream in(std::filesystem::u8path(v)); // arguments are UTF-8 on every platform (see main)
            if (!in) { err = std::string("cannot read ") + v; return false; }
            std::string line;
            while (std::getline(in, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                if (!line.empty()) o.vocab.push_back(line);
            }
        } else if (a == "--boost") { double x = 0; if (!real("--boost", x)) return false; o.boost = float(x); }
        else if (a == "--context") { if (!(v = val("--context"))) return false; o.context = v; }
        else if (a == "--no-partials") { o.partials = false; }
        else if (a == "--rate") { if (!num("--rate", o.rate)) return false; }
        else if (a == "--words") { o.words = true; }
        else if (a == "--no-guard") { o.guard = false; }
        else if (a == "--endpoint-open-ms") {
            if (!(v = val("--endpoint-open-ms"))) return false;
            if (std::string(v) == "off") {
                o.endpoint_open = VOCARET_ENDPOINT_OPEN_OFF;
            } else if (!parse_u32(v, o.endpoint_open)) {
                err = std::string("--endpoint-open-ms: '") + v + "' is not a whole number or 'off'";
                return false;
            }
        }
        else if (a == "--cleanup") {
            if (!(v = val("--cleanup"))) return false;
            if (!parse_cleanup_list(v, o.cleanup)) return false;
        }
        else if (a == "--warmup") { o.warmup = true; }
        else if (a == "--json") { o.json = true; }
        else if (a == "--log-level") {
            if (!(v = val("--log-level"))) return false;
            o.log_level = log_level_from(v);
            if (o.log_level < 0) { err = std::string("bad --log-level '") + v + "'"; return false; }
        } else if (!a.empty() && a[0] == '-') {
            err = "unknown option '" + a + "'";
            return false;
        } else {
            o.files.push_back(a);
        }
    }
    if (o.model.empty()) { err = "--model is required"; return false; }
    if (need_files && o.files.empty()) { err = "no input files"; return false; }
    if (o.rate < 8000 || o.rate > 192000) { err = "--rate must be 8000..192000"; return false; }
    if (o.chunk_ms == 0) o.chunk_ms = 100;
    return true;
}

struct FileStats {
    std::string text;
    std::vector<std::string> languages;
    int n_partials = 0;
    int n_utterances = 0;
    double first_partial_ms = -1;
    double first_partial_after_speech_ms = -1;
    double latency_sum = 0;
    double latency_max = 0;
    int latency_n = 0;
    bool finished = false;
    int errors = 0;
    std::string transcript;
    size_t last_final_start = 0; // where the last FINAL's text begins in `text` (VOCARET_JOIN_REPLACE)
};

void print_event(const Options &o, const std::string &file, const vocaret_event *ev, double t_rel) {
    if (o.json) {
        std::string line = "{\"type\":\"event\",\"file\":\"" + json_escape(file.c_str()) + "\"";
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      ",\"kind\":\"%s\",\"seq\":%llu,\"generation\":%u,\"utterance\":%u,\"t_ms\":%.1f", kind_name(ev->kind),
                      static_cast<unsigned long long>(ev->sequence), ev->generation, ev->utterance_id, t_rel);
        line += buf;
        line += ",\"text\":\"" + json_escape(ev->text) + "\"";
        if (ev->kind == VOCARET_EVENT_PARTIAL || ev->kind == VOCARET_EVENT_FINAL) {
            if (std::strcmp(ev->verbatim_text, ev->text) != 0)
                line += ",\"verbatim_text\":\"" + json_escape(ev->verbatim_text) + "\"";
            std::snprintf(buf, sizeof(buf), ",\"join\":%u,\"transcript_stable_bytes\":%u", ev->join,
                          ev->transcript_stable_bytes);
            line += buf;
            line += ",\"transcript\":\"" + json_escape(ev->transcript) + "\"";
        }
        if (ev->kind == VOCARET_EVENT_FINAL && ev->command) {
            std::snprintf(buf, sizeof(buf), ",\"command\":%u", ev->command);
            line += buf;
            line += ",\"command_target\":\"" + json_escape(ev->command_target) + "\"";
            line += ",\"command_replacement\":\"" + json_escape(ev->command_replacement) + "\"";
            line += ",\"command_said\":\"" + json_escape(ev->command_said) + "\"";
        }
        std::snprintf(buf, sizeof(buf),
                      ",\"stable_bytes\":%u,\"language\":\"%s\",\"language_confidence\":%.3f,\"confidence\":%.3f,"
                      "\"audio_start_ms\":%u,\"audio_end_ms\":%u,\"decode_ms\":%u,\"latency_ms\":%u,\"dropped_ms\":%u",
                      ev->stable_bytes, ev->language, ev->language_confidence, ev->confidence, ev->audio_start_ms,
                      ev->audio_end_ms, ev->decode_ms, ev->latency_ms, ev->dropped_ms);
        line += buf;
        if (ev->kind == VOCARET_EVENT_ERROR) {
            std::snprintf(buf, sizeof(buf), ",\"status\":%d", ev->status);
            line += buf;
            line += ",\"message\":\"" + json_escape(ev->message) + "\"";
        }
        if (ev->words) {
            line += ",\"words\":[";
            for (uint32_t i = 0; i < ev->word_count; ++i) {
                const vocaret_word &w = ev->words[i];
                if (i) line += ",";
                line += "{\"text\":\"" + json_escape(w.text) + "\"";
                std::snprintf(buf, sizeof(buf), ",\"start_ms\":%u,\"end_ms\":%u,\"confidence\":%.3f,\"flags\":%u",
                              w.start_ms, w.end_ms, w.confidence, w.flags);
                line += buf;
                if (ev->word_originals && ev->word_originals[i])
                    line += ",\"original\":\"" + json_escape(ev->word_originals[i]) + "\"";
                line += "}";
            }
            line += "]";
        }
        line += "}\n";
        std::fputs(line.c_str(), stdout);
        std::fflush(stdout);
        return;
    }
    switch (ev->kind) {
    case VOCARET_EVENT_PARTIAL: {
        std::string t = ev->text;
        std::printf("  ~ %8.0f ms  [%s|%s]\n", t_rel, t.substr(0, ev->stable_bytes).c_str(),
                    t.substr(ev->stable_bytes).c_str());
        break;
    }
    case VOCARET_EVENT_FINAL:
        std::printf("  > %8.0f ms  %s  (%s, decode %u ms, latency %u ms)\n", t_rel, ev->text, ev->language,
                    ev->decode_ms, ev->latency_ms);
        break;
    case VOCARET_EVENT_ERROR:
        std::printf("  ! %8.0f ms  error %d: %s\n", t_rel, ev->status, ev->message);
        break;
    case VOCARET_EVENT_OVERRUN:
        std::printf("  ! %8.0f ms  overrun, dropped %u ms\n", t_rel, ev->dropped_ms);
        break;
    default:
        std::printf("    %8.0f ms  %s\n", t_rel, kind_name(ev->kind));
        break;
    }
    std::fflush(stdout);
}

void handle_event(const Options &o, const std::string &file, vocaret_event *ev, double t0, double audio_t0,
                  FileStats &fs) {
    const double t_rel = now_ms() - t0;
    print_event(o, file, ev, t_rel);
    switch (ev->kind) {
    case VOCARET_EVENT_PARTIAL:
        fs.n_partials++;
        if (fs.first_partial_ms < 0) {
            fs.first_partial_ms = t_rel;
            // When pacing, audio position p is pushed at audio_t0 + p / speed.
            (void)audio_t0;
        }
        break;
    case VOCARET_EVENT_FINAL:
        fs.n_utterances++;
        fs.transcript = ev->transcript;
        if (ev->text[0]) {
            // A correction spoken as its own utterance replaces the previous FINAL.
            if (ev->join == VOCARET_JOIN_REPLACE) fs.text.resize(fs.last_final_start);
            if (!fs.text.empty()) fs.text += " ";
            fs.last_final_start = fs.text.empty() ? 0 : fs.text.size() - 1;
            fs.text += ev->text;
        }
        if (ev->language[0] &&
            std::find(fs.languages.begin(), fs.languages.end(), ev->language) == fs.languages.end())
            fs.languages.push_back(ev->language);
        fs.latency_sum += ev->latency_ms;
        fs.latency_max = std::max(fs.latency_max, double(ev->latency_ms));
        fs.latency_n++;
        break;
    case VOCARET_EVENT_FINISHED: fs.finished = true; break;
    case VOCARET_EVENT_ERROR: fs.errors++; break;
    default: break;
    }
    vocaret_event_free(ev);
}

#ifndef VOCARET_CLI_NO_DEBUG
// Diagnostic: the language-ID pre-pass alone (no transcription).
//   vocaret-cli langid --model m [--lang en,de] [--slice-ms 3000] [--ctx N] [--threads N] files...
//   --ctx 0 = full encoder context, otherwise encoder positions (20 ms each).
int cmd_langid(int argc, char **argv) {
    std::string model, lang = "en,de";
    int slice_ms = 3000, ctx = 0;
    unsigned threads = 0;
    std::vector<std::string> files;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&]() -> const char * { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--model") model = next();
        else if (a == "--lang") lang = next();
        else if (a == "--slice-ms" || a == "--ctx" || a == "--threads") {
            uint32_t x = 0;
            const char *arg = next();
            if (!parse_u32(arg, x) || x > 1000000) {
                std::fprintf(stderr, "%s: '%s' is not a whole number\n", a.c_str(), arg);
                return 1;
            }
            if (a == "--slice-ms") slice_ms = int(x);
            else if (a == "--ctx") ctx = int(x);
            else threads = x;
        } else files.push_back(a);
    }
    if (model.empty() || files.empty()) {
        std::fputs("langid: --model and at least one file are required\n", stderr);
        return 1;
    }
    vocaret_engine_config ec;
    vocaret_engine_config_init(&ec);
    ec.num_threads = threads;
    vocaret_engine *engine = nullptr;
    if (vocaret_engine_create(&ec, &engine) != VOCARET_OK) {
        std::fprintf(stderr, "engine_create: %s\n", vocaret_last_error_message());
        return 2;
    }
    int rc = 0;
    vocaret_model_config mc;
    vocaret_model_config_init(&mc);
    mc.id = "m";
    mc.path = model.c_str();
    if (vocaret_engine_load_model(engine, &mc) != VOCARET_OK) {
        std::fprintf(stderr, "load_model: %s\n", vocaret_last_error_message());
        vocaret_engine_destroy(engine);
        return 2;
    }
    for (const auto &f : files) {
        WavData w;
        std::string err;
        if (!read_wav(f, w, err) || w.sample_rate != 16000) {
            std::fprintf(stderr, "%s: %s\n", f.c_str(), err.empty() ? "langid needs 16 kHz input" : err.c_str());
            rc = 3;
            continue;
        }
        size_t n = std::min(w.mono.size(), size_t(slice_ms) * 16);
        char lg[8] = {0};
        float p = 0;
        double ms = 0;
        vocaret_status st = vocaret_debug_detect_language(engine, "m", w.mono.data(), n, lang.c_str(), ctx, lg, &p, &ms);
        if (st != VOCARET_OK) {
            std::printf("{\"file\":\"%s\",\"error\":\"%s\"}\n", json_escape(f.c_str()).c_str(), vocaret_status_string(st));
            if (rc == 0) rc = 4;
            continue;
        }
        std::printf("{\"file\":\"%s\",\"lang\":\"%s\",\"p\":%.4f,\"ms\":%.1f,\"slice_ms\":%zu,\"ctx\":%d}\n",
                    json_escape(f.c_str()).c_str(), lg, p, ms, n / 16, ctx);
        std::fflush(stdout);
    }
    vocaret_engine_destroy(engine);
    return rc;
}

// Diagnostic: the cleanup stage alone, on text instead of audio. Each input
// line is one utterance as a recogniser would write it; the output line says
// what the stage makes of it and which voice command, if any, it reports.
//   vocaret-cli cleanup [--lang en] [--cleanup <list>] [file.txt...]
// Without files the utterances are read from stdin. Lines that are empty or
// start with '#' are skipped. Every word is 300 ms long with 50 ms to the
// next and confidence 0.9; "<gap>" between two words adds a 300 ms pause.
int cmd_cleanup(int argc, char **argv) {
    std::string lang = "en";
    uint32_t mask = 0;
    std::vector<std::string> files;
    for (int i = 2; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--lang" || a == "--cleanup") {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "%s needs a value\n", a.c_str());
                return 1;
            }
            const std::string v = argv[++i];
            if (a == "--lang") lang = v;
            else if (!parse_cleanup_list(v, mask)) return 1;
        } else if (a.size() > 1 && a[0] == '-' && a[1] == '-') {
            std::fprintf(stderr, "cleanup: unknown option '%s'\n", a.c_str());
            return 1;
        } else {
            files.push_back(a);
        }
    }
    if (mask == 0) mask = VOCARET_CLEANUP_DEFAULT;
    if (mask == VOCARET_CLEANUP_OFF) mask = 0;

    const auto run = [&](std::istream &in) {
        std::string line;
        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            if (line.empty() || line[0] == '#') continue;
            std::vector<vocaret::Word> words;
            int32_t t = 0;
            bool gap = false;
            for (vocaret::Word &w : vocaret::split_words(line)) {
                if (w.text == "<gap>") {
                    gap = true;
                    continue;
                }
                if (gap) t += 300;
                gap = false;
                w.conf = 0.9f;
                w.t0_ms = t;
                w.t1_ms = t + 300;
                t += 350;
                if (!words.empty() && w.sep.empty()) w.sep = " ";
                words.push_back(std::move(w));
            }
            vocaret::fill_norms(words);
            const vocaret::CleanupResult r = vocaret::cleanup_words(words, mask, lang);
            std::string out = "{\"type\":\"cleanup\",\"in\":\"" + json_escape(line.c_str()) + "\",\"text\":\"" +
                              json_escape(vocaret::join_words(r.kept).c_str()) + "\",\"command\":" +
                              std::to_string(r.command);
            if (r.command) {
                out += ",\"command_target\":\"" + json_escape(r.command_target.c_str()) + "\"";
                out += ",\"command_replacement\":\"" + json_escape(r.command_replacement.c_str()) + "\"";
                out += ",\"command_said\":\"" + json_escape(r.command_said.c_str()) + "\"";
            }
            out += "}\n";
            std::fputs(out.c_str(), stdout);
        }
    };
    if (files.empty()) {
        run(std::cin);
        return 0;
    }
    int rc = 0;
    for (const auto &f : files) {
        std::ifstream in(std::filesystem::u8path(f), std::ios::binary);
        if (!in) {
            std::fprintf(stderr, "%s: cannot open\n", f.c_str());
            rc = 3;
            continue;
        }
        run(in);
    }
    return rc;
}
#else
int cmd_langid(int, char **) {
    std::fputs("langid is not available in this build (it needs the engine's debug hook; use the static build)\n",
               stderr);
    return 1;
}
int cmd_cleanup(int, char **) {
    std::fputs("cleanup is not available in this build (it needs the engine's internals; use the static build)\n",
               stderr);
    return 1;
}
#endif

int cmd_info() {
    std::printf("vocaret %s (abi %u)\n%s\n", vocaret_version_string(), vocaret_abi_version(), vocaret_build_info());
    return 0;
}

// Creates the engine and loads --model (as "m") and --partial-model (as "p").
// Null on failure (reported on stderr).
vocaret_engine *create_engine(const Options &o, vocaret_model_info &mi) {
    vocaret_engine_config ec;
    vocaret_engine_config_init(&ec);
    ec.num_threads = o.threads;
    ec.max_parallel_decodes = o.parallel;
    ec.vad_model_path = o.vad_model.empty() ? nullptr : o.vad_model.c_str();
    ec.log_fn = o.log_level > 0 ? log_to_stderr : nullptr;
    ec.log_level = o.log_level;
    vocaret_engine *engine = nullptr;
    vocaret_status st = vocaret_engine_create(&ec, &engine);
    if (st != VOCARET_OK) {
        std::fprintf(stderr, "engine_create: %s: %s\n", vocaret_status_string(st), vocaret_last_error_message());
        return nullptr;
    }
    vocaret_model_config mc;
    vocaret_model_config_init(&mc);
    mc.id = "m";
    mc.path = o.model.c_str();
    mc.flags = o.warmup ? VOCARET_MODEL_FLAG_WARMUP : 0;
    st = vocaret_engine_load_model(engine, &mc);
    if (st != VOCARET_OK) {
        std::fprintf(stderr, "load_model: %s: %s\n", vocaret_status_string(st), vocaret_last_error_message());
        vocaret_engine_destroy(engine);
        return nullptr;
    }
    std::memset(&mi, 0, sizeof(mi));
    mi.struct_size = sizeof(mi);
    vocaret_engine_get_model_info(engine, "m", &mi);
    if (!o.json)
        std::fprintf(stderr, "model %s (%s backend, %s), loaded in %u ms, %llu MiB accounted\n", o.model.c_str(),
                     mi.family, mi.type, mi.load_ms, static_cast<unsigned long long>(mi.memory_bytes >> 20));
    if (!o.partial_model.empty()) {
        mc.id = "p";
        mc.path = o.partial_model.c_str();
        st = vocaret_engine_load_model(engine, &mc);
        if (st != VOCARET_OK) {
            std::fprintf(stderr, "load_model (partial): %s: %s\n", vocaret_status_string(st),
                         vocaret_last_error_message());
            vocaret_engine_destroy(engine);
            return nullptr;
        }
        vocaret_model_info pi;
        std::memset(&pi, 0, sizeof(pi));
        pi.struct_size = sizeof(pi);
        vocaret_engine_get_model_info(engine, "p", &pi);
        mi.load_ms += pi.load_ms;
        if (!o.json)
            std::fprintf(stderr, "partial model %s (%s backend, %s), loaded in %u ms\n", o.partial_model.c_str(),
                         pi.family, pi.type, pi.load_ms);
    }
    return engine;
}

// Session config from the options; `vocab` must outlive the open call.
void fill_session_config(const Options &o, vocaret_session_config &sc, const std::vector<const char *> &vocab,
                         uint32_t rate) {
    vocaret_session_config_init(&sc);
    sc.input_sample_rate = rate;
    sc.model_id = "m";
    sc.languages = o.lang.c_str();
    sc.initial_language = o.initial_lang.empty() ? nullptr : o.initial_lang.c_str();
    sc.partials = o.partials ? 1 : 0;
    sc.partial_interval_ms = o.partial_interval;
    sc.endpoint_silence_ms = o.endpoint_ms;
    sc.max_utterance_ms = o.max_utt_ms;
    sc.vad_mode = o.vad;
    sc.vad_threshold = o.vad_threshold;
    sc.quality = o.quality;
    sc.word_details = o.words ? 1 : 0;
    sc.suppress_hallucinations = o.guard ? 1 : 0;
    sc.cleanup = o.cleanup;
    sc.endpoint_open_silence_ms = o.endpoint_open;
    sc.context.preceding_text = o.context.empty() ? nullptr : o.context.c_str();
    sc.context.vocabulary = vocab.empty() ? nullptr : vocab.data();
    sc.context.vocabulary_count = static_cast<uint32_t>(vocab.size());
    sc.context.vocabulary_boost = o.boost;
    sc.partial_model_id = o.partial_model.empty() ? nullptr : "p";
    sc.commit_pause_ms = o.commit_pause;
    sc.commit_min_speech_ms = o.commit_min_speech;
}

int cmd_transcribe(const Options &o) {
    vocaret_model_info mi;
    vocaret_engine *engine = create_engine(o, mi);
    if (!engine) return 2;
    vocaret_status st = VOCARET_OK;
    std::vector<const char *> vocab;
    for (const auto &v : o.vocab) vocab.push_back(v.c_str());
    int rc = 0;
    for (const auto &file : o.files) {
        WavData wav;
        std::string err;
        if (!read_wav(file, wav, err)) {
            std::fprintf(stderr, "%s\n", err.c_str());
            rc = 3;
            continue;
        }
        if (wav.sample_rate < 8000 || wav.sample_rate > 192000) {
            std::fprintf(stderr, "%s: unsupported sample rate %d\n", file.c_str(), wav.sample_rate);
            rc = 3;
            continue;
        }
        vocaret_session_config sc;
        fill_session_config(o, sc, vocab, static_cast<uint32_t>(wav.sample_rate));
        vocaret_session *s = nullptr;
        st = vocaret_session_open(engine, &sc, &s);
        if (st != VOCARET_OK) {
            std::fprintf(stderr, "session_open: %s: %s\n", vocaret_status_string(st), vocaret_last_error_message());
            rc = 2;
            break;
        }
        vocaret_engine_stats before;
        std::memset(&before, 0, sizeof(before));
        before.struct_size = sizeof(before);
        vocaret_engine_get_stats(engine, &before);

        FileStats fs;
        const size_t chunk = std::max<size_t>(1, size_t(wav.sample_rate) * o.chunk_ms / 1000);
        const double audio_ms = 1000.0 * double(wav.mono.size()) / wav.sample_rate;
        const double t0 = now_ms();
        size_t pos = 0;
        vocaret_event *ev = nullptr;
        double full_since = 0; // when the input buffer started refusing this chunk
        while (pos < wav.mono.size()) {
            const size_t n = std::min(chunk, wav.mono.size() - pos);
            if (o.speed > 0) {
                // Pace: the chunk ending at `pos + n` is pushed once that much
                // audio "has been captured".
                const double due = t0 + 1000.0 * double(pos + n) / wav.sample_rate / o.speed;
                while (true) {
                    const double wait = due - now_ms();
                    if (wait <= 0) break;
                    if (vocaret_session_poll(s, static_cast<uint32_t>(std::ceil(wait)), &ev) == VOCARET_OK && ev)
                        handle_event(o, file, ev, t0, t0, fs);
                }
            }
            st = vocaret_session_push_audio(s, wav.mono.data() + pos, n);
            if (st == VOCARET_ERR_OVERRUN) {
                // Backpressure: drain events and retry; never lose audio. A
                // buffer that stays full for a minute means the engine is
                // stuck: stop instead of spinning for ever.
                if (vocaret_session_poll(s, 5, &ev) == VOCARET_OK && ev) handle_event(o, file, ev, t0, t0, fs);
                if (full_since == 0) full_since = now_ms();
                if (now_ms() - full_since < 60000) continue;
                std::fprintf(stderr, "push_audio: the input buffer stayed full for 60 s; giving up on %s\n", file.c_str());
                rc = 2;
                break;
            }
            full_since = 0;
            if (st != VOCARET_OK) {
                std::fprintf(stderr, "push_audio: %s: %s\n", vocaret_status_string(st), vocaret_last_error_message());
                rc = 2;
                break;
            }
            pos += n;
            while (vocaret_session_poll(s, 0, &ev) == VOCARET_OK && ev) handle_event(o, file, ev, t0, t0, fs);
        }
        const double t_push_end = now_ms();
        vocaret_session_finish(s);
        while (!fs.finished) {
            st = vocaret_session_poll(s, 60000, &ev);
            if (st != VOCARET_OK) {
                std::fprintf(stderr, "poll: %s\n", vocaret_status_string(st));
                rc = 2;
                break;
            }
            if (!ev) {
                std::fprintf(stderr, "timed out waiting for FINISHED\n");
                rc = 2;
                break;
            }
            handle_event(o, file, ev, t0, t0, fs);
        }
        const double wall = now_ms() - t0;
        vocaret_engine_stats after;
        std::memset(&after, 0, sizeof(after));
        after.struct_size = sizeof(after);
        vocaret_engine_get_stats(engine, &after);
        const double decode_total = double(after.decode_ms_total - before.decode_ms_total);
        vocaret_session_close(s);
        // ERROR events (a failed decode) are printed above; the exit status
        // says so too, so a script does not take an incomplete text as good.
        if (fs.errors > 0 && rc == 0) rc = 4;

        if (o.json) {
            std::string langs = "[";
            for (size_t i = 0; i < fs.languages.size(); ++i) langs += (i ? ",\"" : "\"") + fs.languages[i] + "\"";
            langs += "]";
            char buf[1024];
            std::snprintf(buf, sizeof(buf),
                          ",\"audio_ms\":%.0f,\"wall_ms\":%.1f,\"push_ms\":%.1f,\"decode_ms_total\":%.0f,\"rtf\":%.4f,"
                          "\"first_partial_ms\":%.1f,\"final_latency_ms\":{\"max\":%.0f,\"mean\":%.1f},"
                          "\"n_partials\":%d,\"n_utterances\":%d,\"n_errors\":%d,\"model_load_ms\":%u,"
                          "\"decodes\":%llu,\"partials_skipped\":%llu,\"speed\":%.2f,\"backend\":\"%s\","
                          "\"model_type\":\"%s\"",
                          audio_ms, wall, t_push_end - t0, decode_total, audio_ms > 0 ? decode_total / audio_ms : 0.0,
                          fs.first_partial_ms, fs.latency_max, fs.latency_n ? fs.latency_sum / fs.latency_n : 0.0,
                          fs.n_partials, fs.n_utterances, fs.errors, mi.load_ms,
                          static_cast<unsigned long long>(after.decodes_total - before.decodes_total),
                          static_cast<unsigned long long>(after.partial_decodes_skipped - before.partial_decodes_skipped),
                          o.speed, mi.family, mi.type);
            std::string line = "{\"type\":\"summary\",\"file\":\"" + json_escape(file.c_str()) + "\",\"text\":\"" +
                               json_escape(fs.text.c_str()) + "\",\"transcript\":\"" +
                               json_escape(fs.transcript.c_str()) + "\",\"languages\":" + langs + buf + "}\n";
            std::fputs(line.c_str(), stdout);
            std::fflush(stdout);
        } else {
            std::printf("%s: %s\n  audio %.0f ms, wall %.0f ms, decode %.0f ms (rtf %.3f), %d partials, %d utterances, "
                        "first partial %.0f ms, final latency max %.0f / mean %.0f ms\n",
                        file.c_str(), fs.text.c_str(), audio_ms, wall, decode_total,
                        audio_ms > 0 ? decode_total / audio_ms : 0.0, fs.n_partials, fs.n_utterances,
                        fs.first_partial_ms, fs.latency_max, fs.latency_n ? fs.latency_sum / fs.latency_n : 0.0);
        }
    }
    vocaret_engine_destroy(engine);
    return rc;
}

// ---------------------------------------------------------------- stream ----
//
// vocaret-cli stream: one live session fed from stdin, for a host process
// that captures the audio (packages/node wraps this protocol).
//
//   stdin: frames of [1 byte type][uint32 LE payload length][payload]
//     'A'  audio: int16 LE mono samples at --rate (default 16000)
//     'X'  context: the draft before the caret, a NUL byte, then vocabulary
//          terms one per line (replaces the context; takes effect next decode)
//     'F'  finish the take; after FINISHED the session resets for the next one.
//          Audio sent in between is kept and starts the next take
//     'U'  flush: end the utterance in progress now, keep the take (FLUSHED answers)
//     'R'  reset   'C' cancel (then reset)   'Q' quit
//   stdout: JSON lines. {"type":"ready"}, then every event as `transcribe
//     --json` prints it, and {"type":"level",...} about 30 times a second
//     while a take is live (state, rms, peak, speech_prob, bands). A command
//     the session refused is answered with {"type":"rejected","command":
//     "context"|"finish"|"flush"|"reset"|"cancel","status":n,"message":"..."},
//     so a host waiting for FLUSHED or FINISHED knows it will not come.
//   exit status: 0 after 'Q' or the end of stdin, 2 when a frame was not valid.

bool read_exact(void *dst, size_t n) {
    char *p = static_cast<char *>(dst);
    while (n > 0) {
        const size_t got = std::fread(p, 1, n, stdin);
        if (got == 0) return false;
        p += got;
        n -= got;
    }
    return true;
}

int cmd_stream(const Options &opts) {
    Options o = opts;
    o.json = true; // stdout is a protocol here
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY); // JSON lines end in \n, not \r\n
#endif
    vocaret_model_info mi;
    vocaret_engine *engine = create_engine(o, mi);
    if (!engine) return 2;
    std::vector<const char *> vocab;
    for (const auto &v : o.vocab) vocab.push_back(v.c_str());
    vocaret_session_config sc;
    fill_session_config(o, sc, vocab, o.rate);
    vocaret_session *s = nullptr;
    vocaret_status st = vocaret_session_open(engine, &sc, &s);
    if (st != VOCARET_OK) {
        std::fprintf(stderr, "session_open: %s: %s\n", vocaret_status_string(st), vocaret_last_error_message());
        vocaret_engine_destroy(engine);
        return 2;
    }
    {
        char buf[512];
        std::snprintf(buf, sizeof(buf),
                      "{\"type\":\"ready\",\"backend\":\"%s\",\"model_type\":\"%s\",\"model_load_ms\":%u,\"rate\":%u}\n",
                      mi.family, mi.type, mi.load_ms, o.rate);
        std::fputs(buf, stdout);
        std::fflush(stdout);
    }

    std::atomic<bool> quit{false};
    std::atomic<bool> eof{false};  // stdin ended without 'Q'
    std::atomic<bool> bad_input{false};
    std::atomic<bool> live{false}; // audio arrived since the last reset
    std::mutex out_m;              // stdout: whole lines, from either thread
    // Resets come from the host ('R') and from the main loop (after FINISHED
    // or CANCELLED). `resets` counts them, which is the session's generation
    // (it starts at 0 and increments on each reset): the main loop only
    // resets when the event it saw belongs to the current generation, so it
    // never wipes a take the host has already started.
    std::mutex reset_m;
    uint32_t resets = 0;
    const auto rejected = [&](const char *command, vocaret_status status) {
        const std::string line = std::string("{\"type\":\"rejected\",\"command\":\"") + command +
                                 "\",\"status\":" + std::to_string(int(status)) + ",\"message\":\"" +
                                 json_escape(vocaret_last_error_message()) + "\"}\n";
        std::lock_guard<std::mutex> lk(out_m);
        std::fputs(line.c_str(), stdout);
        std::fflush(stdout);
    };
    std::thread reader([&] {
        std::vector<char> payload;
        std::vector<float> pcm;
        std::string ctx_text;
        std::vector<std::string> ctx_vocab;
        std::vector<const char *> ctx_ptrs;
        while (!quit) {
            unsigned char hdr[5];
            if (!read_exact(hdr, 5)) { // stdin closed: the input ended, or the host went away
                eof = true;
                break;
            }
            const uint32_t len = uint32_t(hdr[1]) | uint32_t(hdr[2]) << 8 | uint32_t(hdr[3]) << 16 | uint32_t(hdr[4]) << 24;
            if (len > (64u << 20)) { // garbage: the stream is out of step and cannot be read on
                std::fprintf(stderr, "stream: frame of %u bytes is not valid input; stopping\n", len);
                bad_input = true;
                eof = true; // a take in progress is still finished
                break;
            }
            payload.resize(len);
            if (len && !read_exact(payload.data(), len)) {
                eof = true;
                break;
            }
            switch (hdr[0]) {
            case 'A': {
                const size_t n = len / 2;
                pcm.resize(n);
                for (size_t i = 0; i < n; ++i) {
                    const int16_t v = int16_t(uint16_t(uint8_t(payload[2 * i])) | uint16_t(uint8_t(payload[2 * i + 1])) << 8);
                    pcm[i] = float(v) / 32768.0f;
                }
                // Wait rather than lose audio (bounded). OVERRUN: the input
                // buffer is full. INVALID_STATE: the previous take is still
                // being finished (its last FINAL is decoding); this audio
                // belongs to the next take, which starts when the main loop
                // has seen FINISHED and reset the session.
                vocaret_status ps = VOCARET_ERR_OVERRUN;
                int full = 0, finishing = 0;
                while (true) {
                    ps = vocaret_session_push_audio(s, pcm.data(), pcm.size());
                    const bool retry = (ps == VOCARET_ERR_OVERRUN && ++full < 400) ||
                                       (ps == VOCARET_ERR_INVALID_STATE && ++finishing < 6000);
                    if (!retry) break;
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                if (ps == VOCARET_OK)
                    live = true;
                else if (ps == VOCARET_ERR_OVERRUN)
                    std::fprintf(stderr, "stream: the input buffer stayed full for 2 s; dropped %zu samples\n", pcm.size());
                else
                    std::fprintf(stderr, "stream: push_audio: %s; dropped %zu samples\n", vocaret_status_string(ps),
                                 pcm.size());
                break;
            }
            case 'X': {
                const char *b = payload.data();
                const char *e = b + len;
                const char *nul = std::find(b, e, '\0');
                ctx_text.assign(b, nul);
                ctx_vocab.clear();
                for (const char *p = nul == e ? e : nul + 1; p < e;) {
                    const char *nl = std::find(p, e, '\n');
                    std::string term(p, nl);
                    while (!term.empty() && (term.back() == '\r' || term.back() == ' ')) term.pop_back();
                    if (!term.empty()) ctx_vocab.push_back(term);
                    p = nl == e ? e : nl + 1;
                }
                ctx_ptrs.clear();
                for (const auto &t : ctx_vocab) ctx_ptrs.push_back(t.c_str());
                vocaret_context c;
                vocaret_context_init(&c);
                c.preceding_text = ctx_text.empty() ? nullptr : ctx_text.c_str();
                c.vocabulary = ctx_ptrs.empty() ? nullptr : ctx_ptrs.data();
                c.vocabulary_count = static_cast<uint32_t>(ctx_ptrs.size());
                c.vocabulary_boost = o.boost;
                const vocaret_status cs = vocaret_session_set_context(s, &c);
                if (cs != VOCARET_OK) rejected("context", cs);
                break;
            }
            case 'F': {
                const vocaret_status fs = vocaret_session_finish(s);
                if (fs != VOCARET_OK) rejected("finish", fs);
                break;
            }
            case 'U': { // end the utterance now, keep listening
                const vocaret_status us = vocaret_session_flush(s);
                if (us != VOCARET_OK) rejected("flush", us);
                break;
            }
            case 'R': {
                std::lock_guard<std::mutex> lk(reset_m);
                const vocaret_status rs = vocaret_session_reset(s);
                if (rs == VOCARET_OK) {
                    ++resets;
                    live = false;
                } else {
                    rejected("reset", rs);
                }
                break;
            }
            case 'C': {
                const vocaret_status cs = vocaret_session_cancel(s);
                if (cs != VOCARET_OK) rejected("cancel", cs);
                break;
            }
            case 'Q': quit = true; break;
            default: break;
            }
        }
        quit = true;
    });

    const double t0 = now_ms();
    double last_level = 0;
    int last_state = -1;
    while (!quit) {
        vocaret_event *ev = nullptr;
        if (vocaret_session_poll(s, 15, &ev) == VOCARET_OK && ev) {
            {
                std::lock_guard<std::mutex> lk(out_m);
                print_event(o, "", ev, now_ms() - t0);
            }
            const int kind = ev->kind;
            const uint32_t generation = ev->generation;
            vocaret_event_free(ev);
            if (kind == VOCARET_EVENT_FINISHED || kind == VOCARET_EVENT_CANCELLED) {
                // Ready for the next take, unless the host has reset since
                // (then a new take may already be running). `live` first: the
                // reader sets it again once a push is accepted, which is
                // after the reset.
                std::lock_guard<std::mutex> lk(reset_m);
                if (generation == resets) {
                    live = false;
                    if (vocaret_session_reset(s) == VOCARET_OK) ++resets;
                }
            }
        }
        const double now = now_ms();
        if (now - last_level >= 33) {
            vocaret_level lv;
            std::memset(&lv, 0, sizeof(lv));
            lv.struct_size = sizeof(lv);
            if (vocaret_session_get_level(s, &lv) == VOCARET_OK && (live || lv.state != last_state)) {
                char buf[512];
                int n = std::snprintf(buf, sizeof(buf),
                                      "{\"type\":\"level\",\"state\":%d,\"rms\":%.3f,\"peak\":%.3f,\"speech_prob\":%.3f,"
                                      "\"audio_ms\":%llu,\"bands\":[",
                                      lv.state, lv.rms, lv.peak, lv.speech_prob,
                                      static_cast<unsigned long long>(lv.audio_ms));
                for (int b = 0; b < VOCARET_LEVEL_BANDS && n > 0 && n < int(sizeof(buf)) - 16; ++b)
                    n += std::snprintf(buf + n, sizeof(buf) - size_t(n), b ? ",%.3f" : "%.3f", lv.bands[b]);
                std::snprintf(buf + n, sizeof(buf) - size_t(n), "]}\n");
                {
                    std::lock_guard<std::mutex> lk(out_m);
                    std::fputs(buf, stdout);
                    std::fflush(stdout);
                }
                last_state = lv.state;
            }
            last_level = now;
        }
    }
    // Only the reader sets `quit` (on 'Q' or EOF), so it is already ending.
    reader.join();
    if (eof && live) {
        // The input ended in the middle of a take (frames piped from a file,
        // or a host that closed its end without 'F'): finish it, so the last
        // utterance still gets its FINAL. 'Q' quits without this.
        const vocaret_status fst = vocaret_session_finish(s);
        if (fst == VOCARET_OK || fst == VOCARET_ERR_INVALID_STATE) { // INVALID_STATE: already finishing
            double last_event = now_ms();
            bool done = false;
            while (!done && now_ms() - last_event < 15000) {
                vocaret_event *ev = nullptr;
                if (vocaret_session_poll(s, 100, &ev) != VOCARET_OK) break;
                if (!ev) continue;
                last_event = now_ms();
                print_event(o, "", ev, now_ms() - t0);
                done = ev->kind == VOCARET_EVENT_FINISHED || ev->kind == VOCARET_EVENT_CANCELLED;
                vocaret_event_free(ev);
            }
        }
    }
    vocaret_session_close(s);
    vocaret_engine_destroy(engine);
    return bad_input ? 2 : 0;
}

#ifdef _WIN32
// The C runtime hands main() its arguments in the ANSI code page, where a
// path with other characters (a user name with an umlaut, say) does not survive. Take
// the UTF-16 command line and convert it: the library, the WAV reader and
// --vocab-file all expect UTF-8.
std::vector<std::string> utf8_arguments() {
    std::vector<std::string> out;
    int n = 0;
    wchar_t **w = CommandLineToArgvW(GetCommandLineW(), &n);
    if (!w) return out;
    for (int i = 0; i < n; ++i) {
        const int len = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, nullptr, 0, nullptr, nullptr);
        std::string s(len > 1 ? static_cast<size_t>(len - 1) : 0, '\0');
        if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w[i], -1, &s[0], len - 1, nullptr, nullptr);
        out.push_back(std::move(s));
    }
    LocalFree(w);
    return out;
}

// Transcripts are UTF-8; a console in a legacy code page would garble every
// character outside ASCII. Switched for the run and put back on exit (the setting belongs to the
// console window, not to this process).
struct ConsoleUtf8 {
    UINT before = GetConsoleOutputCP();
    ConsoleUtf8() {
        if (before && before != CP_UTF8) SetConsoleOutputCP(CP_UTF8);
    }
    ~ConsoleUtf8() {
        if (before && before != CP_UTF8) SetConsoleOutputCP(before);
    }
};
#endif

} // namespace

int main(int argc, char **argv) {
#ifdef _WIN32
    ConsoleUtf8 console;
    std::vector<std::string> args8 = utf8_arguments();
    std::vector<char *> argv8;
    if (static_cast<int>(args8.size()) == argc) {
        for (auto &a : args8) argv8.push_back(&a[0]);
        argv8.push_back(nullptr);
        argv = argv8.data();
    }
#endif
    if (argc < 2) {
        std::fputs(kUsage, stderr);
        return 1;
    }
    std::string cmd = argv[1];
    if (cmd == "info") return cmd_info();
    if (cmd == "langid") return cmd_langid(argc, argv);
    if (cmd == "cleanup") return cmd_cleanup(argc, argv);
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        std::fputs(kUsage, stdout);
        return 0;
    }
    if (cmd != "transcribe" && cmd != "stream") {
        std::fprintf(stderr, "unknown command '%s'\n%s", cmd.c_str(), kUsage);
        return 1;
    }
    Options o;
    std::string err;
    if (!parse_args(argc, argv, o, err, cmd == "transcribe")) {
        std::fprintf(stderr, "%s\n%s", err.c_str(), kUsage);
        return 1;
    }
    return cmd == "stream" ? cmd_stream(o) : cmd_transcribe(o);
}
