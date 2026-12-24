#include "../src/dataset_filter.hpp"
#include "../src/rig_profile.hpp"

#include <array>
#include <cstdio>

using namespace cvdc;

template<size_t Count>
bool ExactProfile(uint64_t path,const std::array<uint64_t,Count>& hashes,rig_profile::MechanicalRig profile)
{
    struct Name {uint64_t hash;};
    std::array<Name,Count> names{};
    for(size_t i=0;i<Count;++i)names[i].hash=hashes[i];
    if(rig_profile::Classify(path,names)!=profile ||
       rig_profile::Classify(path^1,names)!=rig_profile::MechanicalRig::None)return false;
    std::swap(names[0],names[1]);
    if(rig_profile::Classify(path,names)!=rig_profile::MechanicalRig::None)return false;
    std::swap(names[0],names[1]);
    names[Count-1].hash^=1;
    return rig_profile::Classify(path,names)==rig_profile::MechanicalRig::None &&
        rig_profile::Classify(path,std::span<const Name>(names.data(),Count-1))==rig_profile::MechanicalRig::None;
}

int main()
{
    // Pickup, carry, disposal, drop, aim and throw block independently of
    // the attachment source. Default becomes safe only when the slot clears.
    for(int32_t state=1;state<=6;++state)
        if(EvaluateCarryGate(state,false)!=CaptureGate::CarriedBody ||
           EvaluateCarryGate(state,std::nullopt)!=CaptureGate::CarriedBody)return 1;
    if(EvaluateCarryGate(0,true)!=CaptureGate::CarriedBody ||
       EvaluateCarryGate(std::nullopt,true)!=CaptureGate::CarriedBody ||
       EvaluateCarryGate(0,std::nullopt)!=CaptureGate::CarryStateUnavailable ||
       EvaluateCarryGate(std::nullopt,false)!=CaptureGate::CarryStateUnavailable ||
       EvaluateCarryGate(-1,false)!=CaptureGate::CarryStateUnavailable ||
       EvaluateCarryGate(7,false)!=CaptureGate::CarryStateUnavailable ||
       EvaluateCarryGate(0,false)!=CaptureGate::Ready)return 2;

    if(DatasetKindFromNpcType(6)!=NpcDatasetKind::Human || DatasetKindFromNpcType(0)!=NpcDatasetKind::Android ||
       DatasetKindFromNpcType(4)!=NpcDatasetKind::Other || DatasetKindFromNpcType(1)!=NpcDatasetKind::Unknown ||
       DatasetKindFromNpcType(10)!=NpcDatasetKind::Unknown)return 3;
    for(int32_t value:{2,3,5,7,8}) {
        const auto kind=DatasetKindFromNpcType(value);
        if(kind!=NpcDatasetKind::Mechanical || VisibleMechanicalNpc(kind,0,0,0,0) ||
           !VisibleMechanicalNpc(kind,1,0,0,0) || !VisibleMechanicalNpc(kind,0,1,0,0) ||
           !VisibleMechanicalNpc(kind,0,0,1,0) || !VisibleMechanicalNpc(kind,0,0,0,1))return 4;
    }
    if(VisibleMechanicalNpc(NpcDatasetKind::Human,5,5,5,5) ||
       VisibleMechanicalNpc(NpcDatasetKind::Android,5,5,5,5) || VisibleMechanicalNpc(NpcDatasetKind::Unknown,5,5,5,5))return 5;
    using namespace rig_profile;
    if(!ExactProfile(MinotaurPath,MinotaurNames,MechanicalRig::Minotaur) ||
       !ExactProfile(BombusPath,BombusNames,MechanicalRig::Bombus) ||
       !ExactProfile(WyvernPath,WyvernNames,MechanicalRig::Wyvern))return 6;

    // Alpha and row padding differ; the RGB channels are exactly identical.
    const std::array<uint8_t,24> rgba{1,2,3,4,1,2,3,11,0,100,0,0,1,2,3,7,1,2,3,9,38,7,0,0};
    if(UniformRgb(DXGI_FORMAT_R8G8B8A8_UNORM,2,2,12,rgba)!=UniformRgbStatus::Uniform)return 7;
    auto other=rgba;other[17]=1;
    if(UniformRgb(DXGI_FORMAT_R8G8B8A8_UNORM,2,2,12,other)!=UniformRgbStatus::Nonuniform ||
       UniformRgb(DXGI_FORMAT_R8G8B8A8_UNORM,2,2,12,std::span(rgba).first(23))!=UniformRgbStatus::NotEvaluated ||
       UniformRgb(DXGI_FORMAT_R32_UINT,2,2,12,rgba)!=UniformRgbStatus::NotEvaluated)return 8;
    std::array<uint8_t,16> half{};half[6]=1;half[14]=2;
    if(UniformRgb(DXGI_FORMAT_R16G16B16A16_FLOAT,2,1,16,half)!=UniformRgbStatus::Uniform)return 9;
    half[13]=1;
    if(UniformRgb(DXGI_FORMAT_R16G16B16A16_FLOAT,2,1,16,half)!=UniformRgbStatus::Nonuniform)return 10;
    std::array<uint8_t,8> packed{1,2,3,4,1,2,3,0xc4};
    if(UniformRgb(DXGI_FORMAT_R10G10B10A2_UNORM,2,1,8,packed)!=UniformRgbStatus::Uniform)return 11;
    packed[7]^=1;
    if(UniformRgb(DXGI_FORMAT_R10G10B10A2_UNORM,2,1,8,packed)!=UniformRgbStatus::Nonuniform)return 12;
    std::puts("Dataset scene filter regression passed (carry, NPC type, exact rigs, uniform RGB).");
    return 0;
}
