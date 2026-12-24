#include "settings.hpp"

#include <RED4ext/CName.hpp>
#include <RED4ext/CString.hpp>
#include <RED4ext/Scripting/Natives/Generated/EInputKey.hpp>
#include <Windows.h>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace
{
// Layout of the public Mod Settings 0.2.31 C++ API (AddVariable / ApiVersion).
// Its runtime queues pointers to each descriptor and retains the shared callback.
union SettingValue { bool b; uint32_t u32; int32_t i32; float f32; RED4ext::CName name; };
using SettingCallback = std::function<void(RED4ext::CName, RED4ext::CName, SettingValue)>;
struct SettingDependency
{
    RED4ext::CName className, propertyName;
    RED4ext::CString value;
    void* variable = nullptr;
};
struct SettingVariable
{
    const char* modName;
    const char* className;
    const char* categoryName;
    const char* propertyName;
    RED4ext::CName type;
    const char* displayName;
    const char* description;
    uint32_t order;
    SettingValue defaultValue, stepValue, minValue, maxValue;
    std::shared_ptr<SettingCallback> callback;
    SettingDependency dependency;
};
static_assert(sizeof(SettingValue) == 8 && sizeof(SettingDependency) == 56);
static_assert(offsetof(SettingVariable, callback) == 96 && sizeof(SettingVariable) == 168);

constexpr uint32_t SettingsApiVersion = 1;
constexpr int IntervalIndex = cvdc::ShortcutCount;
constexpr int LimitIndex = IntervalIndex + 1;
constexpr size_t FirstToggle = LimitIndex + 1;
constexpr int32_t MaxIntervalSeconds = 300;
constexpr int32_t MaxLimitGb = 5000;
constexpr size_t RejectMissingRendererIdIndex = FirstToggle + cvdc::CaptureSelection::Count;
constexpr size_t SettingCount = RejectMissingRendererIdIndex + 1;
static_assert(SettingCount < 32);
constexpr std::array<int, FirstToggle> Defaults{VK_F8, VK_F10, VK_F11, 10, 50};
constexpr std::array<const char*, FirstToggle> Properties{
    "NormalCapture", "ToggleSeries", "CancelCapture", "IntervalSeconds", "StorageLimitGb"};
constexpr std::array<const char*, FirstToggle> Labels{
    "Single capture", "Start / stop series", "Cancel current capture", "Interval (seconds)", "Capture storage limit (GB)"};
constexpr std::array<const char*, FirstToggle> Descriptions{
    "Save the selected outputs.", "Start or stop automatic captures during gameplay.",
    "Cancel the capture currently in progress.",
    "0 = try each new game frame when idle. 1-300 = seconds between attempts.",
    "1-5000 GB total, including the next capture. 1 GB = 1,000,000,000 bytes."};
struct BoolSetting
{
    const char* property;
    const char* label;
    bool defaultValue;
    const char* description = "Include this output in single captures and series.";
};
constexpr std::array<BoolSetting, cvdc::CaptureSelection::Count> OutputSettings{{
    {"SaveNativeRgb", "Native RGB", true},
    {"SaveNativeDepth", "Native depth", true},
    {"SaveNativeMask", "Native NPC mask", true},
    {"SavePostRgb", "Post-DLSS RGB", true},
    {"SavePostDepth", "Post-DLSS depth", true},
    {"SavePostMask", "Post-DLSS NPC mask", true},
    {"SavePose2d", "Post-DLSS 2D keypoints", false},
    {"SavePose3d", "Post-DLSS 3D keypoints", true},
    {"SaveDlssInput", "DLSS input depth", false},
    {"SaveModifyDepth", "ModifyDepth audit", false},
    {"SaveDepthJournal", "Depth operations journal", false},
    {"SaveCameraCheck", "Camera reprojection check", false},
    {"SavePoseCheck", "Post-DLSS skeleton overlay", false},
    {"SaveRawPose", "Raw animation pose and static rigs", false},
    {"SaveSkinningDetails", "Skinning verification details", false},
    {"SaveMaskDetails", "Mask and draw-owner details", false},
    {"SaveCameraDetails", "Raw renderer camera data", false},
    {"SaveRendererId", "Experimental renderer ID (native)", false,
        "Save partial NPC renderer tags at native resolution in single captures and series."},
    {"SavePostRendererId", "Experimental renderer ID (Post-DLSS)", false,
        "Save partial renderer tags mapped to the post-DLSS resolution with a depth check."},
}};
constexpr BoolSetting RejectMissingRendererIdSetting{
    "RejectMissingRendererId", "Skip capture if a selected renderer ID mask is missing", false,
    "Skip the entire capture when a selected experimental renderer ID mask is unavailable. The reason is logged and a series continues."};

const BoolSetting& ToggleSetting(size_t index)
{
    return index == RejectMissingRendererIdIndex ? RejectMissingRendererIdSetting : OutputSettings[index - FirstToggle];
}

std::mutex g_settingsMutex;
std::array<int, FirstToggle> g_values = Defaults;
cvdc::CaptureSelection g_selection;
uint32_t g_received = 0;
bool g_acceptSettings = false;
bool g_savedLimitValid = false;
int32_t g_expectedLimitGb = Defaults[LimitIndex];
std::jthread g_registration;

std::string_view Trim(std::string_view text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

bool EqualIniName(std::string_view lhs, std::string_view rhs)
{
    return std::ranges::equal(lhs, rhs, [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); });
}

// The framework can substitute a default for a malformed INI value. Check our
// stored quota independently so this can't silently raise a configured limit.
bool ReadStoredLimit(HMODULE module, int32_t& expected)
{
    wchar_t modulePath[32768]{};
    const auto length = GetModuleFileNameW(module, modulePath, static_cast<DWORD>(std::size(modulePath)));
    if (!length || length >= std::size(modulePath)) return false;
    const auto path = std::filesystem::path(modulePath).parent_path() / L"user.ini";
    std::error_code error;
    if (!std::filesystem::exists(path, error)) return !error;
    std::ifstream file(path);
    if (!file) return false;
    bool inSection = false, found = false, first = true;
    std::string line;
    while (std::getline(file, line))
    {
        std::string_view text(line);
        if (first && text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
        first = false;
        text = Trim(text);
        if (text.empty() || text.front() == ';' || text.front() == '#') continue;
        if (text.front() == '[')
        {
            const auto end = text.find(']');
            inSection = end != std::string_view::npos && EqualIniName(Trim(text.substr(1, end - 1)), "CVDCSettings");
            continue;
        }
        if (!inSection) continue;
        const auto separator = text.find_first_of("=:");
        if (!EqualIniName(Trim(text.substr(0, separator)), Properties[LimitIndex])) continue;
        if (found || separator == std::string_view::npos) return false;
        auto value = text.substr(separator + 1);
        value = Trim(value.substr(0, value.find_first_of(";#")));
        if (value.empty()) return false;
        const auto parsed = std::from_chars(value.data(), value.data() + value.size(), expected);
        if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || expected < 1 || expected > MaxLimitGb)
            return false;
        found = true;
    }
    return file.eof() && !file.bad();
}

int KeyboardVirtualKey(int key)
{
    using enum RED4ext::EInputKey;
    static_assert(int(IK_F1) == VK_F1 && int(IK_F24) == VK_F24);
    static_assert(int(IK_A) == 'A' && int(IK_Z) == 'Z' && int(IK_0) == '0' && int(IK_9) == '9');
    static_assert(int(IK_NumPad0) == VK_NUMPAD0 && int(IK_NumSlash) == VK_DIVIDE);
    if ((key >= VK_F1 && key <= VK_F24) || (key >= 'A' && key <= 'Z') ||
        (key >= '0' && key <= '9') || (key >= VK_NUMPAD0 && key <= VK_DIVIDE)) return key;
    switch (static_cast<RED4ext::EInputKey>(key))
    {
    case IK_Backspace: return VK_BACK;
    case IK_Tab: return VK_TAB;
    case IK_Enter: return VK_RETURN;
    case IK_Space: return VK_SPACE;
    case IK_PageUp: return VK_PRIOR;
    case IK_PageDown: return VK_NEXT;
    case IK_End: return VK_END;
    case IK_Home: return VK_HOME;
    case IK_Left: return VK_LEFT;
    case IK_Up: return VK_UP;
    case IK_Right: return VK_RIGHT;
    case IK_Down: return VK_DOWN;
    case IK_Insert: return VK_INSERT;
    case IK_Delete: return VK_DELETE;
    default: return 0;
    }
}

void OnSetting(RED4ext::CName, RED4ext::CName property, SettingValue raw)
{
    std::lock_guard lock(g_settingsMutex);
    if (!g_acceptSettings) return;
    for (size_t index = 0; index < SettingCount; ++index)
    {
        const bool toggle = index >= FirstToggle;
        const auto* name = toggle ? ToggleSetting(index).property : Properties[index];
        if (property != RED4ext::CName(name)) continue;
        if (toggle)
        {
            uint8_t value = 0;
            std::memcpy(&value, &raw, sizeof value);
            if (index == RejectMissingRendererIdIndex) g_selection.rejectMissingRendererId = value != 0;
            else g_selection.enabled[index - FirstToggle] = value != 0;
        }
        else if (index < cvdc::ShortcutCount)
        {
            uint16_t key = 0; // Mod Settings' override path consumes a 16-bit EInputKey.
            std::memcpy(&key, &raw, sizeof key);
            g_values[index] = KeyboardVirtualKey(key);
        }
        else
        {
            int32_t value = 0;
            std::memcpy(&value, &raw, sizeof value);
            if (index == LimitIndex)
            {
                if (!(g_received & (uint32_t(1) << index))) g_savedLimitValid = g_savedLimitValid && value == g_expectedLimitGb;
                else if (value >= 1 && value <= MaxLimitGb && value != g_values[index]) g_savedLimitValid = true;
            }
            g_values[index] = value;
        }
        g_received |= uint32_t(1) << index;
        return;
    }
}
void RegisterSettings(HMODULE module, RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger,
    const std::string& outputDirectory)
{
    using GetVersion = uint32_t (*)();
    using AddVariable = void (*)(SettingVariable*);
#pragma warning(suppress: 4191) // Exact signatures of the Mod Settings C exports.
    const auto version = reinterpret_cast<GetVersion>(GetProcAddress(module, "ApiVersion"));
#pragma warning(suppress: 4191)
    const auto add = reinterpret_cast<AddVariable>(GetProcAddress(module, "AddVariable"));
    if (!version || !add || version() != SettingsApiVersion)
    {
        logger.Error(handle, "Capture disabled: incompatible Mod Settings C++ API; expected API 1 from Mod Settings 0.2.31.");
        return;
    }
    try
    {
        static const auto callback = std::make_shared<SettingCallback>(&OnSetting);
        static std::array<std::optional<SettingVariable>, SettingCount> variables;
        // Mod Settings retains descriptor pointers and interns their text when loading scripts.
        static const std::string storageCategory = "Save folder: " + outputDirectory;
        static const std::string storageDescription = storageCategory + "\n" + Descriptions[LimitIndex];
        int32_t storedLimit = Defaults[LimitIndex];
        const bool validStoredLimit = ReadStoredLimit(module, storedLimit);
        if (!validStoredLimit) logger.Error(handle, "Capture storage disabled: invalid or unreadable CVDC storage limit in Mod Settings user.ini.");
        {
            std::lock_guard lock(g_settingsMutex);
            if (g_acceptSettings) return;
        }
        for (uint32_t index = 0; index < SettingCount; ++index)
        {
            if (index >= FirstToggle)
            {
                const auto output = index - FirstToggle;
                const auto& setting = ToggleSetting(index);
                const auto* category = output < static_cast<size_t>(cvdc::CaptureOutput::DlssInput)
                    ? "Saved data" : "Diagnostics";
                variables[index].emplace(SettingVariable{"Cyberpunk Vision Data Collector", "CVDCSettings",
                    category, setting.property, RED4ext::CName("Bool"), setting.label,
                    setting.description, index,
                    {.b = setting.defaultValue}, {}, {}, {}, callback, {}});
                continue;
            }
            const bool key = index < cvdc::ShortcutCount;
            const int maximum = index == IntervalIndex ? MaxIntervalSeconds : MaxLimitGb;
            const int minimum = index == IntervalIndex ? 0 : 1;
            const bool storage = index == LimitIndex;
            variables[index].emplace(SettingVariable{"Cyberpunk Vision Data Collector", "CVDCSettings",
                storage ? storageCategory.c_str() : "Capture", Properties[index],
                RED4ext::CName(key ? "EInputKey" : "Int32"), Labels[index],
                storage ? storageDescription.c_str() : Descriptions[index], index,
                {.i32 = Defaults[index]}, {.i32 = 1}, {.i32 = minimum}, {.i32 = maximum}, callback, {}});
        }
        // Mod Settings has no unregister API. Keep callback code alive until process exit.
        HMODULE self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                reinterpret_cast<LPCWSTR>(&g_settingsMutex), &self))
        {
            logger.Error(handle, "Capture disabled: could not retain the Mod Settings callback module.");
            return;
        }
        {
            std::lock_guard lock(g_settingsMutex);
            g_savedLimitValid = validStoredLimit;
            g_expectedLimitGb = storedLimit;
            g_acceptSettings = true;
        }
        for (auto& variable : variables) add(&*variable);
        logger.Info(handle, "Mod Settings API 1 detected. Waiting for all capture settings to initialize.");
    }
    catch (...)
    {
        std::lock_guard lock(g_settingsMutex);
        g_acceptSettings = false;
        g_received = 0;
        logger.Error(handle, "Capture disabled: failed to register Mod Settings variables.");
    }
}
}

namespace cvdc
{
void InitializeSettings(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger,
    const std::filesystem::path& outputDirectory)
{
    // RED4ext calls plugin Load in deployment order. Mod Settings' documented
    // registration queue is thread-safe and accepts entries before script load.
    try
    {
        const auto utf8 = outputDirectory.u8string();
        g_registration = std::jthread([handle, &logger,
            folder = std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size())](std::stop_token stop)
        {
            const auto deadline = GetTickCount64() + 15000;
            do
            {
                HMODULE module = nullptr;
                if (GetModuleHandleExW(0, L"mod_settings.dll", &module))
                {
                    RegisterSettings(module, handle, logger, folder);
                    FreeLibrary(module);
                    return;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            } while (!stop.stop_requested() && GetTickCount64() < deadline);
            if (!stop.stop_requested())
                logger.Error(handle, "Capture disabled: install Mod Settings 0.2.31 for Cyberpunk 2077 2.5, with RED4ext, ArchiveXL and redscript.");
        });
    }
    catch (...)
    {
        logger.Error(handle, "Capture disabled: could not start Mod Settings registration.");
    }
}

void ShutdownSettings()
{
    g_registration.request_stop();
    if (g_registration.joinable()) g_registration.join();
    std::lock_guard lock(g_settingsMutex);
    g_acceptSettings = false;
    g_received = 0;
}

CaptureSettings GetCaptureSettings()
{
    std::lock_guard lock(g_settingsMutex);
    CaptureSettings result;
    result.ready = g_acceptSettings && g_received == ((uint32_t(1) << SettingCount) - 1);
    result.selection = g_selection;
    std::copy_n(g_values.begin(), ShortcutCount, result.keys.begin());
    auto keys = result.keys;
    std::sort(keys.begin(), keys.end());
    result.shortcutsValid = keys.front() != 0 && std::adjacent_find(keys.begin(), keys.end()) == keys.end();
    result.intervalValid = g_values[IntervalIndex] >= 0 && g_values[IntervalIndex] <= MaxIntervalSeconds;
    result.intervalMs = result.intervalValid ? uint64_t(g_values[IntervalIndex]) * 1000 : 0;
    result.limitValid = g_savedLimitValid && g_values[LimitIndex] >= 1 && g_values[LimitIndex] <= MaxLimitGb;
    result.limitBytes = result.limitValid ? uint64_t(g_values[LimitIndex]) * BytesPerGb : 0;
    return result;
}
}
