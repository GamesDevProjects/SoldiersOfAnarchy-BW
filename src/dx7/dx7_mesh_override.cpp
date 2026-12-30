#include "dx7/dx7_mesh_override.h"

#include "common/bw_dx7_bridge_abi.h"
#include "common/bw_logger.h"
#include "dx7/dx7_state.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <sstream>

namespace bw::dx7 {

namespace {

// cos(2.0 degrees) for upright snap threshold in ComputeFallRotationFromVertices.
constexpr float kUprightCosThreshold = 0.999390827f;
constexpr float kTwoPiF = 6.28318530717958647692f;

uint32_t AvalancheHash32(uint32_t x) noexcept {
    x ^= x >> 16u;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13u;
    x *= 0xC2B2AE35u;
    x ^= x >> 16u;
    return x;
}

int32_t QuantizeVariationCoordMeters(float meters) noexcept {
    if (!std::isfinite(meters)) {
        return 0;
    }
    const double scaled = static_cast<double>(meters) / static_cast<double>(kMeshOverrideVariationGridM);
    const double clamped = std::clamp(
        scaled,
        static_cast<double>(std::numeric_limits<int32_t>::min() / 2),
        static_cast<double>(std::numeric_limits<int32_t>::max() / 2)
    );
    return static_cast<int32_t>(std::llround(clamped));
}

float HashToUnitFloat(uint32_t h) noexcept {
    // Top 24 bits produce an exact IEEE-754 float strictly in [0.0f, 1.0f).
    return static_cast<float>(h >> 8u) * (1.0f / 16777216.0f);
}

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

std::string NormalizeTextureBasename(std::string_view raw) {
    std::string t = ToLower(Trim(std::string(raw)));
    if (t.empty() || t == "*") {
        return {};
    }
    std::replace(t.begin(), t.end(), '\\', '/');
    const auto slash = t.find_last_of('/');
    if (slash != std::string::npos) {
        t = t.substr(slash + 1u);
    }
    if (t.empty() || t == "*") {
        return {};
    }
    return t;
}

bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0u; i < a.size(); ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        if (std::tolower(ca) != std::tolower(cb)) {
            return false;
        }
    }
    return true;
}

bool ParseBool(const std::string& v, bool fallback) {
    const std::string low = ToLower(Trim(v));
    if (low == "1" || low == "true" || low == "yes" || low == "on") return true;
    if (low == "0" || low == "false" || low == "no" || low == "off") return false;
    return fallback;
}

bool TryParseFloat(const std::string& v, float& outVal) {
    std::string trimmed = Trim(v);
    if (trimmed.empty()) {
        return false;
    }
    if (trimmed.front() == '+') {
        trimmed.erase(trimmed.begin());
        if (trimmed.empty() || trimmed.front() == '+' || trimmed.front() == '-') {
            return false;
        }
    }
    float parsed = 0.0f;
    const char* const begin = trimmed.data();
    const char* const end = begin + trimmed.size();
    const auto [ptr, ec] = std::from_chars(begin, end, parsed);
    if (ec != std::errc{} || ptr != end || !std::isfinite(parsed)) {
        return false;
    }
    outVal = parsed;
    return true;
}

float ParseFloat(const std::string& v, float fallback) {
    float parsed = fallback;
    return TryParseFloat(v, parsed) ? parsed : fallback;
}

bool SameFileTime(const FILETIME& a, const FILETIME& b) noexcept {
    return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

std::wstring BuildOverrideManifestPath(const std::wstring& baseDir) {
    if (baseDir.empty()) {
        return L"bw_assets\\models\\overrides.ini";
    }
    std::wstring path = baseDir;
    if (path.back() != L'\\' && path.back() != L'/') {
        path.push_back(L'\\');
    }
    path += L"bw_assets\\models\\overrides.ini";
    return path;
}

void FinalizeOverrideSpec(
    MeshOverrideSpec& spec,
    bool invalidAction,
    bool invalidMeshPath,
    bool hasScaleX,
    bool hasScaleY,
    bool hasScaleZ,
    std::vector<MeshOverrideSpec>& out
) {
    if (invalidAction || spec.id.empty() || spec.modelStem.empty()) {
        return;
    }
    spec.modelTagHash = dx7_bridge::HashModelTagAscii(spec.modelStem.data(), spec.modelStem.size());
    if (spec.modelTagHash == 0u) {
        return;
    }
    if (spec.action == MeshOverrideAction::Replace) {
        if (invalidMeshPath || spec.meshKey.empty()) {
            return;
        }
    }

    spec.baseZCm = std::isfinite(spec.baseZCm) ? spec.baseZCm : 0.0f;
    spec.scale = std::clamp(std::isfinite(spec.scale) ? spec.scale : 1.0f, 0.05f, 10.0f);
    spec.scaleX = hasScaleX
        ? std::clamp(std::isfinite(spec.scaleX) ? spec.scaleX : spec.scale, 0.05f, 10.0f)
        : spec.scale;
    spec.scaleY = hasScaleY
        ? std::clamp(std::isfinite(spec.scaleY) ? spec.scaleY : spec.scale, 0.05f, 10.0f)
        : spec.scale;
    spec.scaleZ = hasScaleZ
        ? std::clamp(std::isfinite(spec.scaleZ) ? spec.scaleZ : spec.scale, 0.05f, 10.0f)
        : spec.scale;
    spec.randomScale = std::clamp(
        std::isfinite(spec.randomScale) ? spec.randomScale : 0.0f,
        0.0f,
        kMeshOverrideMaxRandomScale
    );
    if (spec.variantMeshKeys.size() > kMeshOverrideMaxExtraVariants) {
        spec.variantMeshKeys.resize(kMeshOverrideMaxExtraVariants);
    }
    spec.swayAmplitude = std::clamp(std::isfinite(spec.swayAmplitude) ? spec.swayAmplitude : 0.05f, 0.0f, 0.50f);
    spec.leafFlutter = std::clamp(std::isfinite(spec.leafFlutter) ? spec.leafFlutter : 0.015f, 0.0f, 0.15f);
    spec.snowAmount = std::clamp(std::isfinite(spec.snowAmount) ? spec.snowAmount : 0.0f, 0.0f, 1.0f);

    for (MeshOverrideSubmeshMaterial& m : spec.materials) {
        m.normalStrength = std::clamp(std::isfinite(m.normalStrength) ? m.normalStrength : 1.0f, 0.0f, 3.0f);
        m.roughScale = std::clamp(std::isfinite(m.roughScale) ? m.roughScale : 1.0f, 0.05f, 3.0f);
        m.metalScale = std::clamp(std::isfinite(m.metalScale) ? m.metalScale : 1.0f, 0.0f, 3.0f);
        m.aoStrength = std::clamp(std::isfinite(m.aoStrength) ? m.aoStrength : 1.0f, 0.0f, 2.0f);
        m.sssStrength = std::clamp(std::isfinite(m.sssStrength) ? m.sssStrength : 0.35f, 0.0f, 2.0f);
    }

    out.push_back(std::move(spec));
}

} // namespace

bool ValidateOverrideLogicalPath(std::string_view logicalPath, std::string& outNormalized) {
    outNormalized.clear();
    if (logicalPath.empty()) {
        return false;
    }

    const char first = logicalPath.front();
    const char last = logicalPath.back();
    if (first == '/' || first == '\\' || last == '/' || last == '\\') {
        return false;
    }

    outNormalized.reserve(logicalPath.size());
    size_t segStart = 0u;

    auto validateSegment = [](std::string_view seg) noexcept -> bool {
        if (seg.empty()) {
            return false;
        }
        if (seg == "." || seg == "..") {
            return false;
        }
        if (seg.back() == '.' || seg.back() == ' ') {
            return false;
        }
        return true;
    };

    for (size_t i = 0u; i <= logicalPath.size(); ++i) {
        const bool atEnd = (i == logicalPath.size());
        const char ch = atEnd ? '/' : logicalPath[i];

        if (!atEnd) {
            const unsigned char uch = static_cast<unsigned char>(ch);
            if (uch < 0x20u || ch == ':' || ch == '?' || ch == '*' ||
                ch == '"' || ch == '<' || ch == '>' || ch == '|') {
                outNormalized.clear();
                return false;
            }
        }

        if (atEnd || ch == '/' || ch == '\\') {
            const std::string_view seg = logicalPath.substr(segStart, i - segStart);
            if (!validateSegment(seg)) {
                outNormalized.clear();
                return false;
            }
            if (!outNormalized.empty()) {
                outNormalized.push_back('/');
            }
            outNormalized.append(seg.data(), seg.size());
            segStart = i + 1u;
        }
    }

    return !outNormalized.empty();
}

std::vector<MeshOverrideSpec> ParseMeshOverrideManifestText(const std::string& text) {
    std::vector<MeshOverrideSpec> specs;
    std::istringstream iss(text);
    std::string line;
    bool firstLine = true;
    bool inOverride = false;
    bool invalidAction = false;
    bool invalidMeshPath = false;
    bool hasScaleX = false;
    bool hasScaleY = false;
    bool hasScaleZ = false;
    MeshOverrideSpec cur{};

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
            if (inOverride) {
                FinalizeOverrideSpec(cur, invalidAction, invalidMeshPath, hasScaleX, hasScaleY, hasScaleZ, specs);
            }
            cur = MeshOverrideSpec{};
            inOverride = false;
            invalidAction = false;
            invalidMeshPath = false;
            hasScaleX = false;
            hasScaleY = false;
            hasScaleZ = false;

            const std::string sec = Trim(line.substr(1u, line.size() - 2u));
            const std::string secLow = ToLower(sec);
            constexpr const char* kPrefix = "override.";
            constexpr size_t kPrefixLen = 9u;
            if (secLow.size() > kPrefixLen && secLow.compare(0u, kPrefixLen, kPrefix) == 0) {
                cur.id = sec.substr(kPrefixLen);
                inOverride = true;
            }
            continue;
        }

        if (!inOverride) {
            continue;
        }

        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }

        const std::string key = ToLower(Trim(line.substr(0u, eq)));
        const std::string val = Trim(line.substr(eq + 1u));

        if (key == "model") {
            const std::string m = ToLower(val);
            cur.modelStem = (m.empty() || m == "*") ? std::string{} : m;
        } else if (key == "texture") {
            cur.textureKey = NormalizeTextureBasename(val);
        } else if (key == "biome") {
            const std::string b = ToLower(val);
            cur.biome = (b.empty() || b == "*") ? std::string{} : b;
        } else if (key == "action") {
            const std::string a = ToLower(val);
            if (a == "replace") {
                cur.action = MeshOverrideAction::Replace;
                invalidAction = false;
            } else if (a == "hide") {
                cur.action = MeshOverrideAction::Hide;
                invalidAction = false;
            } else {
                invalidAction = true;
            }
        } else if (key == "mesh") {
            std::string normalized;
            if (ValidateOverrideLogicalPath(val, normalized)) {
                cur.meshKey = std::move(normalized);
                invalidMeshPath = false;
            } else {
                cur.meshKey.clear();
                invalidMeshPath = true;
            }
        } else if (key == "meshvariants") {
            cur.variantMeshKeys.clear();
            size_t pos = 0u;
            while (pos <= val.size() && cur.variantMeshKeys.size() < kMeshOverrideMaxExtraVariants) {
                const size_t comma = val.find(',', pos);
                const size_t len = (comma == std::string::npos) ? (val.size() - pos) : (comma - pos);
                const std::string item = Trim(val.substr(pos, len));
                if (!item.empty()) {
                    std::string normalized;
                    if (ValidateOverrideLogicalPath(item, normalized)) {
                        cur.variantMeshKeys.push_back(std::move(normalized));
                    }
                }
                if (comma == std::string::npos) {
                    break;
                }
                pos = comma + 1u;
            }
        } else if (key == "upaxis") {
            const std::string u = ToLower(val);
            if (u == "soa_z") {
                cur.upAxis = GlbUpAxis::SoaZ;
            } else if (u == "gltf_y") {
                cur.upAxis = GlbUpAxis::GltfY;
            }
        } else if (key == "basezmode") {
            const std::string m = ToLower(val);
            if (m == "auto_min_z") {
                cur.baseZMode = MeshBaseZMode::AutoMinZ;
            } else if (m == "origin") {
                cur.baseZMode = MeshBaseZMode::Origin;
            } else if (m == "fixed") {
                cur.baseZMode = MeshBaseZMode::Fixed;
            }
        } else if (key == "basezcm") {
            cur.baseZCm = ParseFloat(val, cur.baseZCm);
        } else if (key == "scale") {
            cur.scale = ParseFloat(val, cur.scale);
        } else if (key == "scalex") {
            float parsed = cur.scaleX;
            if (TryParseFloat(val, parsed)) {
                cur.scaleX = parsed;
                hasScaleX = true;
            }
        } else if (key == "scaley") {
            float parsed = cur.scaleY;
            if (TryParseFloat(val, parsed)) {
                cur.scaleY = parsed;
                hasScaleY = true;
            }
        } else if (key == "scalez") {
            float parsed = cur.scaleZ;
            if (TryParseFloat(val, parsed)) {
                cur.scaleZ = parsed;
                hasScaleZ = true;
            }
        } else if (key == "randomyaw") {
            cur.randomYaw = ParseBool(val, cur.randomYaw);
        } else if (key == "randomscale") {
            cur.randomScale = ParseFloat(val, cur.randomScale);
        } else if (key == "dedup") {
            cur.dedup = ParseBool(val, cur.dedup);
        } else if (key == "fallfromvertices") {
            cur.fallFromVertices = ParseBool(val, cur.fallFromVertices);
        } else if (key == "swayamplitude") {
            cur.swayAmplitude = ParseFloat(val, cur.swayAmplitude);
        } else if (key == "leafflutter") {
            cur.leafFlutter = ParseFloat(val, cur.leafFlutter);
        } else if (key == "bushbend") {
            cur.bushBend = ParseBool(val, cur.bushBend);
        } else if (key == "snowamount") {
            cur.snowAmount = ParseFloat(val, cur.snowAmount);
        } else if (key.size() > 10u && key.compare(0u, 8u, "material") == 0 &&
                   key[8] >= '0' && key[8] < static_cast<char>('0' + kGlbMaxMaterials) &&
                   key[9] == '.') {
            const size_t matSlot = static_cast<size_t>(key[8] - '0');
            const std::string_view subKey = std::string_view(key).substr(10u);
            MeshOverrideSubmeshMaterial& mat = cur.materials[matSlot];

            if (subKey == "albedo") {
                std::string norm;
                if (ValidateOverrideLogicalPath(val, norm)) {
                    mat.albedoKey = std::move(norm);
                } else {
                    mat.albedoKey.clear();
                }
            } else if (subKey == "normal") {
                std::string norm;
                if (ValidateOverrideLogicalPath(val, norm)) {
                    mat.normalKey = std::move(norm);
                } else {
                    mat.normalKey.clear();
                }
            } else if (subKey == "orm") {
                std::string norm;
                if (ValidateOverrideLogicalPath(val, norm)) {
                    mat.ormKey = std::move(norm);
                } else {
                    mat.ormKey.clear();
                }
            } else if (subKey == "foliage") {
                mat.foliage = ParseBool(val, mat.foliage);
            } else if (subKey == "alphacutout") {
                mat.alphaCutout = ParseBool(val, mat.alphaCutout);
            } else if (subKey == "normalstrength") {
                mat.normalStrength = ParseFloat(val, mat.normalStrength);
            } else if (subKey == "roughscale") {
                mat.roughScale = ParseFloat(val, mat.roughScale);
            } else if (subKey == "metalscale") {
                mat.metalScale = ParseFloat(val, mat.metalScale);
            } else if (subKey == "aostrength") {
                mat.aoStrength = ParseFloat(val, mat.aoStrength);
            } else if (subKey == "sssstrength") {
                mat.sssStrength = ParseFloat(val, mat.sssStrength);
            }
        }
    }

    if (inOverride) {
        FinalizeOverrideSpec(cur, invalidAction, invalidMeshPath, hasScaleX, hasScaleY, hasScaleZ, specs);
    }
    return specs;
}

const MeshOverrideSpec* MatchMeshOverrideSpec(
    const std::vector<MeshOverrideSpec>& candidates,
    std::string_view textureKey,
    std::string_view biome,
    uint32_t modelTagHash
) noexcept {
    // Strip path prefix if caller passed a VFS-style path instead of bare filename.
    std::string_view texBase = textureKey;
    const size_t slashPos = texBase.find_last_of("/\\");
    if (slashPos != std::string_view::npos) {
        texBase.remove_prefix(slashPos + 1u);
    }

    const MeshOverrideSpec* best = nullptr;
    int bestScore = -1;

    for (const MeshOverrideSpec& spec : candidates) {
        if (spec.modelTagHash == 0u) {
            continue;
        }
        if (modelTagHash != 0u && spec.modelTagHash != modelTagHash) {
            continue;
        }
        if (!spec.textureKey.empty() && !EqualsIgnoreCaseAscii(spec.textureKey, texBase)) {
            continue;
        }
        if (!spec.biome.empty() && !EqualsIgnoreCaseAscii(spec.biome, biome)) {
            continue;
        }

        int score = 0;
        if (!spec.textureKey.empty()) score += 8;
        if (!spec.biome.empty()) score += 4;

        if (score > bestScore) {
            bestScore = score;
            best = &spec;
        }
    }
    return best;
}

InstanceVariation ComputeInstanceVariation(
    const MeshOverrideSpec& spec,
    float worldBaseXM,
    float worldBaseYM
) noexcept {
    InstanceVariation out{};

    const size_t extraVariants = std::min(spec.variantMeshKeys.size(), kMeshOverrideMaxExtraVariants);
    const size_t totalVariants = 1u + extraVariants;
    const float clampedRandomScale = std::clamp(
        std::isfinite(spec.randomScale) ? spec.randomScale : 0.0f,
        0.0f,
        kMeshOverrideMaxRandomScale
    );

    if (totalVariants <= 1u && !spec.randomYaw && clampedRandomScale <= 0.0f) {
        return out;
    }

    const int32_t qx = QuantizeVariationCoordMeters(worldBaseXM);
    const int32_t qy = QuantizeVariationCoordMeters(worldBaseYM);
    const uint32_t ux = static_cast<uint32_t>(qx);
    const uint32_t uy = static_cast<uint32_t>(qy);

    const uint32_t seed = AvalancheHash32(
        AvalancheHash32(ux ^ 0x9E3779B9u) ^ (uy * 0x85EBCA6Bu + 0x7F4A7C15u)
    );

    if (totalVariants > 1u) {
        const uint32_t h0 = AvalancheHash32(seed ^ 0xA511E9B3u);
        out.variantIndex = h0 % static_cast<uint32_t>(totalVariants);
    }

    if (spec.randomYaw) {
        const uint32_t h1 = AvalancheHash32(seed + 0x9E3779B9u);
        out.yawRadians = HashToUnitFloat(h1) * kTwoPiF;
    }

    if (clampedRandomScale > 0.0f) {
        const uint32_t h2 = AvalancheHash32(seed + 0x3C6EF372u);
        const uint32_t h3 = AvalancheHash32(seed + 0xDAA66D2Bu);
        out.scaleXY = 1.0f + (HashToUnitFloat(h2) * 2.0f - 1.0f) * clampedRandomScale;
        out.scaleZ = 1.0f + (HashToUnitFloat(h3) * 2.0f - 1.0f) * clampedRandomScale;
    }

    return out;
}

float ComputeMinVertexZ(
    const NormalizedFfpVertex* verts,
    uint32_t vertCount,
    float fallbackZ
) noexcept {
    if (!verts || vertCount == 0u) {
        return fallbackZ;
    }
    float minZ = std::numeric_limits<float>::infinity();
    bool found = false;
    for (uint32_t i = 0u; i < vertCount; ++i) {
        const float z = verts[i].pos[2];
        if (std::isfinite(z)) {
            minZ = std::min(minZ, z);
            found = true;
        }
    }
    return found ? minZ : fallbackZ;
}

D3DMATRIX ComputeOverrideLocalToDiff3dMatrix(
    float baseZCm,
    float scaleX,
    float scaleY,
    float scaleZ,
    const D3DMATRIX* optionalFallRot,
    float yawRadians,
    float scaleXY,
    float scaleZVar
) noexcept {
    const float safeScaleX = std::isfinite(scaleX) ? std::clamp(scaleX, 0.05f, 10.0f) : 1.0f;
    const float safeScaleY = std::isfinite(scaleY) ? std::clamp(scaleY, 0.05f, 10.0f) : 1.0f;
    const float safeScaleZ = std::isfinite(scaleZ) ? std::clamp(scaleZ, 0.05f, 10.0f) : 1.0f;
    const float safeBaseZ = std::isfinite(baseZCm) ? baseZCm : 0.0f;

    D3DMATRIX scaleMat = MakeIdentityD3DMatrix();
    scaleMat.m[0][0] = 100.0f * safeScaleX;
    scaleMat.m[1][1] = 100.0f * safeScaleY;
    scaleMat.m[2][2] = 100.0f * safeScaleZ;

    D3DMATRIX transMat = MakeIdentityD3DMatrix();
    transMat.m[3][2] = safeBaseZ;

    const D3DMATRIX rotMat = optionalFallRot ? *optionalFallRot : MakeIdentityD3DMatrix();

    const bool hasYaw = std::isfinite(yawRadians) && (yawRadians != 0.0f);
    const float safeVarXY = std::isfinite(scaleXY) ? std::clamp(scaleXY, 0.2f, 5.0f) : 1.0f;
    const float safeVarZ = std::isfinite(scaleZVar) ? std::clamp(scaleZVar, 0.2f, 5.0f) : 1.0f;
    const bool hasVarScale = (safeVarXY != 1.0f) || (safeVarZ != 1.0f);

    if (!hasYaw && !hasVarScale) {
        return MultiplyD3DMatrix(MultiplyD3DMatrix(rotMat, scaleMat), transMat);
    }

    D3DMATRIX preMat = rotMat;
    if (hasYaw) {
        const float c = std::cos(yawRadians);
        const float s = std::sin(yawRadians);
        D3DMATRIX yawMat = MakeIdentityD3DMatrix();
        yawMat.m[0][0] = c;
        yawMat.m[0][1] = s;
        yawMat.m[1][0] = -s;
        yawMat.m[1][1] = c;
        preMat = MultiplyD3DMatrix(yawMat, preMat);
    }
    if (hasVarScale) {
        D3DMATRIX varScaleMat = MakeIdentityD3DMatrix();
        varScaleMat.m[0][0] = safeVarXY;
        varScaleMat.m[1][1] = safeVarXY;
        varScaleMat.m[2][2] = safeVarZ;
        preMat = MultiplyD3DMatrix(varScaleMat, preMat);
    }

    return MultiplyD3DMatrix(MultiplyD3DMatrix(preMat, scaleMat), transMat);
}

D3DMATRIX ComputeOverrideLocalToDiff3dMatrix(
    float baseZCm,
    float scale,
    const D3DMATRIX* optionalFallRot
) noexcept {
    return ComputeOverrideLocalToDiff3dMatrix(baseZCm, scale, scale, scale, optionalFallRot);
}

bool ComputeFallRotationFromVertices(
    const NormalizedFfpVertex* verts,
    uint32_t vertCount,
    float baseZCm,
    D3DMATRIX& outRot
) noexcept {
    outRot = MakeIdentityD3DMatrix();
    if (!verts || vertCount == 0u || !std::isfinite(baseZCm)) {
        return false;
    }

    float maxDistSq = 0.0f;
    for (uint32_t i = 0u; i < vertCount; ++i) {
        const float x = verts[i].pos[0];
        const float y = verts[i].pos[1];
        const float z = verts[i].pos[2];
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            continue;
        }
        const float dz = z - baseZCm;
        const float d2 = x * x + y * y + dz * dz;
        if (std::isfinite(d2) && d2 > maxDistSq) {
            maxDistSq = d2;
        }
    }

    if (maxDistSq <= 1.0e-6f) {
        return false;
    }

    const float halfDistSqThreshold = 0.25f * maxDistSq; // dist >= 0.5 * maxDist
    double sumX = 0.0;
    double sumY = 0.0;
    double sumZ = 0.0;
    uint32_t count = 0u;

    for (uint32_t i = 0u; i < vertCount; ++i) {
        const float x = verts[i].pos[0];
        const float y = verts[i].pos[1];
        const float z = verts[i].pos[2];
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
            continue;
        }
        const float dz = z - baseZCm;
        const float d2 = x * x + y * y + dz * dz;
        if (std::isfinite(d2) && d2 >= halfDistSqThreshold) {
            sumX += static_cast<double>(x);
            sumY += static_cast<double>(y);
            sumZ += static_cast<double>(dz);
            ++count;
        }
    }

    if (count == 0u) {
        return false;
    }

    const double lenSq = sumX * sumX + sumY * sumY + sumZ * sumZ;
    if (!std::isfinite(lenSq) || lenSq <= 1.0e-8) {
        return false;
    }

    const double invLen = 1.0 / std::sqrt(lenSq);
    const float tx = static_cast<float>(sumX * invLen);
    const float ty = static_cast<float>(sumY * invLen);
    const float tz = static_cast<float>(sumZ * invLen);

    // Upright within 2 degrees -> exact identity.
    if (tz >= kUprightCosThreshold) {
        outRot = MakeIdentityD3DMatrix();
        return true;
    }

    // Nearly 180-degree inversion -> deterministic 180-degree rotation around +X.
    if (tz <= -0.9999f) {
        outRot = MakeIdentityD3DMatrix();
        outRot.m[0][0] = 1.0f;
        outRot.m[1][1] = -1.0f;
        outRot.m[2][2] = -1.0f;
        return true;
    }

    // Shortest-arc row-vector rotation sending (0, 0, 1) -> (tx, ty, tz).
    // Axis k = normalize((0, 0, 1) x (tx, ty, tz)) = (-ty / s, tx / s, 0).
    const float sinTheta = std::sqrt(std::max(0.0f, tx * tx + ty * ty));
    if (sinTheta <= 1.0e-7f) {
        outRot = MakeIdentityD3DMatrix();
        return true;
    }
    const float kx = -ty / sinTheta;
    const float ky = tx / sinTheta;
    const float c = tz;
    const float omc = 1.0f - c;

    // Row-vector Rodrigues matrix R = M_col^T (with kz = 0):
    //   [0, 0, 1] * R = [ky*s, -kx*s, c] = [tx, ty, tz].
    D3DMATRIX r = MakeIdentityD3DMatrix();
    r.m[0][0] = c + kx * kx * omc;
    r.m[0][1] = kx * ky * omc;
    r.m[0][2] = -ky * sinTheta;

    r.m[1][0] = ky * kx * omc;
    r.m[1][1] = c + ky * ky * omc;
    r.m[1][2] = kx * sinTheta;

    r.m[2][0] = ky * sinTheta;
    r.m[2][1] = -kx * sinTheta;
    r.m[2][2] = c;

    outRot = r;
    return true;
}

// ---------------------------------------------------------------------------
// Dx7MeshOverrideRegistry
// ---------------------------------------------------------------------------

void Dx7MeshOverrideRegistry::IndexSpecsLocked(std::vector<MeshOverrideSpec>&& specs) {
    byModelHash_.clear();
    overrideCount_ = specs.size();
    for (MeshOverrideSpec& s : specs) {
        const uint32_t h = s.modelTagHash;
        byModelHash_[h].push_back(std::move(s));
    }
}

void Dx7MeshOverrideRegistry::EnsureManifestLoadedLocked(const std::wstring& baseDir, uint64_t nowTickMs) {
    if (cachedBaseDir_ != baseDir) {
        cachedBaseDir_ = baseDir;
        manifestPath_ = BuildOverrideManifestPath(baseDir);
        manifestLoadedOnce_ = false;
        hasLastWriteTime_ = false;
        lastWriteTime_ = {};
        lastFileSize_ = 0u;
        lastCheckTickMs_ = 0u;
        byModelHash_.clear();
        overrideCount_ = 0u;
    }

    if (manifestLoadedOnce_ &&
        nowTickMs >= lastCheckTickMs_ &&
        (nowTickMs - lastCheckTickMs_) < kMeshOverrideHotReloadIntervalMs) {
        return;
    }
    lastCheckTickMs_ = nowTickMs;

    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    const bool exists = GetFileAttributesExW(manifestPath_.c_str(), GetFileExInfoStandard, &attrs) != 0 &&
                        (attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    if (!exists) {
        if (manifestLoadedOnce_ && overrideCount_ > 0u) {
            byModelHash_.clear();
            overrideCount_ = 0u;
            hasLastWriteTime_ = false;
            lastWriteTime_ = {};
            lastFileSize_ = 0u;
            BW_LOG_INFO("MeshOverride: manifest removed; cleared model override definitions.");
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
    std::vector<MeshOverrideSpec> parsed = ParseMeshOverrideManifestText(oss.str());
    IndexSpecsLocked(std::move(parsed));
    hasLastWriteTime_ = true;
    lastWriteTime_ = attrs.ftLastWriteTime;
    lastFileSize_ = fileSize;
    manifestLoadedOnce_ = true;

    BW_LOG_INFO("MeshOverride: loaded %u override definitions from bw_assets/models/overrides.ini.",
                static_cast<unsigned>(overrideCount_));
}

bool Dx7MeshOverrideRegistry::HasAnyOverrides(const std::wstring& baseDir) {
    return HasAnyOverridesAt(baseDir, GetTickCount64());
}

bool Dx7MeshOverrideRegistry::HasAnyOverridesAt(const std::wstring& baseDir, uint64_t nowTickMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    EnsureManifestLoadedLocked(baseDir, nowTickMs);
    return overrideCount_ > 0u;
}

bool Dx7MeshOverrideRegistry::Lookup(
    const std::wstring& baseDir,
    uint32_t modelTagHash,
    std::string_view textureKey,
    std::string_view biome,
    MeshOverrideSpec& outSpec
) {
    return LookupAt(baseDir, modelTagHash, textureKey, biome, GetTickCount64(), outSpec);
}

bool Dx7MeshOverrideRegistry::LookupAt(
    const std::wstring& baseDir,
    uint32_t modelTagHash,
    std::string_view textureKey,
    std::string_view biome,
    uint64_t nowTickMs,
    MeshOverrideSpec& outSpec
) {
    outSpec = {};
    if (modelTagHash == 0u) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    EnsureManifestLoadedLocked(baseDir, nowTickMs);
    if (byModelHash_.empty()) {
        return false;
    }

    const auto it = byModelHash_.find(modelTagHash);
    if (it == byModelHash_.end()) {
        return false;
    }

    const MeshOverrideSpec* matched = MatchMeshOverrideSpec(it->second, textureKey, biome, modelTagHash);
    if (!matched) {
        return false;
    }

    outSpec = *matched;
    return true;
}

void Dx7MeshOverrideRegistry::Reset() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    cachedBaseDir_.clear();
    manifestPath_.clear();
    manifestLoadedOnce_ = false;
    hasLastWriteTime_ = false;
    lastWriteTime_ = {};
    lastFileSize_ = 0u;
    lastCheckTickMs_ = 0u;
    overrideCount_ = 0u;
    byModelHash_.clear();
}

size_t Dx7MeshOverrideRegistry::GetOverrideCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return overrideCount_;
}

} // namespace bw::dx7
