#include "common/bw_aob.h"
#include "common/bw_config.h"
#include "hook/bw_build_info.h"

#include <cstdio>
#include <vector>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define EXPECT(expr) Expect((expr), #expr, __LINE__)

void TestAoBScanner() {
    const auto pat = bw::ParseAoBPattern("55 8B EC ?? 68 ? ? ? ?");
    EXPECT(pat.has_value());
    EXPECT(pat->bytes.size() == 9);
    EXPECT(pat->mask[3] == 0);
    EXPECT(pat->mask[4] == 1 && pat->bytes[4] == 0x68);

    const std::vector<uint8_t> buf = {
        0x90, 0x90,
        0x55, 0x8B, 0xEC, 0xAA, 0x68, 0x11, 0x22, 0x33, 0x44,
        0xC3
    };
    const auto hit = bw::ScanUnique(buf.data(), buf.size(), "55 8B EC ?? 68 ?? ?? ?? ??");
    EXPECT(hit.has_value());
    EXPECT(*hit == reinterpret_cast<uintptr_t>(buf.data() + 2));

    // Duplicate match must fail ScanUnique.
    const std::vector<uint8_t> dup = {0x55, 0x8B, 0xEC, 0x55, 0x8B, 0xEC};
    EXPECT(!bw::ScanUnique(dup.data(), dup.size(), "55 8B EC").has_value());
    EXPECT(!bw::ParseAoBPattern("ZZ 00").has_value());
}

void TestConfigParser() {
    const char* sample =
        "; comment\n"
        "[General]\n"
        "Enabled = true\n"
        "LogVerbose = 1\n"
        "[Display]\n"
        "BorderlessWindow = off\n"
        "KeepFocus = yes\n"
        "WidescreenHud = 0\n"
        "[QoL]\n"
        "SkipIntro = false\n"
        "ActivePause = on\n"
        "FixMissingSounds = 1\n";

    const bw::Config cfg = bw::ParseConfigText(sample);
    EXPECT(cfg.enabled == true);
    EXPECT(cfg.logVerbose == true);
    EXPECT(cfg.borderlessWindow == false);
    EXPECT(cfg.keepFocus == true);
    EXPECT(cfg.widescreenHud == false);
    EXPECT(cfg.skipIntro == false);
    EXPECT(cfg.activePause == true);
    EXPECT(cfg.fixMissingSounds == true);
}

void TestBuildClassifier() {
    EXPECT(bw::ClassifyBuild(0x0035CEBCu, false) == bw::GameBuild::Retail_112178_RU);
    EXPECT(bw::ClassifyBuild(0x0035CEFCu, true) == bw::GameBuild::Retail_112178_EN);
    EXPECT(bw::ClassifyBuild(0x0035CEBCu, true) == bw::GameBuild::Unknown);
    EXPECT(bw::ClassifyBuild(0x00123456u, false) == bw::GameBuild::Unknown);
}

} // namespace

int main() {
    TestAoBScanner();
    TestConfigParser();
    TestBuildClassifier();

    if (g_failures > 0) {
        std::fprintf(stderr, "%d test(s) failed.\n", g_failures);
        return 1;
    }
    std::printf("All bw_common tests passed.\n");
    return 0;
}
