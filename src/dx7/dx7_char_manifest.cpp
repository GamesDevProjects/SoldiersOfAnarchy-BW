#include "dx7/dx7_char_manifest.h"

#include "common/bw_logger.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace bw::dx7 {

namespace {

constexpr size_t kMaxRefResolutionDepth = 16u;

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

float ParseFloat(const std::string& v, float fallback) {
    std::string trimmed = Trim(v);
    if (trimmed.empty()) {
        return fallback;
    }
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

std::wstring BuildCharManifestPath(const std::wstring& baseDir) {
    if (baseDir.empty()) {
        return L"bw_assets\\characters\\manifest.ini";
    }
    std::wstring path = baseDir;
    if (path.back() != L'\\' && path.back() != L'/') {
        path.push_back(L'\\');
    }
    path += L"bw_assets\\characters\\manifest.ini";
    return path;
}

void AssignValidatedPath(const std::string& raw, std::string& target) {
    std::string normalized;
    if (ValidateCharAssetPath(raw, normalized)) {
        target = std::move(normalized);
    } else {
        target.clear();
    }
}

void ResolveSharedChannelRefs(
    CharManifestData& data,
    bool isNormalChannel
) {
    // Resolve against the immutable direct-path view first so output is independent of hash bucket order.
    std::unordered_map<uint32_t, std::string> resolvedPaths;
    resolvedPaths.reserve(data.materials.size());

    for (const auto& [hash, mat] : data.materials) {
        const std::string& directPath = isNormalChannel ? mat.normalPath : mat.ormPath;
        const uint32_t startRefHash = isNormalChannel ? mat.normalRefHash : mat.ormRefHash;
        if (!directPath.empty() || startRefHash == 0u) {
            continue;
        }

        std::unordered_set<uint32_t> visited;
        visited.insert(hash);

        uint32_t curRef = startRefHash;
        for (size_t depth = 0u; depth < kMaxRefResolutionDepth && curRef != 0u; ++depth) {
            if (!visited.insert(curRef).second) {
                ++data.rejectedCycles;
                break;
            }
            const auto it = data.materials.find(curRef);
            if (it == data.materials.end()) {
                break;
            }
            const CharMaterialManifestEntry& target = it->second;
            const std::string& targetPath = isNormalChannel ? target.normalPath : target.ormPath;
            if (!targetPath.empty()) {
                resolvedPaths.emplace(hash, targetPath);
                if (isNormalChannel) {
                    ++data.resolvedNormalRefs;
                } else {
                    ++data.resolvedOrmRefs;
                }
                break;
            }
            curRef = isNormalChannel ? target.normalRefHash : target.ormRefHash;
        }
    }

    for (auto& [hash, path] : resolvedPaths) {
        auto it = data.materials.find(hash);
        if (it != data.materials.end()) {
            if (isNormalChannel) {
                it->second.normalPath = std::move(path);
            } else {
                it->second.ormPath = std::move(path);
            }
        }
    }
}

} // namespace

bool TryParseCharRigName(std::string_view name, uint32_t& outRigId) noexcept {
    std::string lower;
    lower.reserve(name.size());
    for (char ch : name) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c - 'A' + 'a');
        }
        lower.push_back(static_cast<char>(c));
    }

    if (lower == "con_mann") {
        outRigId = static_cast<uint32_t>(BwCharRigId::ConMann);
        return true;
    }
    if (lower == "con_frau") {
        outRigId = static_cast<uint32_t>(BwCharRigId::ConFrau);
        return true;
    }
    if (lower == "nitro_man") {
        outRigId = static_cast<uint32_t>(BwCharRigId::NitroMan);
        return true;
    }
    if (lower == "monk") {
        outRigId = static_cast<uint32_t>(BwCharRigId::Monk);
        return true;
    }
    if (lower == "unbornknight") {
        outRigId = static_cast<uint32_t>(BwCharRigId::UnbornKnight);
        return true;
    }
    return false;
}

const char* CharRigName(uint32_t rigId) noexcept {
    switch (rigId) {
        case static_cast<uint32_t>(BwCharRigId::ConMann):      return "con_mann";
        case static_cast<uint32_t>(BwCharRigId::ConFrau):      return "con_frau";
        case static_cast<uint32_t>(BwCharRigId::NitroMan):     return "nitro_man";
        case static_cast<uint32_t>(BwCharRigId::Monk):         return "monk";
        case static_cast<uint32_t>(BwCharRigId::UnbornKnight): return "unbornknight";
        default:                                               return "";
    }
}

bool ValidateCharAssetPath(std::string_view rawPath, std::string& outNormalized) {
    outNormalized.clear();
    if (rawPath.empty()) {
        return false;
    }

    const char first = rawPath.front();
    const char last = rawPath.back();
    if (first == '/' || first == '\\' || last == '/' || last == '\\') {
        return false;
    }

    outNormalized.reserve(rawPath.size());
    size_t segStart = 0u;

    auto isValidSegment = [](std::string_view seg) noexcept -> bool {
        if (seg.empty() || seg == "." || seg == "..") {
            return false;
        }
        if (seg.back() == '.' || seg.back() == ' ') {
            return false;
        }
        return true;
    };

    for (size_t i = 0u; i <= rawPath.size(); ++i) {
        const bool atEnd = (i == rawPath.size());
        const char ch = atEnd ? '/' : rawPath[i];

        if (!atEnd) {
            const unsigned char uch = static_cast<unsigned char>(ch);
            if (uch < 0x20u || ch == ':' || ch == '?' || ch == '*' ||
                ch == '"' || ch == '<' || ch == '>' || ch == '|') {
                outNormalized.clear();
                return false;
            }
        }

        if (atEnd || ch == '/' || ch == '\\') {
            const std::string_view seg = rawPath.substr(segStart, i - segStart);
            if (!isValidSegment(seg)) {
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

bool CharManifestData::HasAnyEnabledRig() const noexcept {
    for (const CharRigManifestEntry& rig : rigs) {
        if (rig.defined) {
            return true;
        }
    }
    return false;
}

size_t CharManifestData::GetDefinedRigCount() const noexcept {
    size_t count = 0u;
    for (const CharRigManifestEntry& rig : rigs) {
        if (rig.defined) {
            ++count;
        }
    }
    return count;
}

const CharRigManifestEntry* CharManifestData::FindRig(uint32_t rigId) const noexcept {
    if (rigId >= kBwCharRigCount || !rigs[rigId].defined) {
        return nullptr;
    }
    return &rigs[rigId];
}

const CharMaterialManifestEntry* CharManifestData::FindMaterial(uint32_t keyHash) const noexcept {
    if (keyHash == 0u) {
        return nullptr;
    }
    const auto it = materials.find(keyHash);
    if (it == materials.end()) {
        return nullptr;
    }
    return &it->second;
}

const CharMaterialManifestEntry* CharManifestData::FindMaterialByKey(std::string_view key) const noexcept {
    return FindMaterial(CharKeyHash(key));
}

CharManifestData ParseCharManifestText(const std::string& text) {
    CharManifestData data{};
    for (uint32_t i = 0u; i < kBwCharRigCount; ++i) {
        data.rigs[i].rigId = i;
        data.rigs[i].rigName = CharRigName(i);
    }

    enum class SectionKind : uint8_t {
        None = 0u,
        Rig = 1u,
        Material = 2u,
    };

    SectionKind sectionKind = SectionKind::None;
    CharRigManifestEntry curRig{};
    CharMaterialManifestEntry curMat{};

    auto flushSection = [&]() {
        if (sectionKind == SectionKind::Rig) {
            curRig.scale = std::clamp(std::isfinite(curRig.scale) ? curRig.scale : 1.0f, 0.05f, 10.0f);
            curRig.defaultBodyMatHash = CharKeyHash(curRig.defaultBodyMatKey);
            curRig.defaultHeadMatHash = CharKeyHash(curRig.defaultHeadMatKey);
            if (!curRig.meshPath.empty() && curRig.rigId < kBwCharRigCount) {
                curRig.defined = true;
                data.rigs[curRig.rigId] = curRig;
            }
        } else if (sectionKind == SectionKind::Material) {
            curMat.keyHash = CharKeyHash(curMat.key);
            curMat.normalRefHash = CharKeyHash(curMat.normalRefKey);
            curMat.ormRefHash = CharKeyHash(curMat.ormRefKey);
            curMat.roughness = std::clamp(
                std::isfinite(curMat.roughness) ? curMat.roughness : 1.0f,
                0.04f,
                2.0f
            );
            curMat.metallic = std::clamp(
                std::isfinite(curMat.metallic) ? curMat.metallic : 0.0f,
                0.0f,
                1.0f
            );
            curMat.emissiveScale = std::clamp(
                std::isfinite(curMat.emissiveScale) ? curMat.emissiveScale : 0.0f,
                0.0f,
                8.0f
            );

            const bool hasAnyContent =
                !curMat.albedoPath.empty() ||
                !curMat.normalPath.empty() ||
                curMat.normalRefHash != 0u ||
                !curMat.ormPath.empty() ||
                curMat.ormRefHash != 0u;
            if (curMat.keyHash != 0u && hasAnyContent) {
                data.materials[curMat.keyHash] = std::move(curMat);
            }
        }
        sectionKind = SectionKind::None;
        curRig = CharRigManifestEntry{};
        curMat = CharMaterialManifestEntry{};
    };

    std::istringstream iss(text);
    std::string line;
    bool firstLine = true;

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
            flushSection();
            const std::string sec = Trim(line.substr(1u, line.size() - 2u));
            const std::string secLow = ToLower(sec);

            constexpr const char* kRigPrefix = "rig.";
            constexpr size_t kRigPrefixLen = 4u;
            constexpr const char* kMatPrefix = "mat.";
            constexpr size_t kMatPrefixLen = 4u;

            if (secLow.size() > kRigPrefixLen && secLow.compare(0u, kRigPrefixLen, kRigPrefix) == 0) {
                const std::string rigName = Trim(sec.substr(kRigPrefixLen));
                uint32_t rigId = 0u;
                if (TryParseCharRigName(rigName, rigId)) {
                    sectionKind = SectionKind::Rig;
                    curRig = CharRigManifestEntry{};
                    curRig.rigId = rigId;
                    curRig.rigName = CharRigName(rigId);
                }
            } else if (secLow.size() > kMatPrefixLen && secLow.compare(0u, kMatPrefixLen, kMatPrefix) == 0) {
                const std::string matKey = Trim(sec.substr(kMatPrefixLen));
                if (CharKeyHash(matKey) != 0u) {
                    sectionKind = SectionKind::Material;
                    curMat = CharMaterialManifestEntry{};
                    curMat.key = matKey;
                }
            }
            continue;
        }

        if (sectionKind == SectionKind::None) {
            continue;
        }

        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }

        const std::string key = ToLower(Trim(line.substr(0u, eq)));
        const std::string val = Trim(line.substr(eq + 1u));

        if (sectionKind == SectionKind::Rig) {
            if (key == "mesh") {
                AssignValidatedPath(val, curRig.meshPath);
            } else if (key == "anim_bank") {
                AssignValidatedPath(val, curRig.animBankPath);
            } else if (key == "attach_beret") {
                AssignValidatedPath(val, curRig.attachBeretPath);
            } else if (key == "attach_nvg") {
                AssignValidatedPath(val, curRig.attachNvgPath);
            } else if (key == "attach_longhair") {
                AssignValidatedPath(val, curRig.attachLonghairPath);
            } else if (key == "attach_beard") {
                AssignValidatedPath(val, curRig.attachBeardPath);
            } else if (key == "attach_coat") {
                AssignValidatedPath(val, curRig.attachCoatPath);
            } else if (key == "attach_cowl") {
                AssignValidatedPath(val, curRig.attachCowlPath);
            } else if (key == "attach_glasses") {
                AssignValidatedPath(val, curRig.attachGlassesPath);
            } else if (key == "default_body_mat") {
                curRig.defaultBodyMatKey = NormalizeCharKey(val);
            } else if (key == "default_head_mat") {
                curRig.defaultHeadMatKey = NormalizeCharKey(val);
            } else if (key == "scale") {
                curRig.scale = ParseFloat(val, curRig.scale);
            }
        } else if (sectionKind == SectionKind::Material) {
            if (key == "albedo") {
                AssignValidatedPath(val, curMat.albedoPath);
            } else if (key == "normal") {
                AssignValidatedPath(val, curMat.normalPath);
            } else if (key == "normal_ref") {
                curMat.normalRefKey = NormalizeCharKey(val);
            } else if (key == "orm") {
                AssignValidatedPath(val, curMat.ormPath);
            } else if (key == "orm_ref") {
                curMat.ormRefKey = NormalizeCharKey(val);
            } else if (key == "roughness") {
                curMat.roughness = ParseFloat(val, curMat.roughness);
            } else if (key == "metallic") {
                curMat.metallic = ParseFloat(val, curMat.metallic);
            } else if (key == "emissive_scale") {
                curMat.emissiveScale = ParseFloat(val, curMat.emissiveScale);
            }
        }
    }

    flushSection();

    ResolveSharedChannelRefs(data, true);
    ResolveSharedChannelRefs(data, false);
    return data;
}

bool Dx7CharManifest::LoadFromBaseDir(const std::wstring& baseDir) {
    return LoadFromPath(BuildCharManifestPath(baseDir));
}

bool Dx7CharManifest::LoadFromPath(const std::wstring& manifestPath) {
    std::lock_guard<std::mutex> lock(mutex_);
    manifestPath_ = manifestPath;
    loadedOnce_ = false;
    hasFile_ = false;
    lastWriteTime_ = {};
    lastFileSize_ = 0u;
    lastCheckTickMs_ = 0u;
    data_ = CharManifestData{};
    ReloadLocked();
    return hasFile_;
}

bool Dx7CharManifest::ReloadLocked() {
    if (manifestPath_.empty()) {
        const bool hadData = hasFile_ || data_.HasAnyEnabledRig() || !data_.materials.empty();
        hasFile_ = false;
        loadedOnce_ = true;
        lastWriteTime_ = {};
        lastFileSize_ = 0u;
        data_ = CharManifestData{};
        return hadData;
    }

    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    const bool exists =
        GetFileAttributesExW(manifestPath_.c_str(), GetFileExInfoStandard, &attrs) != 0 &&
        (attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0;

    if (!exists) {
        const bool changed = hasFile_;
        hasFile_ = false;
        loadedOnce_ = true;
        lastWriteTime_ = {};
        lastFileSize_ = 0u;
        if (changed) {
            data_ = CharManifestData{};
            BW_LOG_INFO("Characters: manifest removed; disabled character overrides.");
        }
        return changed;
    }

    const uint64_t fileSize =
        (static_cast<uint64_t>(attrs.nFileSizeHigh) << 32u) | static_cast<uint64_t>(attrs.nFileSizeLow);
    if (loadedOnce_ &&
        hasFile_ &&
        SameFileTime(attrs.ftLastWriteTime, lastWriteTime_) &&
        fileSize == lastFileSize_) {
        return false;
    }

    std::ifstream ifs(manifestPath_.c_str(), std::ios::binary);
    if (!ifs.is_open()) {
        loadedOnce_ = true;
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();

    data_ = ParseCharManifestText(oss.str());
    hasFile_ = true;
    loadedOnce_ = true;
    lastWriteTime_ = attrs.ftLastWriteTime;
    lastFileSize_ = fileSize;

    BW_LOG_INFO(
        "Characters: loaded %u rig(s) and %u material(s) from character manifest.",
        static_cast<unsigned>(data_.GetDefinedRigCount()),
        static_cast<unsigned>(data_.materials.size())
    );
    return true;
}

bool Dx7CharManifest::ReloadIfChanged() {
    std::lock_guard<std::mutex> lock(mutex_);
    return ReloadLocked();
}

bool Dx7CharManifest::ReloadIfChangedThrottled(uint64_t nowTickMs, uint64_t intervalMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (loadedOnce_ &&
        nowTickMs >= lastCheckTickMs_ &&
        (nowTickMs - lastCheckTickMs_) < intervalMs) {
        return false;
    }
    lastCheckTickMs_ = nowTickMs;
    return ReloadLocked();
}

bool Dx7CharManifest::IsEnabled() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return hasFile_ && data_.HasAnyEnabledRig();
}

size_t Dx7CharManifest::GetRigCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_.GetDefinedRigCount();
}

size_t Dx7CharManifest::GetMaterialCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_.materials.size();
}

uint32_t Dx7CharManifest::GetRejectedCycleCount() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return data_.rejectedCycles;
}

bool Dx7CharManifest::FindRig(uint32_t rigId, CharRigManifestEntry& outRig) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const CharRigManifestEntry* found = data_.FindRig(rigId);
    if (!found) {
        outRig = CharRigManifestEntry{};
        return false;
    }
    outRig = *found;
    return true;
}

bool Dx7CharManifest::FindMaterial(uint32_t keyHash, CharMaterialManifestEntry& outMaterial) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const CharMaterialManifestEntry* found = data_.FindMaterial(keyHash);
    if (!found) {
        outMaterial = CharMaterialManifestEntry{};
        return false;
    }
    outMaterial = *found;
    return true;
}

bool Dx7CharManifest::FindMaterialByKey(std::string_view key, CharMaterialManifestEntry& outMaterial) const {
    return FindMaterial(CharKeyHash(key), outMaterial);
}

void Dx7CharManifest::Reset() noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    manifestPath_.clear();
    loadedOnce_ = false;
    hasFile_ = false;
    lastWriteTime_ = {};
    lastFileSize_ = 0u;
    lastCheckTickMs_ = 0u;
    data_ = CharManifestData{};
}

} // namespace bw::dx7
