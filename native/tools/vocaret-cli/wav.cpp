#include "wav.h"

#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace {

std::FILE *open_utf8(const std::string &path) {
#if defined(_WIN32)
    int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (n <= 0) return nullptr;
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &w[0], n);
    return _wfopen(w.c_str(), L"rb");
#else
    return std::fopen(path.c_str(), "rb");
#endif
}

uint32_t u32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
uint16_t u16(const unsigned char *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

} // namespace

bool read_wav(const std::string &path, WavData &out, std::string &error) {
    std::FILE *f = open_utf8(path);
    if (!f) {
        error = "cannot open '" + path + "'";
        return false;
    }
    std::vector<unsigned char> buf;
    unsigned char tmp[65536];
    size_t n;
    while ((n = std::fread(tmp, 1, sizeof(tmp), f)) > 0) buf.insert(buf.end(), tmp, tmp + n);
    std::fclose(f);
    if (buf.size() < 12 || std::memcmp(buf.data(), "RIFF", 4) != 0 || std::memcmp(buf.data() + 8, "WAVE", 4) != 0) {
        error = "'" + path + "' is not a RIFF/WAVE file";
        return false;
    }
    int format = 0, channels = 0, rate = 0, bits = 0;
    const unsigned char *data = nullptr;
    size_t data_len = 0;
    size_t pos = 12;
    while (pos + 8 <= buf.size()) {
        const unsigned char *h = buf.data() + pos;
        const uint32_t len = u32(h + 4);
        const size_t body = pos + 8;
        const size_t avail = buf.size() - body;
        if (std::memcmp(h, "fmt ", 4) == 0 && len >= 16 && avail >= 16) {
            format = u16(buf.data() + body);
            channels = u16(buf.data() + body + 2);
            rate = static_cast<int>(u32(buf.data() + body + 4));
            bits = u16(buf.data() + body + 14);
            if (format == 0xFFFE && len >= 26 && avail >= 26) format = u16(buf.data() + body + 24);
        } else if (std::memcmp(h, "data", 4) == 0) {
            data = buf.data() + body;
            // A writer that streamed the file (ffmpeg to a pipe) could not go
            // back to fill in the length and leaves 0 or 0xFFFFFFFF: the data
            // then runs to the end of the file.
            data_len = (len == 0 || len > avail) ? avail : len;
            if (len == 0) break;
        }
        pos = body + size_t(len) + (len & 1);
    }
    if (!data || channels <= 0 || rate <= 0) {
        error = "'" + path + "' has no usable fmt/data chunk";
        return false;
    }
    const int bytes = bits / 8;
    if (!((format == 1 && (bits == 16 || bits == 24 || bits == 32)) || (format == 3 && bits == 32))) {
        error = "'" + path + "': unsupported WAV encoding (format " + std::to_string(format) + ", " +
                std::to_string(bits) + " bit)";
        return false;
    }
    const size_t frames = data_len / (size_t(bytes) * channels);
    out.sample_rate = rate;
    out.channels = channels;
    out.mono.resize(frames);
    for (size_t i = 0; i < frames; ++i) {
        double acc = 0;
        for (int c = 0; c < channels; ++c) {
            const unsigned char *p = data + (i * channels + c) * bytes;
            float v;
            if (format == 3) {
                std::memcpy(&v, p, 4);
                if (!(v == v) || v > 1e30f || v < -1e30f) v = 0.0f; // NaN / Inf
            } else if (bits == 16) {
                v = float(int16_t(u16(p))) / 32768.0f;
            } else if (bits == 24) {
                // Assembled unsigned: shifting a set bit into the sign is undefined.
                const uint32_t u = (uint32_t(p[0]) << 8) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 24);
                v = float(int32_t(u) >> 8) / 8388608.0f;
            } else {
                v = float(int32_t(u32(p))) / 2147483648.0f;
            }
            acc += v;
        }
        out.mono[i] = float(acc / channels);
    }
    return true;
}
