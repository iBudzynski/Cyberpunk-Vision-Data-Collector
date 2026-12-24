#pragma once

#include "capture.hpp"

#include <RED4ext/Api/v1/Logger.hpp>
#include <array>
#include <cstdint>
#include <filesystem>

namespace cvdc
{
inline constexpr uint64_t BytesPerGb = 1'000'000'000;
inline constexpr uint64_t DefaultStorageLimit = 50 * BytesPerGb;

enum Shortcut : size_t { NormalKey, SeriesKey, CancelKey, ShortcutCount };
struct CaptureSettings
{
    std::array<int, ShortcutCount> keys{};
    CaptureSelection selection;
    uint64_t intervalMs = 10'000;
    uint64_t limitBytes = DefaultStorageLimit;
    bool shortcutsValid = false;
    bool limitValid = false;
    bool intervalValid = false;
    bool ready = false;
    bool operator==(const CaptureSettings&) const = default;
};

void InitializeSettings(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger,
    const std::filesystem::path& outputDirectory);
void ShutdownSettings();
CaptureSettings GetCaptureSettings();
}
