#include "capture.hpp"
#include "game_collector.hpp"
#include "render_collector.hpp"
#include "settings.hpp"

#include <RED4ext/Common.hpp>
#include <RED4ext/GameStates.hpp>
#include <RED4ext/Api/ApiVersion.hpp>
#include <RED4ext/Api/v1/EMainReason.hpp>
#include <RED4ext/Api/v1/PluginInfo.hpp>
#include <RED4ext/Api/v1/Runtime.hpp>
#include <RED4ext/Api/v1/Sdk.hpp>
#include <RED4ext/Api/v1/Version.hpp>
#include <RED4ext/GameEngine.hpp>
#include <RED4ext/Handle.hpp>
#include <RED4ext/RTTISystem.hpp>
#include <RED4ext/Scripting/Natives/EngineTime.hpp>
#include <RED4ext/Scripting/Natives/Generated/game/mounting/MountingInfo.hpp>
#include <RED4ext/Scripting/Natives/ScriptGameInstance.hpp>
#include <RED4ext/Scripting/Utils.hpp>

#include <array>
#include <cstdio>

namespace
{
RED4ext::v1::PluginHandle g_handle = nullptr;
const RED4ext::v1::Sdk* g_sdk = nullptr;
cvdc::CaptureSettings g_settings;
std::array<bool, cvdc::ShortcutCount> g_wasDown{true, true, true};
bool g_series = false, g_reportedGameplayReady = false, g_reportedSettingsUnavailable = false;
const char* g_lastGameplayBindingError = nullptr;
uint64_t g_nextCapture = 0, g_lastSeriesFrame = 0, g_saved = 0, g_missed = 0, g_failed = 0, g_rejected = 0, g_simulationTicks = 0;
bool g_haveSimulationTicks = false, g_intervalJob = false;
uint64_t g_seriesGeneration=0,g_intervalGeneration=0;
uint64_t g_carriedSkipped=0,g_carryUnknownSkipped=0,g_mechanicalSkipped=0,g_transitionSkipped=0,g_uniformRgbSkipped=0,g_gameplayUnavailableSkipped=0;
std::optional<cvdc::CaptureGate> g_lastCaptureGate;
std::optional<int32_t> g_carryState;
std::optional<bool> g_shoulderOccupied;

bool CallBool(void* object, RED4ext::CBaseFunction* function, RED4ext::StackArgs_t& args, bool& value)
{
    return function && function->params.Size() == args.size() && function->returnType &&
        function->returnType->type && function->returnType->type->GetName() == RED4ext::CName("Bool") &&
        RED4ext::ExecuteFunction(object, function, &value, args);
}

bool CallHandle(void* object, RED4ext::CBaseFunction* function, RED4ext::StackArgs_t& args,
    RED4ext::Handle<RED4ext::IScriptable>& value)
{
    return function && function->params.Size() == args.size() && function->returnType &&
        function->returnType->type && function->returnType->type->GetType() == RED4ext::rtti::ERTTIType::Handle &&
        function->returnType->type->GetSize()==sizeof(value) &&
        RED4ext::ExecuteFunction(object, function, &value, args) && value.instance;
}

bool ExactValueType(RED4ext::rtti::IType* type,const char* name,size_t size)
{
    return type && type->GetName()==RED4ext::CName(name) && type->GetSize()==size;
}
bool HandleAccepts(RED4ext::rtti::IType* type,const RED4ext::Handle<RED4ext::IScriptable>& value)
{
    using namespace RED4ext;
    if(!value || !type || type->GetType()!=rtti::ERTTIType::Handle || type->GetSize()!=sizeof(value))return false;
    const auto* expected=static_cast<CRTTIHandleType*>(type)->GetInnerType();
    auto* actual=value->GetType();
    for(unsigned depth=0;actual && depth<64;actual=actual->parent,++depth)if(actual==expected)return true;
    return false;
}
bool HandleReturns(RED4ext::CBaseFunction* getter,const char* className)
{
    using namespace RED4ext;
    auto* type=getter && getter->returnType?getter->returnType->type:nullptr;
    if(!type || type->GetType()!=rtti::ERTTIType::Handle || type->GetSize()!=sizeof(Handle<IScriptable>))return false;
    const auto* inner=static_cast<CRTTIHandleType*>(type)->GetInnerType();
    return inner && inner->GetName()==CName(className);
}
const char* GateName(cvdc::CaptureGate gate) noexcept
{
    using enum cvdc::CaptureGate;
    switch(gate) {
    case CarriedBody:return "carried_body";
    case CarryStateUnavailable:return "carried_body_state_unavailable";
    case SceneTransition:return "scene_transition";
    case GameplayUnavailable:return "gameplay_unavailable";
    case NotObserved:return "not_observed";
    default:return "ready";
    }
}
const char* GateFeedback(cvdc::CaptureGate gate) noexcept
{
    using enum cvdc::CaptureGate;
    switch(gate) {
    case CarriedBody:return "CAPTURE PAUSED CARRYING BODY";
    case CarryStateUnavailable:return "CAPTURE PAUSED BODY STATE UNKNOWN";
    case SceneTransition:return "CAPTURE PAUSED SCENE TRANSITION";
    case GameplayUnavailable:return "CAPTURE PAUSED GAMEPLAY UNAVAILABLE";
    case NotObserved:return "CAPTURE PAUSED BODY STATE UNKNOWN";
    default:return "CAPTURE READY";
    }
}

// Published 2.5 interfaces used by the game and its scripts. The two sources
// are read independently so a positive carry state still blocks when the
// slot lookup fails. A default state alone cannot certify an empty shoulder.
cvdc::CaptureGate ReadCarryGate(const RED4ext::Handle<RED4ext::IScriptable>& player,
    RED4ext::Handle<RED4ext::IScriptable>& definitions,RED4ext::Handle<RED4ext::IScriptable>& blackboardSystem,
    RED4ext::CBaseFunction* mountingGetter,RED4ext::StackArgs_t& gameArg)
{
    using namespace RED4ext;
    std::optional<int32_t> bodyState;
    std::optional<bool> occupied;
    StackArgs_t noArgs;
    auto* playerType=player->GetType();
    auto* idGetter=playerType?playerType->GetFunction("GetEntityID"):nullptr;
    if(!idGetter && playerType)idGetter=playerType->GetFunction("GetEntityID;");
    auto* idType=idGetter && idGetter->returnType?idGetter->returnType->type:nullptr;
    EntityID playerId{};
    const bool playerIdObserved=idGetter && !idGetter->flags.isStatic && idGetter->params.Size()==0 &&
       ExactValueType(idType,"entEntityID",sizeof(EntityID)) &&
       ExecuteFunction(player.instance,idGetter,&playerId,noArgs) && playerId.IsDefined();

    auto* psmProperty=definitions->GetType()->GetProperty("PlayerStateMachine");
    if(psmProperty && psmProperty->type && psmProperty->type->GetType()==rtti::ERTTIType::Handle &&
       psmProperty->type->GetSize()==sizeof(Handle<IScriptable>)) {
        auto* definition=psmProperty->GetValuePtr<Handle<IScriptable>>(definitions.instance);
        if(definition && *definition) {
            Handle<IScriptable> board;
            auto* getLocal=blackboardSystem->GetType()->GetFunction("GetLocalInstanced");
            if(playerIdObserved && getLocal && !getLocal->flags.isStatic && getLocal->params.Size()==2 && getLocal->params[0]->type==idType &&
               HandleReturns(getLocal,"gameIBlackboard") &&
               HandleAccepts(getLocal->params[1]->type,*definition)) {
                StackArgs_t args{{idType,&playerId},{getLocal->params[1]->type,definition}};
                if(!CallHandle(blackboardSystem.instance,getLocal,args,board))board={};
            }
            if(!board) {
                auto* getPlayerBoard=playerType->GetFunction("GetPlayerStateMachineBlackboard");
                if(!getPlayerBoard)getPlayerBoard=playerType->GetFunction("GetPlayerStateMachineBlackboard;");
                if(getPlayerBoard && !getPlayerBoard->flags.isStatic && getPlayerBoard->params.Size()==0 && HandleReturns(getPlayerBoard,"gameIBlackboard") &&
                   !CallHandle(player.instance,getPlayerBoard,noArgs,board))board={};
            }
            if(board) {
                auto* property=(*definition)->GetType()->GetProperty("BodyCarrying");
                auto* getInt=board->GetType()->GetFunction("GetInt");
                if(property && property->type && getInt && !getInt->flags.isStatic && getInt->params.Size()==1 &&
                   getInt->params[0]->type==property->type && getInt->returnType &&
                   ExactValueType(getInt->returnType->type,"Int32",sizeof(int32_t))) {
                    int32_t value=INT32_MIN;
                    StackArgs_t bodyArg{{property->type,property->GetValuePtr<void>(definition->instance)}};
                    if(bodyArg[0].value && ExecuteFunction(board.instance,getInt,&value,bodyArg))bodyState=value;
                }
            }
        }
    }
    Handle<IScriptable> mounting;
    if(playerIdObserved && (HandleReturns(mountingGetter,"gamemountingIMountingFacility") || HandleReturns(mountingGetter,"gamemountingMountingFacility")) &&
       CallHandle(nullptr,mountingGetter,gameArg,mounting)) {
        auto* getInfo=mounting->GetType()->GetFunction("GetMountingInfoSingleWithIds");
        if(getInfo && !getInfo->flags.isStatic && getInfo->params.Size()==3 &&
           getInfo->params[0]->type==idType && getInfo->params[1]->type==idType &&
           ExactValueType(getInfo->params[2]->type,"gamemountingMountingSlotId",sizeof(MountingSlotId)) &&
           getInfo->returnType && ExactValueType(getInfo->returnType->type,"gamemountingMountingInfo",sizeof(MountingInfo))) {
            EntityID child{};MountingSlotId slot{};slot.id=CName("leftShoulder");
            MountingInfo info{};
            StackArgs_t args{{idType,&child},{idType,&playerId},{getInfo->params[2]->type,&slot}};
            if(ExecuteFunction(mounting.instance,getInfo,&info,args)) {
                if(!info.childId.IsDefined())occupied=false;
                else if(info.parentId==playerId && info.slotId.id==slot.id)occupied=true;
            }
        }
    }
    g_carryState=bodyState;g_shoulderOccupied=occupied;
    return cvdc::EvaluateCarryGate(bodyState,occupied);
}

bool GameplayBlocked(const char* bindingError = nullptr)
{
    g_haveSimulationTicks = false;
    if (bindingError && bindingError != g_lastGameplayBindingError)
    {
        g_lastGameplayBindingError = bindingError;
        g_sdk->logger->ErrorF(g_handle, "Capture gameplay gate is closed: %s", bindingError);
    }
    return false;
}

// Read only published script interfaces and validate their RTTI. A missing
// player, world restore, pause/menu or unavailable binding closes the gate.
bool GameplayAllowsCapture(bool readFrameNumber, bool observeCarry, uint64_t& engineFrame,cvdc::CaptureGate& captureGate)
{
    using namespace RED4ext;
    const auto* engine = CGameEngine::Get();
    auto* game = engine && engine->framework ? engine->framework->gameInstance : nullptr;
    auto* rtti = CRTTISystem::Get();
    if (!game || !rtti) return GameplayBlocked();
    auto* playerType = rtti->GetClass("cpPlayerSystem");
    auto* playerSystem = playerType ? game->GetSystem(playerType) : nullptr;
    Handle<IScriptable> player;
    StackArgs_t noArgs;
    if (!playerSystem || !CallHandle(playerSystem, playerType->GetFunction("GetLocalPlayerMainGameObject"), noArgs, player))
        return GameplayBlocked();
    bool attached = false;
    if (!CallBool(player.instance, player->GetType()->GetFunction("IsAttached"), noArgs, attached))
        return GameplayBlocked("Entity.IsAttached is unavailable");
    if (!attached) return GameplayBlocked();
    auto* instanceType = rtti->GetClass("ScriptGameInstance");
    if (!instanceType || instanceType->GetSize() != sizeof(ScriptGameInstance)) return GameplayBlocked("ScriptGameInstance layout mismatch");
    ScriptGameInstance instance(game);
    StackArgs_t gameArg{{instanceType, &instance}};
    const auto staticGetter = [&](CName name) -> CBaseFunction*
    {
        auto* function = instanceType->GetFunction(name);
        return function && function->flags.isStatic && function->params.Size() == 1 &&
            function->params[0]->type == instanceType ? function : nullptr;
    };
    bool restoring = false;
    if (!CallBool(nullptr, staticGetter("IsRestoringState"), gameArg, restoring)) return GameplayBlocked("IsRestoringState is unavailable");
    if (restoring) {captureGate=cvdc::CaptureGate::SceneTransition;return GameplayBlocked();}

    auto* defsFunction = rtti->GetFunction("GetAllBlackboardDefs");
    if (!defsFunction) defsFunction = rtti->GetFunction("GetAllBlackboardDefs;");
    Handle<IScriptable> definitions, blackboardSystem, ui;
    if (!CallHandle(nullptr, defsFunction, noArgs, definitions)) return GameplayBlocked("GetAllBlackboardDefs is unavailable");
    if (!CallHandle(nullptr, staticGetter("GetBlackboardSystem"), gameArg, blackboardSystem))
        return GameplayBlocked("GetBlackboardSystem is unavailable");
    const auto* uiDefinition = definitions->GetType()->GetProperty("UI_System");
    if (!uiDefinition || !uiDefinition->type || uiDefinition->type->GetType() != rtti::ERTTIType::Handle)
        return GameplayBlocked("UI_System blackboard definition is unavailable");
    auto* definition = uiDefinition->GetValuePtr<Handle<IScriptable>>(definitions.instance);
    auto* getBoard = blackboardSystem->GetType()->GetFunction("Get");
    if (!definition || !definition->instance || !getBoard || getBoard->params.Size() != 1 ||
        !getBoard->params[0]->type || getBoard->params[0]->type->GetType() != rtti::ERTTIType::Handle)
        return GameplayBlocked("BlackboardSystem.Get has an unexpected signature");
    StackArgs_t boardArg{{getBoard->params[0]->type, definition}};
    if (!CallHandle(blackboardSystem.instance, getBoard, boardArg, ui)) return GameplayBlocked();
    auto* menuProperty = (*definition)->GetType()->GetProperty("IsInMenu");
    auto* getBool = ui->GetType()->GetFunction("GetBool");
    if (!menuProperty || !getBool || getBool->params.Size() != 1 || getBool->params[0]->type != menuProperty->type)
        return GameplayBlocked("UI_System.IsInMenu has an unexpected signature");
    StackArgs_t menuArg{{menuProperty->type, menuProperty->GetValuePtr<void>(definition->instance)}};
    bool inMenu = true;
    if (!CallBool(ui.instance, getBool, menuArg, inMenu)) return GameplayBlocked("UI_System.IsInMenu read failed");
    if (inMenu) return GameplayBlocked();
    captureGate=observeCarry?ReadCarryGate(player,definitions,blackboardSystem,staticGetter("GetMountingFacility"),gameArg):cvdc::CaptureGate::NotObserved;

    const auto sim = staticGetter("GetSimTime");
    EngineTime time{};
    if (!sim || !sim->returnType || !sim->returnType->type ||
        sim->returnType->type->GetName() != CName("EngineTime") || sim->returnType->type->GetSize() != sizeof time ||
        !ExecuteFunction(static_cast<void*>(nullptr), sim, &time, gameArg)) {
        captureGate=cvdc::CaptureGate::GameplayUnavailable;
        return GameplayBlocked("GetSimTime is unavailable");
    }
    const bool advancing = g_haveSimulationTicks && time.ticks > g_simulationTicks;
    g_haveSimulationTicks = true;
    g_simulationTicks = time.ticks;
    if (advancing && readFrameNumber)
    {
        const auto frameNumber = staticGetter("GetFrameNumber");
        if (!frameNumber || !frameNumber->returnType || !frameNumber->returnType->type ||
            frameNumber->returnType->type->GetName() != CName("Uint64") ||
            !ExecuteFunction(static_cast<void*>(nullptr), frameNumber, &engineFrame, gameArg))
        {
            engineFrame = 0;
            constexpr auto message = "GetFrameNumber is unavailable; frame-interval series is paused";
            if (g_lastGameplayBindingError != message)
            {
                g_lastGameplayBindingError = message;
                g_sdk->logger->Error(g_handle, message);
            }
        }
    }
    return advancing;
}

void StopSeries(const char* reason)
{
    g_series = false;
    char message[64]{};
    if (reason) sprintf_s(message, "%s", reason);
    else sprintf_s(message, "SERIES OFF SAVED %llu", g_saved);
    cvdc::SetCaptureFeedback(false, message);
    g_sdk->logger->InfoF(g_handle, "Capture series stopped: saved=%llu missed=%llu failed=%llu rejected=%llu carried_body=%llu carry_state_unavailable=%llu visible_mechanical_npc=%llu scene_transition=%llu uniform_rgb=%llu gameplay_unavailable=%llu writing=%s reason=%s",
        g_saved,g_missed,g_failed,g_rejected,g_carriedSkipped,g_carryUnknownSkipped,g_mechanicalSkipped,g_transitionSkipped,g_uniformRgbSkipped,g_gameplayUnavailableSkipped,
        g_intervalJob ? "pending" : "no", reason ? reason : "manual");
}

void ReceiveOutcome()
{
    using enum cvdc::CaptureStatus;
    const auto outcome = cvdc::TakeCaptureOutcome();
    if (!outcome) return;
    const bool interval = outcome->source == cvdc::CaptureSource::Interval;
    if (interval)g_intervalJob=false;
    if (interval && g_intervalGeneration==g_seriesGeneration)
    {
        if (outcome->status == Saved) ++g_saved;
        else if (outcome->status == MissingRendererId || outcome->status == IncompletePose || outcome->status == ExcludedCrowd || outcome->status == ExcludedBody) ++g_rejected;
        else if(outcome->status==CarriedBody) {++g_rejected;++g_carriedSkipped;}
        else if(outcome->status==CarryStateUnavailable) {++g_rejected;++g_carryUnknownSkipped;}
        else if(outcome->status==VisibleMechanicalNpc) {++g_rejected;++g_mechanicalSkipped;}
        else if(outcome->status==SceneTransition) {++g_rejected;++g_transitionSkipped;}
        else if(outcome->status==UniformRgb) {++g_rejected;++g_uniformRgbSkipped;}
        else if(outcome->status==GameplayUnavailable) {++g_rejected;++g_gameplayUnavailableSkipped;}
        else ++g_failed;
    }
    const char* message = "CAPTURE FAILED SEE LOG";
    switch (outcome->status)
    {
    case Saved: message = "CAPTURE SAVED"; break;
    case Cancelled: message = "CAPTURE CANCELLED"; break;
    case MissingRendererId: message = "CAPTURE SKIPPED MISSING ID MASK"; break;
    case IncompletePose: message = "CAPTURE SKIPPED INCOMPLETE SKELETON"; break;
    case ExcludedCrowd: message = "CAPTURE SKIPPED UNRECOGNIZED CROWD"; break;
    case ExcludedBody: message = "CAPTURE SKIPPED UNRECOGNIZED BODY"; break;
    case CarriedBody: message = "CAPTURE SKIPPED CARRIED BODY"; break;
    case CarryStateUnavailable: message = "CAPTURE SKIPPED BODY STATE UNKNOWN"; break;
    case VisibleMechanicalNpc: message = "CAPTURE SKIPPED VISIBLE MECHANICAL NPC"; break;
    case SceneTransition: message = "CAPTURE SKIPPED SCENE TRANSITION"; break;
    case UniformRgb: message = "CAPTURE SKIPPED UNIFORM RGB"; break;
    case GameplayUnavailable: message = "CAPTURE SKIPPED GAMEPLAY UNAVAILABLE"; break;
    case TimedOut:
        message = outcome->phase == cvdc::CapturePhase::GpuReadback ? "GPU READBACK TIMED OUT" : "FRAME SELECTION TIMED OUT";
        break;
    case StorageLimit: message = "CAPTURE STORAGE LIMIT"; break;
    case NoDiskSpace: message = "NOT ENOUGH DISK SPACE"; break;
    case StorageUnavailable: message = "CAPTURE STORAGE ERROR"; break;
    default: break;
    }
    if (g_series && (outcome->status == StorageLimit || outcome->status == NoDiskSpace || outcome->status == StorageUnavailable))
        StopSeries(message);
    else if (!interval || outcome->status != Saved)
        cvdc::SetCaptureFeedback(g_series, message);
    else if (!g_series)
    {
        char summary[64]{};
        sprintf_s(summary, "SERIES OFF SAVED %llu", g_saved);
        cvdc::SetCaptureFeedback(false, summary);
    }
}

uint64_t ConsumeSeriesSlots(uint64_t now, uint64_t engineFrame, uint64_t intervalMs,
    uint64_t& nextCapture, uint64_t& lastSeriesFrame)
{
    if (!intervalMs)
    {
        if (!engineFrame || engineFrame == lastSeriesFrame) return 0;
        lastSeriesFrame = engineFrame;
        return 1;
    }
    if (now < nextCapture) return 0;
    const auto elapsed = (now - nextCapture) / intervalMs + 1;
    nextCapture += elapsed * intervalMs;
    return elapsed;
}

void AdvanceSeries(uint64_t now, bool gameplay, uint64_t engineFrame,cvdc::CaptureGate gate)
{
    if (!g_series) return;
    const auto elapsed = ConsumeSeriesSlots(now, engineFrame, g_settings.intervalMs, g_nextCapture, g_lastSeriesFrame);
    if (!elapsed) return;
    if((gameplay && gate!=cvdc::CaptureGate::Ready) || gate==cvdc::CaptureGate::SceneTransition) {
        g_rejected+=elapsed;
        if(gate==cvdc::CaptureGate::CarriedBody)g_carriedSkipped+=elapsed;
        else if(gate==cvdc::CaptureGate::CarryStateUnavailable)g_carryUnknownSkipped+=elapsed;
        else g_transitionSkipped+=elapsed;
        return;
    }
    g_missed += elapsed - 1;
    if (!gameplay || elapsed != 1) { ++g_missed; return; }
    switch (cvdc::RequestCapture(cvdc::CaptureSource::Interval, g_settings.selection))
    {
    case cvdc::CaptureRequest::Accepted: g_intervalJob = true;g_intervalGeneration=g_seriesGeneration;break;
    case cvdc::CaptureRequest::EmptySelection: StopSeries("SELECT CAPTURE OUTPUTS"); break;
    case cvdc::CaptureRequest::StorageUnavailable: StopSeries("CAPTURE STORAGE ERROR"); break;
    default: ++g_missed; break;
    }
}

// Input is polled on Running update; GPU completion and disk writing use the capture worker.
bool OnRunningEnter(RED4ext::CGameApplication*)
{
    g_wasDown.fill(true);
    g_haveSimulationTicks = false;
    g_lastCaptureGate.reset();
    cvdc::ObserveCaptureGate(cvdc::CaptureGate::CarryStateUnavailable);
    return true;
}

bool OnRunningUpdate(RED4ext::CGameApplication*)
{
    if (g_sdk == nullptr)
    {
        return false;
    }

    const auto settings = cvdc::GetCaptureSettings();
    const uint64_t now = GetTickCount64();
    if (settings != g_settings)
    {
        if (g_series && (!settings.intervalValid || !settings.limitValid || !settings.shortcutsValid || !settings.ready))
            StopSeries("CHECK MOD SETTINGS");
        if (g_series && settings.intervalMs != g_settings.intervalMs)
        {
            g_nextCapture = now + settings.intervalMs;
            g_lastSeriesFrame = 0;
        }
        if (settings.keys != g_settings.keys || settings.shortcutsValid != g_settings.shortcutsValid) g_wasDown.fill(true);
        g_settings = settings;
        cvdc::SetCaptureStorageLimit(settings.ready && settings.limitValid ? settings.limitBytes : 0);
        if (settings.ready)
            g_sdk->logger->InfoF(g_handle, "Capture settings: interval_ms=%llu storage_bytes=%llu shortcuts_valid=%s",
                settings.intervalMs, settings.limitBytes, settings.shortcutsValid ? "true" : "false");
    }
    ReceiveOutcome();
    DWORD foregroundProcess = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &foregroundProcess);
    if (!settings.ready && !g_reportedSettingsUnavailable)
    {
        g_reportedSettingsUnavailable = true;
        g_sdk->logger->Error(g_handle, "Capture unavailable until Mod Settings delivers all configured values.");
    }
    const bool focused = foregroundProcess == GetCurrentProcessId();
    uint64_t engineFrame = 0;
    cvdc::CaptureGate gate=cvdc::CaptureGate::GameplayUnavailable;
    std::array<bool,cvdc::ShortcutCount> down{};
    if(focused && settings.ready && settings.shortcutsValid)
        for(size_t i=0;i<down.size();++i)down[i]=GetAsyncKeyState(settings.keys[i])<0;
    const bool observeCarry=g_series || cvdc::CaptureNeedsGateObservation() ||
        (down[cvdc::NormalKey]&&!g_wasDown[cvdc::NormalKey]) || (down[cvdc::SeriesKey]&&!g_wasDown[cvdc::SeriesKey]);
    g_carryState.reset();g_shoulderOccupied.reset();
    const bool running=GameplayAllowsCapture(settings.intervalMs==0,observeCarry,engineFrame,gate);
    const bool gameplay=focused && settings.ready && running;
    cvdc::ObserveCaptureGate(gate);
    if(settings.ready && gate!=cvdc::CaptureGate::NotObserved && (!g_lastCaptureGate || *g_lastCaptureGate!=gate)) {
        g_lastCaptureGate=gate;
        g_sdk->logger->InfoF(g_handle,"Capture scene gate: status=%s body_state=%d shoulder_occupied=%d.",
            GateName(gate),g_carryState.value_or(INT32_MIN),g_shoulderOccupied?int(*g_shoulderOccupied):-1);
        if(g_series)cvdc::SetCaptureFeedback(true,GateFeedback(gate));
    }
    cvdc::UpdateRootPoseObservation();
    cvdc::UpdateNpcInstanceCapture();
    const auto captureWork=cvdc::PlanCapture(settings.selection,false);
    cvdc::SetRendererIdPrewarm(gameplay && !settings.selection.Empty() ? ((captureWork.rendererId?RG_PREWARM_ID:0u) |
        (captureWork.mask?RG_PREWARM_REPLAY:0u) | (captureWork.rendererIdRequested?RG_PREWARM_DEPTH_OWNER:0u)) : 0u);
    if (gameplay && gate==cvdc::CaptureGate::Ready) cvdc::UpdateCapture();
    cvdc::SetCaptureFeedbackVisible(gameplay);
    if (!gameplay || !settings.shortcutsValid)
    {
        g_wasDown.fill(true);
        if (!focused) g_haveSimulationTicks = false;
        AdvanceSeries(now, gameplay, engineFrame,gate);
        return false;
    }
    if (!g_reportedGameplayReady)
    {
        g_reportedGameplayReady = true;
        g_sdk->logger->Info(g_handle, "Mod Settings and gameplay gate ready. Default shortcuts F8/F10/F11.");
    }
    std::array<bool, cvdc::ShortcutCount> pressed{};
    for (size_t index = 0; index < pressed.size(); ++index)
    {
        pressed[index] = down[index] && !g_wasDown[index];
        g_wasDown[index] = down[index];
    }
    if (pressed[cvdc::CancelKey] && cvdc::CancelCapture()) cvdc::SetCaptureFeedback(g_series, "CANCELLING CAPTURE");
    if (pressed[cvdc::SeriesKey])
    {
        if (g_series) StopSeries(nullptr);
        else if (settings.selection.Empty()) cvdc::SetCaptureFeedback(false, "SELECT CAPTURE OUTPUTS");
        else if (settings.limitValid && settings.intervalValid)
        {
            g_series = true;
            ++g_seriesGeneration;
            g_nextCapture = now;
            g_lastSeriesFrame = 0;
            g_saved = g_missed = g_failed = g_rejected = 0;
            g_carriedSkipped=g_carryUnknownSkipped=g_mechanicalSkipped=g_transitionSkipped=g_uniformRgbSkipped=g_gameplayUnavailableSkipped=0;
            cvdc::SetCaptureFeedback(true, gate==cvdc::CaptureGate::Ready?"SERIES STARTED":GateFeedback(gate));
            g_sdk->logger->Info(g_handle, "Capture series started.");
        }
    }
    if (!pressed[cvdc::CancelKey] && pressed[cvdc::NormalKey])
    {
        if(gate!=cvdc::CaptureGate::Ready) {
            g_sdk->logger->InfoF(g_handle,"Manual capture skipped: reason=%s.",GateName(gate));
            cvdc::SetCaptureFeedback(g_series,GateFeedback(gate));
        } else {
            const auto result = cvdc::RequestCapture(cvdc::CaptureSource::Manual, settings.selection);
            const char* message = result == cvdc::CaptureRequest::Accepted ? "CAPTURING" :
                result == cvdc::CaptureRequest::Busy ? "CAPTURE BUSY" :
                result == cvdc::CaptureRequest::EmptySelection ? "SELECT CAPTURE OUTPUTS" :
                result == cvdc::CaptureRequest::StorageUnavailable ? "CAPTURE STORAGE ERROR" : "CAPTURE UNAVAILABLE";
            cvdc::SetCaptureFeedback(g_series, message);
        }
    }
    AdvanceSeries(now, true, engineFrame,gate);
    return false;
}

bool OnRunningExit(RED4ext::CGameApplication*)
{
    g_wasDown.fill(true);
    g_haveSimulationTicks = false;
    g_lastCaptureGate.reset();
    cvdc::SetCaptureFeedbackVisible(false);
    cvdc::SetRendererIdPrewarm(0);
    cvdc::ObserveCaptureGate(cvdc::CaptureGate::GameplayUnavailable);
    cvdc::EndRootPoseObservation();
    cvdc::UpdateRootPoseObservation();
    return true;
}
}

// Plugin metadata and compatibility
// Target an explicit game build; updating the SDK must not silently change compatibility.
RED4EXT_C_EXPORT void RED4EXT_CALL Query(RED4ext::v1::PluginInfo* info)
{
    info->name = L"CyberpunkVisionDataCollector";
    info->author = L"Cyberpunk Vision Data Collector";
    info->version = RED4EXT_V1_SEMVER(CVDC_VERSION_MAJOR, CVDC_VERSION_MINOR, CVDC_VERSION_PATCH);
    info->runtime = RED4EXT_V1_RUNTIME_VERSION_2_50;
    info->sdk = RED4EXT_V1_SDK_VERSION_CURRENT;
}

RED4EXT_C_EXPORT uint32_t RED4EXT_CALL Supports()
{
    return RED4EXT_API_VERSION_1;
}

// Plugin lifecycle
// Load starts the idle capture worker and registers Running input, without reading game objects.
RED4EXT_C_EXPORT bool RED4EXT_CALL Main(
    RED4ext::v1::PluginHandle handle,
    RED4ext::v1::EMainReason reason,
    const RED4ext::v1::Sdk* sdk)
{
    if (sdk == nullptr || sdk->logger == nullptr || sdk->logger->Info == nullptr ||
        sdk->logger->InfoWF == nullptr || sdk->logger->InfoF == nullptr ||
        sdk->logger->Error == nullptr || sdk->logger->ErrorF == nullptr)
    {
        return false;
    }

    switch (reason)
    {
    case RED4ext::v1::EMainReason::Load:
    {
        if (sdk->gameStates == nullptr || sdk->gameStates->Add == nullptr)
        {
            sdk->logger->Error(handle, "Cannot register capture: RED4ext game-state API is unavailable.");
            return false;
        }

        g_handle = handle;
        g_sdk = sdk;
        if (!cvdc::InitializeGameCollector(handle, *sdk))
        {
            g_sdk = nullptr;
            g_handle = nullptr;
            return false;
        }
        if (!cvdc::InitializeCapture(handle, *sdk->logger))
        {
            cvdc::ShutdownGameCollector(handle, *sdk);
            g_sdk = nullptr;
            g_handle = nullptr;
            return false;
        }
        RED4ext::v1::GameState state{
            .OnEnter = &OnRunningEnter,
            .OnUpdate = &OnRunningUpdate,
            .OnExit = &OnRunningExit,
        };
        if (!sdk->gameStates->Add(handle, RED4ext::EGameStateType::Running, &state))
        {
            cvdc::ShutdownCapture();
            cvdc::ShutdownGameCollector(handle, *sdk);
            g_sdk = nullptr;
            g_handle = nullptr;
            sdk->logger->Error(handle, "Cannot register capture: RED4ext rejected the game-state callbacks.");
            return false;
        }

        // Register the deferred REDGraph callback only after all fallible loader initialization.
        cvdc::InitializeSettings(handle, *sdk->logger, cvdc::CaptureOutputDirectory());
        cvdc::InitializeRenderCollector(handle, *sdk->logger);

        sdk->logger->Info(handle,
            "CyberpunkVisionDataCollector loaded; awaiting Mod Settings and the pinned REDGraph host.");
        return true;
    }

    case RED4ext::v1::EMainReason::Unload:
        // Disable input and detach our own lifecycle hooks before releasing the registry.
        g_sdk = nullptr;
        g_handle = nullptr;
        g_wasDown.fill(true);
        cvdc::ShutdownSettings();
        cvdc::ShutdownCapture();
        cvdc::ClearRendererIdEntityKind();
        const bool detached = cvdc::ShutdownGameCollector(handle, *sdk);
        cvdc::ShutdownRenderCollector();
        sdk->logger->Info(handle, "CyberpunkVisionDataCollector unloaded.");
        return detached;
    }

    return false;
}
