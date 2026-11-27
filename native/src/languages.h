#pragma once

#include <string>
#include <vector>

namespace parlance {

// Whisper's language codes, in whisper's id order (independent of whether
// the whisper backend is compiled in).
const std::vector<std::string> &whisper_language_codes();
bool is_known_language(const std::string &code);

// Parses "en, de" -> {"en","de"} (lower-cased, de-duplicated, order kept).
// Throws INVALID_CONFIG on unknown codes. NULL/"" -> {"en"}.
std::vector<std::string> parse_language_list(const char *list);

} // namespace parlance
