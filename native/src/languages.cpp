#include "languages.h"

#include "common.h"

#include <algorithm>

namespace parlance {

const std::vector<std::string> &whisper_language_codes() {
    static const std::vector<std::string> codes = {
        "en", "zh", "de", "es", "ru", "ko", "fr", "ja", "pt", "tr", "pl", "ca", "nl", "ar", "sv", "it", "id",
        "hi", "fi", "vi", "he", "uk", "el", "ms", "cs", "ro", "da", "hu", "ta", "no", "th", "ur", "hr", "bg",
        "lt", "la", "mi", "ml", "cy", "sk", "te", "fa", "lv", "bn", "sr", "az", "sl", "kn", "et", "mk", "br",
        "eu", "is", "hy", "ne", "mn", "bs", "kk", "sq", "sw", "gl", "mr", "pa", "si", "km", "sn", "yo", "so",
        "af", "oc", "ka", "be", "tg", "sd", "gu", "am", "yi", "lo", "uz", "fo", "ht", "ps", "tk", "nn", "mt",
        "sa", "lb", "my", "bo", "tl", "mg", "as", "tt", "haw", "ln", "ha", "ba", "jw", "su", "yue"};
    return codes;
}

bool is_known_language(const std::string &code) {
    const auto &c = whisper_language_codes();
    return std::find(c.begin(), c.end(), code) != c.end();
}

std::vector<std::string> parse_language_list(const char *list) {
    std::vector<std::string> out;
    std::string s = list ? std::string(list) : std::string();
    if (!utf8_valid(s)) fail(PARLANCE_ERR_INVALID_ARGUMENT, "languages is not valid UTF-8");
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = s.find(',', i);
        if (j == std::string::npos) j = s.size();
        std::string code = trim_ws(s.substr(i, j - i));
        for (auto &ch : code) ch = static_cast<char>((ch >= 'A' && ch <= 'Z') ? ch + 32 : ch);
        if (!code.empty()) {
            if (!is_known_language(code)) fail(PARLANCE_ERR_INVALID_CONFIG, "unknown language code '" + code + "'");
            if (std::find(out.begin(), out.end(), code) == out.end()) out.push_back(code);
        }
        i = j + 1;
    }
    if (out.empty()) out.push_back("en");
    return out;
}

} // namespace parlance
