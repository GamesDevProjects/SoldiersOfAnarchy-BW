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

const CharMaterialManifestEntry* FindRefTarget(
    const CharManifestData& data,
    bool isNormalChannel,
    uint8_t scopeRigId,
    uint8_t scopeSlot,
    uint32_t refHash,
    uint64_t selfNodeKey,
    uint64_t& outTargetNodeKey
) noexcept {
    const CharMaterialManifestEntry* selfFallback = nullptr;

    auto hasChannel = [isNormalChannel](const CharMaterialManifestEntry& entry) noexcept -> bool {
        return isNormalChannel
            ? (!entry.normalPath.empty() || entry.normalRefHash != 0u)
            : (!entry.ormPath.empty() || entry.ormRefHash != 0u);
    };

    auto tryScoped = [&](uint8_t r, uint8_t s) -> const CharMaterialManifestEntry* {
        const uint64_t k = MakeScopedCharMaterialKey(r, s, refHash);
        const auto it = data.scopedMaterials.find(k);
        if (it == data.scopedMaterials.end()) {
            return nullptr;
        }
        if (k == selfNodeKey) {
            selfFallback = &it->second;
            return nullptr;
        }
        if (!hasChannel(it->second)) {
            return nullptr;
        }
        outTargetNodeKey = k;
        return &it->second;
    };

    if (scopeRigId < kBwCharRigCount) {
        if (scopeSlot < kBwCharMaxMaterialSlots) {
            if (const CharMaterialManifestEntry* found = tryScoped(scopeRigId, scopeSlot)) {
                return found;
            }
        }
        if (const CharMaterialManifestEntry* found = tryScoped(scopeRigId, kCharMatAnySlot)) {
            return found;
        }
    }

    const uint64_t flatKey = MakeScopedCharMaterialKey(kCharMatAnyRig, kCharMatAnySlot, refHash);
    const auto flatIt = data.materials.find(refHash);
    if (flatIt != data.materials.end()) {
        outTargetNodeKey = flatKey;
        return &flatIt->second;
    }

    if (selfFallback != nullptr) {
        outTargetNodeKey = selfNodeKey;
        return selfFallback;
    }
    return nullptr;
}

void ResolveSharedChannelRefs(
    CharManifestData& data,
    bool isNormalChannel
) {
    // Resolve against the immutable direct-path view first so output is independent of hash bucket order.
    std::unordered_map<uint32_t, std::string> resolvedFlat;
    resolvedFlat.reserve(data.materials.size());
    std::unordered_map<uint64_t, std::string> resolvedScoped;
    resolvedScoped.reserve(data.scopedMaterials.size());

    auto resolveEntry = [&](
        uint64_t startNodeKey,
        const CharMaterialManifestEntry& mat,
        std::string& outPath
    ) -> bool {
        const std::string& directPath = isNormalChannel ? mat.normalPath : mat.ormPath;
        const uint32_t startRefHash = isNormalChannel ? mat.normalRefHash : mat.ormRefHash;
        if (!directPath.empty() || startRefHash == 0u) {
            return false;
        }

        std::unordered_set<uint64_t> visited;
        visited.insert(startNodeKey);

        uint64_t curNodeKey = startNodeKey;
        uint8_t curRigId = mat.rigId;
        uint8_t curSlot = mat.slot;
        uint32_t curRef = startRefHash;

        for (size_t depth = 0u; depth < kMaxRefResolutionDepth && curRef != 0u; ++depth) {
            uint64_t targetNodeKey = 0u;
            const CharMaterialManifestEntry* target = FindRefTarget(
                data,
                isNormalChannel,
                curRigId,
                curSlot,
                curRef,
                curNodeKey,
                targetNodeKey
            );
            if (!target) {
                break;
            }
            if (!visited.insert(targetNodeKey).second) {
                ++data.rejectedCycles;
                break;
            }
            const std::string& targetPath = isNormalChannel ? target->normalPath : target->ormPath;
            if (!targetPath.empty()) {
                outPath = targetPath;
                if (isNormalChannel) {
                    ++data.resolvedNormalRefs;
                } else {
                    ++data.resolvedOrmRefs;
                }
                return true;
            }
            curNodeKey = targetNodeKey;
            curRigId = target->rigId;
            curSlot = target->slot;
            curRef = isNormalChannel ? target->normalRefHash : target->ormRefHash;
        }
        return false;
    };

    for (const auto& [hash, mat] : data.materials) {
        const uint64_t startKey = MakeScopedCharMaterialKey(kCharMatAnyRig, kCharMatAnySlot, hash);
        std::string resolvedPath;
        if (resolveEntry(startKey, mat, resolvedPath)) {
            resolvedFlat.emplace(hash, std::move(resolvedPath));
        }
    }

    for (const auto& [scopedKey, mat] : data.scopedMaterials) {
        std::string resolvedPath;
        if (resolveEntry(scopedKey, mat, resolvedPath)) {
            resolvedScoped.emplace(scopedKey, std::move(resolvedPath));
        }
    }

    for (auto& [hash, path] : resolvedFlat) {
        auto it = data.materials.find(hash);
        if (it != data.materials.end()) {
            if (isNormalChannel) {
                it->second.normalPath = std::move(path);
            } else {
                it->second.ormPath = std::move(path);
            }
        }
    }

    for (auto& [scopedKey, path] : resolvedScoped) {
        auto it = data.scopedMaterials.find(scopedKey);
        if (it != data.scopedMaterials.end()) {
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

bool TryParseCharMaterialSlotName(std::string_view name, uint8_t& outSlot) noexcept {
    std::string lower;
    lower.reserve(name.size());
    for (char ch : name) {
        unsigned char c = static_cast<unsigned char>(ch);
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<unsigned char>(c - 'A' + 'a');
        }
        lower.push_back(static_cast<char>(c));
    }

    if (lower == "body") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::Body);
        return true;
    }
    if (lower == "head") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::Head);
        return true;
    }
    if (lower == "beret") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::Beret);
        return true;
    }
    if (lower == "nvg") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::Nvg);
        return true;
    }
    if (lower == "longhair") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::LongHair);
        return true;
    }
    if (lower == "beard") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::Beard);
        return true;
    }
    if (lower == "coat") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::Coat);
        return true;
    }
    if (lower == "cowl") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::Cowl);
        return true;
    }
    if (lower == "glasses") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::Glasses);
        return true;
    }
    if (lower == "weaponbuiltin") {
        outSlot = static_cast<uint8_t>(BwCharMaterialSlot::WeaponBuiltin);
        return true;
    }
    return false;
}

const char* CharMaterialSlotName(uint8_t slot) noexcept {
    switch (slot) {
        case static_cast<uint8_t>(BwCharMaterialSlot::Body):          return "body";
        case static_cast<uint8_t>(BwCharMaterialSlot::Head):          return "head";
        case static_cast<uint8_t>(BwCharMaterialSlot::Beret):         return "beret";
        case static_cast<uint8_t>(BwCharMaterialSlot::Nvg):           return "nvg";
        case static_cast<uint8_t>(BwCharMaterialSlot::LongHair):      return "longhair";
        case static_cast<uint8_t>(BwCharMaterialSlot::Beard):         return "beard";
        case static_cast<uint8_t>(BwCharMaterialSlot::Coat):          return "coat";
        case static_cast<uint8_t>(BwCharMaterialSlot::Cowl):          return "cowl";
        case static_cast<uint8_t>(BwCharMaterialSlot::Glasses):       return "glasses";
        case static_cast<uint8_t>(BwCharMaterialSlot::WeaponBuiltin): return "weaponbuiltin";
        default:                                                      return "";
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

size_t CharManifestData::GetMaterialCount() const noexcept {
    return materials.size() + scopedMaterials.size();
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

const CharMaterialManifestEntry* CharManifestData::FindMaterial(
    uint8_t rigId,
    uint8_t slot,
    uint32_t keyHash
) const noexcept {
    if (keyHash == 0u) {
        return nullptr;
    }
    if (rigId < kBwCharRigCount) {
        if (slot < kBwCharMaxMaterialSlots) {
            const auto itSlot = scopedMaterials.find(MakeScopedCharMaterialKey(rigId, slot, keyHash));
            if (itSlot != scopedMaterials.end()) {
                return &itSlot->second;
            }
        }
        const auto itRig = scopedMaterials.find(MakeScopedCharMaterialKey(rigId, kCharMatAnySlot, keyHash));
        if (itRig != scopedMaterials.end()) {
            return &itRig->second;
        }
    }
    return FindMaterial(keyHash);
}

const CharMaterialManifestEntry* CharManifestData::FindMaterialByKey(std::string_view key) const noexcept {
    return FindMaterial(CharKeyHash(key));
}

const CharMaterialManifestEntry* CharManifestData::FindMaterialByKey(
    uint8_t rigId,
    uint8_t slot,
    std::string_view key
) const noexcept {
    return FindMaterial(rigId, slot, CharKeyHash(key));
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
                if (curMat.rigId == kCharMatAnyRig && curMat.slot == kCharMatAnySlot) {
                    data.materials[curMat.keyHash] = std::move(curMat);
                } else {
                    const uint64_t scopedKey = MakeScopedCharMaterialKey(
                        curMat.rigId,
                        curMat.slot,
                        curMat.keyHash
                    );
                    data.scopedMaterials[scopedKey] = std::move(curMat);
                }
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
                const std::string spec = Trim(sec.substr(kMatPrefixLen));
                const size_t colonPos = spec.find(':');
                if (colonPos == std::string::npos) {
                    if (CharKeyHash(spec) != 0u) {
                        sectionKind = SectionKind::Material;
                        curMat = CharMaterialManifestEntry{};
                        curMat.key = spec;
                        curMat.rigId = kCharMatAnyRig;
                        curMat.slot = kCharMatAnySlot;
                    }
                } else {
                    const std::string scope = ToLower(Trim(spec.substr(0u, colonPos)));
                    const std::string rawKey = Trim(spec.substr(colonPos + 1u));
                    const uint32_t parsedKeyHash = CharKeyHash(rawKey);

                    uint8_t parsedRigId = kCharMatAnyRig;
                    uint8_t parsedSlot = kCharMatAnySlot;
                    bool scopeValid = false;

                    if (parsedKeyHash == 0u) {
                        BW_LOG_WARN(
                            "Characters: ignoring scoped material section '[%s]' with empty key.",
                            sec.c_str()
                        );
                    } else {
                        const size_t dotPos = scope.find('.');
                        if (dotPos == std::string::npos) {
                            uint32_t rigId32 = 0u;
                            if (TryParseCharRigName(scope, rigId32)) {
                                parsedRigId = static_cast<uint8_t>(rigId32);
                                parsedSlot = kCharMatAnySlot;
                                scopeValid = true;
                            } else {
                                BW_LOG_WARN(
                                    "Characters: ignoring material section '[%s]' with unknown rig scope '%s'.",
                                    sec.c_str(),
                                    scope.c_str()
                                );
                            }
                        } else {
                            const std::string rigPart = Trim(scope.substr(0u, dotPos));
                            const std::string slotPart = Trim(scope.substr(dotPos + 1u));
                            uint32_t rigId32 = 0u;
                            uint8_t slotId = kCharMatAnySlot;
                            if (!TryParseCharRigName(rigPart, rigId32)) {
                                BW_LOG_WARN(
                                    "Characters: ignoring material section '[%s]' with unknown rig scope '%s'.",
                                    sec.c_str(),
                                    rigPart.c_str()
                                );
                            } else if (!TryParseCharMaterialSlotName(slotPart, slotId)) {
                                BW_LOG_WARN(
                                    "Characters: ignoring material section '[%s]' with unknown slot scope '%s'.",
                                    sec.c_str(),
                                    slotPart.c_str()
                                );
                            } else {
                                parsedRigId = static_cast<uint8_t>(rigId32);
                                parsedSlot = slotId;
                                scopeValid = true;
                            }
                        }
                    }

                    if (scopeValid) {
                        sectionKind = SectionKind::Material;
                        curMat = CharMaterialManifestEntry{};
                        curMat.key = rawKey;
                        curMat.rigId = parsedRigId;
                        curMat.slot = parsedSlot;
                    }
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
        const bool hadData = hasFile_ || data_.HasAnyEnabledRig() ||
                             !data_.materials.empty() || !data_.scopedMaterials.empty();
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
        static_cast<unsigned>(data_.GetMaterialCount())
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
    return data_.GetMaterialCount();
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

bool Dx7CharManifest::FindMaterial(
    uint8_t rigId,
    uint8_t slot,
    uint32_t keyHash,
    CharMaterialManifestEntry& outMaterial
) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const CharMaterialManifestEntry* found = data_.FindMaterial(rigId, slot, keyHash);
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

bool Dx7CharManifest::FindMaterialByKey(
    uint8_t rigId,
    uint8_t slot,
    std::string_view key,
    CharMaterialManifestEntry& outMaterial
) const {
    return FindMaterial(rigId, slot, CharKeyHash(key), outMaterial);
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
