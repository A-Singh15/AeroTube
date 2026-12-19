#include "app/StreamQuality.h"

#include "core/I18n.h"
#include "core/Utf.h"

namespace st::app::streamquality {

namespace {

bool startsWith(std::string_view s, std::string_view prefix) { return s.substr(0, prefix.size()) == prefix; }

} // namespace

std::wstring codecName(std::string_view codec) {
    if (codec.empty()) return {};
    if (codec == "opus") return L"OPUS";
    if (codec == "mp3" || codec == "mpeg" || startsWith(codec, "mp4a.6b") || startsWith(codec, "mp4a.69")) return L"MP3";
    if (startsWith(codec, "mp4a")) return L"AAC";
    if (codec == "vorbis") return L"VORBIS";
    return toUpperData(toWide(codec));
}

std::wstring badgeLabel(const Stream& s) {
    const std::wstring codec = codecName(s.codec);
    if (codec.empty()) return {};
    return s.bitrateKbps <= 0 ? codec : codec + L" · " + std::to_wstring(s.bitrateKbps) + L" kbps";
}

std::wstring sourceName(std::string_view source) {
    if (source == "youtube") return L"YouTube";
    if (source == "soundcloud") return L"SoundCloud";
    if (source == "cache") return L"Cache";
    if (startsWith(source, "piped ") || startsWith(source, "invidious ")) {
        const auto host = source.substr(source.find(' ') + 1);
        return i18n::format(L"Backup source · {}", {toWide(host)});
    }
    return toWide(source);
}

std::wstring shortfall(const Stream& s, AudioQuality chosen, Session session) {
    if (chosen == AudioQuality::Normal) return {};
    if (s.source == "soundcloud") return L"Couldn't play on YouTube: playing from SoundCloud in lower quality";
    if (s.bitrateKbps > 0 && s.bitrateKbps < kFullBitrateKbps) return L"This song has no higher quality";
    if (chosen != AudioQuality::Max || isPremium(s)) return {};
    // Maksimum without YouTube Premium's stream: say why.
    if (session == Session::None) return L"Sign in to YouTube Music for Max (Settings › Connections)";
    if (session == Session::Refused) return L"YouTube Music didn't accept the session: sign in again";
    if (s.source != "youtube" && s.source != "cache") return L"Playing from the backup source: no Max quality";
    if (session == Session::NoPremium) return L"This account doesn't seem to have YouTube Premium";
    return L"This song has no Max version";
}

std::wstring describe(const Stream& s) {
    std::wstring codec = codecName(s.codec);
    if (codec == L"OPUS") codec = L"Opus";
    if (codec == L"VORBIS") codec = L"Vorbis";
    std::wstring text = s.bitrateKbps > 0 ? codec + L" " + std::to_wstring(s.bitrateKbps) + L" kbps" : codec;
    if (isPremium(s)) text = levelName(AudioQuality::Max) + L" · " + text;
    if (!s.source.empty()) text += L" · " + sourceName(s.source);
    return text;
}

std::wstring tooltip(const Stream& s, AudioQuality chosen, Session session) {
    std::wstring text = describe(s);
    if (const std::wstring why = shortfall(s, chosen, session); !why.empty()) text += L" · " + why;
    return text;
}

std::wstring levelName(AudioQuality q) {
    switch (q) {
    case AudioQuality::Max: return L"Max";
    case AudioQuality::High: return L"High";
    case AudioQuality::Normal: break;
    }
    return L"Data saver";
}

std::wstring levelHint(AudioQuality q) {
    switch (q) {
    case AudioQuality::Max: return L"AAC / Opus 256";
    case AudioQuality::High: return L"Opus 160 / AAC 128";
    case AudioQuality::Normal: break;
    }
    return L"AAC ≤ 128";
}

std::wstring tierTag(const Stream& s, AudioQuality chosen) {
    if (isPremium(s)) return L"MAX";
    return chosen == AudioQuality::Normal ? L"SAVER" : L"HIGH";
}

} // namespace st::app::streamquality
