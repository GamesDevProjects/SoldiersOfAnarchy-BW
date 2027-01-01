#include "dx7/dx7_pbr.h"

#include "common/bw_dx7_bridge_abi.h"
#include "common/bw_logger.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>

namespace bw::dx7 {

namespace {

std::string Trim(std::string s) {
    auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
    s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
    return s;
}

std::string ToLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool ParseBool(const std::string& v, bool fallback) {
    const std::string low = ToLower(Trim(v));
    if (low == "1" || low == "true" || low == "yes" || low == "on") return true;
    if (low == "0" || low == "false" || low == "no" || low == "off") return false;
    return fallback;
}

float ParseFloat(const std::string& v, float fallback) {
    std::string trimmed = Trim(v);
    if (trimmed.empty()) return fallback;
    if (trimmed.front() == '+') {
        trimmed.erase(trimmed.begin());
        if (trimmed.empty() || trimmed.front() == '+' || trimmed.front() == '-') {
            return fallback;
        }
    }
    float parsed = 0.0f;
    const char* const begin = trimmed.data();
    const char* const end = begin + trimmed.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end || !std::isfinite(parsed)) {
        return fallback;
    }
    return parsed;
}

bool SameFileTime(const FILETIME& a, const FILETIME& b) noexcept {
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

std::wstring BuildManifestPath(const std::wstring& baseDir) {
    if (baseDir.empty()) {
        return L"bw_assets\\pbr\\materials.ini";
    }
    std::wstring path = baseDir;
    if (path.back() != L'\\' && path.back() != L'/') {
        path.push_back(L'\\');
    }
    path += L"bw_assets\\pbr\\materials.ini";
    return path;
}

void FinalizeSpec(PbrMaterialSpec& spec, std::vector<PbrMaterialSpec>& out) {
    if (spec.id.empty() || spec.textureKey.empty() || spec.albedoKey.empty()) {
        return;
    }
    spec.normalStrength = std::clamp(spec.normalStrength, 0.0f, 3.0f);
    spec.roughScale = std::clamp(spec.roughScale, 0.05f, 3.0f);
    spec.metalScale = std::clamp(spec.metalScale, 0.0f, 3.0f);
    spec.aoStrength = std::clamp(spec.aoStrength, 0.0f, 2.0f);
    spec.emissiveIntensity = std::clamp(spec.emissiveIntensity, 0.0f, 8.0f);
    spec.windowDepth = std::clamp(spec.windowDepth, 0.2f, 6.0f);
    spec.windowRoomSize = std::clamp(spec.windowRoomSize, 1.0f, 10.0f);
    spec.windowGlassRough = std::clamp(spec.windowGlassRough, 0.04f, 0.50f);
    spec.windowNightGlow = std::clamp(spec.windowNightGlow, 0.0f, 2.0f);
    if (!spec.modelStem.empty()) {
        spec.modelTagHash = dx7_bridge::HashModelTagAscii(spec.modelStem.data(), spec.modelStem.size());
    } else {
        spec.modelTagHash = 0u;
    }
    out.push_back(std::move(spec));
}

} // namespace

std::vector<PbrMaterialSpec> ParsePbrManifestText(const std::string& text) {
    std::vector<PbrMaterialSpec> specs;
    std::istringstream iss(text);
    std::string line;
    bool firstLine = true;
    bool inMaterial = false;
    PbrMaterialSpec cur{};

    while (std::getline(iss, line)) {
        if (firstLine) {
            firstLine = false;
            if (line.size() >= 3u &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
        }

        const auto commentPos = line.find_first_of(";#");
        if (commentPos != std::string::npos) {
            line.erase(commentPos);
        }
        line = Trim(line);
        if (line.empty()) {
            continue;
        }

        if (line.front() == '[' && line.back() == ']') {
            if (inMaterial) {
                FinalizeSpec(cur, specs);
            }
            cur = PbrMaterialSpec{};
            inMaterial = false;

            const std::string sec = Trim(line.substr(1u, line.size() - 2u));
            const std::string secLow = ToLower(sec);
            constexpr const char* kPrefix = "material.";
            constexpr size_t kPrefixLen = 9u;
            if (secLow.size() > kPrefixLen && secLow.compare(0u, kPrefixLen, kPrefix) == 0) {
                cur.id = sec.substr(kPrefixLen);
                inMaterial = true;
            }
            continue;
        }

        if (!inMaterial) {
            continue;
        }

        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }

        const std::string key = ToLower(Trim(line.substr(0u, eq)));
        const std::string val = Trim(line.substr(eq + 1u));

        if (key == "texture") {
            std::string t = ToLower(val);
            std::replace(t.begin(), t.end(), '\\', '/');
            const auto slash = t.find_last_of('/');
            cur.textureKey = (slash != std::string::npos) ? t.substr(slash + 1u) : t;
        } else if (key == "model") {
            const std::string m = ToLower(val);
            cur.modelStem = (m.empty() || m == "*") ? std::string{} : m;
        } else if (key == "biome") {
            const std::string b = ToLower(val);
            cur.biome = (b.empty() || b == "*") ? std::string{} : b;
        } else if (key == "alphatest") {
            const std::string a = ToLower(val);
            if (a == "0" || a == "false" || a == "opaque") {
                cur.alphaTest = 0;
            } else if (a == "1" || a == "true" || a == "masked" || a == "cutout") {
                cur.alphaTest = 1;
            } else {
                cur.alphaTest = -1;
            }
        } else if (key == "albedo") {
            cur.albedoKey = val;
        } else if (key == "normal") {
            cur.normalKey = val;
        } else if (key == "orm") {
            cur.ormKey = val;
        } else if (key == "emissive") {
            cur.emissiveKey = val;
        } else if (key == "normalstrength") {
            cur.normalStrength = ParseFloat(val, cur.normalStrength);
        } else if (key == "flipnormaly") {
            cur.flipNormalY = ParseBool(val, cur.flipNormalY);
        } else if (key == "roughscale") {
            cur.roughScale = ParseFloat(val, cur.roughScale);
        } else if (key == "metalscale") {
            cur.metalScale = ParseFloat(val, cur.metalScale);
        } else if (key == "aostrength") {
            cur.aoStrength = ParseFloat(val, cur.aoStrength);
        } else if (key == "emissiveintensity") {
            cur.emissiveIntensity = ParseFloat(val, cur.emissiveIntensity);
        } else if (key == "alphacutout") {
            cur.alphaCutout = ParseBool(val, cur.alphaCutout);
        } else if (key == "windowparallax") {
            cur.windowParallax = ParseBool(val, cur.windowParallax);
        } else if (key == "windowdepth") {
            cur.windowDepth = ParseFloat(val, cur.windowDepth);
        } else if (key == "windowroomsize") {
            cur.windowRoomSize = ParseFloat(val, cur.windowRoomSize);
        } else if (key == "windowglassrough") {
            cur.windowGlassRough = ParseFloat(val, cur.windowGlassRough);
        } else if (key == "windownightglow") {
            cur.windowNightGlow = ParseFloat(val, cur.windowNightGlow);
        }
    }

    if (inMaterial) {
        FinalizeSpec(cur, specs);
    }
    return specs;
}

const PbrMaterialSpec* MatchPbrMaterialSpec(
    const std::vector<PbrMaterialSpec>& candidates,
    std::string_view biome,
    uint32_t modelTagHash,
    bool alphaTestActive
) noexcept {
    const PbrMaterialSpec* best = nullptr;
    int bestScore = -1;
    const int wantAlpha = alphaTestActive ? 1 : 0;

    for (const PbrMaterialSpec& spec : candidates) {
        if (spec.modelTagHash != 0u && spec.modelTagHash != modelTagHash) {
            continue;
        }
        if (!spec.biome.empty() && spec.biome != biome) {
            continue;
        }
        if (spec.alphaTest >= 0 && spec.alphaTest != wantAlpha) {
            continue;
        }

        int score = 0;
        if (!spec.biome.empty()) score += 4;
        if (spec.modelTagHash != 0u) score += 2;
        if (spec.alphaTest >= 0) score += 1;

        if (score > bestScore) {
            bestScore = score;
            best = &spec;
        }
    }
    return best;
}

void Dx7PbrRegistry::IndexSpecsLocked(std::vector<PbrMaterialSpec>&& specs) {
    byTexture_.clear();
    materialCount_ = specs.size();
    for (PbrMaterialSpec& s : specs) {
        std::string key = s.textureKey;
        byTexture_[std::move(key)].push_back(std::move(s));
    }
}

void Dx7PbrRegistry::EnsureManifestLoadedLocked(const std::wstring& baseDir, uint64_t nowTickMs) {
    if (cachedBaseDir_ != baseDir) {
        cachedBaseDir_ = baseDir;
        manifestPath_ = BuildManifestPath(baseDir);
        manifestLoadedOnce_ = false;
        hasLastWriteTime_ = false;
        lastWriteTime_ = {};
        lastFileSize_ = 0u;
        lastCheckTickMs_ = 0u;
        byTexture_.clear();
        materialCount_ = 0u;
    }

    if (manifestLoadedOnce_ &&
        nowTickMs >= lastCheckTickMs_ &&
        (nowTickMs - lastCheckTickMs_) < kPbrManifestHotReloadIntervalMs) {
        return;
    }
    lastCheckTickMs_ = nowTickMs;

    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    const bool exists = GetFileAttributesExW(manifestPath_.c_str(), GetFileExInfoStandard, &attrs) != 0 &&
                        (attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    if (!exists) {
        if (manifestLoadedOnce_ && materialCount_ > 0u) {
            byTexture_.clear();
            materialCount_ = 0u;
            hasLastWriteTime_ = false;
            lastWriteTime_ = {};
            lastFileSize_ = 0u;
            BW_LOG_INFO("PBR: manifest removed; cleared PBR material overrides.");
        }
        manifestLoadedOnce_ = true;
        return;
    }

    const uint64_t fileSize =
        (static_cast<uint64_t>(attrs.nFileSizeHigh) << 32u) | static_cast<uint64_t>(attrs.nFileSizeLow);
    if (manifestLoadedOnce_ &&
        hasLastWriteTime_ &&
        SameFileTime(attrs.ftLastWriteTime, lastWriteTime_) &&
        fileSize == lastFileSize_) {
        return;
    }

    std::ifstream ifs(manifestPath_.c_str(), std::ios::binary);
    if (!ifs.is_open()) {
        manifestLoadedOnce_ = true;
        return;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    std::vector<PbrMaterialSpec> parsed = ParsePbrManifestText(oss.str());
    IndexSpecsLocked(std::move(parsed));
    hasLastWriteTime_ = true;
    lastWriteTime_ = attrs.ftLastWriteTime;
    lastFileSize_ = fileSize;
    manifestLoadedOnce_ = true;

    BW_LOG_INFO("PBR: loaded %u material definitions from bw_assets/pbr/materials.ini.",
                static_cast<unsigned>(materialCount_));
}

bool Dx7PbrRegistry::ResolveForDraw(
    ID3D11Device* device,
    Dx7AssetManager& assetManager,
    const std::wstring& baseDir,
    std::string_view textureKey,
    std::string_view biome,
    uint32_t modelTagHash,
    bool alphaTestActive,
    ResolvedPbrMaterial& outMaterial
) {
    outMaterial = {};
    if (!device || textureKey.empty()) {
        return false;
    }

    PbrMaterialSpec matched{};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        EnsureManifestLoadedLocked(baseDir, GetTickCount64());
        if (byTexture_.empty()) {
            return false;
        }
        const auto it = byTexture_.find(std::string(textureKey));
        if (it == byTexture_.end()) {
            return false;
        }
        const PbrMaterialSpec* spec = MatchPbrMaterialSpec(it->second, biome, modelTagHash, alphaTestActive);
        if (!spec) {
            return false;
        }
        matched = *spec;
    }

    TextureLoadOptions albOpts{};
    albOpts.srgb = true;
    albOpts.generateMips = true;
    albOpts.preserveAlphaCoverage = matched.alphaCutout;
    albOpts.alphaCoverageRef = 0.45f;

    ID3D11ShaderResourceView* albedoSrv = assetManager.GetOrLoadTexture(device, baseDir, matched.albedoKey, albOpts);
    if (!albedoSrv) {
        return false;
    }

    ID3D11ShaderResourceView* normalSrv = nullptr;
    bool normalIsBc5 = false;
    if (!matched.normalKey.empty()) {
        TextureLoadOptions normOpts{};
        normOpts.srgb = false;
        normOpts.generateMips = true;
        normOpts.weightMipsByAlpha = false;
        normalSrv = assetManager.GetOrLoadTexture(device, baseDir, matched.normalKey, normOpts);
        if (normalSrv) {
            uint32_t nw = 0u, nh = 0u, nm = 0u;
            DXGI_FORMAT nfmt = DXGI_FORMAT_UNKNOWN;
            if (assetManager.TryGetTextureInfo(baseDir, matched.normalKey, normOpts, nw, nh, nm, nfmt)) {
                normalIsBc5 = (nfmt == DXGI_FORMAT_BC5_UNORM);
            }
        }
    }

    ID3D11ShaderResourceView* ormSrv = nullptr;
    if (!matched.ormKey.empty()) {
        TextureLoadOptions ormOpts{};
        ormOpts.srgb = false;
        ormOpts.generateMips = true;
        ormOpts.weightMipsByAlpha = false;
        ormSrv = assetManager.GetOrLoadTexture(device, baseDir, matched.ormKey, ormOpts);
    }

    ID3D11ShaderResourceView* emissiveSrv = nullptr;
    if (!matched.emissiveKey.empty()) {
        TextureLoadOptions emOpts{};
        emOpts.srgb = true;
        emOpts.generateMips = true;
        emissiveSrv = assetManager.GetOrLoadTexture(device, baseDir, matched.emissiveKey, emOpts);
    }

    outMaterial.albedoSrv = albedoSrv;
    outMaterial.normalSrv = normalSrv;
    outMaterial.ormSrv = ormSrv;
    outMaterial.emissiveSrv = emissiveSrv;
    outMaterial.normalIsBc5 = normalIsBc5;
    outMaterial.normalStrength = matched.normalStrength;
    outMaterial.flipNormalY = matched.flipNormalY;
    outMaterial.roughScale = matched.roughScale;
    outMaterial.metalScale = matched.metalScale;
    outMaterial.aoStrength = matched.aoStrength;
    outMaterial.emissiveIntensity = matched.emissiveIntensity;
    outMaterial.windowParallax = matched.windowParallax;
    outMaterial.windowDepth = matched.windowDepth;
    outMaterial.windowRoomSize = matched.windowRoomSize;
    outMaterial.windowGlassRough = matched.windowGlassRough;
    outMaterial.windowNightGlow = matched.windowNightGlow;
    return true;
}

void Dx7PbrRegistry::Reset() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    cachedBaseDir_.clear();
    manifestPath_.clear();
    manifestLoadedOnce_ = false;
    hasLastWriteTime_ = false;
    lastWriteTime_ = {};
    lastFileSize_ = 0u;
    lastCheckTickMs_ = 0u;
    materialCount_ = 0u;
    byTexture_.clear();
}

size_t Dx7PbrRegistry::GetMaterialCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return materialCount_;
}

} // namespace bw::dx7
