#include "core/ConfigManager.hpp"
#include "core/JsonParser.hpp"

#include <shlobj.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <sstream>

namespace cadence {

namespace {

std::string EscapeJson(std::string_view s) {
    return JsonQuote(s);
}

template <typename T>
T GetNum(const JsonObject& obj, const std::string& key, T fallback) {
    auto it = obj.find(key);
    if (it != obj.end() && it->second.IsNumber()) {
        const double d = it->second.AsDouble();
        if (!std::isfinite(d)) return fallback;
        const double lo = static_cast<double>(std::numeric_limits<T>::lowest());
        const double hi = static_cast<double>(std::numeric_limits<T>::max());
        return static_cast<T>(std::clamp(d, lo, hi));
    }
    return fallback;
}

bool GetBool(const JsonObject& obj, const std::string& key, bool fallback) {
    auto it = obj.find(key);
    if (it != obj.end() && it->second.IsBool()) {
        return it->second.AsBool();
    }
    return fallback;
}

std::string GetStr(const JsonObject& obj, const std::string& key, const std::string& fallback) {
    auto it = obj.find(key);
    if (it != obj.end() && it->second.IsString()) {
        return it->second.AsString();
    }
    return fallback;
}

std::string WriteHotkey(const HotkeyBinding& hk) {
    return std::format(R"({{"source":{},"code":{}}})", static_cast<int>(hk.source), hk.code);
}

HotkeyBinding ReadHotkey(const JsonObject& obj, const std::string& key, HotkeyBinding fallback) {
    auto it = obj.find(key);
    if (it != obj.end() && it->second.IsObject()) {
        const auto& o = it->second.AsObject();
        HotkeyBinding hk{};
        hk.source = static_cast<HotkeySource>(std::clamp(GetNum<int>(o, "source", 0), 0, 1));
        hk.code   = static_cast<uint16_t>(std::clamp(GetNum<int>(o, "code", fallback.code), 1, 254));
        return hk;
    }
    return fallback;
}

std::string WriteCps(const CpsConfig& c) {
    std::string pts = "[";
    const size_t nPts = std::min(c.lockPoints.size(), kMaxClickPoints);
    for (size_t i = 0; i < nPts; ++i) {
        if (i > 0) pts += ",";
        const auto& p = c.lockPoints[i];
        double xp = std::isfinite(p.xPct) ? std::clamp(p.xPct, 0.0, 1.0) : 0.5;
        double yp = std::isfinite(p.yPct) ? std::clamp(p.yPct, 0.0, 1.0) : 0.5;
        if (xp == 0.0) xp = 0.0;
        if (yp == 0.0) yp = 0.0;
        pts += std::format(R"({{"x":{},"y":{},"xPct":{:.4f},"yPct":{:.4f}}})", p.x, p.y, xp, yp);
    }
    pts += "]";

    return std::format(
        R"({{"rateCps":{:.2f},"displayAsMs":{},"button":{},"altKeyEnabled":{},"altKeyVk":{},"pattern":{},"burstCount":{},"burstCooldownMs":{},"holdDurationMs":{},"jitterEnabled":{},"jitterMs":{:.2f},"naturalRhythm":{},"activation":{},"hotkey":{},"cursorMode":{},"coordSpace":{},"lockX":{},"lockY":{},"lockPoints":{},"clickRadiusPx":{},"lockedMicroWiggle":{},"hoverSettle":{},"stopOnMouseMove":{},"limitMode":{},"limitValue":{}}})",
        c.rateCps,
        c.displayAsMs ? "true" : "false",
        static_cast<int>(c.button),
        c.altKeyEnabled ? "true" : "false",
        c.altKeyVk,
        static_cast<int>(c.pattern),
        c.burstCount,
        c.burstCooldownMs,
        c.holdDurationMs,
        c.jitterEnabled ? "true" : "false",
        c.jitterMs,
        c.naturalRhythm ? "true" : "false",
        static_cast<int>(c.activation),
        WriteHotkey(c.hotkey),
        static_cast<int>(c.cursorMode),
        static_cast<int>(c.coordSpace),
        c.lockX,
        c.lockY,
        pts,
        c.clickRadiusPx,
        c.lockedMicroWiggle ? "true" : "false",
        c.hoverSettle ? "true" : "false",
        c.stopOnMouseMove ? "true" : "false",
        static_cast<int>(c.limitMode),
        c.limitValue
    );
}

void ReadCps(const JsonObject& o, CpsConfig& c) {
    c.rateCps           = std::clamp(GetNum<double>(o, "rateCps", c.rateCps), 0.5, 500.0);
    c.displayAsMs       = GetBool(o, "displayAsMs", c.displayAsMs);
    c.button            = static_cast<MouseButton>(std::clamp(GetNum<int>(o, "button", 0), 0, 2));
    c.altKeyEnabled     = GetBool(o, "altKeyEnabled", c.altKeyEnabled);
    if (const int altVk = GetNum<int>(o, "altKeyVk", c.altKeyVk); altVk >= 1 && altVk <= 254) {
        c.altKeyVk = static_cast<uint16_t>(altVk);
    }
    c.pattern           = static_cast<ClickPattern>(std::clamp(GetNum<int>(o, "pattern", 0), 0, 4));
    c.burstCount        = std::clamp(GetNum<uint32_t>(o, "burstCount", c.burstCount), 2u, 20u);
    c.burstCooldownMs   = std::clamp(GetNum<uint32_t>(o, "burstCooldownMs", c.burstCooldownMs), 10u, 5000u);
    c.holdDurationMs    = std::clamp(GetNum<uint32_t>(o, "holdDurationMs", c.holdDurationMs), 1u, 250u);
    c.jitterEnabled     = GetBool(o, "jitterEnabled", c.jitterEnabled);
    c.jitterMs          = std::clamp(GetNum<double>(o, "jitterMs", c.jitterMs), 0.5, 50.0);
    c.naturalRhythm     = GetBool(o, "naturalRhythm", c.naturalRhythm);
    c.activation        = static_cast<ActivationMode>(std::clamp(GetNum<int>(o, "activation", 0), 0, 1));
    c.hotkey            = ReadHotkey(o, "hotkey", c.hotkey);
    c.cursorMode        = static_cast<CursorMode>(std::clamp(GetNum<int>(o, "cursorMode", 0), 0, 1));
    c.coordSpace        = static_cast<CoordSpace>(std::clamp(GetNum<int>(o, "coordSpace", 0), 0, 1));
    // Keep coordinates far inside int32 range so screen-space math can never overflow
    constexpr int32_t kCoordLimit = 1'000'000;
    c.lockX             = std::clamp(GetNum<int32_t>(o, "lockX", c.lockX), -kCoordLimit, kCoordLimit);
    c.lockY             = std::clamp(GetNum<int32_t>(o, "lockY", c.lockY), -kCoordLimit, kCoordLimit);
    if (auto it = o.find("lockPoints"); it != o.end() && it->second.IsArray()) {
        std::vector<ClickPoint> pts;
        for (const auto& item : it->second.AsArray()) {
            if (pts.size() >= kMaxClickPoints) break;
            if (!item.IsObject()) continue;
            const auto& po = item.AsObject();
            ClickPoint pt{};
            pt.x    = std::clamp(GetNum<int32_t>(po, "x", c.lockX), -kCoordLimit, kCoordLimit);
            pt.y    = std::clamp(GetNum<int32_t>(po, "y", c.lockY), -kCoordLimit, kCoordLimit);
            pt.xPct = std::clamp(GetNum<double>(po, "xPct", 0.5), 0.0, 1.0);
            pt.yPct = std::clamp(GetNum<double>(po, "yPct", 0.5), 0.0, 1.0);
            if (pt.xPct == 0.0) pt.xPct = 0.0;
            if (pt.yPct == 0.0) pt.yPct = 0.0;
            pts.push_back(pt);
        }
        c.lockPoints = std::move(pts);
    }
    c.clickRadiusPx     = std::clamp(GetNum<uint32_t>(o, "clickRadiusPx", c.clickRadiusPx), 0u, 20u);
    c.lockedMicroWiggle = GetBool(o, "lockedMicroWiggle", c.lockedMicroWiggle);
    c.hoverSettle       = GetBool(o, "hoverSettle", c.hoverSettle);
    c.stopOnMouseMove   = GetBool(o, "stopOnMouseMove", c.stopOnMouseMove);
    c.limitMode         = static_cast<RepeatLimitMode>(std::clamp(GetNum<int>(o, "limitMode", 0), 0, 2));
    c.limitValue        = std::clamp(GetNum<uint32_t>(o, "limitValue", c.limitValue), 1u, 1000000u);
}

std::string WriteKps(const KpsConfig& k) {
    std::string seq = "[";
    for (size_t i = 0; i < k.sequenceVks.size(); ++i) {
        if (i > 0) seq += ",";
        seq += std::to_string(k.sequenceVks[i]);
    }
    seq += "]";

    return std::format(
        R"({{"rateKps":{:.2f},"displayAsMs":{},"inputMode":{},"targetVk":{},"modCtrl":{},"modShift":{},"modAlt":{},"sequenceVks":{},"pressDurationMs":{},"holdCycleMs":{},"gapCycleMs":{},"jitterEnabled":{},"jitterMs":{:.2f},"naturalRhythm":{},"dispatchMethod":{},"activation":{},"hotkey":{},"releaseOnStop":{},"limitMode":{},"limitValue":{}}})",
        k.rateKps,
        k.displayAsMs ? "true" : "false",
        static_cast<int>(k.inputMode),
        k.targetVk,
        k.modCtrl ? "true" : "false",
        k.modShift ? "true" : "false",
        k.modAlt ? "true" : "false",
        seq,
        k.pressDurationMs,
        k.holdCycleMs,
        k.gapCycleMs,
        k.jitterEnabled ? "true" : "false",
        k.jitterMs,
        k.naturalRhythm ? "true" : "false",
        static_cast<int>(k.dispatchMethod),
        static_cast<int>(k.activation),
        WriteHotkey(k.hotkey),
        k.releaseOnStop ? "true" : "false",
        static_cast<int>(k.limitMode),
        k.limitValue
    );
}

void ReadKps(const JsonObject& o, KpsConfig& k) {
    k.rateKps         = std::clamp(GetNum<double>(o, "rateKps", k.rateKps), 0.5, 500.0);
    k.displayAsMs     = GetBool(o, "displayAsMs", k.displayAsMs);
    k.inputMode       = static_cast<KeyInputMode>(std::clamp(GetNum<int>(o, "inputMode", 0), 0, 3));
    k.targetVk        = static_cast<uint16_t>(std::clamp(GetNum<int>(o, "targetVk", k.targetVk), 1, 254));
    k.modCtrl         = GetBool(o, "modCtrl", k.modCtrl);
    k.modShift        = GetBool(o, "modShift", k.modShift);
    k.modAlt          = GetBool(o, "modAlt", k.modAlt);
    if (auto it = o.find("sequenceVks"); it != o.end() && it->second.IsArray()) {
        std::vector<uint16_t> seq;
        for (const auto& item : it->second.AsArray()) {
            if (seq.size() >= kMaxSequenceKeys) break; // Same limit as the UI
            if (item.IsNumber()) {
                // Range-check the double BEFORE converting (out-of-range float->int casts are UB)
                const double d = item.AsDouble();
                if (d >= 1.0 && d <= 254.0) seq.push_back(static_cast<uint16_t>(d));
            }
        }
        if (!seq.empty()) k.sequenceVks = std::move(seq);
    }
    k.pressDurationMs = std::clamp(GetNum<uint32_t>(o, "pressDurationMs", k.pressDurationMs), 1u, 500u);
    k.holdCycleMs     = std::clamp(GetNum<uint32_t>(o, "holdCycleMs", k.holdCycleMs), 20u, 60000u);
    k.gapCycleMs      = std::clamp(GetNum<uint32_t>(o, "gapCycleMs", k.gapCycleMs), 10u, 60000u);
    k.jitterEnabled   = GetBool(o, "jitterEnabled", k.jitterEnabled);
    k.jitterMs        = std::clamp(GetNum<double>(o, "jitterMs", k.jitterMs), 0.5, 50.0);
    k.naturalRhythm   = GetBool(o, "naturalRhythm", k.naturalRhythm);
    k.dispatchMethod  = static_cast<KeyDispatchMethod>(std::clamp(GetNum<int>(o, "dispatchMethod", 0), 0, 1));
    k.activation      = static_cast<ActivationMode>(std::clamp(GetNum<int>(o, "activation", 1), 0, 1));
    k.hotkey          = ReadHotkey(o, "hotkey", k.hotkey);
    k.releaseOnStop   = GetBool(o, "releaseOnStop", k.releaseOnStop);
    k.limitMode       = static_cast<RepeatLimitMode>(std::clamp(GetNum<int>(o, "limitMode", 0), 0, 2));
    k.limitValue      = std::clamp(GetNum<uint32_t>(o, "limitValue", k.limitValue), 1u, 1000000u);
}

std::string WriteProfileObj(const Profile& p) {
    return std::format(
        R"({{"id":{},"name":{},"mode":{},"cps":{},"kps":{},"robloxTarget":{},"quickSlot":{}}})",
        EscapeJson(p.id),
        EscapeJson(p.name),
        static_cast<int>(p.mode),
        WriteCps(p.cps),
        WriteKps(p.kps),
        p.robloxTarget ? "true" : "false",
        p.quickSlot
    );
}

bool ReadProfileObj(const JsonObject& o, Profile& p) {
    p.id           = GetStr(o, "id", "");
    p.name         = GetStr(o, "name", "Unnamed");
    if (p.id.empty()) p.id = p.name;
    p.mode         = static_cast<OperatingMode>(std::clamp(GetNum<int>(o, "mode", 0), 0, 1));
    p.robloxTarget = GetBool(o, "robloxTarget", false);
    p.quickSlot    = static_cast<uint8_t>(std::clamp(GetNum<int>(o, "quickSlot", 0), 0, 9));
    if (auto it = o.find("cps"); it != o.end() && it->second.IsObject()) ReadCps(it->second.AsObject(), p.cps);
    if (auto it = o.find("kps"); it != o.end() && it->second.IsObject()) ReadKps(it->second.AsObject(), p.kps);
    return true;
}

// Upgrades an older config object in place, one step per format version, and returns the new version.
// Example for a future bump to v2:  if (version < 2) { /* convert v1 fields */ version = 2; }
int MigrateConfig(JsonObject& /*config*/, int version) {
    return version;
}

} // namespace

std::wstring_view DescribeConfigLoadError(ConfigLoadError error) noexcept {
    switch (error) {
        case ConfigLoadError::NotFound:    return L"No settings file yet";
        case ConfigLoadError::TooLarge:    return L"Settings file is too large";
        case ConfigLoadError::ReadFailed:  return L"Settings file could not be read";
        case ConfigLoadError::ParseFailed: return L"Settings file is damaged";
    }
    return L"Settings file could not be loaded";
}

std::filesystem::path ConfigManager::DefaultConfigPath() {
    PWSTR appData = nullptr;
    std::filesystem::path base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        base = appData;
        CoTaskMemFree(appData);
    } else {
        base = std::filesystem::current_path();
    }
    return base / L"Cadence" / L"config.json";
}

std::string ConfigManager::Serialize(const AppConfig& config) {
    const auto& s = config.settings;
    std::string settingsJson = std::format(
        R"({{"hybridQpcTimer":{},"disablePowerThrottle":{},"mmcssPriority":{},"stopOnSelfFocus":{},"targetWindowLock":{},"targetAutoRoblox":{},"targetProcessName":{},"robloxMode":{},"targetFps":{},"frameSafeGuard":{},"parallelCpsKps":{},"miniHudEnabled":{},"miniHudCorner":{},"audioTickEnabled":{},"keepAliveEnabled":{},"keepAliveIntervalMin":{},"keepAliveVk":{},"minimizeToTray":{},"alwaysOnTop":{},"checkForUpdates":{},"panicHotkey":{},"macrosOnStart":{},"macroToggleHotkey":{},"showMacros":{}}})",
        s.hybridQpcTimer ? "true" : "false",
        s.disablePowerThrottle ? "true" : "false",
        s.mmcssPriority ? "true" : "false",
        s.stopOnSelfFocus ? "true" : "false",
        s.targetWindowLock ? "true" : "false",
        s.targetAutoRoblox ? "true" : "false",
        EscapeJson(s.targetProcessName),
        s.robloxMode ? "true" : "false",
        SanitizeTargetFps(s.targetFps),
        s.frameSafeGuard ? "true" : "false",
        s.parallelCpsKps ? "true" : "false",
        s.miniHudEnabled ? "true" : "false",
        static_cast<int>(s.miniHudCorner),
        s.audioTickEnabled ? "true" : "false",
        s.keepAliveEnabled ? "true" : "false",
        s.keepAliveIntervalMin,
        s.keepAliveVk,
        s.minimizeToTray ? "true" : "false",
        s.alwaysOnTop ? "true" : "false",
        s.checkForUpdates ? "true" : "false",
        WriteHotkey(s.panicHotkey),
        s.macrosOnStart ? "true" : "false",
        WriteHotkey(s.macroToggleHotkey),
        s.showMacros ? "true" : "false"
    );

    std::string profilesJson = "[";
    for (size_t i = 0; i < config.profiles.size(); ++i) {
        if (i > 0) profilesJson += ",\n    ";
        profilesJson += WriteProfileObj(config.profiles[i]);
    }
    profilesJson += "]";

    return std::format(
        "{{\n  \"version\": {},\n  \"activeMode\": {},\n  \"activeProfileId\": {},\n  \"cps\": {},\n  \"kps\": {},\n  \"settings\": {},\n  \"profiles\": [\n    {}\n  ]\n}}\n",
        kConfigVersion,
        static_cast<int>(config.activeMode),
        EscapeJson(config.activeProfileId),
        WriteCps(config.cps),
        WriteKps(config.kps),
        settingsJson,
        profilesJson.substr(1, profilesJson.size() - 2)
    );
}

bool ConfigManager::Deserialize(const std::string& jsonText, AppConfig& outConfig) {
    JsonParser parser(jsonText);
    JsonValue root;
    if (!parser.Parse(root) || !root.IsObject()) {
        return false;
    }
    auto& o = std::get<JsonObject>(root.data);

    // Files without a version field predate versioning and use the v1 layout
    const int fileVersion = std::max(1, GetNum<int>(o, "version", 1));
    outConfig.loadedVersion = (fileVersion < kConfigVersion) ? MigrateConfig(o, fileVersion) : fileVersion;

    outConfig.activeMode      = static_cast<OperatingMode>(std::clamp(GetNum<int>(o, "activeMode", 0), 0, 1));
    outConfig.activeProfileId = GetStr(o, "activeProfileId", "default");

    if (auto it = o.find("cps"); it != o.end() && it->second.IsObject()) {
        ReadCps(it->second.AsObject(), outConfig.cps);
    }
    if (auto it = o.find("kps"); it != o.end() && it->second.IsObject()) {
        ReadKps(it->second.AsObject(), outConfig.kps);
    }
    if (auto it = o.find("settings"); it != o.end() && it->second.IsObject()) {
        const auto& so = it->second.AsObject();
        outConfig.settings.hybridQpcTimer       = GetBool(so, "hybridQpcTimer", true);
        outConfig.settings.disablePowerThrottle = GetBool(so, "disablePowerThrottle", true);
        outConfig.settings.mmcssPriority        = GetBool(so, "mmcssPriority", true);
        outConfig.settings.stopOnSelfFocus      = GetBool(so, "stopOnSelfFocus", true);
        outConfig.settings.targetWindowLock     = GetBool(so, "targetWindowLock", false);
        outConfig.settings.targetAutoRoblox     = GetBool(so, "targetAutoRoblox", false);
        outConfig.settings.targetProcessName    = GetStr(so, "targetProcessName", "");
        outConfig.settings.robloxMode           = GetBool(so, "robloxMode", false);
        outConfig.settings.targetFps            = SanitizeTargetFps(GetNum<uint32_t>(so, "targetFps", 60u));
        outConfig.settings.frameSafeGuard       = GetBool(so, "frameSafeGuard", false);
        outConfig.settings.parallelCpsKps       = GetBool(so, "parallelCpsKps", false);
        outConfig.settings.miniHudEnabled       = GetBool(so, "miniHudEnabled", false);
        outConfig.settings.miniHudCorner        = static_cast<HudCorner>(std::clamp(GetNum<int>(so, "miniHudCorner", 1), 0, 3));
        outConfig.settings.audioTickEnabled     = GetBool(so, "audioTickEnabled", false);
        outConfig.settings.keepAliveEnabled     = GetBool(so, "keepAliveEnabled", false);
        outConfig.settings.keepAliveIntervalMin = std::clamp(GetNum<uint32_t>(so, "keepAliveIntervalMin", 12u), 1u, 60u);
        const int kaVk = GetNum<int>(so, "keepAliveVk", VK_SPACE);
        outConfig.settings.keepAliveVk          = (kaVk >= 1 && kaVk <= 254) ? static_cast<uint16_t>(kaVk) : static_cast<uint16_t>(VK_SPACE);
        outConfig.settings.minimizeToTray       = GetBool(so, "minimizeToTray", true);
        outConfig.settings.alwaysOnTop          = GetBool(so, "alwaysOnTop", false);
        outConfig.settings.checkForUpdates      = GetBool(so, "checkForUpdates", true);
        outConfig.settings.panicHotkey          = ReadHotkey(so, "panicHotkey", outConfig.settings.panicHotkey);
        outConfig.settings.macrosOnStart        = GetBool(so, "macrosOnStart", false);
        outConfig.settings.macroToggleHotkey    = ReadHotkey(so, "macroToggleHotkey", outConfig.settings.macroToggleHotkey);
        outConfig.settings.showMacros           = GetBool(so, "showMacros", false);
    }
    if (auto it = o.find("profiles"); it != o.end() && it->second.IsArray()) {
        outConfig.profiles.clear();
        for (const auto& pv : it->second.AsArray()) {
            if (pv.IsObject()) {
                Profile p{};
                if (ReadProfileObj(pv.AsObject(), p)) {
                    outConfig.profiles.push_back(std::move(p));
                }
            }
        }
    }
    return true;
}

std::string ConfigManager::SerializeProfile(const Profile& profile) {
    return WriteProfileObj(profile);
}

bool ConfigManager::DeserializeProfile(const std::string& jsonText, Profile& outProfile) {
    JsonParser parser(jsonText);
    JsonValue root;
    if (!parser.Parse(root) || !root.IsObject()) {
        return false;
    }
    return ReadProfileObj(root.AsObject(), outProfile);
}

std::expected<void, ConfigLoadError> ConfigManager::LoadFromFile(const std::filesystem::path& path, AppConfig& outConfig) {
    constexpr uintmax_t kMaxConfigBytes = 2 * 1024 * 1024; // 2 MB cap against memory DoS
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return std::unexpected(ec ? ConfigLoadError::ReadFailed : ConfigLoadError::NotFound);
    }
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec) return std::unexpected(ConfigLoadError::ReadFailed);
    if (sz == 0) return std::unexpected(ConfigLoadError::ParseFailed);
    if (sz > kMaxConfigBytes) return std::unexpected(ConfigLoadError::TooLarge);

    std::ifstream in(path, std::ios::binary);
    if (!in) return std::unexpected(ConfigLoadError::ReadFailed);
    std::string buf(static_cast<size_t>(sz), '\0');
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    if (!in && !in.eof()) return std::unexpected(ConfigLoadError::ReadFailed);
    buf.resize(static_cast<size_t>(in.gcount()));

    // Parse into a copy so a damaged file never leaves a half-applied config behind
    AppConfig parsed = outConfig;
    if (!Deserialize(buf, parsed)) {
        return std::unexpected(ConfigLoadError::ParseFailed);
    }
    outConfig = std::move(parsed);
    return {};
}

std::optional<std::filesystem::path> ConfigManager::BackupFile(const std::filesystem::path& path) {
    std::filesystem::path backup = path;
    backup += L".bak";
    std::error_code ec;
    std::filesystem::copy_file(path, backup, std::filesystem::copy_options::overwrite_existing, ec);
    if (ec) {
        return std::nullopt;
    }
    return backup;
}

bool ConfigManager::SaveToFile(const std::filesystem::path& path, const AppConfig& config) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::filesystem::path tmpPath = path;
    tmpPath += L".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        const std::string payload = Serialize(config);
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        out.flush();
        if (!out.good()) {
            out.close();
            std::filesystem::remove(tmpPath, ec);
            return false;
        }
    }
    if (MoveFileExW(tmpPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
    return true;
}

} // namespace cadence
