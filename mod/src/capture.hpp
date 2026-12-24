#pragma once

#include "dataset_filter.hpp"

#include <RED4ext/Api/v1/Logger.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>

namespace cvdc
{
bool InitializeCapture(RED4ext::v1::PluginHandle handle, const RED4ext::v1::Logger& logger);
const std::filesystem::path& CaptureOutputDirectory();
enum class CaptureOutput
{
    NativeRgb, NativeDepth, NativeMask, PostRgb, PostDepth, PostMask, Pose2d, Pose3d,
    DlssInput, ModifyDepth, DepthJournal, CameraCheck, PoseCheck, RawPose,
    SkinningDetails, MaskDetails, CameraDetails, RendererId, PostRendererId, Count
};
struct CaptureSelection
{
    static constexpr size_t Count = static_cast<size_t>(CaptureOutput::Count);
    std::array<bool, Count> enabled{};
    bool rejectMissingRendererId = false;
    constexpr bool Has(CaptureOutput output) const { return enabled[static_cast<size_t>(output)]; }
    constexpr bool Empty() const
    {
        for (const bool value : enabled) if (value) return false;
        return true;
    }
    bool operator==(const CaptureSelection&) const = default;
};
struct CaptureWork
{
    std::array<bool, 4> images{}; // Native RGB/depth, post RGB/depth.
    bool mask = false, postVisibility = false, postMaskImage = false;
    bool camera = false, projection = false, dlssInput = false, depthAudit = false, depthJournal = false;
    bool rawPose = false, skinning = false, maskDetails = false, skinningDetails = false;
    bool rendererId = false, rendererIdRequested = false, postRendererId = false;
    bool excludedCrowdFilter = false;
    bool postRendererIdVisibility = false, postRendererIdImage = false;
    bool NeedsPreliminary() const { return rawPose || skinning; }
};
CaptureWork PlanCapture(const CaptureSelection& selection, bool preliminary);
enum class CaptureSource { Manual, Interval };
enum class CaptureRequest { Accepted, Busy, Unavailable, StorageUnavailable, EmptySelection, GameplayBlocked };
enum class CaptureStatus { Saved, Cancelled, TimedOut, Failed, StorageLimit, NoDiskSpace, StorageUnavailable, MissingRendererId, IncompletePose, ExcludedCrowd, ExcludedBody,
    CarriedBody, CarryStateUnavailable, VisibleMechanicalNpc, SceneTransition, UniformRgb, GameplayUnavailable };
enum class CapturePhase { Preliminary, Observation, Final, GpuReadback, RigInventory, Writing, PoseValidation };
struct CaptureOutcome
{
    CaptureSource source;
    CaptureStatus status;
    CapturePhase phase;
};
CaptureRequest RequestCapture(CaptureSource source, const CaptureSelection& selection);
std::optional<CaptureOutcome> TakeCaptureOutcome();
void SetCaptureStorageLimit(uint64_t limitBytes);
bool CancelCapture();
void ObserveCaptureGate(CaptureGate gate); // Main thread, including all active requests until publication.
bool CaptureNeedsGateObservation();
void UpdateCapture(); // Main thread: rearm the final frame after preliminary visibility/pose registration.
void ShutdownCapture();
}
