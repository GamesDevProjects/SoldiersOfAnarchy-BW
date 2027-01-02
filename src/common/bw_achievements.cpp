#include "common/bw_achievements.h"

#include "common/bw_logger.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace bw {

namespace {

// Verified 24-achievement catalog (matches docs/achievements_spec.md §3, zero em dashes).
constexpr AchievementDef kCatalog[kAchievementCount] = {
    // A. Gameplay Mechanics & Skill Mastery (11 -> General tab)
    {
        AchievementId::MechNoFlyZone,
        "mech_no_fly_zone",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Rambo Approves",
        "Рэмбо одобряет",
        "Shoot down an enemy helicopter. Any way you like.",
        "Сбей вражеский вертолёт. Чем угодно.",
        1u, 0u
    },
    {
        AchievementId::MechSilentBlade,
        "mech_silent_blade",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Lights Out",
        "Тихий час",
        "Drop an enemy with a throwing knife or a crossbow.",
        "Сними врага метательным ножом или из арбалета.",
        1u, 1u
    },
    {
        AchievementId::MechWallClimber,
        "mech_wall_climber",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Over the Garden Wall",
        "По ту сторону изгороди",
        "Gates are for amateurs. Climb over and drop an enemy on the other side.",
        "Ворота для слабаков. Перелезь через стену и сними врага за ней.",
        1u, 2u
    },
    {
        AchievementId::MechSapperTrap,
        "mech_sapper_trap",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "I'll Just Leave This Here",
        "Я просто оставлю это здесь",
        "Plant a mine or explosive charge and blow up an enemy armored vehicle.",
        "Заложи мину или взрывчатку и подорви вражескую бронетехнику.",
        1u, 3u
    },
    {
        AchievementId::MechDefusalExpert,
        "mech_defusal_expert",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Cut the Red! No, the Blue!",
        "Режь красный! Нет, синий!",
        "Have your sapper lift three enemy mines. They'll come in handy.",
        "Сними сапёром три чужие мины. В хозяйстве пригодятся.",
        3u, 4u
    },
    {
        AchievementId::MechSmokeScreen,
        "mech_smoke_screen",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Smoke Break",
        "Перекур",
        "Armor under fire? Pop smoke!",
        "Броня под огнём? Ставь дымы!",
        1u, 5u
    },
    {
        AchievementId::MechFlyHigh,
        "mech_fly_high",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Witness Me!",
        "Запомните меня!",
        "Pop a Fly and drop three enemies before it wears off.",
        "Прими «Флай» и уложи троих, пока не отпустило.",
        1u, 6u
    },
    {
        AchievementId::MechFireStarter,
        "mech_fire_starter",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Hans, Get the Flamethrower!",
        "Ханс, неси огнемёт!",
        "Burn an enemy. Lead can wait.",
        "Сожги врага. Свинец подождёт.",
        1u, 7u
    },
    {
        AchievementId::MechSpotterSniper,
        "mech_spotter_sniper",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Eye of Sauron",
        "Око Саурона",
        "Spot a target through binoculars, then pick it off with the Dragunov from long range.",
        "Засеки цель в бинокль и достань её из СВД с дальней дистанции.",
        1u, 8u
    },
    {
        AchievementId::MechGrenadeStrike,
        "mech_grenade_strike",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Holy Hand Grenade",
        "Святая граната Антиохийская",
        "One pin. At least three kills.",
        "Одна чека. Минимум трое убитых.",
        1u, 9u
    },
    {
        AchievementId::MechCleanHijack,
        "mech_clean_hijack",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Everybody Out!",
        "Освободите салон!",
        "Kill the enemy crew and drive off in their vehicle.",
        "Перебей вражеский экипаж и забери машину себе.",
        1u, 10u
    },

    // B. Hidden Secrets, Exploration & Replayability (8 -> Missions tab)
    {
        AchievementId::MissGhostsAndDemons,
        "miss_ghosts_and_demons",
        AchievementCategory::Missions,
        "mission_1|mission_2|mission_4",
        "Missions 1, 2, 4",
        "Миссии 1, 2, 4",
        "The Truth Is Out There",
        "Истина где-то рядом",
        "Three oddballs swear something unholy haunts these parts. Hear each of them out.",
        "Трое чудаков божатся, что в этих краях водится нечисть. Выслушай каждого.",
        3u, 11u
    },
    {
        AchievementId::MissM1Hermit,
        "miss_m1_hermit",
        AchievementCategory::Missions,
        "mission_1",
        "Mission 1",
        "Миссия 1",
        "Not a Fifth Wheel",
        "Пятый не лишний",
        "Not every survivor is thumbing a ride by the road.",
        "Не все выжившие стоят у дороги с поднятой рукой.",
        1u, 12u
    },
    {
        AchievementId::MissM3ContainerCar,
        "miss_m3_container_car",
        AchievementCategory::Missions,
        "mission_3",
        "Mission 3",
        "Миссия 3",
        "Baker Street Irregulars",
        "Сыщики с Бейкер-стрит",
        "Nobody listens to kids. Big mistake.",
        "Детей никто не слушает. А зря.",
        1u, 13u
    },
    {
        AchievementId::MissM4BothSides,
        "miss_m4_both_sides",
        AchievementCategory::Missions,
        "mission_4",
        "Mission 4",
        "Миссия 4",
        "A Fistful of Dollars",
        "За пригоршню долларов",
        "Win the gang war for both sides. Money's money.",
        "Выиграй войну банд за каждую из сторон. Деньги не пахнут.",
        2u, 14u
    },
    {
        AchievementId::MissM7LastTiger,
        "miss_m7_last_tiger",
        AchievementCategory::Missions,
        "mission_7",
        "Mission 7",
        "Миссия 7",
        "Endangered Species",
        "Красная книга",
        "Spot the big cat. No need to shoot.",
        "Найди полосатого. Стрелять не нужно.",
        1u, 15u
    },
    {
        AchievementId::MissM7Bm21Snatch,
        "miss_m7_bm21_snatch",
        AchievementCategory::Missions,
        "mission_7",
        "Mission 7",
        "Миссия 7",
        "Gone in 60 Seconds",
        "Угнать за 60 секунд",
        "Your prize is about to drive away. Don't blink.",
        "Тяжёлый трофей скоро уедет без тебя. Не зевай.",
        1u, 16u
    },
    {
        AchievementId::MissM8aPerfectCover,
        "miss_m8a_perfect_cover",
        AchievementCategory::Missions,
        "mission_8a",
        "Mission 8A",
        "Миссия 8A",
        "Act Natural",
        "Не вызывай подозрений",
        "Stay in character to the end. Not a single alarm.",
        "Играй роль до конца. Ни одной тревоги.",
        1u, 17u
    },
    {
        AchievementId::MissAllEndings,
        "miss_all_endings",
        AchievementCategory::Missions,
        "mission_9a|mission_9b",
        "Finale",
        "Финал",
        "War. War Never Changes.",
        "Война. Война никогда не меняется.",
        "See this story through to the end. Three times, three different ways.",
        "Доведи эту историю до конца. Трижды, и каждый раз по-другому.",
        3u, 18u
    },

    // C. Comedy & Mischief Gags (4 -> Missions tab, 1 -> General tab)
    {
        AchievementId::JokeTutFriendlyFire,
        "joke_tut_friendly_fire",
        AchievementCategory::Missions,
        "tutorial",
        "Tutorial",
        "Обучение",
        "Private Pyle",
        "Рядовой Куча",
        "Open fire on your own squad. The instructor will love it.",
        "Открой огонь по своим. Инструктор оценит.",
        1u, 19u
    },
    {
        AchievementId::JokeTutImpatientPilot,
        "joke_tut_impatient_pilot",
        AchievementCategory::Missions,
        "tutorial",
        "Tutorial",
        "Обучение",
        "Leeroy Jenkins!",
        "Лирой Дженкинс!",
        "Get in the helicopter first. Briefing later.",
        "Сначала садись в вертолёт. Инструктаж потом.",
        1u, 20u
    },
    {
        AchievementId::JokeM1EnjoyTheWalk,
        "joke_m1_enjoy_the_walk",
        AchievementCategory::Missions,
        "mission_1",
        "Mission 1",
        "Миссия 1",
        "Thanks, I'll Walk",
        "Спасибо, я пешком",
        "Who needs a ride when you have legs.",
        "Зачем машина, когда есть ноги.",
        1u, 21u
    },
    {
        AchievementId::JokeM7BeepingNoise,
        "joke_m7_beeping_noise",
        AchievementCategory::Missions,
        "mission_7",
        "Mission 7",
        "Миссия 7",
        "Schrödinger's Chopper",
        "Вертолёт Шрёдингера",
        "Unclaimed, full tank. So is it yours or not?",
        "Стоит ничейный, бак полный. Так он всё-таки твой или нет?",
        1u, 22u
    },
    {
        AchievementId::JokeToughChurch,
        "joke_tough_church",
        AchievementCategory::General,
        nullptr, nullptr, nullptr,
        "Power of Faith",
        "Сила веры",
        "Some buildings are built tougher than a bunker. Think you can bring one down? No reward.",
        "Некоторые здания построены лучше бункера. Сможешь снести? Награды не будет.",
        1u, 23u
    },
};

uint32_t Popcount32(uint32_t v) noexcept {
    uint32_t c = 0u;
    while (v != 0u) {
        v &= (v - 1u);
        ++c;
    }
    return c;
}

std::string EscapeJsonString(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8u);
    for (unsigned char c : in) {
        switch (c) {
            case '\"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[8]{};
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

// Minimal strict JSON scanner for our achievements & sidecar files (zero external deps).
class MiniJsonParser {
public:
    explicit MiniJsonParser(const std::string& text) : s_(text), pos_(0u) {}

    void SkipWs() noexcept {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            ++pos_;
        }
    }

    bool Consume(char ch) noexcept {
        SkipWs();
        if (pos_ < s_.size() && s_[pos_] == ch) {
            ++pos_;
            return true;
        }
        return false;
    }

    bool Peek(char ch) noexcept {
        SkipWs();
        return pos_ < s_.size() && s_[pos_] == ch;
    }

    bool ParseString(std::string& out) {
        SkipWs();
        if (pos_ >= s_.size() || s_[pos_] != '\"') {
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '\"') {
                return true;
            }
            if (c == '\\') {
                if (pos_ >= s_.size()) {
                    return false;
                }
                const char esc = s_[pos_++];
                switch (esc) {
                    case '\"': out.push_back('\"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos_ + 4u > s_.size()) {
                            return false;
                        }
                        uint32_t cp = 0u;
                        for (size_t i = 0u; i < 4u; ++i) {
                            const char h = s_[pos_++];
                            cp <<= 4u;
                            if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                            else return false;
                        }
                        if (cp < 0x80u) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800u) {
                            out.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        } else {
                            out.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
                            out.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        }
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool ParseBool(bool& out) noexcept {
        SkipWs();
        if (s_.compare(pos_, 4u, "true") == 0) {
            pos_ += 4u;
            out = true;
            return true;
        }
        if (s_.compare(pos_, 5u, "false") == 0) {
            pos_ += 5u;
            out = false;
            return true;
        }
        return false;
    }

    bool ParseUint64(uint64_t& out) noexcept {
        SkipWs();
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            return false;
        }
        uint64_t val = 0u;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) {
            const uint64_t digit = static_cast<uint64_t>(s_[pos_++] - '0');
            if (val > (UINT64_MAX - digit) / 10u) {
                return false;
            }
            val = val * 10u + digit;
        }
        out = val;
        return true;
    }

    bool SkipValue(int depth = 0) {
        if (depth > 32) {
            return false;
        }
        SkipWs();
        if (pos_ >= s_.size()) {
            return false;
        }
        const char c = s_[pos_];
        if (c == '\"') {
            std::string dummy;
            return ParseString(dummy);
        }
        if (c == '{') {
            ++pos_;
            if (Consume('}')) {
                return true;
            }
            while (true) {
                std::string key;
                if (!ParseString(key) || !Consume(':') || !SkipValue(depth + 1)) {
                    return false;
                }
                if (Consume('}')) {
                    return true;
                }
                if (!Consume(',')) {
                    return false;
                }
            }
        }
        if (c == '[') {
            ++pos_;
            if (Consume(']')) {
                return true;
            }
            while (true) {
                if (!SkipValue(depth + 1)) {
                    return false;
                }
                if (Consume(']')) {
                    return true;
                }
                if (!Consume(',')) {
                    return false;
                }
            }
        }
        if (s_.compare(pos_, 4u, "true") == 0) { pos_ += 4u; return true; }
        if (s_.compare(pos_, 5u, "false") == 0) { pos_ += 5u; return true; }
        if (s_.compare(pos_, 4u, "null") == 0) { pos_ += 4u; return true; }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            if (s_[pos_] == '-') ++pos_;
            if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            if (pos_ < s_.size() && s_[pos_] == '.') {
                ++pos_;
                while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            }
            if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
                ++pos_;
                if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
                while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) ++pos_;
            }
            return true;
        }
        return false;
    }

private:
    const std::string& s_;
    size_t pos_;
};

bool WriteFileAtomicUtf8(const std::wstring& path, const std::string& content) {
    if (path.empty()) {
        return false;
    }
    try {
        const std::filesystem::path dst(path);
        if (dst.has_parent_path()) {
            std::error_code ec;
            std::filesystem::create_directories(dst.parent_path(), ec);
        }
        const std::wstring tmpPath = path + L".tmp";
        {
            std::ofstream ofs(tmpPath.c_str(), std::ios::binary | std::ios::trunc);
            if (!ofs) {
                return false;
            }
            ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
            ofs.flush();
            if (!ofs.good()) {
                return false;
            }
        }
        if (!MoveFileExW(
                tmpPath.c_str(),
                path.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tmpPath.c_str());
            return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

enum class FileReadStatus {
    Ok,
    NotFound,
    IoError,
};

FileReadStatus ReadFileUtf8Status(const std::wstring& path, std::string& out, DWORD& outWin32Err) {
    out.clear();
    outWin32Err = ERROR_SUCCESS;
    if (path.empty()) {
        outWin32Err = ERROR_INVALID_PARAMETER;
        return FileReadStatus::IoError;
    }

    HANDLE hFile = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        outWin32Err = GetLastError();
        if (outWin32Err == ERROR_FILE_NOT_FOUND || outWin32Err == ERROR_PATH_NOT_FOUND) {
            return FileReadStatus::NotFound;
        }
        return FileReadStatus::IoError;
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart < 0) {
        outWin32Err = GetLastError();
        CloseHandle(hFile);
        return FileReadStatus::IoError;
    }

    constexpr LONGLONG kMaxJsonFileBytes = 16LL * 1024LL * 1024LL;
    if (fileSize.QuadPart > kMaxJsonFileBytes) {
        outWin32Err = ERROR_FILE_TOO_LARGE;
        CloseHandle(hFile);
        return FileReadStatus::IoError;
    }

    std::string buf;
    buf.reserve(static_cast<size_t>(fileSize.QuadPart));
    char chunk[4096];
    while (true) {
        DWORD bytesRead = 0;
        if (!ReadFile(hFile, chunk, sizeof(chunk), &bytesRead, nullptr)) {
            outWin32Err = GetLastError();
            CloseHandle(hFile);
            return FileReadStatus::IoError;
        }
        if (bytesRead == 0) {
            break;
        }
        if (buf.size() + bytesRead > static_cast<size_t>(kMaxJsonFileBytes)) {
            outWin32Err = ERROR_FILE_TOO_LARGE;
            CloseHandle(hFile);
            return FileReadStatus::IoError;
        }
        buf.append(chunk, bytesRead);
    }
    CloseHandle(hFile);

    // Strip optional UTF-8 BOM.
    if (buf.size() >= 3u &&
        static_cast<unsigned char>(buf[0]) == 0xEFu &&
        static_cast<unsigned char>(buf[1]) == 0xBBu &&
        static_cast<unsigned char>(buf[2]) == 0xBFu) {
        buf.erase(0u, 3u);
    }
    out = std::move(buf);
    return FileReadStatus::Ok;
}

bool ReadFileUtf8(const std::wstring& path, std::string& out) {
    DWORD ignoredErr = ERROR_SUCCESS;
    return ReadFileUtf8Status(path, out, ignoredErr) == FileReadStatus::Ok;
}

} // namespace

const AchievementDef* GetAchievementCatalog(uint32_t& outCount) noexcept {
    outCount = kAchievementCount;
    return kCatalog;
}

const AchievementDef* GetAchievementDef(AchievementId id) noexcept {
    const uint32_t idx = static_cast<uint32_t>(id);
    if (idx >= kAchievementCount) {
        return nullptr;
    }
    return &kCatalog[idx];
}

std::optional<AchievementId> FindAchievementByApiName(const std::string& apiName) noexcept {
    for (uint32_t i = 0u; i < kAchievementCount; ++i) {
        if (apiName == kCatalog[i].apiName) {
            return kCatalog[i].id;
        }
    }
    return std::nullopt;
}

const char* AchievementCategorySlug(AchievementCategory category) noexcept {
    switch (category) {
        case AchievementCategory::General:  return "general";
        case AchievementCategory::Missions: return "missions";
        default:                            return "general";
    }
}

std::wstring ResolveAchievementsProfileDirW() {
    PWSTR docsPath = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE, nullptr, &docsPath);
    if (SUCCEEDED(hr) && docsPath && docsPath[0] != L'\0') {
        std::wstring result(docsPath);
        CoTaskMemFree(docsPath);
        if (!result.empty() && result.back() != L'\\' && result.back() != L'/') {
            result.push_back(L'\\');
        }
        result += L"My Games\\soldiers-of-anarchy-bw";
        return result;
    }
    if (docsPath) {
        CoTaskMemFree(docsPath);
    }

    wchar_t userProfile[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"USERPROFILE", userProfile, MAX_PATH);
    if (n > 0u && n < MAX_PATH) {
        std::wstring result(userProfile, n);
        if (!result.empty() && result.back() != L'\\' && result.back() != L'/') {
            result.push_back(L'\\');
        }
        result += L"Documents\\My Games\\soldiers-of-anarchy-bw";
        return result;
    }

    wchar_t tempDir[MAX_PATH]{};
    const DWORD t = GetTempPathW(MAX_PATH, tempDir);
    if (t > 0u && t < MAX_PATH) {
        std::wstring result(tempDir, t);
        result += L"basov-works\\soldiers-of-anarchy-bw";
        return result;
    }
    return L"soldiers-of-anarchy-bw";
}

std::wstring ResolveDefaultAchievementsPathW() {
    std::wstring dir = ResolveAchievementsProfileDirW();
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') {
        dir.push_back(L'\\');
    }
    dir += L"achievements.json";
    return dir;
}

std::wstring BuildAchievementSidecarPathW(const std::wstring& savePath) {
    if (savePath.empty()) {
        return {};
    }
    return savePath + L".ach.json";
}

std::string WidePathToUtf8(const std::wstring& wide) {
    if (wide.empty() || wide.size() > static_cast<size_t>(INT_MAX)) {
        return {};
    }
    const int required = WideCharToMultiByte(
        CP_UTF8,
        0,
        wide.data(),
        static_cast<int>(wide.size()),
        nullptr,
        0,
        nullptr,
        nullptr
    );
    if (required <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(required), '\0');
    const int written = WideCharToMultiByte(
        CP_UTF8,
        0,
        wide.data(),
        static_cast<int>(wide.size()),
        out.data(),
        required,
        nullptr,
        nullptr
    );
    if (written <= 0) {
        return {};
    }
    out.resize(static_cast<size_t>(written));
    return out;
}

LocalJsonAchievementBackend::LocalJsonAchievementBackend(std::wstring storagePath)
    : storagePath_(std::move(storagePath)) {}

bool LocalJsonAchievementBackend::IsReadOnlyPreservation() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return readOnlyPreservation_;
}

void LocalJsonAchievementBackend::SetClockOverrideForTest(uint64_t unixEpochSec) noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    clockOverrideSec_ = unixEpochSec;
}

uint64_t LocalJsonAchievementBackend::CurrentUnixSeconds() const noexcept {
    if (clockOverrideSec_ != 0u) {
        return clockOverrideSec_;
    }
    const auto now = std::chrono::system_clock::now();
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    return (secs > 0) ? static_cast<uint64_t>(secs) : 0u;
}

std::string LocalJsonAchievementBackend::SerializeRecordsToJson(
    const AchievementRecord (&records)[kAchievementCount]
) {
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"schema_version\": " << kAchievementsSchemaVersion << ",\n";
    oss << "  \"achievements\": {\n";

    bool first = true;
    for (uint32_t i = 0u; i < kAchievementCount; ++i) {
        const AchievementRecord& rec = records[i];
        if (!rec.unlocked && rec.progress == 0u && rec.mask == 0u) {
            continue;
        }
        if (!first) {
            oss << ",\n";
        }
        first = false;
        oss << "    \"" << EscapeJsonString(kCatalog[i].apiName) << "\": { "
            << "\"unlocked\": " << (rec.unlocked ? "true" : "false")
            << ", \"unlocked_at\": " << rec.unlockedAt
            << ", \"progress\": " << rec.progress;
        if (rec.mask != 0u) {
            oss << ", \"mask\": " << rec.mask;
        }
        oss << " }";
    }

    if (!first) {
        oss << "\n";
    }
    oss << "  }\n";
    oss << "}\n";
    return oss.str();
}

bool LocalJsonAchievementBackend::ParseRecordsFromJson(
    const std::string& jsonText,
    AchievementRecord (&outRecords)[kAchievementCount]
) {
    AchievementRecord parsed[kAchievementCount]{};
    MiniJsonParser p(jsonText);
    if (!p.Consume('{')) {
        return false;
    }

    bool sawAchievements = false;
    uint64_t schemaVersion = kAchievementsSchemaVersion;

    if (!p.Consume('}')) {
        while (true) {
            std::string rootKey;
            if (!p.ParseString(rootKey) || !p.Consume(':')) {
                return false;
            }
            if (rootKey == "schema_version") {
                if (!p.ParseUint64(schemaVersion)) {
                    return false;
                }
            } else if (rootKey == "achievements") {
                sawAchievements = true;
                if (!p.Consume('{')) {
                    return false;
                }
                if (!p.Consume('}')) {
                    while (true) {
                        std::string apiName;
                        if (!p.ParseString(apiName) || !p.Consume(':')) {
                            return false;
                        }
                        if (!p.Consume('{')) {
                            return false;
                        }
                        AchievementRecord rec{};
                        if (!p.Consume('}')) {
                            while (true) {
                                std::string field;
                                if (!p.ParseString(field) || !p.Consume(':')) {
                                    return false;
                                }
                                if (field == "unlocked") {
                                    if (!p.ParseBool(rec.unlocked)) return false;
                                } else if (field == "unlocked_at") {
                                    if (!p.ParseUint64(rec.unlockedAt)) return false;
                                } else if (field == "progress") {
                                    uint64_t v = 0u;
                                    if (!p.ParseUint64(v)) return false;
                                    rec.progress = static_cast<uint32_t>(std::min<uint64_t>(v, UINT32_MAX));
                                } else if (field == "mask") {
                                    uint64_t v = 0u;
                                    if (!p.ParseUint64(v)) return false;
                                    rec.mask = static_cast<uint32_t>(std::min<uint64_t>(v, UINT32_MAX));
                                } else {
                                    if (!p.SkipValue()) return false;
                                }
                                if (p.Consume('}')) break;
                                if (!p.Consume(',')) return false;
                            }
                        }
                        const auto idOpt = FindAchievementByApiName(apiName);
                        if (idOpt.has_value()) {
                            const uint32_t idx = static_cast<uint32_t>(*idOpt);
                            const uint32_t pmax = kCatalog[idx].progressMax;
                            if (rec.mask != 0u) {
                                const uint32_t bits = Popcount32(rec.mask);
                                if (bits > rec.progress) {
                                    rec.progress = bits;
                                }
                            }
                            if (rec.unlocked && rec.progress < pmax) {
                                rec.progress = pmax;
                            }
                            if (rec.progress > pmax) {
                                rec.progress = pmax;
                            }
                            parsed[idx] = rec;
                        }
                        if (p.Consume('}')) break;
                        if (!p.Consume(',')) return false;
                    }
                }
            } else {
                if (!p.SkipValue()) {
                    return false;
                }
            }
            if (p.Consume('}')) {
                break;
            }
            if (!p.Consume(',')) {
                return false;
            }
        }
    }

    if (schemaVersion != kAchievementsSchemaVersion || !sawAchievements) {
        return false;
    }

    for (uint32_t i = 0u; i < kAchievementCount; ++i) {
        outRecords[i] = parsed[i];
    }
    return true;
}

bool LocalJsonAchievementBackend::Load() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string content;
    DWORD win32Err = ERROR_SUCCESS;
    const FileReadStatus status = ReadFileUtf8Status(storagePath_, content, win32Err);
    if (status == FileReadStatus::NotFound) {
        // Fresh profile with no file yet: reset in-memory records and allow writes.
        for (uint32_t i = 0u; i < kAchievementCount; ++i) {
            records_[i] = AchievementRecord{};
        }
        readOnlyPreservation_ = false;
        return true;
    }
    if (status == FileReadStatus::IoError) {
        readOnlyPreservation_ = true;
        BW_LOG_WARN(
            "Achievements: failed to read '%s' (win32=%lu); entering read-only preservation mode.",
            WidePathToUtf8(storagePath_).c_str(),
            static_cast<unsigned long>(win32Err)
        );
        return false;
    }
    AchievementRecord loaded[kAchievementCount]{};
    if (!ParseRecordsFromJson(content, loaded)) {
        readOnlyPreservation_ = true;
        BW_LOG_WARN(
            "Achievements: malformed or unsupported schema in '%s'; entering read-only preservation mode.",
            WidePathToUtf8(storagePath_).c_str()
        );
        return false;
    }
    for (uint32_t i = 0u; i < kAchievementCount; ++i) {
        records_[i] = loaded[i];
    }
    readOnlyPreservation_ = false;
    return true;
}

bool LocalJsonAchievementBackend::SaveLocked() const {
    if (readOnlyPreservation_) {
        return false;
    }
    const std::string json = SerializeRecordsToJson(records_);
    return WriteFileAtomicUtf8(storagePath_, json);
}

bool LocalJsonAchievementBackend::Save() {
    std::lock_guard<std::mutex> lock(mutex_);
    return SaveLocked();
}

bool LocalJsonAchievementBackend::Unlock(AchievementId id) {
    const uint32_t idx = static_cast<uint32_t>(id);
    if (idx >= kAchievementCount) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    AchievementRecord& rec = records_[idx];
    if (rec.unlocked) {
        return false;
    }
    rec.unlocked = true;
    rec.unlockedAt = CurrentUnixSeconds();
    if (rec.progress < kCatalog[idx].progressMax) {
        rec.progress = kCatalog[idx].progressMax;
    }
    if (readOnlyPreservation_) {
        BW_LOG_WARN(
            "Achievements: preserving existing '%s' (read-only mode); unlock for '%s' kept in memory only.",
            WidePathToUtf8(storagePath_).c_str(),
            kCatalog[idx].apiName
        );
    } else if (!SaveLocked()) {
        BW_LOG_WARN(
            "Achievements: failed to persist unlock for '%s' to '%s'.",
            kCatalog[idx].apiName,
            WidePathToUtf8(storagePath_).c_str()
        );
    }
    return true;
}

bool LocalJsonAchievementBackend::AddProgress(AchievementId id, uint32_t delta) {
    const uint32_t idx = static_cast<uint32_t>(id);
    if (idx >= kAchievementCount || delta == 0u) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    AchievementRecord& rec = records_[idx];
    if (rec.unlocked) {
        return false;
    }
    const uint32_t pmax = kCatalog[idx].progressMax;
    const uint64_t next = static_cast<uint64_t>(rec.progress) + static_cast<uint64_t>(delta);
    const uint32_t clamped = static_cast<uint32_t>(std::min<uint64_t>(next, pmax));
    const bool changed = (clamped != rec.progress);
    rec.progress = clamped;

    bool newlyUnlocked = false;
    if (rec.progress >= pmax) {
        rec.unlocked = true;
        rec.unlockedAt = CurrentUnixSeconds();
        newlyUnlocked = true;
    }
    if (changed || newlyUnlocked) {
        if (readOnlyPreservation_) {
            BW_LOG_WARN(
                "Achievements: preserving existing '%s' (read-only mode); progress for '%s' kept in memory only.",
                WidePathToUtf8(storagePath_).c_str(),
                kCatalog[idx].apiName
            );
        } else if (!SaveLocked()) {
            BW_LOG_WARN(
                "Achievements: failed to persist progress for '%s' to '%s'.",
                kCatalog[idx].apiName,
                WidePathToUtf8(storagePath_).c_str()
            );
        }
    }
    return newlyUnlocked;
}

bool LocalJsonAchievementBackend::SetBitmaskBit(AchievementId id, uint32_t bitIndex) {
    const uint32_t idx = static_cast<uint32_t>(id);
    if (idx >= kAchievementCount || bitIndex >= 32u) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    AchievementRecord& rec = records_[idx];
    if (rec.unlocked) {
        return false;
    }
    const uint32_t bit = 1u << bitIndex;
    if ((rec.mask & bit) != 0u) {
        return false;
    }
    rec.mask |= bit;
    const uint32_t pmax = kCatalog[idx].progressMax;
    const uint32_t count = Popcount32(rec.mask);
    rec.progress = std::min(count, pmax);

    bool newlyUnlocked = false;
    if (rec.progress >= pmax) {
        rec.unlocked = true;
        rec.unlockedAt = CurrentUnixSeconds();
        newlyUnlocked = true;
    }
    if (readOnlyPreservation_) {
        BW_LOG_WARN(
            "Achievements: preserving existing '%s' (read-only mode); bitmask update for '%s' kept in memory only.",
            WidePathToUtf8(storagePath_).c_str(),
            kCatalog[idx].apiName
        );
    } else if (!SaveLocked()) {
        BW_LOG_WARN(
            "Achievements: failed to persist bitmask for '%s' to '%s'.",
            kCatalog[idx].apiName,
            WidePathToUtf8(storagePath_).c_str()
        );
    }
    return newlyUnlocked;
}

bool LocalJsonAchievementBackend::IsUnlocked(AchievementId id) const {
    const uint32_t idx = static_cast<uint32_t>(id);
    if (idx >= kAchievementCount) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return records_[idx].unlocked;
}

AchievementRecord LocalJsonAchievementBackend::GetRecord(AchievementId id) const {
    const uint32_t idx = static_cast<uint32_t>(id);
    if (idx >= kAchievementCount) {
        return {};
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return records_[idx];
}

uint32_t LocalJsonAchievementBackend::GetUnlockedCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    uint32_t total = 0u;
    for (uint32_t i = 0u; i < kAchievementCount; ++i) {
        if (records_[i].unlocked) {
            ++total;
        }
    }
    return total;
}

std::string SerializeAchievementSidecarJson(const AchievementRunSidecar& sidecar) {
    std::ostringstream oss;
    oss << "{\n";
    oss << "  \"schema_version\": " << kAchievementsSchemaVersion << ",\n";
    oss << "  \"mission_leaf\": \"" << EscapeJsonString(sidecar.missionLeaf) << "\",\n";
    oss << "  \"save_size\": " << sidecar.saveSize << ",\n";
    oss << "  \"save_mtime\": " << sidecar.saveMtime << ",\n";
    oss << "  \"tainted\": " << (sidecar.tainted ? "true" : "false") << ",\n";
    oss << "  \"m4_decided_side\": " << sidecar.m4DecidedSide << ",\n";
    oss << "  \"m8a_alarm_raised\": " << (sidecar.m8aAlarmRaised ? "true" : "false") << ",\n";
    oss << "  \"player_placed_mine_ids\": [";
    for (size_t i = 0u; i < sidecar.playerPlacedMineIds.size(); ++i) {
        if (i > 0u) oss << ", ";
        oss << sidecar.playerPlacedMineIds[i];
    }
    oss << "],\n";
    oss << "  \"non_player_mine_ids\": [";
    for (size_t i = 0u; i < sidecar.nonPlayerMineIds.size(); ++i) {
        if (i > 0u) oss << ", ";
        oss << sidecar.nonPlayerMineIds[i];
    }
    oss << "],\n";
    oss << "  \"defused_mine_ids\": [";
    for (size_t i = 0u; i < sidecar.defusedMineIds.size(); ++i) {
        if (i > 0u) oss << ", ";
        oss << sidecar.defusedMineIds[i];
    }
    oss << "],\n";
    oss << "  \"hijack_candidate_unit_ids\": [";
    for (size_t i = 0u; i < sidecar.hijackCandidateUnitIds.size(); ++i) {
        if (i > 0u) oss << ", ";
        oss << sidecar.hijackCandidateUnitIds[i];
    }
    oss << "]\n";
    oss << "}\n";
    return oss.str();
}

bool ParseAchievementSidecarJson(const std::string& jsonText, AchievementRunSidecar& outSidecar) {
    AchievementRunSidecar parsed{};
    MiniJsonParser p(jsonText);
    if (!p.Consume('{')) {
        return false;
    }

    uint64_t schemaVersion = 0u;
    bool sawSchema = false;
    bool sawMissionLeaf = false;
    bool sawSaveSize = false;
    bool sawSaveMtime = false;
    bool sawTainted = false;
    bool sawM8aAlarm = false;
    if (!p.Consume('}')) {
        while (true) {
            std::string key;
            if (!p.ParseString(key) || !p.Consume(':')) {
                return false;
            }
            if (key == "schema_version") {
                if (!p.ParseUint64(schemaVersion)) return false;
                sawSchema = true;
            } else if (key == "mission_leaf") {
                if (!p.ParseString(parsed.missionLeaf)) return false;
                sawMissionLeaf = true;
            } else if (key == "save_size") {
                if (!p.ParseUint64(parsed.saveSize)) return false;
                sawSaveSize = true;
            } else if (key == "save_mtime") {
                if (!p.ParseUint64(parsed.saveMtime)) return false;
                sawSaveMtime = true;
            } else if (key == "tainted") {
                if (!p.ParseBool(parsed.tainted)) return false;
                sawTainted = true;
            } else if (key == "m4_decided_side") {
                uint64_t v = 0u;
                if (!p.ParseUint64(v)) return false;
                parsed.m4DecidedSide = static_cast<uint32_t>(std::min<uint64_t>(v, 2u));
            } else if (key == "m8a_alarm_raised") {
                if (!p.ParseBool(parsed.m8aAlarmRaised)) return false;
                sawM8aAlarm = true;
            } else if (key == "player_placed_mine_ids" ||
                       key == "non_player_mine_ids" ||
                       key == "defused_mine_ids" ||
                       key == "hijack_candidate_unit_ids") {
                auto& vec = (key == "player_placed_mine_ids")
                    ? parsed.playerPlacedMineIds
                    : ((key == "non_player_mine_ids")
                        ? parsed.nonPlayerMineIds
                        : ((key == "defused_mine_ids")
                            ? parsed.defusedMineIds
                            : parsed.hijackCandidateUnitIds));
                if (!p.Consume('[')) return false;
                if (!p.Consume(']')) {
                    while (true) {
                        uint64_t v = 0u;
                        if (!p.ParseUint64(v)) return false;
                        if (vec.size() >= kAchSidecarMaxIdListEntries || v > 0xFFFFFFFFull) {
                            return false;
                        }
                        vec.push_back(static_cast<uint32_t>(v));
                        if (p.Consume(']')) break;
                        if (!p.Consume(',')) return false;
                    }
                }
            } else {
                if (!p.SkipValue()) return false;
            }

            if (p.Consume('}')) break;
            if (!p.Consume(',')) return false;
        }
    }

    if (!sawSchema || schemaVersion != kAchievementsSchemaVersion ||
        !sawMissionLeaf || !sawSaveSize || !sawSaveMtime || !sawTainted || !sawM8aAlarm) {
        return false;
    }
    outSidecar = std::move(parsed);
    return true;
}

bool WriteAchievementSidecarFile(const std::wstring& sidecarPath, const AchievementRunSidecar& sidecar) {
    return WriteFileAtomicUtf8(sidecarPath, SerializeAchievementSidecarJson(sidecar));
}

bool ReadAchievementSidecarFile(const std::wstring& sidecarPath, AchievementRunSidecar& outSidecar) {
    std::string content;
    if (!ReadFileUtf8(sidecarPath, content)) {
        return false;
    }
    return ParseAchievementSidecarJson(content, outSidecar);
}

bool VerifySidecarFingerprint(
    const AchievementRunSidecar& sidecar,
    uint64_t actualSaveSize,
    uint64_t actualSaveMtime
) noexcept {
    if (sidecar.saveSize == 0u || actualSaveSize == 0u) {
        return false;
    }
    if (sidecar.saveSize != actualSaveSize) {
        return false;
    }
    // Allow minor NTFS/FAT timestamp quantization (~2 seconds = 20,000,000 100ns ticks).
    constexpr uint64_t kMaxMtimeDriftTicks = 20000000ull;
    const uint64_t diff = (sidecar.saveMtime >= actualSaveMtime)
        ? (sidecar.saveMtime - actualSaveMtime)
        : (actualSaveMtime - sidecar.saveMtime);
    return diff <= kMaxMtimeDriftTicks;
}

std::string NormalizeMissionLeaf(const std::string& rawPath) {
    if (rawPath.empty()) {
        return {};
    }
    size_t start = rawPath.find_last_of("\\/");
    start = (start == std::string::npos) ? 0u : (start + 1u);
    std::string leaf = rawPath.substr(start);
    const size_t dot = leaf.find_last_of('.');
    if (dot != std::string::npos) {
        leaf.resize(dot);
    }
    for (char& c : leaf) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return leaf;
}

bool IsOfficialCampaignLeaf(const std::string& leaf) noexcept {
    static constexpr const char* kCampaignLeaves[] = {
        "mission_1",  "mission_2",  "mission_3",  "mission_4",
        "mission_5a", "mission_5b", "mission_6a", "mission_6b",
        "mission_7",  "mission_8a", "mission_8b", "mission_9a", "mission_9b",
    };
    for (const char* k : kCampaignLeaves) {
        if (leaf == k) {
            return true;
        }
    }
    return false;
}

bool IsOfficialCampaignOrTutorialLeaf(const std::string& leaf) noexcept {
    return leaf == "tutorial" || IsOfficialCampaignLeaf(leaf);
}

} // namespace bw
