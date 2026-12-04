#include "app/AccessTier.h"

#include "../TestEnv.h"

#include <cstdio>

namespace tier = st::app::tier;

static int g_failures = 0;
static void check(bool cond, const char* msg) {
    if (cond) return;
    std::printf("  FAIL: %s\n", msg);
    ++g_failures;
}

int main() {
    st::testenv::utf8Console();

    // Demo Free: no accounts connected -> capped to Normal quality.
    const auto demo = tier::evaluate(false, false, false, false, false);
    check(!demo.unlocked(), "no accounts stays Demo Free");
    check(demo.badgeLabel() == L"DEMO FREE", "Demo Free badge label");
    check(demo.accountSummary().empty(), "Demo Free has empty account summary");
    check(tier::effectiveQualityFor(demo.unlocked(), st::AudioQuality::High) == st::AudioQuality::Normal,
          "Demo Free caps High audio to Normal");
    check(tier::effectiveQualityFor(demo.unlocked(), st::AudioQuality::Max) == st::AudioQuality::Normal,
          "Demo Free caps Max audio to Normal");
    check(tier::effectiveQualityFor(demo.unlocked(), st::AudioQuality::Normal) == st::AudioQuality::Normal,
          "Demo Free allows Normal audio");

    // Any account unlock: Spotify, YouTube Music, SoundCloud, Last.fm, or ListenBrainz unlocks full Pro access.
    for (const auto& [s, name] : {
             std::pair{tier::evaluate(true, false, false, false, false), L"Spotify"},
             std::pair{tier::evaluate(false, true, false, false, false), L"YouTube Music"},
             std::pair{tier::evaluate(false, false, true, false, false), L"SoundCloud"},
             std::pair{tier::evaluate(false, false, false, true, false), L"Last.fm"},
             std::pair{tier::evaluate(false, false, false, false, true), L"ListenBrainz"},
         }) {
        check(s.unlocked(), "single account unlocks Pro");
        check(s.badgeLabel() == L"PRO UNLOCKED", "Pro badge label");
        check(s.accountSummary() == name, "account summary matches single account");
        check(tier::effectiveQualityFor(s.unlocked(), st::AudioQuality::High) == st::AudioQuality::High,
              "Pro allows High audio");
        check(tier::effectiveQualityFor(s.unlocked(), st::AudioQuality::Max) == st::AudioQuality::Max,
              "Pro allows Max audio");
    }

    // Multiple connected accounts combine cleanly.
    const auto multi = tier::evaluate(true, true, true, false, true);
    check(multi.unlocked(), "multiple accounts unlocked");
    check(multi.accountSummary() == L"Spotify + YouTube Music + SoundCloud + ListenBrainz", "multi-account summary");

    std::printf("\n%s (%d failure(s))\n", g_failures == 0 ? "ALL OK" : "FAILED", g_failures);
    return g_failures == 0 ? 0 : 1;
}
