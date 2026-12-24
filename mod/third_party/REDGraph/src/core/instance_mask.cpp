// Original-shader depth-only replay. Own DSV only; changed list state is restored.
#include "core/instance_mask.hpp"
#include "core/renderer_id_probe.hpp"
#include "core/material_probe.hpp"
#include "core/transparent_mask.hpp"
#include "core/vrs_map.hpp"
#include "core/noise_upload.hpp"
#include "core/tagged_depth_copy.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "core/engine_231.hpp"
#include "core/engine_250.hpp"
#include "core/engine_blocks.hpp"
#include "core/internal.hpp"
#include "core/instance_owners.hpp"
#include "core/native_id_capture.hpp"
#include "core/gpu_assets.hpp"
#include "core/internal.hpp"
#include "dxil_hash.hpp"
#include "mask_resolve_shader.hpp"
#include "mask_merge_shader.hpp"
#include "palette_copy_shader.hpp"
#include "camera_copy_shader.hpp"
#include "depth_constants_shader.hpp"
#include "depth_read_shader.hpp"
#include "dither_constants_shader.hpp"
#include "dither_noise_shader.hpp"

// API9 consumes API8's x64 tail padding; old trace arrays keep their stride.
static_assert(sizeof(rg_depth_write_event)==160 && offsetof(rg_depth_write_event,shader_hash_known_mask)==156);

// Compiled once by CMake. UINT_MAX marks ownership ambiguity, exported as 0.
[[maybe_unused]] constexpr char ResolveSource[] = R"resolve(
Texture2D<float> scratch : register(t0);
Texture2D<float> scene : register(t1);
RWTexture2D<uint> heads : register(u0);
RWStructuredBuffer<uint4> entries : register(u1); // label, replay depth bits, next (index+1), original-rate material depth bits
RWTexture2D<uint> labels : register(u2);
RWByteAddressBuffer control : register(u3); // byte 0 allocation attempts, byte 4 flags: 1 overflow, 2 invalid list
RWTexture2D<uint> materialLabels : register(u4);
RWStructuredBuffer<uint> depthOwnerEntries : register(u5);
RWTexture2D<uint> depthOwnerLabels : register(u6);
cbuffer Shape : register(b0) { uint width; uint height; uint npc; uint capacity; uint targetCount; uint mode; }
void fail(uint flag) { uint ignored; control.InterlockedOr(4,flag,ignored); }
[numthreads(8,8,1)] void merge(uint3 id:SV_DispatchThreadID) {
    if(id.x>=width || id.y>=height || control.Load(4)!=0)return;
    float z=scratch.Load(int3(id.xy,0));
    if(!isfinite(z) || z<=0 || z>1)return;
    uint head=heads[id.xy], node=head, steps=0;
    while(node!=0) {
        if(node>capacity || ++steps>targetCount) {fail(2);return;}
        uint4 e=entries[node-1];
        if(e.x==0 || e.x>targetCount || e.z>=node) {fail(2);return;}
        if(e.x==npc) {
            // One thread owns a screen pixel per dispatch. UAV barriers order
            // all draw/merge pairs, so only the global allocator needs atomics.
            e.y=max(e.y,asuint(z));
            if(mode&1)e.w=max(e.w,asuint(z));
            if(mode&4)depthOwnerEntries[node-1]=max(depthOwnerEntries[node-1],asuint(z));
            entries[node-1]=e;
            return;
        }
        node=e.z;
    }
    uint slot; control.InterlockedAdd(0,1,slot);
    if(slot>=capacity) {fail(1);return;}
    entries[slot]=uint4(npc,asuint(z),head,(mode&1)?asuint(z):0u);
    if(mode&8)depthOwnerEntries[slot]=(mode&4)?asuint(z):0u;
    heads[id.xy]=slot+1;
}
[numthreads(8,8,1)] void resolve(uint3 id:SV_DispatchThreadID) {
    if(id.x>=width || id.y>=height)return;
    float reference=scene.Load(int3(id.xy,0)); uint label=0, material=0, depthOwner=0;
    uint node=heads[id.xy], steps=0;
    if(control.Load(4)==0 && isfinite(reference) && reference>0 && reference<=1) {
        float tolerance=max(4*(asfloat(asuint(reference)+1)-reference),1e-8);
        while(node!=0) {
            if(node>capacity || ++steps>targetCount) {fail(2);label=material=depthOwner=0;break;}
            uint4 e=entries[node-1]; float z=asfloat(e.y);
            if(e.x==0 || e.x>targetCount || e.z>=node) {fail(2);label=material=depthOwner=0;break;}
            if(isfinite(z) && z>0 && z<=1 && abs(z-reference)<=tolerance) {
                label=(label!=0 && label!=e.x)?0xffffffff:e.x;
            }
            // Require exact D32 equality for the independent material test.
            if((mode&2) && e.w==asuint(reference)) {
                material=(material!=0 && material!=e.x)?0xffffffff:e.x;
            }
            if((mode&8) && depthOwnerEntries[node-1]==asuint(reference)) {
                depthOwner=(depthOwner!=0 && depthOwner!=e.x)?0xffffffff:e.x;
            }
            node=e.z;
        }
    }
    labels[id.xy]=label;
    if(mode&2) materialLabels[id.xy]=(label!=0xffffffff && label==material)?material:0;
    if(mode&8) depthOwnerLabels[id.xy]=(label!=0xffffffff && label==depthOwner)?depthOwner:0;
}
)resolve";

// Read the CURRENT palette through the exact VS t10 descriptor and the actual
// instance vertex stream. No engine shader or descriptor is patched.
[[maybe_unused]] constexpr char PaletteCopySource[] = R"palette(
ByteAddressBuffer palette : register(t0);
ByteAddressBuffer instanceData : register(t1);
RWByteAddressBuffer result : register(u0);
cbuffer Shape : register(b0) { uint count; }
[numthreads(64,1,1)] void main(uint i:SV_DispatchThreadID) {
    uint4 skin=instanceData.Load4(48);
    uint bytes; palette.GetDimensions(bytes);
    bool valid=skin.y==48 && skin.x<=bytes && count<=(bytes-skin.x)/48;
    if(i==0) result.Store4(0,uint4(0x43565047,valid?1:2,skin.x,skin.y));
    if(i<16) result.Store(32+i*4,instanceData.Load(i*4));
    if(valid && i<count*12) result.Store(96+i*4,palette.Load(skin.x+i*4));
}
)palette";


// Read the actual VS b1 descriptor; no mutation of the game's camera buffer.
[[maybe_unused]] constexpr char CameraCopySource[] = R"camera(
cbuffer Camera : register(b0) { uint4 cameraRows[40]; }
RWByteAddressBuffer result : register(u0);
cbuffer Proof : register(b1) { uint frameLo; uint frameHi; uint drawLo; uint drawHi; }
[numthreads(64,1,1)] void main(uint i:SV_DispatchThreadID) {
    if(i==0) result.Store4(0,uint4(frameLo,frameHi,drawLo,drawHi));
    if(i<40) result.Store4(16+i*16,cameraRows[i]);
}
)camera";

namespace core::instance_mask {
namespace {
using Microsoft::WRL::ComPtr;
std::atomic<bool> g_enabled{false};
std::atomic<uint64_t> g_stencilEpoch{0};
uint64_t g_nextStencilEpoch = 0; // Protected by g_mutex; zero disables barrier tracking.
std::mutex g_mutex;
// Both original shader stages need an owned copy. The engine
// descriptor is borrowed during creation; no pointers into it survive that call.
struct GeometryDesc {
  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
  ComPtr<ID3D12RootSignature> root;
  std::shared_ptr<const std::vector<uint8_t>> vs, ps;
  std::vector<D3D12_INPUT_ELEMENT_DESC> layout;
  std::vector<std::string> names;
  size_t bytes = 0;
};
// Bulk DXIL audit of both pinned 2.5 caches: current INSTANCE_SKINNING_DATA.xy
// addresses raw VS t10 as base + paletteIndex * stride; rows 0/16/32 feed
// SV_Position. Includes direct 4/8-influence and integer bitset-remapped paths.
// The sorted HASH-chunk catalog and source-cache digests are pinned in UPSTREAM.json.
// Eligibility only: every draw STILL needs layout/state/fence/full-byte/QS checks.
// No engine shader bytecode is shipped. Do not add a hash without a fresh audit.
constexpr const char* PaletteVertexShaders[]={
  "00071046c968e8af477be6268d9cdacb",
  "000e1a5934dd5e1b0e414889a90cb050",
  "0020a2edb018f97c285c8a20d6d18c29",
  "0035c5f1075aad83a51f659fa91dbc30",
  "003cad661f85872c03ecaf8b31838af9",
  "00438779ccc0880dc99b799b6e6a979a",
  "005f47bd1ced4e37814ae3a1a7aef567",
  "006d304668c4d53f2468e63eece6fc36",
  "007278573efb725a119f6184fe0667a0",
  "00a42be19c3a01152c84be9e5956c8f8",
  "00b714fb03bf82476a811adc1c013416",
  "00c4c98802a75dae50914e2490b21a8d",
  "00cf94f8d9cbaa29ef95f65067c9847e",
  "00f1972889edf9c50d9f40c6fa8deb79",
  "012e6bf1935bdcfdcdaac30639183dd0",
  "01740ff08c81cb0ef6b9650fd670a2ee",
  "0179684ff1fe3c2706f1cc36a88dccee",
  "01d3554c1ba9ac2f4b576536a6013712",
  "01e27a8533d69d91fc33fce0406191e5",
  "01e8ddfb17a42c76d4813a272675c332",
  "01fa06ecb0b1dce4a980ddcb47e86723",
  "02039807ebeab211cfdf5faabc5b33bc",
  "021059d9892ed52795bfd6e6f486240d",
  "0220004280b02c825c482a9ad7820cce",
  "026bf068af0bdfd35b277ceae0d80b61",
  "02a9280548523509277eb046a7de7f7c",
  "02bc0c97b6d14c860f6e4c8b52870ff0",
  "02bc6d66a8897db4d69358ebeb624130",
  "02e0a9efb1f3973034566dbab20c2180",
  "0303a9f76663a6689fc17ccc1bb31dee",
  "032e2e73d650c70680db9d44da95ea04",
  "033022396c6cb907ec5a4528224f34f5",
  "0341cfe245d1d3ea91a1a6421678ca1b",
  "034a7154d3bac3e1c5283e469c9da112",
  "03554bbf281b07b555eecdabac5f4121",
  "0387c0fcbf344470b1dd1712914eb496",
  "03d9afcbb8ea1adab656f3c657728b5d",
  "03ff101fbd4bf3e8ef178183ddd0687b",
  "041aaf1e17be61fa44ea06185d35b06c",
  "0428faa274e2d0ef738499f734bcc702",
  "04371e5cc1b425e24e2f0bd0e5d4bf1e",
  "046243a0fb0b324df53a2b8b8d846832",
  "04682404de368a96531e5ef08af9de1b",
  "0489d78e1def694c6cdd97d633800710",
  "049a401ba49a041d3b231148b3a5458a",
  "04a02e374e177395c15bedf67824d7f9",
  "04da8345543116733769a9cb8233bfdc",
  "04e269f3a2e946896855a45b2dfc3f9e",
  "0526545a93f65b31e128b753bbc4887a",
  "05291847588dc9e198d57d9f6a211c00",
  "054e32da055cd6f83290b6d39350611e",
  "059bc7c61d5c52b1637a7f6747fc2994",
  "05b12921c65c8bfc2658fba122626d33",
  "05b734310df556157fd633c26257db6d",
  "05be11cf1487e629817780af88c2f347",
  "05dad4fd52a82171e1d687ef523ac653",
  "061d9aa33d25e1c919c11b3c2c7ff213",
  "06278a23bbd81225954917d7d005b6e9",
  "06286cdee62e83bb02ee42f692066752",
  "06306e47ec492ae8f851c3a68770c11c",
  "063ca48071d5e21b5c0f87712744469b",
  "063e4c4620e739394b1abb8eef9a1a55",
  "067b85ab23be3d20910d757b1ce9c22e",
  "06858c184eb2323dfacce0c28045c16d",
  "06947f932799869128e14be799347ac7",
  "06bf4c7b8b629c0253acf780f70709f0",
  "0769a27e2a28b9463779dd674737dc09",
  "077945776568d907b2eb0c1079833aef",
  "078b3025a67aad2593c4ebcfc3132c9c",
  "07c7e6542814192e328c4cbc2c04eb1c",
  "07c7ef4efd684f869398f4a9d1d681ac",
  "07ed50b06a2f30985a0a6fe6e377ffe2",
  "07f910126c422ad706b1c8288fba2fd6",
  "080492a2633db8245de40c365cc4ccbd",
  "080a8daff182cc205bb11bb746d902f2",
  "0831c3350869639366c004531208c030",
  "087ff1265087214ed1b7b2bc090a36f5",
  "088c287d628cf6ed623f882db9dcf51b",
  "089c9d8e70a4b402104dca1eb440962e",
  "08adc470088761d2f75736637a12eb84",
  "08b04f1bc872e00f907768d713716ea6",
  "08c74c6dfac58beee1303bc21246ea4b",
  "08ed0de865bd78d83b6126c2a47d01ff",
  "08fa8a63dd239954ff1cd529d6928334",
  "0914608ee7f1ba756d5b988a0c804575",
  "0916b58a848862309ad5c6d229af1b29",
  "091e0aad630c30b2c6b7e5a46c42d1f2",
  "0926c643e268dc495de3ca221007c629",
  "0930b3331df583864a97db02e7e60d36",
  "0935267b0978ad9d495484af04b40da3",
  "09462e51dd9957f598fa889dead8a8e5",
  "096736ab0dd01152393adc97938c2eb4",
  "0983ccd5404cad9168794239e1700621",
  "099bf847e7c59b053627ae9ec4796c56",
  "099dee0e0f5ede1d875e569e957719db",
  "09c32182826d330d571b0c72d157bf8d",
  "09e4660e4764d502cabf89d18e2a334f",
  "09ef4f881c996613ae6317c799a6335c",
  "09f531e6b72268e3b7372291a477f5e4",
  "0a0407e4c144fd80b0f3656a73cd9bf1",
  "0a1d9e6a3ba59bf80120ba4b65ea55d4",
  "0a30a5dec8df07c2f9aa87e6c62b4e83",
  "0a3442c3a41982584eb4d916e90daae5",
  "0a37b293a98fbc5185bb57bbc8934471",
  "0a39ceb9aaae8656d5e0165ab84daded",
  "0a4618478e74bb50ed107803332548ce",
  "0a60cc44549127ad2ba4c1aaecb934b6",
  "0a6b3c2017cebd16a44a7b682636d5bb",
  "0a822a38d6027afb7c0c09d2d8869f68",
  "0ad8ed62cb6e274ddbd4cefb9f8f9729",
  "0adf577ec50572ac3ddc817a160bd53f",
  "0afd1ef3cddc40a89835d35263014537",
  "0b3bd4de5a0b2cddefb997f95ae09927",
  "0b418c41eef280050c3c06135c68cbf0",
  "0b74014590a91137020d7821290bdc15",
  "0b851beff6297472ce832e0ff1c4d1eb",
  "0b8957202410c7f4c371490801b78bd9",
  "0bac3a1035b1acb212b7dd91107ae802",
  "0bbdcb2321d55e7c5137451a585fda76",
  "0c12fe5ae43f40aba9c78593247e73f9",
  "0c17e4cefc329a53b2ddfac661ac1673",
  "0c8506a687ad7bd7c4d6d53be2ecc032",
  "0cd0b80ffd7c87dab7a2ba40d0549f7c",
  "0d029c619a639c6d7be98105348aaa51",
  "0d3eafd71f6e90762f1bdfa247fb6c84",
  "0d5faf0ada9b2d75dd1b9e5bdb302fd3",
  "0d83bb81eb9847c2d2db973417110d72",
  "0d8b31d64d58e7c74d06c32ada1999bb",
  "0d90f31011d8a8ff307f4cc7cd184fce",
  "0d959d1d298868cafc8ed80597b15e43",
  "0e14cd02a8812f6141a44fb876648f57",
  "0e2aec3f75df5c6800f6d985009daebc",
  "0e487fd0f40b73365a6fb05a2b5b06ca",
  "0e629cc033b6f2949b6a8eff3bcdc8b0",
  "0e63df33e2f3dc36d9314255c77bbc87",
  "0e825a5f00eb978d87c76377e358a850",
  "0ec4235260d8464e03c00d7117ccaeda",
  "0ed8c3e3ddff89e1d693138f291f8cd3",
  "0ef9497a2c8a047c24231725d66998a8",
  "0f2753ad8ab57caaaf8a440fd3eaa609",
  "0f38fbde31a90cba6ddbe102d00f0334",
  "0f3fc250a4b47e8d5c947379293ee732",
  "0f63ff3ca7d2ec021710fd050956db11",
  "0f6664c9a10f4e2b2bf46f41796b1660",
  "0f71dcbdc52ab6c9a2849b232f37aa6b",
  "0f7b287228214da7f8cbf8714c88ef5f",
  "0f7da06b02973c5d48a1f194bfd39445",
  "0f85f11b9555828e18f3021c917bf9c2",
  "0f9a7f16f6d36f5fe22d8f86ad37de0e",
  "0fa7dcea907ea8815c1743c49031bffc",
  "0fba2776042c4db31350fc5c8ddb24c2",
  "0fcd5d27f06e9bb861e43e937db29ca0",
  "0fd462cd9dd6f0227229d85931ca8fb2",
  "0fe3e6dbd9a3981226f8305014ceb64e",
  "0fe6b0341bc735e0fa539d70c171f539",
  "0ff90aa946a6712867b8954cb6bc8a58",
  "1011d68ffdd05f5d9731c69a7015f414",
  "101f97542c4b90d4e3eca42944c52621",
  "103a651724a55c54a1779156dfe50268",
  "1043f742ca75dd9a583c91bdc4a0b091",
  "10456c2f2f635a5eadbc6f6eb08a88a6",
  "10508f402ac7492e585c5048067cfac2",
  "1054b230eb1c4af6b4076afba7ede8a4",
  "1077189b839731bd0e93a1b6001b7acd",
  "10943646a152c221d79d6d24f88c72c6",
  "10a50639553524c884f12d258949a334",
  "10a947e7dc147d61419b05209c6d9206",
  "10ac7a9fc703b47e92f897548023507b",
  "10ba3132b67303a994b6df381400bf95",
  "1101b3212e62bd35ba7529d77407305f",
  "110760c13e34d08b6c3406d90477fd92",
  "110a99125d10b8fa6e8661d4bfc5bda6",
  "1119a20c4a2d3fcd2358ed0d837dcc5b",
  "113759e567636d10bd4a7c13fa9d7832",
  "113fcf98f1367ceee26e7adb46269a39",
  "1170a8270e3990f3c40a2898105690d9",
  "117ca444ecdf4306cd13888dd9ec0f94",
  "11b78f3481e9f68ecb566a22ec9d10a8",
  "120d7b3a2839d8ff857c58ed268db848",
  "120e582856615083f0ccf06fa5695c74",
  "1299033d2372d723851ff9bab84051f7",
  "12b63c01b246d03450bddc752766ba0e",
  "12c64d2bb5f5730c3f75da1131ff3273",
  "1344392061cbfc126b02902abb9fbc9a",
  "13490357b5dc640d8ba19af66b47341f",
  "134914dd73e55ffbb93a3c1feebd95ff",
  "138a1b2c0987070d16ecec8f1fd7a4a2",
  "13aba3da80e86cca282e7af81e7b2077",
  "13acf112838c4d4672c9da9030ac6f20",
  "13b8bc96cf5a4efbb401c09afca62094",
  "13bffb34c0ed4d1de16600988accf6fd",
  "13dd89fa0a4dd0ae3c24e5db8873473a",
  "13f9dfc254bb9652a68a504f9a4221ea",
  "13fd867e1bd512e52b4a6bb8516a6d9a",
  "1407f331f50e6e81280a5294bbad72b7",
  "1415c72ec28e320cdb79d24d290aac46",
  "143c41d343edf75f80372ec355f5a108",
  "144b53c399ccb5480d936c1acc99c844",
  "14d0fc4d1b8cf2a5d0880c2870ac105f",
  "150c4720a53a38ccbab85a7c3c5d72e0",
  "153cd89d4baff7fd4f6cf3542f7ed6f2",
  "1566c16503fc110879f0f924a9560c1a",
  "156740d272b4362870dae8c31210ab82",
  "157959f1bf5a1c5e96dcfc2072852143",
  "15dfca8f596ad66e768593d0783dec5f",
  "15eacfb404960b839f947a5aa4b3546a",
  "15feb8c4894e0d11151cdec23431b9f9",
  "16024a99857f05cdc307d92d1dbd9199",
  "163112a2aa8bd29b02726d4846492244",
  "16c81f95872c409eb40cce86b04a7711",
  "16ea43c268feb1e83a78ffdb56b6e4ef",
  "16fa1bf8d4a873c8be44de6bdd4a69fd",
  "170f964219d2f5c18bff2f1e438cf38c",
  "1717835d27ef334659419777960639b0",
  "171fab1e792e34b0d62a5ec002bef503",
  "173102c9de85aff7a4b95f15965249c2",
  "174da433fe60688aa063b361e6c979f7",
  "175846ba3148c9bd7a0208cb86912d99",
  "175d7e5f0a2392d107a966dc46335381",
  "177d455ae484ef14964c7fe7d796f491",
  "1784e096997777a84ae0283486e900f3",
  "17914cca19d27ded3c5cf304c91e76be",
  "17a1e4c51f4a6741cdbc080edddadf8f",
  "17bd38e3a8b550a25b34e8ef0b1de46b",
  "17e21e553ed1487236b67eba4e0f39c1",
  "17f59588ea725db38307a5e4c668735a",
  "180747ad701cc203b330fae6f9cc5060",
  "180af8086fe1dc9d8e85d2b4ec0cb0c4",
  "18214eaeae0a9fdba38863d3c91d76c1",
  "1860da928d6be3c11d01f03203c243fa",
  "18b7c6480ea33c87b56f111be5642e04",
  "18c6e6302c5d71b65bcf090431e5dac9",
  "18e99c67d1b3d026d2540e0cfcf28b0b",
  "18ee9111aae5edf5c88d3dcf417ff857",
  "1920311cb5cfc51f1cafbcd285b71381",
  "1921c1d7cb7d479ea6125613130eb7cf",
  "1942066debdf52c1024ec3110a7e64ff",
  "19698b235d09ef225895b7cd06cf095c",
  "198698d63816a4b44fbe7fe3155f5ac6",
  "19aadd83ce1ce7872504d26d563a5909",
  "19d34242c842c43364d3ee975f240ebb",
  "19e47df8497c81d8e38b235241c2c834",
  "1a404c5b7b8cf3f80ed2a7adaeb991e1",
  "1a5c925368c5501b907e75a59d5bd369",
  "1a6a0bb850e7d6bc8d6c86135318d2be",
  "1a95a39d3bd66a7fdfa4a4663485f41c",
  "1aa8fd2f4ca43f75774c422b651c728f",
  "1ac98d5515edb9976b6b91d183063ddd",
  "1aeb1e494dadc3bcabfcdbe8daa51557",
  "1af1696606655118b6d6225de2af981b",
  "1b0a80a32d7a6b9a6ab6eef08acd249b",
  "1b0f0d1092f0dcbda52a34454fb6f098",
  "1b24a1f0d5731800106a04bea10d6329",
  "1b504c7d348e6635bea1dd6c90f12ff5",
  "1b55cc37bd2bac1c3ad1c93d28599ac4",
  "1b5c7eda8772fe10fdb19732c9571174",
  "1b97e085deca82dbbb98d19292d1fe2c",
  "1bfc335cd3e1c667907dd83bc69794a0",
  "1c0279469d81e45c75f20cb3a9b6c528",
  "1c4ca9ae27c7bfc3b90950b910ee5126",
  "1c8da6456273238eb047789cf35666f2",
  "1c90a35f9b873c853da1c6c62f729525",
  "1c96af2db45fa3551643af4c624133c0",
  "1c996f9207f156506186901bb4e0cc01",
  "1cd4b300736b6bc2a278ec59b76e4417",
  "1ceac6b18dae6a3af1d93d756c276a8a",
  "1cfef1ddb2e39c7edb2e4715d4277973",
  "1d4e8dd20d251cf015f6cb75fb91379e",
  "1d6dd841b8e61e29f2fa71ada8918334",
  "1d8cb0db31d9f54a6bf08d83797a47eb",
  "1d9afd16488d6d860311e7e2bbd40109",
  "1da63d1923e4ec72bf3a957fbbe3f9a6",
  "1daed2c3034560248ec77ba0a3c658d5",
  "1db770040d66c74385344cf34cbf9799",
  "1dec46e918961e219bedcf7804e4772a",
  "1df634e140b43f2367b7090c128ba72a",
  "1df7a3276f9a2258cdbf4120bfbaa853",
  "1e55ad04f77567d6365bf6c323dc6825",
  "1e5b3e71c82fec847e1b9b5e6739e3cb",
  "1e67f32c402587e6c12e66d0a89338c7",
  "1e6ecf6b2c65c23f49661bccb258fc5e",
  "1e7a4cb56390a4659c2bdb4b352a43cc",
  "1efcdc053f7a54bb09463edf8394d239",
  "1f1014ed95ffd3ff614f4b49c576c01b",
  "1f1dc9df87989ab058fc4742cd09eb5b",
  "1f289079d9d7133b15cf9d5375e4f7fe",
  "1f4832336093638e9491865471662a0c",
  "1f5b8c5cb1aaafcda887d8622309bab7",
  "1f766a00c5b3f0c0b01d0501c72b03c0",
  "1fa6dd0c729944fd030f501aee60f924",
  "1fbe6261a74c6f3cbd838cf5a5be628d",
  "1fc3772822a947b6b76b7534ec4ba3aa",
  "1ff11b3d18cc9f9f21528771a22d1f6d",
  "1ffdc8a65f0046abb81ca244215d9695",
  "2015b54357e61e19586ac8c87994df74",
  "20336d7e22c7aec5a481e6b5ef680065",
  "203d04d922c19a7d0f1022140ca64559",
  "205361ff6c586e75f4e1121140fa1f0d",
  "205ceb6e9e0822fab7c1792a7476d57e",
  "2065c0bb37760220a67e6124428c2794",
  "2089f3427798729af0a6a3a3ee5788de",
  "209b504a4720f8c862f17f095c4730b5",
  "20e495206f0327089f6cdde1596143f6",
  "20ff74848f3e1227e8deeaff5c6535cf",
  "211134efcaa3800d7c6fb464a9f2b617",
  "213b70f9252238fab476099e4131c776",
  "214160bae874f32e285bf191c4c4c33c",
  "214c994391a3922739116d41fbd1eb77",
  "21794a75bc2f65239f69ede9f05b9b60",
  "21b9ce9f66f7cc74e79d58aa8461cea5",
  "21ba33665da1ca2bb13556d9bd52d888",
  "21cdec917a32b335b7df7759d9b27c48",
  "21e70af8f32f49ca464852f86f2363cc",
  "2205f2aa4828ed4a99ac23750a4786d9",
  "2217c40a495df9da625d40195965c719",
  "2227a80ba7aa7e8392989ebff41233c1",
  "22341f606501e4f2d8afa0db11a84195",
  "224c93e3d566ecdd22f5560ed8307526",
  "224f9ce2f61db3e6bbf79a9642b17d9b",
  "22886345cd3e0848fe3c671bee04a332",
  "22a9d969b50ef3dca302cb9c98af28eb",
  "22e8fa683746ab093052235539330bb6",
  "22f48ac27c806fced4687f2590de12ce",
  "2302a4d30251e92c74628b551b06f24b",
  "2302fc010d089617bb40713d03bf3bea",
  "2342f124bb7cd81d57a12ecff2f88401",
  "235110ca54bf4f19f9efbcd3d8e30fba",
  "236820a055cd207e487ba6429fc3b383",
  "237f98c9008cf35f60f3b928050b712d",
  "23897fec27ec362198386bce7c95507d",
  "23a9c1794f6506bd458137db44418758",
  "23b1238d580dd1fd6f5d2d457fcb7f2d",
  "23d8c60198703947a63f4d203f83ce22",
  "23ea8f8c9d988f1de3fbb4439f32c10e",
  "23eeeeefe472a60eec6507570db56135",
  "23f644bde7f7033227d6e46c00eef3f1",
  "23f7a43f92f5e6c38caef888fad62d9c",
  "24134c6f98e1c0fc82a79f2e5361e34f",
  "2419c692341766d3396981b3e8c040c9",
  "241cc8e804dd18e49c0a3d119dfb1186",
  "2441f8e2a9bdb897a0c34b556e780ab3",
  "244e337b8d78a07a6936eb1f2e5edb84",
  "24652308ebd3a669862740ff27b05b9f",
  "24893189c6fdf31a4497fb360e3f2678",
  "249b0973c1aa42775e643bae99507932",
  "24be2005665b7dd559a1bec67376ca64",
  "24cc18cf0bf17abe63b74a0c329210d2",
  "24cc5e0b5abb235d5cd45fce1d5b600c",
  "24cea30c0b7e4151600ef59f2b606dfb",
  "24eb209091e48c3f500c6c65826f9b7b",
  "24f7e540a16ada4c2822d69d0a044681",
  "252558d0ef350b9a5c4cba3965dab830",
  "2529f9ca05c30bf79887759205665ed6",
  "252a66b35a28ec0d540eef8b28af187b",
  "2534e830983b9e52521bf772be586269",
  "25456a017960d468c46ef468b141b647",
  "254ad378ac8fcc8efdf6f47d8608be1a",
  "25536058c441ed9ef5187981459bf918",
  "257806f135cb416f187338cc037473cd",
  "259af6a2dc1dea64a1a1fdcf4061ccbc",
  "25b5ff7518e9c1c00b907b334a343623",
  "25d7bf324aacb24d906b48288862f06e",
  "2620e854ac8e9c7bacd9f23d0f51b8a1",
  "26390464a5b755eb15f1e654609b0826",
  "2677b48c150e439c9007f76fdd9f3f80",
  "26a5db41e1c72e62bc7879d78e26ec15",
  "26ac06334702141e534c1eb862d9aa3c",
  "26acbdef5e86ca79f5967f3a92894226",
  "26b7e86363e7664798835efb1bf9e7a0",
  "26d25e80fac1cdc76b2aab2bb47a4141",
  "26d42c3084a598aa36e5be65645eb2c8",
  "26d5b81ba30fc5e0cee253f41d32bfd4",
  "26e1c88b1389c450e1a5515bd9b9dae0",
  "26e658adab6c4eb01dbf142647074b49",
  "2704767b785f023f8856a4ec1944f316",
  "2777f197b51e45b01a588ac10ce4e673",
  "278032bbf2ff0acb3fccb22353c4998a",
  "27836b346647b5e4a2ce3f9af92da526",
  "27da12e5362ea61ae52062f37d04f908",
  "27db4e3ef083dabb68ec82e76adc8211",
  "27ddce5732fc5a51f5f2c827c56ecbfc",
  "27f1536120597d3666e771775bf1912e",
  "281cbf1fdc571e1c4e26ef8388c9d4cf",
  "2822b0392f8071d67dad66455811141c",
  "285beeec89633cd23182fad6405b4a7c",
  "286e6879e00c9e16e0a7239bed81c781",
  "28a46883707752b9ece0148d4a27691f",
  "28abb319b533551ea054e28a1dee3bb6",
  "28be97562c38ee56a74ea9dc4593f34c",
  "28ec892c7fab95f0bac40e7d20c0c1b7",
  "28f46b84704fa63cf30607ff64f70817",
  "28f50be36d09742a2712335d87802749",
  "28fe219c989215fe1da5906ea5f0df53",
  "29012b3bf8e3d0b87e267df6af6e6fd3",
  "290bcfa0dfa518807be72ce72fa35842",
  "29177774bcda9188fd9a005fda6a50f5",
  "2917c1ae3847e074ea54c28f18095a24",
  "292ef47188530a9da119f066c80aff3b",
  "296bc25fd49d46b7dcef5fa1c83194ef",
  "2985760ee0f5c2c29251ca349fe1d6fd",
  "2999e62838b2c2fcc37a3b79fbe9488f",
  "29abf87729e161c11a1ff5ecf4d74ddf",
  "29d794d36b3da3f808a30a8a8e62fc23",
  "29ee7d89376e4d364f61b48475ecb8da",
  "29fa377782fc67855579fc0b83965e1b",
  "2a0f0fd71795189ba84b15ac12f7dfdd",
  "2a50c7bd35e2de9c64839ddc22aafb60",
  "2a5ac35819fb80949610c3ae5a25caa9",
  "2a6b49cf497fdcfd908dba756fc351aa",
  "2a6ea1ae9f8d9fc0b0822887e7aebbc3",
  "2a7618582e9aa74f413464b7d22d1497",
  "2abe7231dcd6044eb0307389db3e44fc",
  "2af466134bc0daee0db53df8a3f61dc4",
  "2af6f7524ee1f3f8798fe4b7f877c416",
  "2af9c31c7ba1e634ea3ca5510bb60280",
  "2b18edf008ab327e9bf32c932a197dbf",
  "2b2d7458d87ca3d69b76606d050b00d3",
  "2b4bb19fa595a46b2d210205a0a2dbbe",
  "2b55e0778c94fcf15e96ed28d7f9a893",
  "2b571503412a335e34397e6e18b46112",
  "2b806f3a7bc277e007938af07f90027c",
  "2b8ac61b5ec23052860b218f8786643a",
  "2b8ee46f6bdf461f12fa8b18f608773e",
  "2ba7c53bbab9b1dcf44e42ec711b4829",
  "2bb148140dcf845573b230d4ee7150aa",
  "2bce4a3cd528f9386fd2507aec9eabe1",
  "2c1946cda32ed97f97b9e6343d7d2130",
  "2c19f80bb4abd55393e590e71481fd17",
  "2c6832f98a2026400f4a0eefcb98ee29",
  "2c81617083756cf310620821cf35389d",
  "2caad3bdbab6a588d7aea29d1612c9b7",
  "2ccb3779960d53ea716ae0a5601e3478",
  "2d0557aeb38b2da0339062f1cbce1507",
  "2d1302e6cbafd4dc32e5bdb2d1020807",
  "2d15564fa8752d71dfdcc906ab2b6c6f",
  "2d22109e98da58ed5c7966bd7eeca4be",
  "2d3849db331dfacc975c335c15e18855",
  "2d513affba19e9d75ed7d3188f5d4510",
  "2d5a5551dc3420c75b36cf9892b01ea2",
  "2d5e17f56dda774b2946c1b15fb43099",
  "2d66bf78449c9db180e5a63daef46217",
  "2da241d077d9f525c8d9302b3a574b69",
  "2dbaf7ddc6ce2184f26a4ba69825862f",
  "2de5a35c270c364641b59e253cabd749",
  "2e047ec7725ce335014fb124c1423835",
  "2e075c93f7e1fd8730fec4007b49d0d4",
  "2e0a48553d140a7e5b6b7e20deebf6e5",
  "2e246e802fdf6502752500ae345940eb",
  "2e2815de2bde1c5a3c788585723200a3",
  "2e3467cf7575ba9fb7d6e93d55768ed1",
  "2e51ae630661d4aeb962ff8aee484d84",
  "2e56a0071387fc84cc92e5f11eccc1fc",
  "2e96e139b1086683e206e422a69c443c",
  "2eb3b341efc352d47673e31ed97081c5",
  "2ec4cf3fb2e9ff4260018e4beca291a9",
  "2ec680ddde07584c90daf5bce0b152a2",
  "2ed635aef798d1f52edd7f15b2a00421",
  "2ee3334661b25d303e5c1d336363a948",
  "2f08a75309850d4f404d6f25dd19da50",
  "2f0b7a96e0a42d9367e066c73c40b4b3",
  "2f3c4d2c8b2014db1cdc78f91aa11f90",
  "2f471874811176e0503ac214fc96b888",
  "2f7e46bbb309553da6e4856b4700c822",
  "2fdb1a52267bd826c80714da00c43fc5",
  "2fe85d22426325201478293ff748143f",
  "2fe88ef739a9e52a21ed50bf75ecea62",
  "3064d33dac1cdcba8b25f114154c8f5f",
  "307f79dc47d71884d59c8b7db866cb56",
  "308c0a6923633ac00badb47e5ae65e9b",
  "30a4fa402569546b9b4cf7ecee71e159",
  "3108b333cd54193d225bb053b01467e2",
  "31128c0badd0f166803ec5cc56b86250",
  "312f75a1ac7de5ed48e82fada426183f",
  "313d525cd50d83e7c31164adee3b1fdd",
  "3156a3a4cc3d5a053984af3df743d52e",
  "316c74980d238b76da1e6c619cdc59ae",
  "317209daf6c88073a14cb6ced536d88c",
  "31b64c7cc196de4ae54d28fb96b9d0c8",
  "31d66910bb17266715e6ea816222bcbe",
  "31e163cd31c3ffcd6a0b7511285875b7",
  "31f4cb107f5673268f03f8261a124a2b",
  "31f9d5c540addf6de53cdf886322a078",
  "32138fda1c6b216f927c6e8f390c38cf",
  "32199162c0867dc72f3b676d09b033bc",
  "322f9fdc067412d9c6fbf4f5ba730f1d",
  "325305a7f519b019ae28004296176798",
  "326524bdde38e8aa457ec831d4b7dd65",
  "328f77cfba9da4eab2a3b436756bdb87",
  "32a2d7be8b536977777688a78a3fff79",
  "32afc06b085ad79fe73ced9e2847983e",
  "32c2eff81135971c3c496fc7aa8fb590",
  "32f03086817ac2f5b19158cee438ef66",
  "32f8f7708ec4d2d24cf2fd66f8ccef6b",
  "33094ebf190319093bad8719f7b20ac0",
  "3315c600a85cb86b9ed5ffbb85f1c443",
  "3316885dc592cc9157e1d11901517f1b",
  "331c4d21aa1b8baf6ef00183247d9970",
  "33246e538665b976c4fd2548b166e725",
  "3325472e19d42e9951e6bf6400f59dc9",
  "3329288a1012b648e97fcc359b215592",
  "33a7d81959cac63c93c9f46db0ff303d",
  "33e18a7e709d800d79478bea7ddde3d6",
  "34094cb2bcb43dcad3414fbd75edffce",
  "3452f6169d81948cd3dcb7aa0d85870b",
  "348362659ae5cb08ae4be7dd426c6ab9",
  "348db9298289c9b5e7d9d75748d2d0aa",
  "3493d3e8a83c0ed0890993583b3843b3",
  "349d246a64b59c80164582ca6519b7d1",
  "34b2de0186c6aecf9d341fc89205b4cf",
  "35092bd99a9f096d323b37e6abb9657a",
  "3551db89387955b3182c358e0c46bbc1",
  "358ce82c685ae58ad994b948901e7d1c",
  "35a0270533c5e42cc2260845bc0820a8",
  "35a74487632cc3c33ce0ec4964e34856",
  "35d48375b867cf0801cef911e8ac702e",
  "3612fb020237f18882bbdb0a1411c26f",
  "361d04e3a5d1bbf4009d892beaaacb83",
  "366030d69adc93282dfd46193885faa7",
  "3662dc438fbd45e38257b1c9960ab7dc",
  "368677c509e5d2d8db0bdd92ef48af6c",
  "36af420e9385c0bd071d5d370b4481d2",
  "36b0fd2bfd682e6d98d771b9e442f828",
  "36b30ab64c0b5312b8e96838ae62fc24",
  "36be128021ebf1125415db10b6cba648",
  "36cd3e3803b12dd7bb037456ad46d91d",
  "36d833a70e5937c61c47782b80da253d",
  "36dae46d9dcb247e57cacca7164116c6",
  "37446212733995624c3e205e6840b707",
  "374e5ff5202a05db93e021fc902c18ae",
  "375be88bf0a7da57cd3ff7272027cf74",
  "3797759950d07e74a907cec673530de4",
  "3797cc22cdf02a88c766d8de34011925",
  "37ef6193eebd3885cfa2501e0e4640a3",
  "385d1ea4e46701baf28cb49caa19fea4",
  "3860e1c46b3108ca967ed785e009c3e7",
  "386f41ed4b8aef70a3453f459627dc77",
  "3880baa10132818669947ffb3e6f7153",
  "388956d5ab3ae0cc98fa347365857ce9",
  "389cc218fea173bceeadce9582ea672c",
  "38c05557f1f6f70af96295d7af47cea4",
  "38cd5f743278a4f702624ce755b5e8f2",
  "3905eeeeaa46fb183f412458bb34d906",
  "3927f698b6936b84710575f7e86fa0c2",
  "39586653b3cf4216b42c3a561783df25",
  "395bcccdfa283f4c131985166300e4e3",
  "3967a7d927f512180d96afcbe86ce603",
  "397d4e75bfc3a215a9960c12e90874fd",
  "3982048fa5443916b32e05e277581fc6",
  "39a11678c53f50d87aba4a699fda8170",
  "39c8d8ced17f2e117dd96739ba8bbf4c",
  "39d726b26a474ee93251588fc3a7003e",
  "39e67baac1c4abe3472cc80f1cec32b0",
  "39e6f5129ca64f3d7c40af52fc368526",
  "3a0121526a30f1095d2edaafcac1ae44",
  "3a035aad657d8fe1c09b77479cea6a16",
  "3a122fcdc9555480676ab894a5d8f828",
  "3a735a3bb4e0cd7ddba10b115c1df0d9",
  "3a953476965914c99cf4f2d3a4f80a42",
  "3a9f3c3125eb3af8c9dcb209cfd8180c",
  "3ae0a5e36b06163bb1290e1060e1cc66",
  "3ae97e018225d51082a1625a6f026bc1",
  "3af782657fe87c99418e03a765616ac2",
  "3b0568b9f00a92abd28d6c83d9c80b42",
  "3b05c4e3bee6349abf74363d61be83b7",
  "3b4b2e51c292c62274cdaf847cfc58c7",
  "3b52914cd00eab17dbc4aca5bfb8b56b",
  "3b5f1cac72f0a22e38a40d0146e31e44",
  "3ba4adf22ab9b545a31ca19626500b47",
  "3bbe80955678fb6b712e45f3ab3058c9",
  "3be8db17008f3964aa30e6e359fc51fc",
  "3c064fbc281287d5ae732b9163535ac1",
  "3c211b3fa74228687c6e4974bbe3b076",
  "3c324a111d04aebfb88881ba0b2a583f",
  "3c5a289140628d539554a0c404eabeb1",
  "3c6fdb25f05569b1beb9ec8fcc48ca59",
  "3c7422c0ccd93665d5ed4147f21a0cbd",
  "3c7963cc3740c6a236836108f1e24667",
  "3c7cbfb1a28787b2fde2a70d09a6cc47",
  "3cb7d0d1e061ce1f9b46061954164be9",
  "3cc851c2b518bd8cf99c44551966e400",
  "3ce4eaa8a28811550793dca7e6146909",
  "3d03480e3a1a8e1b2233baf3a5fe749c",
  "3d0645a61f0838ca88d0855a9d46abef",
  "3d3aed97ae05fd47469b01f3d56572d1",
  "3d68ea99479559d5dce598cb3a1639e7",
  "3d6d2ce2f0dc9bf7fdd3a4e6322af91a",
  "3daca33937587b21990357c9ec24baed",
  "3e0be04c70bbb7bf21de4be1adec2707",
  "3e13db071c6aa38b4b87edb8286b05ff",
  "3e3a332e639b419dda3ac8ed966af3cf",
  "3e671ecb6520f54fb940071a4841b331",
  "3eac45bd033822c8dd631d0ed18bbe1b",
  "3eb0af693a02af950fe4c495c9bb479e",
  "3ee8831144289d3f49cf2d94da887aa4",
  "3eead0234897efcd359a92e88c9e54ad",
  "3f25e575f3411fe632831a2ea92ba937",
  "3f44a5737d63071d23fddd453eefa2b9",
  "3f756ae571e444a4b068089a6feeaaba",
  "3f87a6ed96cb6a2c7479e3eaf1d46aee",
  "3faffe7934d63b9f5486f31e3b4bf562",
  "3fb6a165d124f1eae5a00213c4135f40",
  "3ff1759f6935c0ad7b68934b14e4e6e9",
  "4000e702e3b54a95cc2ce8109288184c",
  "400413394eef00ebc58713ba8714056a",
  "40064241516009afb68cd5c25179d166",
  "400b42c965d0f51f1f86d4c97895a9d6",
  "4025ce200765b8186be2774208d2566d",
  "4034860b64cb889e99b680884a119a14",
  "40408403027e06c5356bb779039f6fd1",
  "404e67215e312b72e9c164b94bb955a6",
  "4062cbc2cc218cec67f6b50ef5fe2522",
  "40850a6f224f4087335fbc47a956d758",
  "40d1d76ec23efbb5ea47f17134995811",
  "40d88ea414baeabba4b3f2fcc01afb89",
  "411d07c59043b878bf05905f955cabc0",
  "41336a3b3e37aca6aa3e9ffc40844a6f",
  "416e6bfadb970fe395c1ff9585a7e8ab",
  "41740c7c48e84ebfafc0b2096f6bdce9",
  "41c18c87422f39176e8fa22e4fc329c0",
  "41ef594833ac40202a251646f7862ebb",
  "4260491b7c7d8f10535f875636bc8816",
  "42ad98051a3790f5b23c84fa589f4e2c",
  "42ebd00cbc8caca5090db2bd5f74c631",
  "42fc0fe886055225c25bcdaf0f0e3a30",
  "43000d29837c1976411cd62fc7b6ae53",
  "4337f23d600ea97a333b9161fd8bfc3b",
  "4359f6c8995c118346d20a29d97b8ab8",
  "4381e18d2a34e70fbffb35da816b9b02",
  "439eaea7e3669313665fc4895cdc9a29",
  "43f62480fb2fb7f4898b65e89d1e60b1",
  "4404f1ad57d2c7deeb3ebbcb7aea11d8",
  "440e824c5b1e8c0e66c46f7e8c780b2a",
  "4411855075a6281c5c9251c93e4f9a8f",
  "4430150c1e4db879e208ef9b64bd5e20",
  "446d9d734c757f3e004df46cb4fff1d4",
  "4480b49444e0ea143011d285b7dead5f",
  "44b6a2f0b3410973ce68232426ba4bc1",
  "44c780cd69f2361427acde349cf6f779",
  "44cac23a93871e30bb29d808489e9ed7",
  "4537db5b282ca05d7c71e1135dc015ff",
  "4550d2fed36851587805748f2740dde6",
  "457489220ea86b863c25e340e5476f0d",
  "4583678fc965c4f0b43df3fc216a54bc",
  "45ae2956387c82e62559eaab6be4b2a8",
  "45dcd323c4253179439d39f52b97e766",
  "4600ae02dcbc9522dae949507a9f0b7e",
  "46077464a3da14e59ea0eb64fb741603",
  "46282cbd52aa9aed8bb6bb4262429d4d",
  "463522d4361a6048b61e2e42b65df5f9",
  "464063e9870fa86461dc89ccfbc2f242",
  "465a5e4754b9b48ee44f91baedc9b156",
  "46821aeb2233bfd2c193abbbd5e8b8bb",
  "46b051cd4f7f634f34dc03ce1fd4b5f2",
  "46dbfde848c2a90a73d5e7ab14cc7456",
  "46f31e3651183675eb3560dfeee2162f",
  "46ff31deb6daa092cb38bfc85f9cb746",
  "470186d749ab60a19efbe311999db523",
  "47151f7f146ce0849332f927439874ce",
  "4773a285444946d3f43e0da5e97fac7f",
  "478836c7cee87ad8c3e15cdaff347a71",
  "47890c86e69ad5989da1d7868766544b",
  "47e9d4790f4d6be8d12c10088d79351b",
  "485193407ffda79ffb00e8699b2d3930",
  "486579d9385c876eebe62c7808c9ed4e",
  "486f802c5857bcfc7414fd59e4a5c927",
  "487a78f42edc9e6c91a366f7e7f9d65a",
  "48af78f2a303f9e6716581636580eae4",
  "48b2190180edc2daac4cb34d3c428977",
  "48b4c496b45070ee1b8b3927670cf489",
  "48b70616acb8adab47c782dfd7244b98",
  "49588695067c13d525e3859522cec156",
  "495fcedc2ac7e0f3e7a3a494b538963b",
  "496c70b182a0932df8310ce862c14149",
  "498a368a0744dae0964881903ac89a45",
  "49b60d2d72bae246240c9d37d85c9ab4",
  "49baa019197639bea1fc9286f88df698",
  "49bdaff8f975e73a0bf4ef2b203d2c7a",
  "49cd8a31ce870443c2e09e6a46240e96",
  "49dd391d1daaa52ad81ef188d22801a9",
  "49e35ffcc73106ce310410c136e73853",
  "49f2f2d3b48ac5595569d514b0aa25ff",
  "4a1cbaa349de5d9105fd3c9e22110033",
  "4a1d5ce1e52ff048d6b42b0b5d230496",
  "4a1fc1dc3b230dd72099ab056d55e7c0",
  "4a342dcfd2b057600573acdbb1019681",
  "4a58d0f87e8cf1f3fbba3633845e3e8e",
  "4a67e0be0eb03b07a9e8f616572e8681",
  "4a695bf6b1fea194257bec7c6df4a76f",
  "4a73422af580fc0c6bb026de934f4601",
  "4a84c64d85ad22037016f9f0e37663f2",
  "4a97c693e3526e38f92fccb913b87a95",
  "4ab9c3975d09aa808e32c58349a872bd",
  "4abcff6beb8c7d64646d9d72bc296ebf",
  "4af803dc9864c890f9da9d8e1a72bc4a",
  "4afa018e6650f0ab5a2fe38d25245635",
  "4b194c2eb8e109e14ad3acca754e6793",
  "4b1cb5b6d59fbaac632518fcdc50f81a",
  "4b33150d688100400204e3b555e17686",
  "4b697aad0dbb67953af9e93e96b0c1c7",
  "4b921b6ddeb9bb87f27e53e2c56460cf",
  "4bb4ec981c12ffa1f19b75bffe2c46cb",
  "4bd12415d3f030b060632532b21db0c9",
  "4bd237090274f4570afa50b796e4ee6f",
  "4c640368edfdec41a0ffb5aaea5338e5",
  "4c6de8fb77ab46628eb884719c3172da",
  "4c738bc41af373ed633965a2f56a3583",
  "4c76949f6a3d51bcc2b18c8f76e565d5",
  "4c7a08507b1700db8a5dde8cbc56f433",
  "4ca097b7ccc2b5e5b76952a0599ea705",
  "4ca94ace1e6facd15afbbf953272a6c5",
  "4cc68b43fbaf90d0be56f0ab241a5828",
  "4cc92930c431e41de80996a8fbe1dc37",
  "4d00c11efc7331eab802b76730ba38d0",
  "4d142850dd193c9982d8590d336865c2",
  "4d27b30e44b089ca8976ef687f5ac366",
  "4d332606ee99019fe0b7b1f885c86ebb",
  "4d3ab8ca8f7941de8db4797019a78231",
  "4d5746e3b7ba2d87bf1cbf1ae7a9ee50",
  "4d785d45a53a7aed46d6f55fa6fed3b3",
  "4d8c3f72a7259e348c91d2704303b3f9",
  "4d907e88b3c379e60da5d7a19ad885cf",
  "4dae325691e9ba9f8dad9fb2fd6f6542",
  "4dc1ba90ba0606f318ea297bfad6b772",
  "4dccb2485011a081790e55dd5a7d2f3a",
  "4dd1fca2faa2fb605a2f5e65a482796d",
  "4e2f65b653ee1a73a28d853cb8a9d25e",
  "4e39922d86a204e1c4a18e50bd805bb2",
  "4ebe158b3fad6fa5830c04a7fa15131f",
  "4ed14a4bc836089bab2fb8c00673bbf5",
  "4eeb8a31b6bf98a27f073eb7228ae691",
  "4efd167e074e88768b60f225b75406fa",
  "4f097f88ce4900c1fe9b3e007206daf7",
  "4f1cce300f0c322a52f73d603235c2a3",
  "4f4f89f42a6319bb3caf215976c406b8",
  "4f55f2909dfbd282354ed4b07a169200",
  "4f638b63cb9830ae44313290238b8585",
  "4f95fdc8b3ca1f5fd3decfb31a2e7b3c",
  "4fa0168f918c477c0d06c736269a73cd",
  "4fa9732c8b5ab836c1c85ae7184a5567",
  "4fab54e0ee21a94f8f35697ad117b18d",
  "4fee8bb0cd4020178c58879a46abe9de",
  "503e9123dc02120f4f4c21cf9f5f90d0",
  "50b1d886a4926c0eac556350ef810dcc",
  "5118c51e5ea76f34d2fe672653754369",
  "51389aacd8dc1f5be881460471a9aaf3",
  "514f820ae69a5550f636f387f8fe082f",
  "51639d3f20a6bf0423d822c1a857684f",
  "516bf4b7b3aceff022bc421819e4779f",
  "51742412dd0af37529e60f7f9dffb15a",
  "5175da123f37aec55d3f00d856af1a0c",
  "5176a518ea4ac2fa217ad1e1437d8a43",
  "51795cf840df17b4dbae975cd5dc24ae",
  "519b591ad3b60e5f0a415c21c1048490",
  "51c335301afb92fcdcf895340c6b9491",
  "51da909e7753b75e313e24c25beda07a",
  "520e30527c86ad7028d50709833d005c",
  "52629c02f27f80fb79adedc1a321cf4e",
  "5265aa15c1552d2f60fe465da0368749",
  "52d5e6f8486c65f1611737a2fdfc9300",
  "52e5138ec2ac4bb02ce4f737380ff4a9",
  "52f8542806aa4c34c6073468f5b6854d",
  "534409ff4128b270a8269a452f227b79",
  "534e8f2cea29dedf5fed34b532ca8822",
  "537029b5cd1d3fa677a8f2dc9cfcf07d",
  "5384df6db7b0f491f9c93e55c93dcd56",
  "538c3ee8c81b0a2e06814f407ac31949",
  "53956424300a760d7480ee7e9931dd68",
  "5398a0faa89a5c74f97af283bb5c286f",
  "53bba66d80ff4bf33e513f773cf2317a",
  "53d773bc22093b2b55c9fbe3b5fcd6f8",
  "53dc415469455e87e0c491766c26cf5d",
  "53f6f04505d736e3d05b1364f50b30c0",
  "54003fb945d3665cbf736a5f7c8e35a7",
  "541966f62229171d35f863a110f4f91a",
  "541d2105fea1496823548583ce3ac6c0",
  "542c77f048092015adead24fd5862b48",
  "54501ddfaaa5ea40c4e12ab44fcbe87f",
  "54522f196bc6cad83d16389e88536a53",
  "546c045c72f58d27eb8cb5396871caff",
  "54cedee34ab8e70e57cc4abdd37b4061",
  "54e3938d4b80a4bb4b5e8e1a8d2614af",
  "54f48b6192fb982f054f4b4f959467c1",
  "54fd8c70936a4943658889b3df539b08",
  "552103f6cf125a1045a25e4b3ab2d396",
  "55795fa7d3a8e2140e01f0935fcdae21",
  "5580fdf7a6948e326eaa138e9239ede4",
  "55fdf2183c109aaa299f8b114cedb6eb",
  "561af8183d775ad431a57ce3d5c02da4",
  "561b0b667147c6617339376c8fffaa0e",
  "5630e0a253bbbee1ee3a859c5016c21f",
  "56321023f48d13826da3f220248f7876",
  "56516257c469680b609047146553fda9",
  "567e1450f79bf1b74b0bee23d846a39b",
  "569c7ebaae80ae9ba6579dec8528f5bf",
  "56ceaa47e28448ed1c46399161db9032",
  "56cebc8134735a70cb1cf3de53ff66f8",
  "56d156d6f8b54b3e478cac48f1ecf904",
  "56e7dbcdaaab3541efd9c9aad70add8b",
  "56fb10ecb58a7ee66f06247a7332ee3b",
  "5710161f47ec3e92e245cbce0e252534",
  "5721db7e4d5331651b8bb7db3d96b775",
  "574d29d866c23d141d6a5ffdef2cc678",
  "57556a8f2e6be5c86ef5f1d1f725a427",
  "5755b178a063dc4aaf7a89054404c185",
  "577eddcd363e8e586115927b66dbf9d6",
  "577f68cb609bc826d3874d7371ce21b9",
  "578707aa3ef28004b0aef889df7ee314",
  "57940d21490b989e123d26ba25b8a9b8",
  "5798a2e4310aa0ab0b724d1cd98613da",
  "57a6e8dfcadaeb3624fdd70f5e6bc13f",
  "57bc4da9b524b2005483f63df6bc65d3",
  "57cf20d636e568fe9e07697c9ea7e354",
  "57d357a933d4178664c9e9b3f2d6f2ad",
  "580d0ebb3c04ba65240c84e172a08b60",
  "5822e617425bfff06f34bb4ccc28b5d3",
  "582c4c29f0dd8711ef6244c61091a232",
  "583bdb69c06b77c031bacfa437fd9a2a",
  "5868eaf84ec52f37dee8b2c21eb12dc7",
  "589948a279f8144c7bc16849c830f144",
  "58c32d2a750a665ae91fcba1801c05be",
  "58e60c4da16358dca724d855ef227517",
  "58e90543861a4a94faaf9ed4af1b6d50",
  "58ee9bcba5761b84c5284a266e458f07",
  "5904d66f27897b42b87030f9bf6e5806",
  "590bfb84e592c3af3e7c4937a7c4b9c4",
  "5922278232b0840069f92f1bf5a660ea",
  "5975dc17b47a496952f849504e044f62",
  "59b26a75788bc177d1377390cf400267",
  "59d27c3ae8e71587c6eefe8e6ce85c24",
  "59e2ecb38fea4a49fa5cd1f760e90b69",
  "5a0679f3920401e9ad48f947e4160f25",
  "5a0ab35f7950f4d1c49b3fd705d984d6",
  "5a25acb6852316cbcd2043c080aa0572",
  "5a2e1718fc24d1c3a9e960a5f69075b0",
  "5a4eea7fa048ef2b201ef44373722fa5",
  "5a7d170897faa5fd31df17ea6fdaefb3",
  "5a8375cc2b4530a24eb091edfab6f2c9",
  "5a96e83b0d5c048ec2ff03bc9d9ed757",
  "5a9827b903a13c8465f7ca92674932e5",
  "5a985a480715f734b943bc3f7b06a41a",
  "5ac170900042cb7ef8bf7c38ff286ded",
  "5ae18f1f89a463896d00fb8824571480",
  "5afc4503cd2c01e1ff2ff06f686a6e74",
  "5b04e9a48075c9d43f7176faf56c07bc",
  "5b1e2ac2281c7f298d3e8da103ce7bde",
  "5b3431fa68a754e5f3b511ec450d985d",
  "5b45f40d105d955014986abde495d0b6",
  "5b61ba6abe063a7b3289373a8ac2474b",
  "5b645758257500c7e757d1ed4d7a5600",
  "5b661c7d9ab17b0467a7632d74b68022",
  "5b8243a7da7c05debe829f321b2ee2ed",
  "5bafb10ce0bfc2ece32c773177b09111",
  "5bbf1ac64907b4fc6f6b4dbf6dd144af",
  "5bdc30d91ea852ccad4806cba557611e",
  "5c01dcc501db36c46fa897d10a67b862",
  "5c10630a300b77ce8cf3cfeec22d89a3",
  "5c39aa47294137bd14189d3450748dd8",
  "5c3a9e63d08ea81ceb06d5b96570fdc8",
  "5c423a5c9521b35350f3423bb60d152e",
  "5c44ff0d30ff4f04556a8a018868e4c4",
  "5c58d70b9d03c0baf46ed108747fd0fa",
  "5c78a39cb997c1e38d65143a0b48e229",
  "5cecbf1d65a25e903bcfe0a38104d592",
  "5d1b43e35f811a4a3af8c703fae16cde",
  "5d1ff5ee52d68fad2fce405a088ee4e2",
  "5d203d76395e3cad5c83adf2b2bd1bf5",
  "5d29c89d735a1150495dc8ceb7df7516",
  "5d36ff87e68076c5c07c9898f93d0581",
  "5d70194797ec5c3d85c9aede080859dd",
  "5d8222c0ae26600ee2c91ef2ee6ce4f1",
  "5d8303d67a724047ab332b5d3056d3da",
  "5d89a1f8144a5ef9f7a5bccb086d086b",
  "5dc49183fa9713e0831f21ccfda2c5bc",
  "5e03b18357df163920f592ad1dbe59d3",
  "5e1b4a48d6ff74d1a3401ff1f9059c1f",
  "5e27ac7ce0cc2d7157ed94c30164d175",
  "5e9e3fc22fad6747fd29f8cd18dc0cf1",
  "5ea8e7e264ca144a734d94433ece149c",
  "5ed864b631f707706e6d56ddc15f9f4e",
  "5ed9811d833cbb5c047734d7c5ac14d5",
  "5edadff78daae25efd1c033e3700ab81",
  "5efd38a523ba9ff6fb6375e591d7b88b",
  "5f16df7d8ecb6da337c642d6fa658173",
  "5f21488772014cc5c1fcae42f3752b58",
  "5f3481e8206df46a26b8216a86d4ed21",
  "5f75c0540eb55c377c01b7d1c4a65fd2",
  "5f90adbd1956f17aa8b4c1943dd7292d",
  "5f9408f5899d138b7bc7ee74d69a6262",
  "5fd90a30670b0ba05e080ddea60bbf73",
  "5feb884d1db90801899ec0d1bdeea757",
  "600c163c607cb1d78ba05dacc806f24f",
  "601df632f93b3cd234ccb7e9e6e82d22",
  "6028abc3ad41da5f8adb32972f561e3d",
  "6052260758737a2ac942620e5723adb6",
  "60633679708fc438dbbab7fae674ff9c",
  "6098dc77ec391c89b83228ff0709514e",
  "60bbd60da7001aec9972bcd02169ac79",
  "60d293af6b7c4db9ba063df69ce9cf0f",
  "60f0f5c6b332aea978fbaae6d790c575",
  "612772d1b52c71e6a34fc7b0a716ffe6",
  "6137a3a582e146e06bfa591e0d5bca4e",
  "6137eaff8c736846660616fbce0435b6",
  "616c6690021c873dc41bd6134c5d711e",
  "616d5aa42a1cf8332da4075d72eb0c1b",
  "61c3cf683d62b4f2d945f55796f5174c",
  "61e6b7ac1e4fb958a52d07082d512057",
  "61fd5b954990de0dedfa30e840a08520",
  "620ef931256e5a9b6bd52ed8ebfa4abd",
  "62312a7852d72d3ab123c969d5a2f177",
  "624e1799331f3c34065e770df2a6da65",
  "6251b951f6947fdd75c9b1549846e3f8",
  "625202db3012b6ae615651b56d43c01a",
  "6277f29f28913f8e0384e534bb88ac43",
  "6284358fa6fa3587cd7e8bddd027014b",
  "628d47c34c7e1d698d075be2d71999ba",
  "62962b591457d18d146835eebb5b5c0e",
  "62ab78d1945230ef0111a8b4abbf8be3",
  "62ace4793d9e2df72b648289f52e5397",
  "62c8b933cc04d4151549f1b7052e027f",
  "62db87703eee6d896cc5ea5d0af55319",
  "62ec7baa39f2af8f42bdd363504f4b74",
  "634f3f96165347c09ba1af75e35632d3",
  "6354c84a99bcaf2a5236d51804d53100",
  "63702d97801cd73cfefa774a5d6e4b08",
  "63c299c1bc8de0bbb263de349bef55c6",
  "64308b517e99aa375f580498095fb57b",
  "6432df85543b34b1a3ecc7ed90397b68",
  "643d85917b297361e3e05902e18ae264",
  "645b3804b54435aadd0dc1ddf8dcf609",
  "646b859966db0826207c8d3a35da0c52",
  "64b75fc8d6fce96f4d0bed7d9d6133c5",
  "64ba6cdd9098dd9a81ef4ed86d5ea101",
  "64d18f2763cb11d13c2eae4296517b60",
  "64dcabe9409034095612ef1aa5c717d8",
  "64fc5140f51a49cf0711b6a64115c13e",
  "6509effd251d59659c0ddddd138e8ab4",
  "651a32eb0fb342a7920988363c91db78",
  "655b8082a9092b37b267fc14fc24fb64",
  "656eb8cdfe687358709a834612c7c2dc",
  "6586ffe26448d6e6ffd7e22c92f00791",
  "659f97478f7597313218f77e22f35551",
  "65d2261a09691ac5bc6a790387e6d83d",
  "65e92b10bd7120901b0e915faae657cb",
  "66006f63da521fce78353f9b295640f8",
  "66254118f00ad908f264b0086e0fe224",
  "66505a112c99d211ca2fb54f8a01981e",
  "66556bf5f52f73658d79637823f8dc15",
  "66a2ec7923b4c3c29d00c402c747f45e",
  "66bc3a4d4f094e76c3c349a823260a5b",
  "670362e4360ee71070af583daae6f6f2",
  "670c22d168ff238234b1b89e2c1790a7",
  "672a45c024a65cf41243b3be7899b3ae",
  "673df21f72fc379120d97168a504fb3d",
  "675b90eae530e4be3089f80f7cae485e",
  "67840e92c5f5a2d2440036ed0afadc89",
  "67b3cdb333b17e0b162828a8fdc3d734",
  "67c2e003acd8b4675d8871e4dc661d85",
  "680909d191ff76b603390e7bc1174e5a",
  "680ce9b9102a55aa38abd79a3582b5b4",
  "683c937cc3c17da9edee1afe836b777b",
  "685b87bdab0f2d20cba7b31d9a81e3f4",
  "6883d9681a53578fe0046e6cb28a0c47",
  "689be0d152ecd286dd2e19b84f6435f5",
  "68a74fc308f6392a209637507c22f35a",
  "68abefc175337f222265465f02cd59df",
  "68b7031cf2f49c5610b73f0f04a4632d",
  "68d10a77cc38f401415b94e90bc69ef4",
  "6927c3a7ff0ae4e7d40eb5c0ed616a72",
  "6945115d21af30c69aae168745563c05",
  "694b5ca230ed1bc0991f161cc10751dc",
  "695ea31962c27a097d3a75958ad384fd",
  "6987bb45be36ad7eb703115f9990166f",
  "699fedf52b0c883d4d6567024c2a98c0",
  "69a1570234a98a79a29a7f621d52d12b",
  "69aa3b2821b452488fd2be32f3235a18",
  "69b9ac4094f50983c34dbd9c282b6652",
  "69bde904f85c317e65cc7ef53858e38f",
  "69e81321394a21238c6271823b4f4102",
  "69f32c244c854aff6a0fb3b57cc41cf9",
  "69f6543c0319bee20a0c96dfa1f4298b",
  "6ab473c58d066b37614a4eb1e89d15fa",
  "6ad3730cd3c6b65b4a0246611c7131b6",
  "6b337636f3ea889fbb38badf2f813d1d",
  "6b8a1ae087b259b6faa5937d1af11d3c",
  "6b8e109f11d840baf8629d39d5ab65e3",
  "6ba68e442c9d651017d68e7b4ba755ba",
  "6baa2d841e52b839f1bfd5e73d6746ac",
  "6bbcd8d2db39f84d6a0bbff57f65bf42",
  "6bdf531b455b1b274f6dc10efcdf2adc",
  "6bee9821be81e38b6b20f64ba4be6377",
  "6c18552be04607a3cc34356cf49729e1",
  "6c20dd54a6a36d066ccc43028d3782db",
  "6c36fb621fae3fea569ddceddbd6e163",
  "6c88499ea37e1d34c76d4d1d4e2bce5c",
  "6c9fb386d1390c404e37a5f41aeae86d",
  "6ced07f0d0fe00c06f418be480c20434",
  "6cf0f5068d91bf0e922b3dd18485de99",
  "6d0ec31241f37f4a9222ff3e96be1f59",
  "6d1d2b7cd1305e396d2326a8317e3857",
  "6d2708c3993aa98eaf8557f41c60457a",
  "6d2ac977be06e75e6c645e5f9f545362",
  "6d2bfd16994af3e902e43d1d1e338bad",
  "6d313add26a4eeffefefb62c8a9391bd",
  "6d825a67fb804bb516323d884c17d195",
  "6d91ea6b1c5c7a153b35ecc87d9450ad",
  "6e0919898a6e8afe740d067b92eeb437",
  "6e65500bc048ab498e3f22e283e31291",
  "6e6bca6840102e81470fa678c82592f7",
  "6e71106c928f105b3d7d2a8387e7782e",
  "6e8795734d33f642cb606a3fea7183f7",
  "6e92a7546a6b53741f362aa8b1f2144b",
  "6eca6a5a7e2c27bece3e0476823c94f5",
  "6ed57f2b592573ac5014d4fb71bbe03d",
  "6eedc7bd541b6a9f961877ccef3d9ab0",
  "6eeed091090b49ec625a45ced8c7b8cf",
  "6ef6a743f2560635e031e4894babe8cd",
  "6ef87d8c6bbdfb7ee8e81f14b86d5780",
  "6ef89d92ae89810faabb2d6a043a3eff",
  "6f10752418840819d124c2560ec6f8bb",
  "6f1fc16de7aec52c63426aaee3d4da09",
  "6f224d49961a0ee3a2bbe0769bcd37a2",
  "6f2ca2ec95aa64f4d65cdd6b6d6c2418",
  "6f3abf57ca4e7c1addf391c2a478fe69",
  "6f45a6f22a4f748cea650809df67355c",
  "6f5c7b0656bf27d1420c9d5c2def3111",
  "6f7cacf8efab8239027db52c5f61e0db",
  "6f852d157d5f6a0aa696945269974968",
  "6fa0df4fe0d3f918b5c28eb19926ed37",
  "6fa518672780bfddf5644248dd927fbd",
  "6fb51238ca8de09de02245c0033e8d3a",
  "6fcc076e50e8e3cb152e50ae8092159a",
  "6fd66ac9feb65b5cb3d81fe3f4301122",
  "6ff79e93633f3820e0e2d06955c9d136",
  "700978f8ae3692eec0e33ed2b4b489a9",
  "701df8d0098f7888c3de2f3e99618773",
  "70214eab5273ef0ebf0b3ff45b2a63d3",
  "704e37da6f77fee290cfbce8d260c360",
  "70606d3eeadbf4bc152227518b0c1c66",
  "7069f12dc50eb48d7d588d46c33ff11e",
  "70773428f583c537749aed397cfa55f0",
  "707be1d6bb0c4e55f6d876b6d0815077",
  "70a7cd201d84c4727e8ec76640845ea1",
  "70def7e54b1ddbd8296504fe074bfe32",
  "70e544254ca2c985a4169cea100d8198",
  "71248710ac88bceb34675d192b92cf6b",
  "71317fc61176da039859f6395727e64f",
  "715bc56fd18f368d2931eae54f16a747",
  "715e0852e9ab8f2009e4423614a031ed",
  "71930c8919bd13bf43d6fad3de00054b",
  "71f15775659e94024a9afe59a1b54e53",
  "71f997296b550bfaf3e45d1ca6581c47",
  "72056c99008f4001a5a275f0c27fa457",
  "720dd2fdde1311eb4b74c6b9181d3208",
  "724b24709b3213b96a6f84ef9cb7ef37",
  "72564f2a8923177293f751d279bd1a4e",
  "726913318fc3a5ba2cd33dceed56e999",
  "728c956d9ed862f7c7873bc3907072b4",
  "72947aab55dfd0eacc6919d6ba8f4b67",
  "72e9c9b4a9c51c874fff53e96ef8bcb2",
  "731869e29c7ec75669c9f4e690e2f928",
  "7327f36105e11aa8b848ed5a7c1c4011",
  "737533e6257a21dfe9e630fc8bf03574",
  "738b7c8418b73ee737533b367e9e1966",
  "73e72e31c2648c6693deb869febcd700",
  "73edcb38933dbce986fcbe963df59ace",
  "73ede0b37f9ce857ff7a68ded8789db9",
  "73f6e12bc55e8a0a68244db25f1f7734",
  "743de378843d426862e41ca9448f8456",
  "74707762ff048e1eadde21f17100a3f6",
  "74ad89b1782aaf40c835b8d926cd7ca9",
  "74b357877a61102fd64b6b0a7b176df8",
  "74cc8ed51dd4d8b04288c2cd4c26bc67",
  "74d8c7312634823e39e92a7523ff0d07",
  "74ee34e98ab7bae72c8928b24d2b1bed",
  "750fbe7bdba9edc79c403c498733f2d9",
  "755d0c5c7b5336db422b8107d8cd68a8",
  "756562697b614baa1db83549291284f1",
  "7583be3de1e345434fa124b1f99df1e6",
  "75866013c78112f953c15339f5ee7a41",
  "758bb30c398729835751748da6cbef6f",
  "7596cba4878f0d44eb772e412eddc049",
  "75d981def491e5f4ad31f5d2f3b2a0b5",
  "75fad915bd9c7700aff5767830bf6c47",
  "760b9465d4f0aa76c3f4bd9943449161",
  "768db8b722a84f4fa57e184e0209de2a",
  "7699c37310d8aeb5f66ab1c453fae077",
  "76dd18731b02364840ad8f20d3c51c13",
  "76dda859efde95454f74d75fb3654afc",
  "76f193600f3bede93cb5717707d790d8",
  "76f32b792fd8607168567fc68efd901e",
  "76f55486de61952a8230316fa1486f2a",
  "770da57c4c508c2397e724e31c84170b",
  "771d23172ca9cfef17f154c5ffc04d75",
  "77338e502e69957bf2b5cd65d27c59f9",
  "7745abaa8b363ee85df791efcef9e81a",
  "774e9f85dacac34eb25310b1865c8ce0",
  "775aa655a2137797867a74c6e21daa5b",
  "77623c91d2120ed59870b51e75aff3b6",
  "77a6c2a081db06d05c3017d39efdad22",
  "77b5a15e78307f47ade8647799d89931",
  "77b97f03f03ecad681a86aed99108f6d",
  "77da35b0b16bc300e8935a43bb34ce34",
  "77edc2b5b90cbf8dce4e6edf878143cf",
  "781059ce98493b1b35e6ac35f7da6e9f",
  "78183b384c9ba15eb0787b6949eb269b",
  "7843f81dc93c49f2f95016a86a761c06",
  "7850b217d02c0cbbd7ac18f8bd09a782",
  "789f8d7580cd8ac193d20647ae1609c1",
  "78aeda091051670a62fc04d9b857c38c",
  "78af34010ad4fd2dbe9a4e65c413e1af",
  "78d8667dbad9d10272d3c86438df88f1",
  "7924a109d71959ecb21bcca85d0e5cef",
  "7969418d92009c6e66e61fc81173ecaf",
  "79725e3ddd98755109c437b4a7f93ab1",
  "7972fb06ce6aec4b22481684acddf21f",
  "7988e36b4dfb317dc5fdb750dc9c4e62",
  "79b836bfdad1035e9decff5c7d247515",
  "79ce139a037254d267110705e065a700",
  "79d140ec08a1bbb9baf125af58827073",
  "79df3551eecad7c83620668910d46ee3",
  "79e04cc5968d0a80709074f31422096e",
  "79e7c12b0d7ccf553067feb9efc767dd",
  "7a146c1898fe273ca2906ec88104747f",
  "7a26125a69b4e3314b58816a32020546",
  "7a319ee624d16be5a76866d6259364e0",
  "7a5460a6949f3174366c22692189c31e",
  "7a90a8193941561655089cd8e25233bc",
  "7a9fb2e2ffc0ca660b3270e2c8a6f4e4",
  "7aa183ed29d2ac5006fcd58fd1cfc878",
  "7aa5a44a51805a774dac87ae857bfb33",
  "7ab8f187d49ef7f3b708c71e2935f557",
  "7acabe13b3baec4fcd2f05e0173cd165",
  "7ada96d503d5d85ad75c291d87f69cd1",
  "7ae97f3765b7a6960ae32cbde3687d68",
  "7b36ae16a44eeb59aa9a49f326c6121b",
  "7b9cd032226fea3381bdd08d7db595cf",
  "7bc3d1ecae80543c608c09472e91e89e",
  "7be21a0234c0b14631df7a6cb9d3a8dc",
  "7bec406cb7b16eb86793340939a47b34",
  "7c2226d330ae215455ddd1bc81cd4774",
  "7c74362f86a042abf86c848b092eb361",
  "7c7c3789b86ff9f9eb23709014197f04",
  "7c92aef28e326356aa5310303bc9a870",
  "7cb5966476c2507d6e3024e23ded0618",
  "7cbc9d3dee75be2fc71b1a70d6e23d75",
  "7cc71c2779db00849308065cd07de9ad",
  "7ccb392566e0a72b7452b3a21cffa89e",
  "7cd11f778a314c7e91d2a50ec2a9c68e",
  "7cd5c441701b090cd6471a408f683755",
  "7cf0aa871c3e8d7b42b0079c15655639",
  "7d392ff29338a40e26dac1dd4faaf362",
  "7d464ce835ed78677cb7dc0048195b84",
  "7d6703590b8a5399e196818ea341fffc",
  "7da38bbb44b29670c5e868257dc459f8",
  "7dd98fb9f028dbbde9b7091ebf82baa6",
  "7de746ac0733f5b2338d4eedc0a95060",
  "7de7cd8231da379dfbf3d52d26d87692",
  "7e078814f5a881ac30ac9e50882ed99a",
  "7e27dce11e0549e0ca82d55d02120ded",
  "7e6735555784fa935a3187e0462b0f8f",
  "7e72a59a5a726cffb1c5b79f84a9bb86",
  "7e885acdfaddbd5e30b3b490fa260069",
  "7e8fc14db1e740cc6ab10485a9c81cd5",
  "7eae4e213d2e0289ac503abb10a79732",
  "7f016ff6464d32e6aa940775937be18f",
  "7f1d2e6e40a2db77a4515392f8513839",
  "7f480970b3957aec5bf9831ede2af3f1",
  "7f5e8f949dc33a9ad069c7d1223f4561",
  "7f8de35430300347409d90a111bd0409",
  "7fa7866317ee80ae24f441d0fdbeaefe",
  "7faf9f2edf0737f7c4fba38be1805224",
  "80015abb11e49027eda1493ef7d5ded1",
  "8012a38039e822c52f4689c84a0e8887",
  "801b960e70113b0024c5757090ed78b8",
  "80287a722797a3c309d9b0524ab762ec",
  "8040de7f6d4093952350646ddcee96d0",
  "805ac8d9515b1434b6dd1688a554cc0f",
  "8066ed3045c3d56daa87adf60034469c",
  "806a072dde110a7dd3bae0082b337c41",
  "809651c646ae3aec1f31f5935254e2a5",
  "80a8f4774639476c6f7b37551760cdd3",
  "80aebe65f2600214e10c8d9002d74cc0",
  "80b0aaef5830d4ad1e1da46e573b490b",
  "80b530d242116aeff4516ce3ac328644",
  "80cda74c98e17c29e54fa7ab572ea304",
  "80dae8caf1cd24afe04430c961ed4625",
  "80dfaee119dc993f08541842ff3df35e",
  "80f220db467dad7449c4ac416d06da6b",
  "8141552201e26bd49ebf83a4bcb2ea81",
  "8143179adae1ad5e01755a60a934edf2",
  "814acab02130f87d6f0eda783d6c19d3",
  "816ae0f6243a8587f6ac7052fa6f043b",
  "818d29e0fabfd2a020da16d7dcd3f651",
  "81c96a00924b95154053acbcbbbf4f95",
  "81d460d1b67d6512f07b2547b7605ce7",
  "824c438dbe6e80b506c6bd474e19047f",
  "8283f3d1b46549b4e38e03f06b833e97",
  "8284711ed349cb0f83cf817aff135942",
  "828988ea41efe47213f2b65c9813378a",
  "8291fae83acbab908be92f2599b6abca",
  "82a78a2b08dc7b6ad99e7c7987624183",
  "82a8d883c608d9fe954a7c7ccd4b8c78",
  "82c3138f924a66e72e7aab5e2a9cc299",
  "82e05e557b6e8421cbe20da347e5cc85",
  "82eb8d69aaabf2919da1e4ea27dcbec9",
  "830efc3bea09c7c912970c7b5c541687",
  "832425f806146782cce24eb444a35149",
  "835a77b5052ed59d67a786121b751b51",
  "836aec8e22ce6474668bac4ef589d965",
  "837ee39c572dc3b7abfc9fe11a5006d3",
  "838056a00e03049ef9aab9b59604e1fd",
  "8392379f22aa21ab7a173790221882c6",
  "83a46aed19ca320e950635b518921ca9",
  "83ba6679eed9de19053e4fc08cebebe4",
  "83e1c5e73d39572e779179117cf22390",
  "83e4a32216f7a7fadfe9a11a1bc3eac0",
  "83e567bf22ea8f29c191c6288efa1775",
  "83f261b996e1c38533794196f623b622",
  "83f322a901c6ecf1af995ab4a80e2aa8",
  "840cc42e472dabea4806b6b08a3a0ff2",
  "8426f712821129116b92246de4dc275b",
  "84432eadf4ac9e5d980d465f77972267",
  "848b522ad48921268fd8615606348505",
  "84973a5b195fc1778ddb5ecde7834d85",
  "84a1f1d96b3556a1158f1cb04e88c2ec",
  "84aa33b7b95a0e185c65fe0751e8e626",
  "84b55cd81436fe68dba6cbc127b91241",
  "84f6d0a4172388cace8b5fa370473000",
  "85074148fff1f18f31e2fa805647508f",
  "85254c31382a29f35aa42be394c9b43b",
  "85301581f1819accd2d8ac4377b22c8d",
  "85379734eabbca96144cf6eb9f575dff",
  "855e4f6004c3fa060aa6568387b014a6",
  "857146341720002cef146b892b9c0713",
  "857577f00c288ff4eb9324147443e9d0",
  "859967c9cb88cc7a877138b2f01a61a9",
  "85a5f98df0c3ac3551e791667c5625ec",
  "85a94ba34ee9a4e0dc5e70ae9145987e",
  "85b2784cb6657f80297feaa6d615a1ec",
  "85b6638f7dbd413ffdc28210e445104c",
  "85bcdcc09069b2ebc73af796ac0cd6d7",
  "8606243df5e72b4584d57581238d8525",
  "8641d8eff3c9222aeea15267c7d055bf",
  "866a2132eacfebc86a4f30d5f7eee45c",
  "86813ff72cafad254cb3ac2469ce4ff8",
  "86986a5938a5ecbe2cbbf5a2ba09d7fa",
  "86adb025e0d5448562e132bc52ee0ce1",
  "86b46c407980d56d30a2a07dd632ac7b",
  "87092fe1438623e49c64138712871394",
  "870dcdce6d956e3eefdac938c919c47d",
  "872e276ef75675fe87c6d55d56d03627",
  "87315b94a28dded6ed524257886f853e",
  "8799c78be9500e77b460fdd8d96e0820",
  "87a9a288991de21cf87e246a267392e3",
  "87d3ac0f5a0a4c125528baddadf60852",
  "87ea4b43b7509a82ab8bf765c00c3acb",
  "87eb8abfe8c97163298bb063c3e55ac3",
  "87f8e5afbcf5ba6a309ed3102d7c87fe",
  "8828227dde9fbfc7079a1f0c4d405595",
  "88458774464c68f44f0c0cf62192a36f",
  "885344589d486f39ca33dd91e714811d",
  "8868898ddd29b090d05b734409b971e2",
  "88837edb3001c876c84981bc07728389",
  "88983994c020246e8d51ca0b018413db",
  "88bc0327610dcf5b28b387d8ae63a0ef",
  "88e0b501328da0bb336348906cdc10f4",
  "8936718624213fd6850c167cb84bc118",
  "896eae90da195ef0c229682e628cd2f8",
  "897d6343416f4b1e42a23d792202c914",
  "8983dd388077421ae3814d9a46f3559e",
  "899a2116ad19c2b54e1f8ef6edfddb1d",
  "89dc2c610ddcc1c610ef1783968aea9b",
  "8a160eae937aef5c40e5387935139b5a",
  "8a1874e2544e48666bf7a7f671e4196c",
  "8a307391b20dc45e083da930d529ddb6",
  "8a4ffdf77a5ca2e88984f527535a7333",
  "8a508371e0bae1e5ce2c061de09650f8",
  "8a52d2c2cb185aef69eb8e111f277b13",
  "8a604ec2e77f5a782341e5e586308c8c",
  "8aa88597570f5c1fdeef6202b135b1bb",
  "8aefe245178de4e8ea611dafae709cfc",
  "8b1d3cbbf60e75a91f00a18c688074a5",
  "8b2282a850a31f75907315382fa0603f",
  "8b3e076606a81d2e3aeebd1effddbbad",
  "8b572daf547f77c01796754ac7c4420d",
  "8b5f86bcab8ca4d3dc096563880019e3",
  "8b8a35828604fdca3bba8c03db7c8164",
  "8ba28005d5ee7a2a9733416a73cd0b10",
  "8bad1581ee7e29770f4b38f533e93577",
  "8bb0958ec330a26620ab62e33cc4ed63",
  "8bc10e75ab23414befe143d49fdcdee9",
  "8bdaf0c5ed19344fa4b6992df038c9e8",
  "8bdf08574f8b2061c6ce7941a817e533",
  "8be823ce284fbc0aef24a333ef7bd6a2",
  "8bf6093625030687d9a1a7e945592298",
  "8bfefad453fc3b25e4584c2bcdb0b401",
  "8c06828b2f8a8dbb95cf270d64442520",
  "8c0c5b928eaa053f3813f6b06eab9682",
  "8c14a6d9ad7578600cbb5ca3083bafaf",
  "8c15e55fb919d195c960fba8e5cc2d3b",
  "8c45c40e2187c13845b439e7bf092f3a",
  "8c69ecfd15e3ec71ea1fe2729f919daa",
  "8c6ef8b182396ca3f0545da8404b3643",
  "8c72bb55b9cc65c509f2f86e68f6aedc",
  "8c9b16b4f05d977d1b2a7a9137f9f525",
  "8cb32b073fd2a7f2f28190090d0f620f",
  "8ce88827596d08741abd5c19558676ee",
  "8cf81d34db436752c35def762112b1a9",
  "8d0924454fe047fa4c70547614ccb86e",
  "8d23813d8f9b3e4c914965cab8d6ac7f",
  "8d272cbc2cfd0bdf67bd2200f88a2918",
  "8d359d004721fe763289b5d072b79e69",
  "8d5738fdcd3f1547131830076cb0329e",
  "8d5cdf3130d386048db2d25173e55a0c",
  "8db2f732a14671140ead957a8d41d89e",
  "8e1c407a2e33d1166963376d32bad14d",
  "8e1d697ea323db03888781fb395353c1",
  "8e35221b88146502bcd5a86bdcc0b70b",
  "8e7079df24c6bd4f33957f41c8db5a06",
  "8e744d2fbed0eb3fd8ff50d48f78e2c9",
  "8e9f7e02bf7ba60ce066a7234686fb27",
  "8ea13e7c6100ef50b3a947322a322efd",
  "8ea3ca5ecbc700566b0f55c1bd0b54b3",
  "8eddbb8d23ac252328d4e00738d71c60",
  "8f2388e6ecbe4851de62e044fe53e023",
  "8f377420db54ab77924ad2e7fefb7f93",
  "8f3e1dbf8caf0cbafed061536d8e0eeb",
  "8f44318300f39b96ec95313b317739f9",
  "8f542a9e93948143f3c68b856751bdce",
  "8f9070cd7362ef55fbcf7649f6c40cf4",
  "8f915b2e66166fe140824e2746bc8f61",
  "8fae825fc56820efe08ee44dded03846",
  "8fd6e1693255d3fca5fa4f44b11da279",
  "8ff5ccae711614762ded3f4663504bb7",
  "9013d9d51a2ac047e66c13fba4f0a1bf",
  "9077269a0f85263e23bd6e9372f9142f",
  "907aae1d14440c33684c4bfec3d816a8",
  "90a31c0f36caaa7613ca818ad96b3697",
  "90bcb10f4960ae9f0136ea99a0f1a6f7",
  "90d62466f719c31b5630b7254c60f380",
  "90f48d912d18ff77329933e1123b9e70",
  "910ace3e0a500c8297b7079c2408c049",
  "91107c7400092f217c220ef15779baac",
  "91123b63a7e37cf8f5699f429ee3ac72",
  "9130dfbc5e7d39d260bc2590e014fb89",
  "9178ece92c3c8f04534efb701b893608",
  "917b608879935595db2f6cbe28d969b6",
  "9182b7592d0e7fe64844a5bb859deec6",
  "919715c508ec3346a834a5363ec2a041",
  "91a45e671cacac2db6b1374876950b06",
  "91b8f758807653dda6aba53cc336acc1",
  "91d78d2e4747f623a8dff52bd3090c5d",
  "9224a7ff560bd5397a4c47a3c2032370",
  "922addcbc271a0f7b5206be6d4c8894c",
  "923b2ff761f6debc154743a68c5d7e93",
  "92a308d5ad9309891309ef195a5650f8",
  "92de443ea8a4d6466ebd8851a2e90d7b",
  "92e8d337f59623bf808c67690944dae4",
  "92fcc561d7a102397b6a6a2d94df76f8",
  "932b5d31d517bd1c57171306ca5ed4ed",
  "93336cf9e8126d37d595ec25416fd6f9",
  "933d9f63d3b99657e4e3d03befebcc9f",
  "9360aaf55ad55d9db470afe8df0fa4fa",
  "93643a687006536cf38683df7e94b6a3",
  "93808486841033ef2d52ebba0240733c",
  "93888e72dce87a787fe4968b020cdc96",
  "93b9c5876e60a10d071c13fd3d8821c6",
  "93f200b00029600dc89025d6cfa50755",
  "94289d98628800f5ac21de8f42f72551",
  "9458ff02fb8b7344731cec54fceb4a00",
  "945e3f44a6a127dda884e6bb3ad92859",
  "946b45fa5c136712ecd9c0dcb71c8040",
  "947cdbec885d2ddcbae10970b96b4d4a",
  "94ca34804dedef1cfffce5c407185d68",
  "94cd920786086c2b6bf9c9fd194552d0",
  "94e1ce10815edc9e22446d8e6fa17a6c",
  "94f78047e76145987db7ac1406ffaa3c",
  "9508a57226207cd0a3cc0b91a9c1e0ea",
  "9559ced38aab2ac5fd85b799d1bf6c4c",
  "955ac45954ba34dc93b316d2bcd1016c",
  "956a7203274ca7cef8f4033c576308eb",
  "956b6424d25f17d29e4e1a6580bf0941",
  "956ddeccca26c353611c295d303e7ed9",
  "9644b047eef25b708f9e6e30a6936039",
  "96668d2ce32641b30cf9eb3861dac9a9",
  "968da7ce951b2a58d56b416f939976ee",
  "969ad35ee5e3489f6c6f95da5f4c1fd2",
  "96bb358bc0e06b12099c989bf4b94214",
  "96bdd2e9809820c01ef923abcbe02536",
  "96fe02e6c9e98cc9daa7823e356fbe73",
  "970f46715a44d93fe46b326e686f669c",
  "973be69129a9bfca85fcf99e91fa714e",
  "976ffbb78e2650d4576f867cc543acd0",
  "978616fae53acbf210f6c41ff9e900b6",
  "9797d7e0cf0caebea8edf017456ad997",
  "97c1af1c5ec76c61d31056b9b29aec51",
  "97e9216088c49fa3c7b938ccbe472beb",
  "9832df02fdb799a712d1fc6188975a99",
  "983c95d7f1e63ecc1031c47a8035696c",
  "98465771a7f58537b3ee7028da6e4018",
  "984ca86f3187a82d1279730756930261",
  "986ebde80f2ca998fa199e9d19b2e1ad",
  "98ae929f4c89f51e57dfd1531ae5c624",
  "98ce9fb2bffc1c817888b54e26281ddb",
  "98d56af2602afedd6a0beba0fc8e5d4a",
  "9914e2adc0de9f842e7f3361fbcf20d0",
  "99246f36eadcb6d0ceaba7280ac96710",
  "9928b67d78dea546ca8be49d0152c554",
  "993f6bef4de80f41daabd38bd33d71cd",
  "994c5fa9dd4af30924dfb022c1aeb6e4",
  "9968f96552c240e0576a9dabff3e5acd",
  "996a8252cd870ffb0c006f42d4d2ba07",
  "9979fc67e111028869a01fb8549b1235",
  "99935e1d64b627cc7147a830f447d209",
  "99b124435d523a70b3b38d54c4286e12",
  "99b77e12b51312ef6cb32defa3f02ae2",
  "99b9bb5501f390870acd421815fcebec",
  "99c5e33624eb80de246a23f01ad6aa7d",
  "99c777043a9286e2f50b4f99114f8065",
  "99c82cb89f1c12dff19e462129ba3f87",
  "99d5bd6628e2e03d4528ef23a1b9ced9",
  "99d8b1dce0cf4773e974dc33672d858a",
  "99fc3a046b47f3ec2f200d61e758a27b",
  "9a31b54b57023ec30bef8ce81293cd90",
  "9a3d73b3a4db8602fa10f16d168365ac",
  "9a6c405eea3e9d52b5fa511faed129aa",
  "9a89aa8e2da459be3a103a860e19c759",
  "9aa433e947a3d77e1694a55fc6488004",
  "9ab40ef88b49280adef633c0d40d5723",
  "9ac2a4bbd253628e352379ea4fa0cdf1",
  "9ada32d76c71b4d1a1f8adcde2ffb7d1",
  "9adcf2488624cfc038d5ce7dea1dbd17",
  "9b09dfbdd015a7b205acd4c414aa7344",
  "9b1dab6379e13642b30d851ee0aea51b",
  "9b48685e5f40ea077969d379d69d2f0b",
  "9b55ec4f5f99b910c4312b8fc7686255",
  "9b86acb902cffeee95b38f71ee982b03",
  "9bc681915bde0c0c494007d38759a5b8",
  "9bd537cd175a03675bf934c65ac38448",
  "9bd5745f77660384f4a9cafe1a84fd81",
  "9bd98c0356a8327a0f4b148e963913a5",
  "9c035528e6e28ab7c2854b79c2860332",
  "9c04ec3d46fd2fe7b3806e7a83f02b3e",
  "9c06dd2b37a04e471030381b6597cca9",
  "9c10054459436d8fee89ddeb97420e97",
  "9c3c127f242a45fc6416a892f72653c4",
  "9c458e49c6aa29f56620a549d69b866b",
  "9c4decf512d628afc44570c505ebcee0",
  "9c6b57ce8f8af2bb0a3a3ed759f895ef",
  "9c7fd176060478c2887f7a216860aa45",
  "9c9cb9768d6fd51807cd5d3b3cf0b7b1",
  "9cc1a2ac6d9be1120bd46e57bdbb473b",
  "9cfaf1bccfbc60430d32e18c0e68897d",
  "9d0c3e828c9d4cac7d145b54c2e48777",
  "9d3fccdd5229187290bcbcb0b1c154af",
  "9d44053e9bf705265555e8f38e65320e",
  "9d7dfe98e72e2b4c745ff705b1389554",
  "9db9cd08cd490c286030e368bfabaa42",
  "9dbaf34cc689d150b1535fadf9b5caa8",
  "9dcab7b7fd406f4d4ec2257c5171346e",
  "9de02e5f1d07c35b3f66cc5d2c477cdc",
  "9de6ba4329c6fdf27a89ca4b12c54b83",
  "9df190ebb5c27b83b7310e3d186199c8",
  "9e16f5a1a37fd125ea8ee5f297da9243",
  "9e48a0ef8ab6f8fb1e178af2f409e185",
  "9ea46cd148ae43f6572302ab0ac76ef0",
  "9ed53441317924eb4bf09cf5bb99acc3",
  "9ee43f8577561dad398c2b02acf4bbc1",
  "9ee46fe42715bfc040e86267f73b79bd",
  "9ef63307b9c9afff1ac572844564b8e7",
  "9f04be5c4f48ce4fb8467e2173c60964",
  "9f076f95cec5f2d4a517c8833c66c235",
  "9f096e366759caba149448f0102f473f",
  "9f09c990043b3ae3548143fc87463967",
  "9f18630a103b52d341b876c4279fbc45",
  "9f2ff585dc94c6e3baea15b2d3a68595",
  "9f4bc76bc3ac84d253def786bf5f3edc",
  "9f58edec020466a07500bb0fba18db43",
  "9f61630a0d5c4e3cfd35606772a5197b",
  "9f89a78cbaa4c0e7e08b8e6ebe07ddc1",
  "9ff9ad9241f5520dd942cd37a2470f98",
  "9ffefe608503389669e5f5e27512dd52",
  "a006c3afbf18f00ffc4d14c0a701ab04",
  "a0400912f887f36354b369b2c80f1d77",
  "a076d5b93b1c55ae5aaa7db1be8d3cfe",
  "a0a263838a082f55a3c9775092484bec",
  "a0d5a4a7704160e68f2cdba0c4894748",
  "a0e845fb9ddbba695352bd340d048ea6",
  "a10b09b1e290250f1c2dd2e6ee2ec0e8",
  "a125d3abb066b06e18c36955938b680e",
  "a12be4c8cee445480cdae62759958e45",
  "a12c50ddfd17f4014b7102f6432bcdf3",
  "a12cb4376458f969d1e69ce4f2ef4eee",
  "a14ac20c77884af2de1a0903432a3bba",
  "a1805f83afaebcd5a7e7847a8ec62c11",
  "a18d350b1b2b04a4ea398bb7d36d18b0",
  "a1e0f0cdb0f6dce3d0d7b016f83ba1c4",
  "a1e56037ad111a28d57729a045ae39de",
  "a203bb0e50de965720e24465092287ac",
  "a204a16e740e3b8c313772fefa1be083",
  "a2140a2c5d29451880fd25f837dba624",
  "a21838e0cc728f91d4f5494f078c4693",
  "a23f53f528b03e4131a06a89ab310b7e",
  "a24e5c533c183fad37c07314026b3898",
  "a269327204d4513f9b58a0d0e262150b",
  "a26958e0d3d9d6211add2b612d8bfe44",
  "a28903c4932e40194eb21dcf27534a9a",
  "a2bb9ef12e10ae1479408267e8680922",
  "a2bd8d77c69d79e0d11900d049f16a26",
  "a311e41b1d05b3b62cc9c237d584e04c",
  "a3125e42501e55ea993d920241bd48ae",
  "a324ec91f5ab524155bd90f958173e66",
  "a36aa4fdb4fffb2c61698fb142152024",
  "a36b21d2c82b5f4442162d1cbfed44a7",
  "a37d63b9b7fff6c81a97454c566c636f",
  "a39727fb02b2ab26d9859407d508f7df",
  "a3a2a4ad9ca252b483dca3fa855d9c47",
  "a3ae9f2e30998f48af0cd9b636b2c797",
  "a3d56ed6cc5c6ff2f8d14fcd909df85d",
  "a3e71e4f89d6dcb053f9bc820380d247",
  "a3ee65c5c7649a45fd09e73657179f92",
  "a40d4bdfbf48c6740fd546ef004a2dc9",
  "a4297d1ee7ff03a9820f140d50c3911b",
  "a45fb8e6ded4e6215cd0c1954032014e",
  "a47aea4f44b1cf61b3665ef7b08ebd2b",
  "a49777c30fdad6f58cd374bf6327463e",
  "a4bce68ca0d54334e13aac23a634574d",
  "a4e2d7252710b9c5297deaaa2fb9164b",
  "a5365b54eab2680f08e5f8943f03acbb",
  "a536d2a7c5d2a05ecf491448674c2691",
  "a5410686520d35f5625217592a2fe7a4",
  "a545359c99f85e8b0857d95a6a025b83",
  "a56080a31a6d3d6d24ffdf5197e22c68",
  "a574c50fbe0c07957349a3258a0512e5",
  "a5757b2c4eb2c5f0e21e49ec6f2fddc8",
  "a581967eba5c18c3d92c304254054911",
  "a5ae8580e3c116fed6f78873d8e934b6",
  "a5b9262f505f9f2deb87f298ab07e4b5",
  "a5c66d4cdd1de2d7a9c5d57cfad2a717",
  "a5e7b0abdb4e70f03bdc25242b78549d",
  "a61286015d29d57ce361ca1417291fc3",
  "a623fdb393edff0283e294ab5a23522c",
  "a66f51437faf9d3c6923f9f78fec6e94",
  "a6b97bfbf1fcfb7893d37dcbeef88a50",
  "a6dd5dabd35e3a32d45a10246701d9c7",
  "a702337e265251625f86b1b9227916cf",
  "a7074dadd63f6a8bf9d2966c1375d18a",
  "a70bdb869e51180bd15acddbe5395b1c",
  "a70e79100b5e37e24de54c6bf4e0ac1a",
  "a711d5a38e5db82649728043246eef73",
  "a720115e40f8109b3275fb2c8b98f2ce",
  "a79e3d8d1425e9d58b8fcccb353361c0",
  "a7bededa5a22e7887ca388d1ccecfc7c",
  "a7c138d27f07f79437a208aa1e793f12",
  "a7e291399d2dc44c2220af0efe2a0b29",
  "a7f266e99449f7b09af3f9b8236fe8a4",
  "a81dc6facccc0638889e284d3796b804",
  "a820806efdee4f9006b330f7dfe1e3c4",
  "a852b5f96f4c4d03233a9d77b919f618",
  "a899cba0e323af49591798ae319e21bd",
  "a8c05a0d69a80193c995c71c848fa603",
  "a8df80cd00692da9d3043c0f08e79d00",
  "a9175d259dd61937bb84c5ae38450ea6",
  "a92c2bcab616034922f0eb62cab64b56",
  "a94ca4e7935e6a678482841a29219e09",
  "a95b1cb6a032685de0a173789f7c7595",
  "a9676a65b38196a237831f0a89cef4d8",
  "a9975c217ab2df5f1cb3fccb203c5fd7",
  "a998f56b2e0ff66f2df26e5411560e86",
  "a9a60fbceb0b4a3d4eb7db6de0b1d289",
  "a9aed4f08a270dbf612a8c247d9a2409",
  "a9b45877f4ab533d0afe052ba53164af",
  "a9d0971360331115ac3c37e32721f14b",
  "a9f43f00d18ea4d219f1700a4e7dd56f",
  "aa122b3317019d398da6266a6a1fd29d",
  "aa12601cc9837c52895b84e7256c104a",
  "aa31ac56745dc9592ac0189c9ef4ab4e",
  "aa52fd84a273f349a05b2f2ab2b1d66f",
  "aa55621509b9bd56f66d26be38d78ce9",
  "aa578867b0421db5f785a72991d41056",
  "aa5be1ec96e1fe1c3f73f13c3f8a6721",
  "aa60de15e2457d84612be22f4e49ddb7",
  "aa8c0264a897fb75824557c1f448208d",
  "aa97273f561c39ec74269ac84ddd160c",
  "ab02e15d5479797246973aeecf3aba55",
  "ab363e92942a21590c77e117b5d7cde3",
  "ab414489a1db1aff19a6da52fd72600a",
  "ab6c01df1ded21adb04aaee3b149c25e",
  "ab6d64851e8209177ea619b73d5177b7",
  "ab8e8b6e7c0b381cb100a38a16e571e5",
  "ab98a300d8a13c86b36eb963ed4490ac",
  "abac05295b15a20353c1aff9be7f859c",
  "abd068ab14ea8d54bbdd9625c4c9913c",
  "abe17d4e882d0b2876829fadbdc44e6f",
  "ac477420e95fadac934cf0adb48de105",
  "ac48db4767dafb2e9f91a87b42daaf6e",
  "ac5ad363894fac59e141b2fe731d832d",
  "ac86b455ef4ede11153dc38eaeb9232f",
  "aca580f9811fb0ec8caad23c4ac7edcc",
  "acf76a7fe8bd5d570673b6c74a8b5741",
  "ad20e96e5b6eda97b795eaa88cb76e3d",
  "ad8776542de159136485b9fc5c46d61d",
  "ad9b5d21f3040e2b8cda938e5cce22aa",
  "ada54f5a70c5ce64b35710472f2e14db",
  "adabd058da019da6a210c22eb2f22965",
  "add3fa07fce0441fd05085261dc3feed",
  "ae05a7af15d13f55c585d621d17bd7ba",
  "ae07c259b1668cbaad18da22a0df5208",
  "ae258e5fda00f7103f39b69a37f05db8",
  "ae5465fd060f9ef27d7affe7272dd027",
  "ae641f3a505bd80927c53e3d81903a9e",
  "ae8df90a60f077210700ca65aa60fd22",
  "ae9380f504e968027a339c835b6ce67a",
  "ae996e3fef6095580e396ca964ab4cf8",
  "ae9e88ab957b95a8cbac5bb0aae0274e",
  "aea5cf2c2e27c6550d9d851f6dd49f88",
  "aef69b4240aeeda0fde012ae2453f857",
  "af053330172b7a08082bdda65bed893d",
  "af0e8eaec4d3867f0d7711b2bf1af921",
  "af197f12ec757521a46cef71c337d7e4",
  "af912d54ca65371213a822204fd9189a",
  "afa1c64ee6916acf0b144c7856ff9f05",
  "afa8f0f8bb305a185f37eac9a49d035a",
  "afb70d7e5cfb7523de7e05d26ff5b2d2",
  "afbe3a8acbfb524ce4ef74a0febf3e53",
  "afe226f44d82c711f5f675dda230caa2",
  "afee46922faef5747ff611146bed3906",
  "b0242abbf44705b579b7e2f6cf2e2a41",
  "b03377523319bf1146437e74f2f5689d",
  "b067f0c96c3ad5381fd31393c281b82f",
  "b069b4040ba4815c9d4b038db36ae98b",
  "b0ad014be98644eadb82438da0512675",
  "b0bcd2892133761c6d1ea8a2c4bf793f",
  "b0c8182ebd367240c2ab66ad09e18e1d",
  "b0e2d44bd92acc0d48b3d6dd850f9e8a",
  "b128913814202f1d0a1ac1bbe9b07d1c",
  "b1462b63fbc33ea661b2356bcf2d5d3e",
  "b159edc2b0992903bb35af65ea944dea",
  "b19abaaf25234e3118ca5fa094359703",
  "b1b4d4f1e23b664f34d6bb5fdf665cd3",
  "b1b736ce7bcc2e52798d9fb893c58f7b",
  "b1ca66bfb220f5613c1d057e22c9d9f7",
  "b21f40b12b1051d619a21451df4fa25b",
  "b225ad7c052d1ca5c2d7d60197dd130d",
  "b22b0bddc5f3935258360cf6cbc27495",
  "b24c74cc0dcfb650608eddab19b28283",
  "b257a69b5bf2399aa43469f11d23dbaa",
  "b25a9855f3c79179288b7fafeb101185",
  "b29bab2b80715edcca57f67ad58141f5",
  "b2bc2d8618dba132c2cc96a7d9a8b5a7",
  "b3292be7fd58fd642e0c3f42186bfc3e",
  "b33d0d1c0925b7402335d0ab0d63f6cb",
  "b33ef4bed55775b4033c16c68ff956d3",
  "b350a4c9068f369eebb8b918f98c6b6d",
  "b36d9bd7ade8043c8f14efedecff41c2",
  "b38f4fc44eaee434273c9e2e1439bdac",
  "b3beb3acec1936ccbce4fbaa9469c322",
  "b3c9d8b2f5eb79b27066191629f0307d",
  "b3f872d9c5832917b209d4d0c9c0959c",
  "b419f708365bcac0cc14ad80ca4254af",
  "b427295ef93442c68de119eea95e2df3",
  "b42f936bfb655fed40077e2fa071f944",
  "b43e1129c960a9fc112f18116f0d9785",
  "b45770bc658dc045ac2469c14b74881b",
  "b45832f485bde25a6db5dacede217908",
  "b45ea3f107b3d88d3cdbf309aa2eac5d",
  "b4617bac29161ec289da43f109742020",
  "b483989db4320b02471a08685b1ae5f1",
  "b483b194bc056224cbc58d82a4478e27",
  "b491985bb3ac2a5f27c47ec5353ad7b8",
  "b49c7fcc7f05ebe55fdbe6f273c64318",
  "b5330efdb3e7c79b843814393edcf726",
  "b5778bf048bcb9b85c8a4837f2562558",
  "b5ad4345cd47f14d530c00918bb16c1b",
  "b5b3b8a7929809b20a9e57a8e158951f",
  "b5be69992e1025e1f9027359c93a1a03",
  "b61abe3f1c313b170baf5cbafa2226ff",
  "b626b6e6e2d6800b8ec34365e562c95a",
  "b644bb215f079a368a8314bf5f42639e",
  "b65e8ad1d7fb87e114038af3a09db217",
  "b6759a99ad8c5eb96007f921e14a45dc",
  "b6c1e4738a1f0bdcb7f8498a53852094",
  "b6fcfd5eee202d782ee334438b8989b1",
  "b6fff208418d9b5be314b7a17acfba43",
  "b70b4e93094f61043cb9128a90c44616",
  "b712ac6d67f30886d1dcadff157adee4",
  "b712cfe0c5cc2233e45f67dc1d4163ab",
  "b7134119e8329d3104de23374199e811",
  "b71367e2c0df0bda019b0a7413112969",
  "b71b8011b329127c274bfc453b303a12",
  "b71ce731c1071f82f9e288236c57224f",
  "b721f00889247fae4d84995c29a9537b",
  "b72812f4baf5beb7aa7e43a8ef308ce0",
  "b73d6d911d51f2f625430d60fdef4964",
  "b7574e756b9cc96078cb22793274b396",
  "b7aa896c91a76150777a7b56db0f1f26",
  "b7bae0f99d4a2d2e6f537f8a7113c516",
  "b7c4b92fb01eb0936f8ef6814bdcac2e",
  "b7c6e4238b18d2cec22b69230f38ebc4",
  "b7e921aff114b2e4ce9c598a21277a50",
  "b823e13cf9dd3b123d893e9ea6807758",
  "b826b1a34ea30c7838fd595cb63fa2a9",
  "b83d51d92fd3f204a78ec0cdff41deae",
  "b84b6803094952fd7fd50e6effb9349d",
  "b85b7567c9a180167b81c875aeaba6cb",
  "b862b9237b04063d125f06044a817b41",
  "b886b6cc3fe50ce6fe09befeed019264",
  "b8b568772aeb49d98f5d2c214d5e4c0c",
  "b9363edfd2adb043e004b8bd8d38eb70",
  "b94b81fbc84624a0fe48ea83d0af350e",
  "b96930259a63940c954fe5c4eaf43d24",
  "b96e6da16bfd471ca3f61fa6aa472f09",
  "b97b1387ef06f0d3a5e77d916df2a80d",
  "b99486c16bb8cccb5acbf37a92847bf4",
  "b9ad7ede4343770edb290ed99a307c9f",
  "b9babfb58f3d5867a2e10856b96d86e9",
  "b9c1ef99d283d7f8c6369192d4a7a065",
  "b9ce03647a71a5b92c77ff1029397c98",
  "b9d82d47ecc777c4b0286294e8a854cb",
  "b9ddc8c0d9efcaef9e7c08fc1b893235",
  "ba00c38297e9ed568a5cfd9aafb35a85",
  "ba05849618f596caadd921cb93fb4adf",
  "ba2066b44d042b7ce7138ed38f88c2b9",
  "ba394f93b1fe05282aff06ab2f649703",
  "ba45062ba5e5d41e7c391ba7c1a54df8",
  "babe33210ac70edfc6a57437ff8e5eb5",
  "bac7a7eb219e712a0355038df8b0c179",
  "bac8074ca872ba59c65e5d8be4a72d7c",
  "bb250b167f57f9b44e6bf7a2737b1660",
  "bb49815813e6dfb733070538b757ae47",
  "bb4dbbbd213e8cc3bfd6f0abc9c77221",
  "bb60ff93a4220b5229c21216fb1b3d82",
  "bb83734958a33e9db7947986a0484905",
  "bb8a0e587c4ef99af5f8da5ee50e00fb",
  "bbb843c4ec0ecac8ae59b7cfec27929f",
  "bbbb578d2e9dee4c2b95fd76a315da29",
  "bbd1e0559f5a84c7f4d575cf455248c5",
  "bbf79be2803a93016f8688c16919540e",
  "bc028c8b3962025165925d74327c5cd4",
  "bc308e4e5453e79c00b3b9a51edc601c",
  "bc362d12b42aa1a8d7f61e5b4a19c6ac",
  "bc8e2f0aafb38f3baecb701ada6f2c23",
  "bca4eaee1bdb46af9fb9d8bbfb13ef87",
  "bcad5b7a16280d3c11b3a3159d94a818",
  "bcc93c09a1faf699cbeaf1d7df9d8df6",
  "bced6258b90253e43968dbfa1b23af63",
  "bd1755ffd3795a9ea012225ac1562cba",
  "bd38d6f6f6f3f562b97d6b6e98b68bc1",
  "bd5d3f0b166af2d45d25cc689bc112b1",
  "bdbe9874cba3398e3a6a94e2809fe37a",
  "bddca429660d9c06ed7b56f3d44758c8",
  "bde6a36182c6699c52a292162808ce47",
  "be2778840b90ba536274b640fd899b8a",
  "be358948c41e34494ea60f501e6217a1",
  "be39ef808db9e2b23a9fabaab36fe297",
  "be3e35200b983f800ba8231ae38972f7",
  "be6d4b384e82aa60d030d0c96b37022a",
  "be862a8733ecbadfdb8439f40e760713",
  "bea5db49ce7939a0fd2832cbcd841af4",
  "bed35bafdb1b2b480097b27e811452ec",
  "beef0af04a8902c4d74b9ff693abb266",
  "bef01a6889dce632967d1193323328a5",
  "bf0d98d71d712a62a6a6d6485510c238",
  "bf1cb3fe7dcd7ac7f75c8f26c93a1a7d",
  "bf1ef719ec73298fac864834c245b13b",
  "bf21b4e4511e7f62427a92475693c794",
  "bf233b3d5b069b5513a1dff8e8cba4d3",
  "bf65ca1a5a23293dbac52b172fcf0941",
  "bf7500342644b7d249c0f3beed35ef05",
  "bf774099bae1684ca022d57d1a3a9179",
  "bf8fad8198f293a08eb3dd01447b2e34",
  "bf97cccc532501b4fd18b3ec4dff821d",
  "bfa2fded1e13d03b3af9966e9cfd5e30",
  "bfc7a398f635ef0340d1a57974b2171b",
  "bfd5aa92ee29b47eb3947a00881f1fa1",
  "bfdc7a0428cace375b09ea1cb4cc69cf",
  "bffa41d8c2f82dd60b14c3f6086c5cf3",
  "c03e2b445c84081047f1f5f397f80f26",
  "c06838d4f0c2081e06a9622875db63a1",
  "c083f6bc0e8ce6169c55bf2f49cf5058",
  "c09a0a3d109e45349448c435402851f3",
  "c09f4b83942d6b356cf61c00e11d739c",
  "c0c3ef140159fe91b46ad16eca7f982f",
  "c0dd0e3ab4bcfabb3387e846eddff1ea",
  "c0dfe4dedb50bc91bc53a5daafad0096",
  "c0ede95b19d8416dda19892ad69f3f84",
  "c1071ae7920c4be8f24ffb9e227826c9",
  "c121ca8d6bfd6551015c22eba487260a",
  "c13aae06d3a3dc40b3deb4d145c29924",
  "c15011b7b48bc3b900ae228295d0180a",
  "c189a3c705105ba20cd7ca4b87273846",
  "c1a27545c2a44227e7f4ddcc7de66a8b",
  "c1afb3f9691bedcd924bc8312648154f",
  "c1c83f18bfdcfde8da67c8380ff49fbb",
  "c1d3c3ce25d6dc976638cc9ef59096b7",
  "c1f55e18c406e21c361e8ee0e2606cb0",
  "c214bf1d3511e9b73d2abcc550823713",
  "c2322277ece148c0e48073d57da6b485",
  "c23bdd44dd52fd5a09f5169dd5be23fd",
  "c249303016b70aa826f1495daf3237da",
  "c24e232035dc28c3caa2adfca60aaf50",
  "c25316d69d2cc6386aab1c8bbb6ac063",
  "c266382f475565f9f12b5f37e92b2329",
  "c283a1ac002b272cb4e6a9b003b8afd7",
  "c29d4e02a8dcae052e15375d29f59269",
  "c2a0c97870358652d251fb287181f5d5",
  "c2af99b2463e7e177b80b94ad25e60e8",
  "c2f35411c89f641cfd57982a7b9ebab7",
  "c2fbcbe4ba0b8672f70e97340a57ef83",
  "c309339061916e5394ccaef10e056f60",
  "c3136bf8ebc8dda3c27e097522965bc4",
  "c34d965aeb72449a13570e07c69395c6",
  "c35f2eb174d999f15c3eab99570b52d2",
  "c3808cb6287bf01c2c1f888028431bf2",
  "c3895a1ac7c43c49cef3a458dd97391e",
  "c3cef07b65e7c929789dba6f84f2303c",
  "c3dcc7a146c319d657539cfa68259d1a",
  "c3eecb2241c80e89e6f6057bb70e7c48",
  "c3fc03ee5380eab494ca801f7a6b1e19",
  "c4014c985a6f458c599868a78080864c",
  "c401900305a99941be25b0f0dfafaec4",
  "c40cd721db8c364728d4650860b979cc",
  "c412e79f31a08257f227624cc5f3a1f7",
  "c4555a454c2b7996fb24c0129eae9b23",
  "c46b32b13c657d9b60a146d672b8204b",
  "c4765380cdc6a78d62e4f1571f7d172a",
  "c481a12635ccf761e1f162caa8e71087",
  "c4bc214fc2f710b4cd308a4b75a5b1d6",
  "c4f641849c8cc7c3c556267fd169755b",
  "c504077ef6b725497b7157eb8767a66d",
  "c510765a5ea3d98ad3d240ecf39674be",
  "c51dd729deedb6fd76081aae55717e60",
  "c52640f9edd92bcd1edfbabc20422d1d",
  "c52bb3c14a49d5a3daec0bcd830b8aba",
  "c53284295e17f4b69c763b12ce0d7d50",
  "c5b388618c2280ec659cd630dace8670",
  "c5dfefa40a17705eab6dad48d4224b9c",
  "c630cc4a2c9fbd719c05362ea7755569",
  "c68f4750367a3d50b350df07fe7e128c",
  "c69576b14fb4e606e67a4c1444213971",
  "c69aa1b8f64b6ab16e7f6ebf404f7967",
  "c69ab3fe29bfd31e85c8bbde6a428c67",
  "c6b46e977ddf5de44e2844820a97ba48",
  "c6b4e4acf6400f4e6b0d6f04ab4eb220",
  "c6b6e0006c4aa33a1235fbfc40fa2bb7",
  "c6ca431549f0c6af5ee19cc1df1d39eb",
  "c725a3ab8f2893300d9e3e45b5bc311e",
  "c72a45a2a119887f933a1b2c968f54bb",
  "c775f317fbcb3f0aab4af806d14bd36c",
  "c77684aeb8071077ea8c21e39d4925c2",
  "c776e904d1aee23de7e918dc73ecf032",
  "c783faf31a79faa87ba30e383ef16981",
  "c78fe574014168e40c3c592104a823d6",
  "c7b06fd2cb130f982fa2f3a6400f8098",
  "c7cd78202c65526a3847328d266f7ae8",
  "c81f5f556f8d19fc15535cd1324b143c",
  "c821f7fcd14fc6e25408af2ab27a4dfe",
  "c8265880843a25b306f247561f6646e7",
  "c83d93824f34c5d3196d225574d2b669",
  "c86fe547b113df4c918fbd68a05de5d8",
  "c87fdad36119b6ab5b08c6aeed86851e",
  "c8bffdbc9891b606b3b4184f07d47fdf",
  "c8c1f1c572f58258693bcfd422a9e137",
  "c8c425743badbf20fb03a0623165a8c0",
  "c8deb72535067b8eea226222661ceddc",
  "c90862ad33cf3363a7a185bed00d3b42",
  "c90d1e1f5818d50ab1fb22282e77e4e1",
  "c91b680ab1b780b952bb1f4e73f3c2fe",
  "c9528b9cda908f2492cd280cab555abd",
  "c97cc5d8f8734110ed46da096087e594",
  "c99345e5460f7322cebfbb41f5482027",
  "c9bded56f5f928bfa650bbe68537d8da",
  "c9df4c84c935f9b305767afe0ad4bdb6",
  "c9f64ad2ecd9ba5719e9b02f6f633dcf",
  "ca0dccc82497def141abc5e3a21cb224",
  "ca12154ab6e8a8f95c3df057961ebdb7",
  "ca17ec1f7e06aecef53e0b59645ddd7c",
  "ca1efa04b5232133c61089a79a9dce5c",
  "ca3abaacddfc946ade600bcab82e37e9",
  "ca78a8798bfa5b1a45211fe1e3a5dbdb",
  "ca827e13a3d46a8f1fd27ef13de5a0cb",
  "cad1cc66dde34f50fbabb5e9c52e3f92",
  "cb321bc06c443eefdf1594cff4ad0193",
  "cb39e1b16806034940516daa241457e0",
  "cb5725ea8989e59a41dfccc730b3bb15",
  "cb857cc9066666db5c84ee66451b6067",
  "cb9dad9ff6184ea044bcbb44e3087a03",
  "cb9dd812023363f7b97139533bdf3829",
  "cbb44942173f658daec99605ab84dd74",
  "cbdf8f7d80109ac3543ed727e043c6aa",
  "cbf09b4554e4044193e0815bb2acf0fe",
  "cbf45810ae968cebcbf7c5b601f72f46",
  "cbf5368ac91ecc6f67533b4aee9bb4f5",
  "cc1cb28fe12fe47634721734ee2d3ce4",
  "cc5c370c2ed063c8ffec2ac073f93163",
  "cc8932ec8eeb5de6ce892aaa80c64cd3",
  "cc934d6c41e8b5f0ad56cf6a08f4d586",
  "cc9ebc03c4d76c02d47f04032e1c6cc0",
  "ccad0c67ee6fa1cadf761b8bc85dd863",
  "ccef55ee29906973a20b1b442ee550f0",
  "ccf0b2e0d6317733e7dd4cb32b98a287",
  "cd1627e521cc914528b57d9e4b89c5a2",
  "cd2bc1b4c2b24f76486e16b67b3e0657",
  "cd361edb5d4d040cb4f666cce11fb4e5",
  "cd4e25d1ea5ce2d687243ed586181285",
  "cd6f99eb4db8f037a5516954258114d1",
  "cd884deae4b2f741ed152c2202475f46",
  "cdbaf68a822b3276fd49cbcfb3a6ba8a",
  "ce005768e5f1bdd41042be795ed059c0",
  "ce04d3cfae8b80c78867b8c2e4856df6",
  "ce17e5ee03a934d083710be254efe093",
  "ce1e22aa10b557991b3c5a669ba76d65",
  "ce33cc98d4395ae85cafaf173cdd4f61",
  "ce35c3d813f4578cbf95faa039e6d813",
  "ce3ef2ba28199f94e79df0f8c3d74da8",
  "ce4f8ed885731f5fd629c7533dab12e3",
  "ce69197dd86bf07cdbb94aed5fe919e1",
  "ce78f32ac427c2c14adb03f381429d55",
  "ce8b98267fde0e522672060f41c004e0",
  "ce904d2fdb7137b97570e07e1b3d21b2",
  "ced4ca9d343771587931b861c9f3d412",
  "ceedc9e789b8b68204ea38436e3cebfd",
  "cef54a4668e34bb0c3d1bbcf95a21a4b",
  "cf0205d66812baa800984ef1c1b0ece1",
  "cf07fae817a97c48c8021b8b393fdcbd",
  "cf14a93b8752250a01305e44bf848810",
  "cf1a0caba2d342f13dfac1ee5a521fa9",
  "cf6a4b0bd170a5516e1838ccd936a66c",
  "cf6cc0ffcb9b8a5a30a15e989c279820",
  "cf6e0376002a577148b67174ba432236",
  "cf898a1dbd7f14190237256396f8b8b4",
  "cf9cf377a182b7fdf36ae729461a987c",
  "cfaa38c502a9ea82b46af10ab5d7c9ad",
  "cfd315d9ce4f89e25c3000033e2cefe7",
  "d00642604df516b5b11bea1b9b984c17",
  "d0340d98065cfd47d9b6705853abece8",
  "d03d1444e7c9a43d7a7db71a402fd1af",
  "d05335e492ac20fc30669a855e89f043",
  "d088a2de6da76d258d2570a45c42df13",
  "d097084cf711ae0955d383ac8f4b3a40",
  "d0ab3477845a55acdaefeb0930e7fab0",
  "d0ff233b78f992b540ba59c307f60da3",
  "d10c2dde132bf274acecc5d0e7096e73",
  "d1234de20061fc37554db76e6f4c3f02",
  "d14f17e3fe68e6e3244888f1c08b7870",
  "d153b629a47f746db414609372279ba3",
  "d15b17852ace2e807a6b29551dea1639",
  "d15ea72c4de982708c117f2b55327015",
  "d1655bf581cd57f0a0d0d741c7a790c5",
  "d16a0e3f77688a022cb98246cf5948e9",
  "d1ad38632455a07f1107c8c038651f5e",
  "d1b621f787891f9540ac03a6323870fd",
  "d1b918f8ee11ea45f0f93d0a0e7242cd",
  "d1e0231b6896187a728f7647f0a3101a",
  "d1f8a5ce217ba1cbcfbed70c2929a131",
  "d2257f96be40dab39d4e67ee1b4dc104",
  "d24c9184d7c92ec52bd23512347b0e1f",
  "d256b30c797ee000267d1bd7f06c406e",
  "d274e93145811b16a1e965855581b34b",
  "d27a8485c7b29376e970dea873d19421",
  "d27ae8099fb6652391ce8e8942ee6a32",
  "d27d2132b3f4660633f6320b6547ce86",
  "d28f038b5853b9c193c78bc8883bc0ee",
  "d2ae60678c9bd2dd9ab5c231fc90e147",
  "d2b5c564d357f2e5dac5e5770f41d197",
  "d30c35413850a322c218efc2b0b54666",
  "d31540c44a0c654ebe5d7d7a32f1e149",
  "d3594a41b1e2de165597b0e141f0a9ac",
  "d39007b7b165431fc38417306bb5001b",
  "d3ac52ea0e2919ea4ca2ca1cf6cd6039",
  "d3b250510943a892b873241578b28270",
  "d3d1d7edb81bb349ad9e09cd08145f66",
  "d3d375c78ce594c6e6b0b21a56f444e6",
  "d3e2ea70f97e700feedae2cb0cfabcaa",
  "d3f4998ddf0b15b3926244e121e2d52d",
  "d422d5513d48dd7575355259c18da70d",
  "d42967f69bc6cc06291fa5a901f3ba87",
  "d42f6c15c258ed6193bf5a4888af8de7",
  "d43c87ba6ce06d37358e295efa028c3f",
  "d45de9c7b39108a66288813ffa5047f7",
  "d466928ed63486dc12a6314100d0b99e",
  "d481f223c21262b4658767205cbb3f31",
  "d489e4bfac60a973eea67cefb9761c5c",
  "d4ab3bef917bfe577028ac66057a9c20",
  "d4c0c417c9fda472ca9a4f29ff3c6b9e",
  "d4da2502ecb4762a87e5991fafe76e78",
  "d50937c09b09e14b138fc54f32219619",
  "d5270af9621b0cc0b232cd950c514d2c",
  "d58e1b0dc1c51d2154e97ebd05f97363",
  "d5a070871d8a60bf8b3f7fbcd0cf4f00",
  "d5a3b9fd8b608f147357041c0d3b0216",
  "d5b6637fbc3aa721332cd8fd580f86c7",
  "d5c49163787d1cd06e925f5f062d5156",
  "d5ee338a1698f54321147fa0704acff2",
  "d5f490a10750e6a7dfdab6c4fc689e0e",
  "d5f7bdb105bacdd0e636318eff526150",
  "d5fd95465953219708773bf8ac85d503",
  "d5feef7bea6f830c8988fd584b9d2316",
  "d63806c577a00507515f001d87544504",
  "d6604239683ea2a1e54dd50156730a38",
  "d67f8ec2ea1c4bba3296376cac36d667",
  "d68f63d06d396c2b942232293ab95b7c",
  "d6b804c5d32ff6e0a7bb887d4d517e68",
  "d6e9065adfb5c545272255cd8146db4b",
  "d6eb61b6b69e50db97551324fa4d41ed",
  "d6ed4e16f47cc004569cb69aa2f3659b",
  "d6ede7d3c6e31f528588da9c66f9e976",
  "d70fd1c2950e1493567e73e4a7819d24",
  "d71915f01e2964f62aa8041c8b8c95ef",
  "d79204dcdc2948277af96cd3221984d7",
  "d7a224d0f6995dc6cfe62fc6024e8eda",
  "d7bbbca3b67fe3b3e94ff10705b6a436",
  "d7cba8ad2b91f51e8655e20ee11dfc75",
  "d7d6710530431c2b629bb090bb72a75e",
  "d7dbaa15789c4fac00a03958e7203348",
  "d806288c14244c3ccbb67bc0d2d8d134",
  "d80a32b91df8fd04dacda295a6b3c6ba",
  "d849d0d71896051c71676bc864c5bf1d",
  "d84b581c1ca9297f33f9751c52dcae30",
  "d86cea8011c621458f11dd3d05a4f12c",
  "d886e7b9011dadfba94d471559223b65",
  "d8b45b49ca73822a1b58b07157c80054",
  "d8da4c10b632262ed74e3a4db8f7e3d0",
  "d8fb2ade21676b626de367014a02f507",
  "d938d6495b17ebac1db3a24d7c5ac4d7",
  "d962f3cbe058884a4b728b6c0167b475",
  "d9ea7f5b8e7ac43ee0c72f573a2d08f4",
  "d9fd504bf059fb97c77601418ca06191",
  "da1ead1ecffcae4c4d2e3be42d783ce9",
  "da59e6da35af8963c6ac6c5150c9105d",
  "da6937cec8920b05498ff7eccfd0f9a1",
  "dab00a97ff3938123f1afceca34d6fa3",
  "dab83bca7328d2df210df154a6d6a4cc",
  "dac0b85a68a83681a836abb9630ba30a",
  "dadf86788901d104a6d22e4a61c0ffe3",
  "daef36996bc10c048b8423f21204896b",
  "db12dc4a92c248e05928d49d31b4a8f3",
  "db2c2168767cef7f3fe543dc1af6b8b0",
  "db3b3d32578411ce8fefb2ffd320cdea",
  "db406adfc225284cf410c4b9f883c976",
  "db4b53eb1cc4b296d889f5925fd979a0",
  "db55781ce9c9ef440874b28cf484fe2e",
  "dbb4e6423e81950cf598a734db0a0583",
  "dbc4c6bebc4be3645d9edfc34fe99b0a",
  "dbc727f0b1abe591f8619f3f314a5e12",
  "dbf5a229da30c2e207508696c252cb84",
  "dc2a00881d3ba522f16f1ef6933ffe86",
  "dc3930000edf51e071802e427800b225",
  "dc45fdeea398707493f9c3f071eabb1c",
  "dc867cdce58bdd776f4d67c906d5f88f",
  "dca34565ee11b252245393d157aec26e",
  "dcb55ada9b018e0f7b018a27f76d1eec",
  "dcd648cc879558fb58048e5b01b530dc",
  "dcda235e69e7faaa8aef7086a4204cce",
  "dce94897379e7bcbc0f9dbbaf5868e07",
  "dcf34d6a649b87c287325e4dc429abae",
  "dcf604e124765bfb21d933b7b06cd8df",
  "dd075898206c5a8bc5d03f03408465b2",
  "dd1a0542490402cfd73132f89a5c363c",
  "dd3e83eaf8474cda81b287a448087163",
  "dd9ce64fd2aa8af18f8fb69aeed50205",
  "ddd2a7be1793c92a790e8077eceabfb9",
  "de08fb59cf70197c2fa85408e5769d44",
  "de0a36596612def375f732658ee61899",
  "de1da5bb5e4cf12d2dbef5f377ddeee1",
  "de3da9567a6216fac77f8b18abe2ee16",
  "de48ffa38a95678669346c533665aedb",
  "de8d6394e5b99b1b5a6ff265dc157f7a",
  "de95757536b4e0db0553c6a7feb627ef",
  "deb1c50022c9ddd6ddabb685dc685d25",
  "deb431774ff17309cb2749f36425cec3",
  "ded16e6af554cae9e572b7bbb662b2ad",
  "ded4a45f84957391355741c9ea5accb4",
  "deed736c66d9f15a6b836539f96ac4c8",
  "df4a427ad16ce38ba2a7506aa39e0b09",
  "df71943f1543c2147d7193c55fc21768",
  "df72dc8e29e49184c30f8423c3035610",
  "df8a91683ab20abbe95b6bd259513996",
  "dfaf4879807800a2e1ad20448cbb952a",
  "dfb112fd211fe2a92927cda0227b633a",
  "dfb6944da1c89f00c3dd31af78942239",
  "dfbbc2aa7ba6a1aef1ea7a575268f863",
  "dfd98829ebd3878b07cdcab20b4feaab",
  "dff81019f3ab38c68863c77ad36aff15",
  "e00a77f8694bfc955916092875251696",
  "e02685b1c95d8e267fb9a1370a0290b0",
  "e07d7b004433f407f34952044c7bdc3d",
  "e088c8028aad45dbdee978b6e49d31e3",
  "e0ecd37d0f958f61b2274c0a9af6e772",
  "e0f2a275651b1a7b467c89bf56ec0068",
  "e102cc52eb6c5176d740d82166ce740c",
  "e12815f268cf58acfdaceca726985b14",
  "e168347a539c3fe03ae8f622bc6bfed7",
  "e16f62c52443d82456aa70ec5f0edb2c",
  "e17955d4d17249cbd5f35b3471a38f75",
  "e1c5c506f2a9ae567ae094258b40b84c",
  "e1c89106eff11afe33ed4d113bc004af",
  "e1d48d556628a8632b50988f212613dd",
  "e1dde843d87ad798479acb58f4c58359",
  "e214467f4f5479c391908914a80eb0b1",
  "e21cb7b95ba89f0ca2308bea654dff81",
  "e25a40a6e4d9173fced22e580dacbb47",
  "e2753c86e38fbb856ce88a440064bf03",
  "e2ab66e3f3f8d8b489f6ccab9fcbb0e4",
  "e2bbcdfa21356ac3c8199a264192f64f",
  "e2d191786cdfb52973091c4d77a8fc10",
  "e2d417f014617d1362e09a5f3549ce59",
  "e2d9d3b5f1ba22125ee45b152c05020f",
  "e318710ea20d4380660746420fa14e64",
  "e322c40185b606448d08d9496b271db4",
  "e36be2913825b33bc164ee8f6dc41c1b",
  "e3c211cb84ac367c0b6d095977b5085a",
  "e3d79f4481c1896b06a618263dc785cf",
  "e3d956b07701ee253212bf9e389acb34",
  "e407e125e18cdb546a50fea0a731bf9a",
  "e43ce1e297def9f42bb987ec4db3289f",
  "e4b0402ca9b7486cc227680d6c0b975d",
  "e4f136436bb434d4a36a9ec83ff3390f",
  "e4f9555b7f205c34f987892aed443ed9",
  "e5040f0f7a607f5ebf0571a504018cec",
  "e56a21edce64150049fbac4504d7f6d0",
  "e5779836537ea023beb7d94d5a0724bc",
  "e5904cadc24c90f596a386a2565f8de0",
  "e5af1679939881316be0f9ad9fc34284",
  "e5b7e374bcf6787cf4ac763fb6664f3e",
  "e5bf5cafa5a0a034ddcb6d6cbb9896b0",
  "e5d6a1c6cf6fdf28b6593e976302df37",
  "e5da33c94990d70035b41f4fc1e6ae73",
  "e5eea28c7a066a5a9769b92cdfb5c572",
  "e613a7a809f35234d76516a66468e68c",
  "e62250d48a375b890cf1fe1d4f4647ec",
  "e6371cd07048a2f9edbd814daf1a7f72",
  "e68d544f26494aa8d1bb1e9b6cd098b9",
  "e6b1777ee6d86e55d31065524a7e1de8",
  "e6b9ac0612a72590af5626dffe654075",
  "e742a5773cdd731f8e84088ad0d0f755",
  "e75838441dada35c82aff99b5061a5b6",
  "e75907ee0eccd4e2a32eedeb0650a61a",
  "e7609f30f8bf47a4e1196fef18ebc4a7",
  "e790761ca3e9df307f474c1763a7085c",
  "e79761623e91d0551c6bb951b55bc37d",
  "e7c4c4f750b762b98a324b292952ace7",
  "e7c5927d0d6cd371bd3864412f0b8152",
  "e7f7a949333be1e2763e803e76f3a79e",
  "e8048beb149c5b6806ecc6ad3060bd06",
  "e81543ccfbdcb5648c77048a0cbc6c20",
  "e8236d76d41047f87c1cbee7e4995ddd",
  "e836b2a7f9908ff45094eaada4549e62",
  "e83c0a23c746b5a90b79a9c6a5176cd9",
  "e8473b4ffafb29af1ae9146c3eeae826",
  "e8e3177c882f8e1c531ff327f4fc4649",
  "e8e4de7874403e4ffc5695d89ef8fc19",
  "e905551e9c9d6c85dcef7d43559d67cb",
  "e91db5f1d0fac9c523563ce6aa716694",
  "e91eb324dee93c5fb95c9f3b4e43ef19",
  "e9245f34d69625f80bdbf5e73187d017",
  "e951f66d85c9fbf7f6e4fa33abc6327f",
  "e95d2bd3a33c18023f8c13b7d8074270",
  "e999b6fc7d0a790747d5e55ec12da038",
  "e9c66c21c13662537fbccaea4a279740",
  "e9d5f2a7166ef1269d51fd351c0d7531",
  "e9e5198f45bf49e6e39bd2f7516e2335",
  "e9f11b5b935b33cbd8bdebff3dd7a052",
  "e9f403776390927b0a928e46b91d4490",
  "ea2ba3d299b5dc913fe8f71ab4720ca2",
  "ea47a38c8b65f44d3f1149be3fa60653",
  "ea566b2a4775547d4d7d65713c823999",
  "ea6ba4f5dad3277c5f9a3ee920c7c461",
  "ea967a838941d1956dc7f76d750a1088",
  "eaa124e500b1ab927a8741460c3e03c0",
  "eaacfb504fe75f3203bd9a6fb6aa5898",
  "eab5a6535c3e4a1f1a8a6e6ae43871a4",
  "eab6b0190de4b2849038e082ee8b33e1",
  "eac2e1fa55cfc93fb0c7a4df96d48a7b",
  "eac5598666acbd6e13baa9ba23cc718e",
  "eac9d4465e7a8a4e1444b3ef28cc6f7c",
  "ead488456292e0f40d24b87adfbc1d76",
  "eb023fd5e7fd9deb3a133cc1702c1934",
  "eb0efc04b38b0daf9c2c2e0c6e6a7a64",
  "eb2680f4d30e36fa8de36b1d608c8df9",
  "eb3464a41ee4658f205adcaa0262883c",
  "eb4b2a360e2f2c61ab571014bf6c8168",
  "eb4d8c0122262747b62bc9c96240cedd",
  "eb769085d35bf3b1a182bb1741be8e15",
  "eb7a9eeb2d22b4e6a8bda386773dba44",
  "eb7f47c14643b42a47c4351eafee08ed",
  "eb908f137ccf7634c9deda53c793cbb0",
  "eb9421ac0b7b0115484890c951d9cee8",
  "ebbe33bdfa39fed6a7e399bf4a3487c0",
  "ebc987ec3394cf7f0679546d49e9da70",
  "ebe201dc2b58ae011b5fb9305b25af33",
  "ebf2ce6a39e59de875ccd466860415f7",
  "ec0485a6d91e7d6edd465fbf6d5fcd69",
  "ec06d77fe8476fd113639541bed91b47",
  "ec0ed1e549bd59bfa2187d320f3f4887",
  "ec36f80e83b54a2e2c57f19a410da79d",
  "ec45a2b784dc08af8fc1401bc3616c69",
  "ec77354132552af214a3ffd94b5cd016",
  "ec9d97078bd7b4277a447b105a195fda",
  "ecb8c38d49283ac6d3cab6968db1c463",
  "ecc307b86dbe8b224c708dd4f5864994",
  "eccce2bdb7b9d6719c420f98728fca90",
  "ecee92856b3e0c1676505b27e20dc18f",
  "ed1da42e2901f66b7f36349dbca42ece",
  "ed3e66e983f4c339ffcad679c3281137",
  "ed62ddd8565940ab84f6a92e28131ac6",
  "ee05912930ff559c88ce04335404afc4",
  "ee05d5df81c6ecdc530cf6dc503a95a1",
  "ee3596170649ec50e8418a87f7d9c650",
  "ee3d2b422cbd74ef47427b477e0881b4",
  "ee44cbc9da1a20e85116d3f84d39e1aa",
  "ee4ef9716599decf4ac0b1d09b0c60e5",
  "ee55bf0db0dc7befb0f5bebfa07c9252",
  "ee8631103cb30dbccc7d07346888808c",
  "eea351232eb28fed0412944cbc4e8239",
  "eeac3b9566f79e4f10b818f53d8f5b29",
  "eec11a35b61ff0fde4830e2d21a2f2a4",
  "eec613a44f4c700b5f93f340da01baa8",
  "eee2671b0510b3abd75d3ef8bf56f157",
  "ef1d87c16b242156c4aeccd94dce85c1",
  "ef91e01e27f8ff67d6a720d0c545f51c",
  "ef9b141d2549cfa51d4065f452045a7e",
  "efa69d2aa6469e2a0865ab3195e243c1",
  "effe7683323e38ab5bfa41a538e38c2d",
  "f00cbbf2503fe004bb421891963f2d76",
  "f02705fd24500eba6bb49ab867405fd8",
  "f064585a95020f4b1cfa5f38dcb6330d",
  "f09de61787b6393947f3b2eb7339301b",
  "f0c6792a747774ad9be03cd0e6cd29dc",
  "f0ebd56143b1e8025a249e2a3b9b4abf",
  "f116b803b916c4d59a1a2f2fb06888b9",
  "f131a4790606da8019dbfcdecdb58d6d",
  "f13d444aa2f26abd7236581fe532564c",
  "f1527fa04fcfc3b66bb0fcf8602cd819",
  "f160020563bf06af76baca3f876eff35",
  "f1691afd676cda84334d6f78d2a7d652",
  "f1806018c8838067f79674fb115d1e52",
  "f184ab8388187186e7fdb59b8c5866f7",
  "f1a6e61284aa8530234f0567ba4bd17c",
  "f1af4bdc03472e0fb2162629407d680f",
  "f1c06079435c7be2de0a4773502ef6b7",
  "f1d13cd7dde853919ad124bb6c45bdc0",
  "f1db7ff01f92bb71b77c8363af73b67a",
  "f1f3932351a92a98027c50445b319ea4",
  "f2011fddb8057dc684e60f279353bf0f",
  "f20f71d80a99215c75e7928b3665f023",
  "f22a67fcb52be5b9885e9a32b511eebf",
  "f250f018144c1493376724ff79eb1f90",
  "f256dabbde2cf6fefadf7d189add3357",
  "f25871ecb7fb9d0924f9d72f27123c9f",
  "f273d725f427c7038b292ff86421fd80",
  "f27b389d02b7637eeeaa25361f59d164",
  "f2865a842affc3f78cda757c628d8d60",
  "f29d262c17f4e04debec0914970124f4",
  "f3369121ae9122afb5fbc3f1ccdc2641",
  "f3606ae57f9cca3a64ae58f2b67f0b8a",
  "f365275c407fe023bcc9ba0c5f5672ee",
  "f382f39c39749a74f5e4f697d4572341",
  "f3f2fd0456b83bf32ad2663a50436447",
  "f3f7ac8396ab143784964a55fe2cf458",
  "f3fba9b26265f7dc38a2df91990b81bd",
  "f43b62543c0947a72576eee8707e585b",
  "f47de8214bb8dfe3a9c2a3f75b8e5aef",
  "f485149a945b56dff2a205b88508219b",
  "f4a5a127d68d88d863ca4fe4a25e2a9f",
  "f4be4f16a45ccbc40152655dc420f34b",
  "f4ca035bce2e03941c6aa7449b6af9b1",
  "f4e0e90539a3a5cdfc94c83f6e1c333f",
  "f4f5a030aa17605be4b5a9bc7b0ff238",
  "f531a8eacb1773e28b2138148a2a905f",
  "f5328a190b5d0e57ceb58809fb41d4a2",
  "f53780f2b8bdaca616f5570c0bdd3a29",
  "f5441a72e626dc35b99b4909ea280401",
  "f555642cca643eb8f030ad6d52f6cab3",
  "f55f660e7dd1e8cb953257be5fff2afe",
  "f574a6252b2cb887fc16eec67dfac4dc",
  "f58e09e7ec2f8d2e1b7e3bc85714e282",
  "f59cf279f145d6514894df1c1009c81d",
  "f5c451ba46e017087e4dd2fee351928a",
  "f5cabde83a94c181ac13f1c311426991",
  "f604180bb212cf7466956cd03e572592",
  "f60cb87a2516a73d2de936875c925788",
  "f634c7f0a90798aa7574101c85a9152a",
  "f64c9504f87befdd4fef09d0f3ca8af7",
  "f659f7e1a155ccca222d218aa1f2321e",
  "f6727158a48ffa18040237fa3550fc71",
  "f6ccb534bc99fb885271098c511cb0bd",
  "f73a41cc08c069c22e837054f8cb4794",
  "f73dc8f775b24e89e6982ca7bf03d142",
  "f7445310ff608ad911725bffdf82e197",
  "f780c3528d83ba8ecc4829b7e0423547",
  "f79b43ee04d6d08a665c84057119e6a2",
  "f7c5cedfb610062f3dcdfddf14675a95",
  "f7e810e58fc0e7bf534cd5e182c41850",
  "f801813e6f1e25de5a8f15013e61ddd6",
  "f830f29269db048743b69355bea9106e",
  "f83d1f1ec089d7c0dfd549edf78a5243",
  "f841f7f501a585b11aac4808b09541f2",
  "f898f1abed3dead13abc70fb3f038c7d",
  "f8a002cedf98f3bc02c52eac040febb9",
  "f8c5656d1c5fffce731ce3ff8f7b79b1",
  "f8ef85c6b0c0be5be9c7fc646015bb6f",
  "f8f1de20cddcca8eecd4d981510600b7",
  "f8fb1763409fd6ed661c3b2eca45174e",
  "f9005995787a8d6a2bc0bfb268cda67f",
  "f959908bd8dee55aaed250b3928a3e68",
  "f95aac94313f7e5a323dc81e70803170",
  "f96bcf2a19313d144c9e612031f399af",
  "f984ca39e83dee3ebceafcdd3fbbc380",
  "f9c12f59832dc4e2692864656d9b0414",
  "f9c4ab482af585db1a74780ff3441121",
  "f9db4d1bf9991a1b2f7a77052c03e634",
  "fa1212e734863a1a64c370be2db6e7f4",
  "fa17f270aa7f210c7ee6ef38f03c4fc7",
  "fa3a7d11214125d395417ce9c389c904",
  "fa49e1d82b82afd01f80dd429daea451",
  "fa599a331b69bca655bad6135fc0a32d",
  "fa664df291cc81f05cc598b5f477d4ff",
  "fa68d8079c714841dd6f68e6ca23ba9c",
  "fa9f5fe91ab54da7620fe2c84de07784",
  "faafa91cc91a777221a697f54b2df5ca",
  "fab0298cefccef346bcdc4b79e2cdf78",
  "fab825f2aae3b4946c4716b2f784ee29",
  "fac6bd55cbb51bbd4aa73ef4dcb38ab7",
  "fad2d2560f2bde8b24bc1bb797e9b5d8",
  "fb0e95d3409c26503f7544c7a41d1113",
  "fbcb51a7cce182a2b11c008b3f88e20f",
  "fbffa4d764b6cde647d4f88a02f976a6",
  "fc28e9a839cfdcc059d5d4d88c10f59d",
  "fc29423ad1914340711145863da5443c",
  "fc382d105e33ed8352ea6e3931b51035",
  "fc64098d0c6209205dd87a32c430f077",
  "fc67b543ecac399693d5f12612fec80a",
  "fc6fee97f14eb9ea07a5b878ed661183",
  "fc832c8e4d0ecf2baa89d4aa5b2f47af",
  "fcabef01c037f57c37f0eebec7995e9e",
  "fcb4044be6a4a1347fb48e36152362ee",
  "fcbd920666d0f1aa2df98dea22fd0711",
  "fccac7d6ffb159c6d50cfa3a4857abc7",
  "fcd7dd208aed6a562e15c283845a09f3",
  "fce28e8ae5d94804e78900abcaa6cd6e",
  "fce8e088e8ca4c846f6e596d21efed34",
  "fcedbf11cd69a904eaa0403b7b616551",
  "fcfc73bd3680a5957be3991fd3fe3cb1",
  "fd13780a05a0d4b86da066e0fb54491c",
  "fd29573f36d23d7708999d1a54a1fd7f",
  "fd38214f02e707a2de93bffe31b7b514",
  "fd5e911ddea0e56c39b22ae3ce77977a",
  "fd6927e28807491125edc665c22ec7c1",
  "fd6affeaca9791752171f97493b88b74",
  "fd6fb2f8e326e19d99e32bc4e06948f1",
  "fd840c9ae8f44b1d6d3d50de7a711eca",
  "fd96692eae8a106dbe6063bcf7c27ff7",
  "fda4cdc63234bd675ba65dc040d51aba",
  "fdd57bb826f6c02432ce81fe78e44ada",
  "fdf3a8b7d1dcc3a1cb32aabdd671b58d",
  "fe0ba033b69cdf48d89ee8cea8bbf595",
  "fe612e42149b5ab9ecdb16a5a3bfba48",
  "fe8b385302d4ea7387a8c53a4705a0af",
  "febce1be793f5652f79d22eaeee56ea4",
  "fec114561ccf906d1996e30fa4dbd554",
  "fed36aad82723d58aacce67316fea3ed",
  "ff01979bc426a5097458ed677c1af27d",
  "ff5c2bd69a43f06e19465b1f0e96708e",
  "ff95458c628d5e5af04680e3ff12f74f",
  "ff9681c43174c389bd553ba3f35da144",
  "ff9acbddc8d9ed27128eb2a7f65c0a62",
  "ff9e8fa3440630ece4a92a327f1944a1",
  "ffdcecdc06aab0281764d81d14d1882c",
};

// Audited current SV_Position: b1 rows 28..31, fixed-point origin row 38.
constexpr const char* CameraVertexShaders[] = {
  "00071046c968e8af477be6268d9cdacb",
  "00438779ccc0880dc99b799b6e6a979a",
  "006d304668c4d53f2468e63eece6fc36",
  "007278573efb725a119f6184fe0667a0",
  "00cf94f8d9cbaa29ef95f65067c9847e",
  "00d72a6ece05b2f47d899f84f0573e8c",
  "00f1972889edf9c50d9f40c6fa8deb79",
  "012e6bf1935bdcfdcdaac30639183dd0",
  "013b758685ce41972f3a310d87d1f3b0",
  "0159d4d826debf10bd155fafb0f154fe",
  "01740ff08c81cb0ef6b9650fd670a2ee",
  "01d3554c1ba9ac2f4b576536a6013712",
  "01e27a8533d69d91fc33fce0406191e5",
  "01fa06ecb0b1dce4a980ddcb47e86723",
  "02039807ebeab211cfdf5faabc5b33bc",
  "0220004280b02c825c482a9ad7820cce",
  "023fa1acd4f4939b7b4949c24e47330a",
  "02696f19355efc41cc29d8d54b664ad7",
  "02a9280548523509277eb046a7de7f7c",
  "02bc0c97b6d14c860f6e4c8b52870ff0",
  "02bc6d66a8897db4d69358ebeb624130",
  "0303a9f76663a6689fc17ccc1bb31dee",
  "033022396c6cb907ec5a4528224f34f5",
  "03a21b38f650dcf8a3d530c09d1d26af",
  "041aaf1e17be61fa44ea06185d35b06c",
  "04371e5cc1b425e24e2f0bd0e5d4bf1e",
  "046243a0fb0b324df53a2b8b8d846832",
  "0489d78e1def694c6cdd97d633800710",
  "0526545a93f65b31e128b753bbc4887a",
  "059bc7c61d5c52b1637a7f6747fc2994",
  "05b12921c65c8bfc2658fba122626d33",
  "05be11cf1487e629817780af88c2f347",
  "05e4cc903a2ceeea8d41ee5e6dc5c033",
  "06286cdee62e83bb02ee42f692066752",
  "063e4c4620e739394b1abb8eef9a1a55",
  "06aa487b2038a00c0972167da6d9beeb",
  "06bf4c7b8b629c0253acf780f70709f0",
  "06e1aa707ed4f496203840d83c75f95e",
  "06f9eaf8180e3077b95be40392dc1640",
  "0745e9656cf486f84d880c4ccc77f40e",
  "0769a27e2a28b9463779dd674737dc09",
  "0796945ca34427a984dc7d6d74bb22b9",
  "07ed50b06a2f30985a0a6fe6e377ffe2",
  "080492a2633db8245de40c365cc4ccbd",
  "0831c3350869639366c004531208c030",
  "085c6fa95fe89e6d58a837f218754d5d",
  "088c287d628cf6ed623f882db9dcf51b",
  "089c9d8e70a4b402104dca1eb440962e",
  "0907401224a75a9e1bed9d41e1bcf474",
  "0916b58a848862309ad5c6d229af1b29",
  "0926c643e268dc495de3ca221007c629",
  "0930b3331df583864a97db02e7e60d36",
  "09462e51dd9957f598fa889dead8a8e5",
  "096736ab0dd01152393adc97938c2eb4",
  "099dee0e0f5ede1d875e569e957719db",
  "09abd1379111cf9dcbd1922f1cf8a4d6",
  "09f13f7e3c6727dd48f5d8f3cc0f0d6d",
  "09f531e6b72268e3b7372291a477f5e4",
  "0a1d9e6a3ba59bf80120ba4b65ea55d4",
  "0a30a5dec8df07c2f9aa87e6c62b4e83",
  "0a3442c3a41982584eb4d916e90daae5",
  "0a39ceb9aaae8656d5e0165ab84daded",
  "0a60cc44549127ad2ba4c1aaecb934b6",
  "0a822a38d6027afb7c0c09d2d8869f68",
  "0ad8ed62cb6e274ddbd4cefb9f8f9729",
  "0aeb7c37e339d81e074570d8ddf93b3d",
  "0afd1ef3cddc40a89835d35263014537",
  "0b189bf3078094ecfa449b7c4b1ae568",
  "0b3bd4de5a0b2cddefb997f95ae09927",
  "0b6ce26a88b02744adfe2dd2827eec50",
  "0b74014590a91137020d7821290bdc15",
  "0b851beff6297472ce832e0ff1c4d1eb",
  "0bac3a1035b1acb212b7dd91107ae802",
  "0bbdcb2321d55e7c5137451a585fda76",
  "0c36dbca7a713c55ddc264416631347a",
  "0c8506a687ad7bd7c4d6d53be2ecc032",
  "0cc0c08c38fe9f8fef260f5e32a2ba03",
  "0cff5b05ecf921f396bf66ece66f98fe",
  "0d3eafd71f6e90762f1bdfa247fb6c84",
  "0d5faf0ada9b2d75dd1b9e5bdb302fd3",
  "0d83bb81eb9847c2d2db973417110d72",
  "0d90f31011d8a8ff307f4cc7cd184fce",
  "0e2a7330c4e77e68ee07e4aa159fc461",
  "0e2aec3f75df5c6800f6d985009daebc",
  "0e487fd0f40b73365a6fb05a2b5b06ca",
  "0e4e7ed7cff1ab134cf4c871fc4acf99",
  "0e629cc033b6f2949b6a8eff3bcdc8b0",
  "0e63df33e2f3dc36d9314255c77bbc87",
  "0f2753ad8ab57caaaf8a440fd3eaa609",
  "0f2ce1b146110139191c51c526e2afb2",
  "0f627c8e41051182aaebde6222871a29",
  "0f6cabff1fdd089a602b3a9da8ac39cc",
  "0f71dcbdc52ab6c9a2849b232f37aa6b",
  "0f7b287228214da7f8cbf8714c88ef5f",
  "0f7da06b02973c5d48a1f194bfd39445",
  "0fba2776042c4db31350fc5c8ddb24c2",
  "0fcd5d27f06e9bb861e43e937db29ca0",
  "0fda91cd158b8972226a47674fed3647",
  "0fe3e6dbd9a3981226f8305014ceb64e",
  "1011d68ffdd05f5d9731c69a7015f414",
  "101f97542c4b90d4e3eca42944c52621",
  "10508f402ac7492e585c5048067cfac2",
  "1054b230eb1c4af6b4076afba7ede8a4",
  "10943646a152c221d79d6d24f88c72c6",
  "10a9c25c57e2ca73964dde4e72525f58",
  "10d95d32080a54344680d28d66ff814f",
  "10f366ab7ea9f05a02335cdc791e5755",
  "110a99125d10b8fa6e8661d4bfc5bda6",
  "1116e87550b31bed012a64d2eedbdbbd",
  "1119a20c4a2d3fcd2358ed0d837dcc5b",
  "1146af57aa3a2826982fa090df45601b",
  "1170a8270e3990f3c40a2898105690d9",
  "11b78f3481e9f68ecb566a22ec9d10a8",
  "11b8b20ae3e4048ca979192a64118064",
  "11bdae618e3cde3466d31782e41c9ee0",
  "120e582856615083f0ccf06fa5695c74",
  "12bebdb94bc41a7e3f1a7ccd68f8c443",
  "12c64d2bb5f5730c3f75da1131ff3273",
  "1344392061cbfc126b02902abb9fbc9a",
  "138a1b2c0987070d16ecec8f1fd7a4a2",
  "13ad6b18ec917998f74504e3bc53e7d7",
  "13bffb34c0ed4d1de16600988accf6fd",
  "13dd89fa0a4dd0ae3c24e5db8873473a",
  "13fd867e1bd512e52b4a6bb8516a6d9a",
  "1415c72ec28e320cdb79d24d290aac46",
  "143c41d343edf75f80372ec355f5a108",
  "144b53c399ccb5480d936c1acc99c844",
  "1459aacf687c530fec54547caaee3179",
  "14d0fc4d1b8cf2a5d0880c2870ac105f",
  "14d8c5cf6a61f93bc03feee2b3b35005",
  "150c4720a53a38ccbab85a7c3c5d72e0",
  "153d94dc3f328ca0be50e24af1df516d",
  "156740d272b4362870dae8c31210ab82",
  "157959f1bf5a1c5e96dcfc2072852143",
  "15897cfa2b68189aaab102adf7696e6d",
  "15b700f40af24ca6d8d235c7260d559e",
  "15feb8c4894e0d11151cdec23431b9f9",
  "162842dc679586c9f88197f164db96fa",
  "164e6e4ca469d332eb0b627b863e91b5",
  "16d32562bf82cd392a248c0d3cda62e4",
  "16ea43c268feb1e83a78ffdb56b6e4ef",
  "16fa1bf8d4a873c8be44de6bdd4a69fd",
  "170f964219d2f5c18bff2f1e438cf38c",
  "1717835d27ef334659419777960639b0",
  "171fab1e792e34b0d62a5ec002bef503",
  "174da433fe60688aa063b361e6c979f7",
  "174f3df875d586a2da53dcbc3fd19823",
  "175d7e5f0a2392d107a966dc46335381",
  "17a1e4c51f4a6741cdbc080edddadf8f",
  "17bd38e3a8b550a25b34e8ef0b1de46b",
  "17e21e553ed1487236b67eba4e0f39c1",
  "180af8086fe1dc9d8e85d2b4ec0cb0c4",
  "183b01a857addb1609a8c9584db929df",
  "1860da928d6be3c11d01f03203c243fa",
  "18871552b7e19bfb19f71518876d637b",
  "18b7c6480ea33c87b56f111be5642e04",
  "18c6e6302c5d71b65bcf090431e5dac9",
  "18ee9111aae5edf5c88d3dcf417ff857",
  "198c71bbfafe6e51d54f8f63ec922d0b",
  "19ce6a98859d83109b443834d157d396",
  "19d34242c842c43364d3ee975f240ebb",
  "19e47df8497c81d8e38b235241c2c834",
  "1a2bad51f571e410bb8dba9d7236ec48",
  "1a6a0bb850e7d6bc8d6c86135318d2be",
  "1a95a39d3bd66a7fdfa4a4663485f41c",
  "1aa8fd2f4ca43f75774c422b651c728f",
  "1ab52d8ae650deecb382ad32e553ed69",
  "1ade19947eda80ee567847a91c1c53da",
  "1aeb1e494dadc3bcabfcdbe8daa51557",
  "1af1696606655118b6d6225de2af981b",
  "1b09b379b47b7d31561a945c845937f5",
  "1b0a80a32d7a6b9a6ab6eef08acd249b",
  "1b0f0d1092f0dcbda52a34454fb6f098",
  "1b504c7d348e6635bea1dd6c90f12ff5",
  "1b55cc37bd2bac1c3ad1c93d28599ac4",
  "1b5c7eda8772fe10fdb19732c9571174",
  "1b957fa94866b9c853bf815ca0a52513",
  "1bb48c22734739e020d4aa781152bb8c",
  "1bfc335cd3e1c667907dd83bc69794a0",
  "1c0279469d81e45c75f20cb3a9b6c528",
  "1c4ca9ae27c7bfc3b90950b910ee5126",
  "1c55e4325d653231998bdcad10285417",
  "1c8da6456273238eb047789cf35666f2",
  "1c96af2db45fa3551643af4c624133c0",
  "1cd4b300736b6bc2a278ec59b76e4417",
  "1ce187e387672fbee1527e7c82961f24",
  "1cfef1ddb2e39c7edb2e4715d4277973",
  "1d6dd841b8e61e29f2fa71ada8918334",
  "1d8cb0db31d9f54a6bf08d83797a47eb",
  "1daed2c3034560248ec77ba0a3c658d5",
  "1db770040d66c74385344cf34cbf9799",
  "1dec46e918961e219bedcf7804e4772a",
  "1df634e140b43f2367b7090c128ba72a",
  "1e496213420cbdd51d60171423b168b7",
  "1e7a4cb56390a4659c2bdb4b352a43cc",
  "1efcdc053f7a54bb09463edf8394d239",
  "1f1014ed95ffd3ff614f4b49c576c01b",
  "1f289079d9d7133b15cf9d5375e4f7fe",
  "1fa6dd0c729944fd030f501aee60f924",
  "1fbe6261a74c6f3cbd838cf5a5be628d",
  "1fd33eb9dd5eb156aab0f94456d37116",
  "2019ee42183beed6bcf833ecc8f061de",
  "20336d7e22c7aec5a481e6b5ef680065",
  "205361ff6c586e75f4e1121140fa1f0d",
  "205ceb6e9e0822fab7c1792a7476d57e",
  "20903070ed637bc0e5a2b87164d2da24",
  "209b504a4720f8c862f17f095c4730b5",
  "20a949192e677e205c97175b93017688",
  "211134efcaa3800d7c6fb464a9f2b617",
  "213a8803c321ecc8231d6f31c27ae952",
  "2156fbce29825af807e24c26f3cf9e54",
  "21b9ce9f66f7cc74e79d58aa8461cea5",
  "21e70af8f32f49ca464852f86f2363cc",
  "2215be5bba3c6485a0b7aa3b569692ed",
  "2227a80ba7aa7e8392989ebff41233c1",
  "22341f606501e4f2d8afa0db11a84195",
  "224bbc28b567719bb025c531818e89c2",
  "224c93e3d566ecdd22f5560ed8307526",
  "22886345cd3e0848fe3c671bee04a332",
  "22a85c21f27a2c1a45a5f798934cca34",
  "22a9d969b50ef3dca302cb9c98af28eb",
  "22f48ac27c806fced4687f2590de12ce",
  "2302a4d30251e92c74628b551b06f24b",
  "2302fc010d089617bb40713d03bf3bea",
  "2342f124bb7cd81d57a12ecff2f88401",
  "236820a055cd207e487ba6429fc3b383",
  "23a9c1794f6506bd458137db44418758",
  "23b27d2fa34055b6340e027128b9f262",
  "23bb62e108c529284fa06f4202240a4a",
  "23d8c60198703947a63f4d203f83ce22",
  "23e1d59b50d45244015afcc04d28c3a6",
  "23ea8f8c9d988f1de3fbb4439f32c10e",
  "23eeeeefe472a60eec6507570db56135",
  "23f644bde7f7033227d6e46c00eef3f1",
  "24134c6f98e1c0fc82a79f2e5361e34f",
  "241cc8e804dd18e49c0a3d119dfb1186",
  "24221337add2a6715861dc8f51c2bafc",
  "2425c35872b8bc1f515395d08b952df5",
  "244e337b8d78a07a6936eb1f2e5edb84",
  "24893189c6fdf31a4497fb360e3f2678",
  "2497dde7993d2dcfb2d0e168686f02d1",
  "249bfbc40e6ef7997d142ffa584631f2",
  "24be2005665b7dd559a1bec67376ca64",
  "24cc5e0b5abb235d5cd45fce1d5b600c",
  "24cea30c0b7e4151600ef59f2b606dfb",
  "24d70222ecda71ea7019562912685029",
  "24e30ddf84f29fdcbceaaeca694d2037",
  "24f7e540a16ada4c2822d69d0a044681",
  "2529f9ca05c30bf79887759205665ed6",
  "252a66b35a28ec0d540eef8b28af187b",
  "254ad378ac8fcc8efdf6f47d8608be1a",
  "25536058c441ed9ef5187981459bf918",
  "259af6a2dc1dea64a1a1fdcf4061ccbc",
  "25a4b8a53f789229ca635c8fc606b033",
  "25d7bf324aacb24d906b48288862f06e",
  "25e563bbdf0c560e93e014ee9c1e1083",
  "2620e854ac8e9c7bacd9f23d0f51b8a1",
  "267ca4bebd99daac966daf6a42f4054f",
  "26a5db41e1c72e62bc7879d78e26ec15",
  "26a95fa27b4993de7abf08d37dbb9b1f",
  "26ac06334702141e534c1eb862d9aa3c",
  "26acbdef5e86ca79f5967f3a92894226",
  "26b7e86363e7664798835efb1bf9e7a0",
  "26d42c3084a598aa36e5be65645eb2c8",
  "26e658adab6c4eb01dbf142647074b49",
  "2777f197b51e45b01a588ac10ce4e673",
  "277c21dfabf408c6ec22e8d10238608c",
  "278032bbf2ff0acb3fccb22353c4998a",
  "27db4e3ef083dabb68ec82e76adc8211",
  "27f1536120597d3666e771775bf1912e",
  "280163fe11989b8a8eee5a6d6f3cedaa",
  "285beeec89633cd23182fad6405b4a7c",
  "286bd145957c21ad3409853ed112e316",
  "28be97562c38ee56a74ea9dc4593f34c",
  "28f50be36d09742a2712335d87802749",
  "290bcfa0dfa518807be72ce72fa35842",
  "29177774bcda9188fd9a005fda6a50f5",
  "2917c1ae3847e074ea54c28f18095a24",
  "292ef47188530a9da119f066c80aff3b",
  "296bc25fd49d46b7dcef5fa1c83194ef",
  "2979e5726a279e637a8e31b97e05f96b",
  "2999e62838b2c2fcc37a3b79fbe9488f",
  "29d794d36b3da3f808a30a8a8e62fc23",
  "29fa377782fc67855579fc0b83965e1b",
  "2a2c2e3461236c79c87c5e4a9ca24191",
  "2a50c7bd35e2de9c64839ddc22aafb60",
  "2a6b49cf497fdcfd908dba756fc351aa",
  "2aa1854aa0e5115fedd80af841eef9c6",
  "2aa56d11779d8ab2614457f5abbc1536",
  "2abc0adf651a24c44faa633e9c3f7206",
  "2b18edf008ab327e9bf32c932a197dbf",
  "2b806f3a7bc277e007938af07f90027c",
  "2b8ee46f6bdf461f12fa8b18f608773e",
  "2ba7c53bbab9b1dcf44e42ec711b4829",
  "2bb148140dcf845573b230d4ee7150aa",
  "2bdb3bff2b7efc4b00a3abbd9eefe228",
  "2c448777d15663d7ac434f6d1256dad7",
  "2c6832f98a2026400f4a0eefcb98ee29",
  "2c81617083756cf310620821cf35389d",
  "2d0557aeb38b2da0339062f1cbce1507",
  "2d1302e6cbafd4dc32e5bdb2d1020807",
  "2d15564fa8752d71dfdcc906ab2b6c6f",
  "2d2a59b03c7e21f4c287e0ae276ae10a",
  "2d2b5ac397da741d30e032c95f29d887",
  "2d3849db331dfacc975c335c15e18855",
  "2d5e17f56dda774b2946c1b15fb43099",
  "2dbaf7ddc6ce2184f26a4ba69825862f",
  "2dbf94ec357f7cab1849547bb40bd48f",
  "2de5a35c270c364641b59e253cabd749",
  "2e047ec7725ce335014fb124c1423835",
  "2e246e802fdf6502752500ae345940eb",
  "2e3467cf7575ba9fb7d6e93d55768ed1",
  "2ec4cf3fb2e9ff4260018e4beca291a9",
  "2ec680ddde07584c90daf5bce0b152a2",
  "2f08a75309850d4f404d6f25dd19da50",
  "2f0b7a96e0a42d9367e066c73c40b4b3",
  "2f25905863c8ab70d835f35e5be8848e",
  "2f7d37df71fadbe212cbf5e475d3326d",
  "2f7e46bbb309553da6e4856b4700c822",
  "2f8d86d85be75d63ff59dbe0fb0437d1",
  "2fdf9bfee74c7c8916c0f334429ea65e",
  "2fe88ef739a9e52a21ed50bf75ecea62",
  "3064d33dac1cdcba8b25f114154c8f5f",
  "3079c14fd3eaae5c2bfc11f2adb89d96",
  "308c0a6923633ac00badb47e5ae65e9b",
  "30a1e350dfb6fce7cfc330477fb7d8de",
  "312f75a1ac7de5ed48e82fada426183f",
  "3156a3a4cc3d5a053984af3df743d52e",
  "31e163cd31c3ffcd6a0b7511285875b7",
  "31f4cb107f5673268f03f8261a124a2b",
  "31f9d5c540addf6de53cdf886322a078",
  "32199162c0867dc72f3b676d09b033bc",
  "322f9fdc067412d9c6fbf4f5ba730f1d",
  "325305a7f519b019ae28004296176798",
  "326524bdde38e8aa457ec831d4b7dd65",
  "326de77bd179c6408df81ec0943bfd16",
  "32a2d7be8b536977777688a78a3fff79",
  "32afc06b085ad79fe73ced9e2847983e",
  "32c2eff81135971c3c496fc7aa8fb590",
  "32ca66a7cd878e5eaddbc6d9bfeb62d5",
  "32d054fef356385523966f4fd2332437",
  "33094ebf190319093bad8719f7b20ac0",
  "3315c600a85cb86b9ed5ffbb85f1c443",
  "33246e538665b976c4fd2548b166e725",
  "332b47190cc5600dfbbd720b8e44297a",
  "337e8e94ebf83ea312c4fc2379fff04e",
  "33e18a7e709d800d79478bea7ddde3d6",
  "34094cb2bcb43dcad3414fbd75edffce",
  "348362659ae5cb08ae4be7dd426c6ab9",
  "348db9298289c9b5e7d9d75748d2d0aa",
  "34b2de0186c6aecf9d341fc89205b4cf",
  "34dff5ac393e751889d30529170297ac",
  "34e5d4bf59e65c9af8925b7640bb7677",
  "34f7f9fb589b81ca36618f5bb5e829c1",
  "351578b59afd8dcca84aa1b5de682489",
  "358ce82c685ae58ad994b948901e7d1c",
  "35a0270533c5e42cc2260845bc0820a8",
  "35a74487632cc3c33ce0ec4964e34856",
  "360ca1816419cc70fa44900e53910f27",
  "360ccbfacad948ab397f0cb0160bb2a1",
  "3662dc438fbd45e38257b1c9960ab7dc",
  "36be128021ebf1125415db10b6cba648",
  "36d833a70e5937c61c47782b80da253d",
  "36dae46d9dcb247e57cacca7164116c6",
  "370e401c768b157e6cde69c55ae890b6",
  "37446212733995624c3e205e6840b707",
  "374e5ff5202a05db93e021fc902c18ae",
  "375be88bf0a7da57cd3ff7272027cf74",
  "376b54976a22a4f77472f6f7b40a7a74",
  "3797cc22cdf02a88c766d8de34011925",
  "3880baa10132818669947ffb3e6f7153",
  "38926a6bf5c14f3e08ba078235001572",
  "389cc218fea173bceeadce9582ea672c",
  "38c05557f1f6f70af96295d7af47cea4",
  "38e6f6a3946e555947e68b3c5e3096f4",
  "38f6da602600f47d9481ec1e05f30a7e",
  "39286989ad228b978dfc63e6033920c8",
  "39586653b3cf4216b42c3a561783df25",
  "397d4e75bfc3a215a9960c12e90874fd",
  "3982048fa5443916b32e05e277581fc6",
  "39d726b26a474ee93251588fc3a7003e",
  "3a04e45bed17385f7dea2155824eac45",
  "3a3a87afcc9734846b438d8e2879d2ef",
  "3a9f3c3125eb3af8c9dcb209cfd8180c",
  "3ae0a5e36b06163bb1290e1060e1cc66",
  "3ae97e018225d51082a1625a6f026bc1",
  "3af782657fe87c99418e03a765616ac2",
  "3b0568b9f00a92abd28d6c83d9c80b42",
  "3b05c4e3bee6349abf74363d61be83b7",
  "3b295ff60af7bab7b50335431194f89f",
  "3b52914cd00eab17dbc4aca5bfb8b56b",
  "3b5f1cac72f0a22e38a40d0146e31e44",
  "3b7d55bff9870b7b7667a99b7e6d742d",
  "3bbe80955678fb6b712e45f3ab3058c9",
  "3c7422c0ccd93665d5ed4147f21a0cbd",
  "3c7963cc3740c6a236836108f1e24667",
  "3c9332fcd2cafb79344c3f17041566b6",
  "3cc851c2b518bd8cf99c44551966e400",
  "3d0645a61f0838ca88d0855a9d46abef",
  "3df4276776d16c57e3b07fc4b26ac942",
  "3e671ecb6520f54fb940071a4841b331",
  "3e7ec5ddae4e79d31b6408cba64bfa8e",
  "3eac45bd033822c8dd631d0ed18bbe1b",
  "3eb0af693a02af950fe4c495c9bb479e",
  "3ee8831144289d3f49cf2d94da887aa4",
  "3f25e575f3411fe632831a2ea92ba937",
  "3f44a5737d63071d23fddd453eefa2b9",
  "3f87a6ed96cb6a2c7479e3eaf1d46aee",
  "3fb6a165d124f1eae5a00213c4135f40",
  "400413394eef00ebc58713ba8714056a",
  "401bfd79913f11d3c755b8fcd2b19a06",
  "40490e43afa3dd5d6de230e9ee89a156",
  "404e4f5528e851e283c9a4169738ecaa",
  "40aceb30994b73b2fc4f5bb45696f3a1",
  "40d1d76ec23efbb5ea47f17134995811",
  "411d07c59043b878bf05905f955cabc0",
  "41336a3b3e37aca6aa3e9ffc40844a6f",
  "416e6bfadb970fe395c1ff9585a7e8ab",
  "41740c7c48e84ebfafc0b2096f6bdce9",
  "42359d2c6b3b49d0881428a87e2e6c69",
  "425b0d7668f209ca7a2d079006ab8bb2",
  "42ad98051a3790f5b23c84fa589f4e2c",
  "42ebd00cbc8caca5090db2bd5f74c631",
  "43000d29837c1976411cd62fc7b6ae53",
  "4337f23d600ea97a333b9161fd8bfc3b",
  "4381e18d2a34e70fbffb35da816b9b02",
  "439eaea7e3669313665fc4895cdc9a29",
  "440e824c5b1e8c0e66c46f7e8c780b2a",
  "4411855075a6281c5c9251c93e4f9a8f",
  "44308a067b00bad7a2d9149c3f4056b7",
  "444fc84a25d70feade78c0e5facd1ab9",
  "446d9d734c757f3e004df46cb4fff1d4",
  "44b6a2f0b3410973ce68232426ba4bc1",
  "44bf2928cec269ff241ca70a39b3facb",
  "4509907d3a84fabd8c982dae71f52925",
  "455447cfb264f77b95ecc60606a8dae2",
  "45a54147342977596ef2a9d5895c92bb",
  "45ae2956387c82e62559eaab6be4b2a8",
  "4600ae02dcbc9522dae949507a9f0b7e",
  "46077464a3da14e59ea0eb64fb741603",
  "46282cbd52aa9aed8bb6bb4262429d4d",
  "46ae427395177dfb92a002ba75d8dd60",
  "46b051cd4f7f634f34dc03ce1fd4b5f2",
  "46dbfde848c2a90a73d5e7ab14cc7456",
  "470a0d8d8bb0028f9ad42b8c77a6a192",
  "470f6bf44b1d217f773534e5bea17c9f",
  "475ccc27624bf943961839e812609320",
  "47629fe22a3eb389091c18399a51a311",
  "4773a285444946d3f43e0da5e97fac7f",
  "4817536b2eb9bb07f90b46205e644c78",
  "4867869bc0b35ed648c22146ff1b1a43",
  "486f802c5857bcfc7414fd59e4a5c927",
  "487a78f42edc9e6c91a366f7e7f9d65a",
  "48af78f2a303f9e6716581636580eae4",
  "48b4c496b45070ee1b8b3927670cf489",
  "48b70616acb8adab47c782dfd7244b98",
  "48bf70ffe62125857a7fc7b299eeb4f3",
  "49588695067c13d525e3859522cec156",
  "496c70b182a0932df8310ce862c14149",
  "498a368a0744dae0964881903ac89a45",
  "49ddaccb0c7675618682cc98434ea464",
  "4a1fc1dc3b230dd72099ab056d55e7c0",
  "4a342dcfd2b057600573acdbb1019681",
  "4a58582dbb6c2eee903beab3c914c107",
  "4a58d0f87e8cf1f3fbba3633845e3e8e",
  "4a67e0be0eb03b07a9e8f616572e8681",
  "4a72b4a0ce8088ec3ab7f4fa4c471ca1",
  "4a73422af580fc0c6bb026de934f4601",
  "4a97c693e3526e38f92fccb913b87a95",
  "4abcff6beb8c7d64646d9d72bc296ebf",
  "4af803dc9864c890f9da9d8e1a72bc4a",
  "4b0b7d1441ca85a532d1ae884151383f",
  "4b1cb5b6d59fbaac632518fcdc50f81a",
  "4b6312c5df247309cfaaa1b1007f5605",
  "4bb4ec981c12ffa1f19b75bffe2c46cb",
  "4bd12415d3f030b060632532b21db0c9",
  "4bd237090274f4570afa50b796e4ee6f",
  "4c6dfb042598513c65148b7f35ccaa76",
  "4c7a08507b1700db8a5dde8cbc56f433",
  "4ca097b7ccc2b5e5b76952a0599ea705",
  "4ca94ace1e6facd15afbbf953272a6c5",
  "4cbb2442d1a5beedca36b523b0b99d0c",
  "4cc68b43fbaf90d0be56f0ab241a5828",
  "4cc92930c431e41de80996a8fbe1dc37",
  "4d00c11efc7331eab802b76730ba38d0",
  "4d108539d0f80877700786b4b059ee0d",
  "4d142850dd193c9982d8590d336865c2",
  "4d27b30e44b089ca8976ef687f5ac366",
  "4d332606ee99019fe0b7b1f885c86ebb",
  "4d3ab8ca8f7941de8db4797019a78231",
  "4d5746e3b7ba2d87bf1cbf1ae7a9ee50",
  "4d785d45a53a7aed46d6f55fa6fed3b3",
  "4d907e88b3c379e60da5d7a19ad885cf",
  "4dccb2485011a081790e55dd5a7d2f3a",
  "4dd1fca2faa2fb605a2f5e65a482796d",
  "4e16bce5f8666eaca7ba0ac2c0cfaa4e",
  "4e39922d86a204e1c4a18e50bd805bb2",
  "4ebe158b3fad6fa5830c04a7fa15131f",
  "4efd167e074e88768b60f225b75406fa",
  "4f097f88ce4900c1fe9b3e007206daf7",
  "4f55f2909dfbd282354ed4b07a169200",
  "4f638b63cb9830ae44313290238b8585",
  "4f780a1bdb736d4623faa7715bb895b8",
  "4fa9732c8b5ab836c1c85ae7184a5567",
  "4fd0d33532ac1cfebcb372359c0b6ddb",
  "5118c51e5ea76f34d2fe672653754369",
  "514f820ae69a5550f636f387f8fe082f",
  "51639d3f20a6bf0423d822c1a857684f",
  "51742412dd0af37529e60f7f9dffb15a",
  "51795cf840df17b4dbae975cd5dc24ae",
  "5185fbd7e5ba75aa5e6d702fa971bc87",
  "51c06b2e0870d6f3497b53ffb015e17a",
  "51c335301afb92fcdcf895340c6b9491",
  "51da909e7753b75e313e24c25beda07a",
  "51dad7a4cb18d5c5fe7186cae91115fe",
  "52629c02f27f80fb79adedc1a321cf4e",
  "52ccbe129c3bb724725785a3b10d4185",
  "52d5e6f8486c65f1611737a2fdfc9300",
  "52f8542806aa4c34c6073468f5b6854d",
  "5328c89ca4b5902b88d186d1747a84b0",
  "534e8f2cea29dedf5fed34b532ca8822",
  "536aeb00748bae6b6ed123b1ff8cc3c2",
  "536c1487fe2537166c534f3037eea341",
  "5384df6db7b0f491f9c93e55c93dcd56",
  "538c3ee8c81b0a2e06814f407ac31949",
  "53956424300a760d7480ee7e9931dd68",
  "53fa99af287769be9c9afca9034c5a28",
  "5413f42ef042d080c413cf9413597ad0",
  "541966f62229171d35f863a110f4f91a",
  "542c77f048092015adead24fd5862b48",
  "54379d34f0b445ee0f7dc4f4f8a5e5c2",
  "546c045c72f58d27eb8cb5396871caff",
  "54c955cd91e3b13c373f771787bbf4d4",
  "54fd8c70936a4943658889b3df539b08",
  "555e49a032c157bbcde4c967b91441e1",
  "5580fdf7a6948e326eaa138e9239ede4",
  "561b0b667147c6617339376c8fffaa0e",
  "5630e0a253bbbee1ee3a859c5016c21f",
  "56321023f48d13826da3f220248f7876",
  "56516257c469680b609047146553fda9",
  "569c7ebaae80ae9ba6579dec8528f5bf",
  "56ceaa47e28448ed1c46399161db9032",
  "56cebc8134735a70cb1cf3de53ff66f8",
  "56e7dbcdaaab3541efd9c9aad70add8b",
  "574d29d866c23d141d6a5ffdef2cc678",
  "576d4b073c4a261a9b05bc2926c8107d",
  "578707aa3ef28004b0aef889df7ee314",
  "57cf20d636e568fe9e07697c9ea7e354",
  "580d0ebb3c04ba65240c84e172a08b60",
  "5868eaf84ec52f37dee8b2c21eb12dc7",
  "58c32d2a750a665ae91fcba1801c05be",
  "58e90543861a4a94faaf9ed4af1b6d50",
  "58f00e914ba817b063fda686fb341209",
  "5904d66f27897b42b87030f9bf6e5806",
  "5909388c031fdf02ce6250736d02558c",
  "590bfb84e592c3af3e7c4937a7c4b9c4",
  "5975dc17b47a496952f849504e044f62",
  "59b26a75788bc177d1377390cf400267",
  "59bbc2d5a60dea5defb3f867674fbc6a",
  "5a0ab35f7950f4d1c49b3fd705d984d6",
  "5a1ecb5f692c86befd6dbbd31bdcc5bd",
  "5a3f51df4feadc02e372e6b0987f114b",
  "5a7d170897faa5fd31df17ea6fdaefb3",
  "5a8375cc2b4530a24eb091edfab6f2c9",
  "5ac170900042cb7ef8bf7c38ff286ded",
  "5ae18f1f89a463896d00fb8824571480",
  "5ae3360654124ee6339bce5c8d6c6e71",
  "5aee337eb281fafbf920801bf75a3a1c",
  "5afc4503cd2c01e1ff2ff06f686a6e74",
  "5b45f40d105d955014986abde495d0b6",
  "5b661c7d9ab17b0467a7632d74b68022",
  "5bbf1ac64907b4fc6f6b4dbf6dd144af",
  "5bc2e6b93ebaf016875dbfafeffb1f11",
  "5bdc30d91ea852ccad4806cba557611e",
  "5c184be8ce146576401003628e0b0602",
  "5c39aa47294137bd14189d3450748dd8",
  "5c3a9e63d08ea81ceb06d5b96570fdc8",
  "5c44ff0d30ff4f04556a8a018868e4c4",
  "5d203d76395e3cad5c83adf2b2bd1bf5",
  "5d29c89d735a1150495dc8ceb7df7516",
  "5d70194797ec5c3d85c9aede080859dd",
  "5d80edfc5cc711874ab1c2bf607f3882",
  "5d8222c0ae26600ee2c91ef2ee6ce4f1",
  "5d89a1f8144a5ef9f7a5bccb086d086b",
  "5dd19f66c89f2e9ecdc324082d893124",
  "5e1d80e090fc4bf0bb4e81cd2e11d5d4",
  "5e27ac7ce0cc2d7157ed94c30164d175",
  "5ea8e7e264ca144a734d94433ece149c",
  "5efd38a523ba9ff6fb6375e591d7b88b",
  "5f16df7d8ecb6da337c642d6fa658173",
  "5f643359792e3fce458e9c7af21c5e1b",
  "5f75c0540eb55c377c01b7d1c4a65fd2",
  "5f90adbd1956f17aa8b4c1943dd7292d",
  "5fdb33244c613e38fbe11672f4897873",
  "6052260758737a2ac942620e5723adb6",
  "60c3e379b29f9ff477fc634b22d50ee7",
  "612772d1b52c71e6a34fc7b0a716ffe6",
  "61603bb3d9d6adc25acb70d3a2e24ca0",
  "616c6690021c873dc41bd6134c5d711e",
  "61c3cf683d62b4f2d945f55796f5174c",
  "61fd5b954990de0dedfa30e840a08520",
  "6200526a319279ccdf5aeb8e57766328",
  "624e1799331f3c34065e770df2a6da65",
  "625202db3012b6ae615651b56d43c01a",
  "6277f29f28913f8e0384e534bb88ac43",
  "6284358fa6fa3587cd7e8bddd027014b",
  "628d47c34c7e1d698d075be2d71999ba",
  "62962b591457d18d146835eebb5b5c0e",
  "62ace4793d9e2df72b648289f52e5397",
  "62c862a73a2c540c11d788b08e9fff98",
  "62c8b933cc04d4151549f1b7052e027f",
  "62d20fc793c4b3a01c97aef471fdbb32",
  "63c299c1bc8de0bbb263de349bef55c6",
  "63d1a832be34cc37b55ffe756525725f",
  "63f40069e1b5d196a9d8df43727abac7",
  "64308b517e99aa375f580498095fb57b",
  "6432df85543b34b1a3ecc7ed90397b68",
  "643d85917b297361e3e05902e18ae264",
  "645b3804b54435aadd0dc1ddf8dcf609",
  "646edef39f766455fdbec947c91a1318",
  "64a7f22ec2c4c04b82314a4946b7b7c3",
  "64b75fc8d6fce96f4d0bed7d9d6133c5",
  "64ba6cdd9098dd9a81ef4ed86d5ea101",
  "64d16f524bc25475bc08750cda69af45",
  "64d18f2763cb11d13c2eae4296517b60",
  "651ab4d4cba5877b880be3711beabb8b",
  "656eb8cdfe687358709a834612c7c2dc",
  "657e079aba2d94a2c285406b54e5293e",
  "659f97478f7597313218f77e22f35551",
  "65e92b10bd7120901b0e915faae657cb",
  "66505a112c99d211ca2fb54f8a01981e",
  "670c22d168ff238234b1b89e2c1790a7",
  "672a45c024a65cf41243b3be7899b3ae",
  "673df21f72fc379120d97168a504fb3d",
  "67439cebbb980bae7e3daac40d442b3a",
  "67840e92c5f5a2d2440036ed0afadc89",
  "67940b06aacf6e37a4627e13698117e2",
  "680ce9b9102a55aa38abd79a3582b5b4",
  "681b4689199c3b92b433c6cb06792cdc",
  "686c5ac560254e7da4d3e1e54e4cbab9",
  "689be0d152ecd286dd2e19b84f6435f5",
  "68abefc175337f222265465f02cd59df",
  "68b7031cf2f49c5610b73f0f04a4632d",
  "68d10a77cc38f401415b94e90bc69ef4",
  "68e56565a198c8e2e15075c67fddb976",
  "6942c5fb1fd332f7922d9fe217508a2f",
  "6945115d21af30c69aae168745563c05",
  "694b5ca230ed1bc0991f161cc10751dc",
  "695ea31962c27a097d3a75958ad384fd",
  "69a1570234a98a79a29a7f621d52d12b",
  "69bde904f85c317e65cc7ef53858e38f",
  "69d74cde69156488614b1617e10c81d0",
  "69f6543c0319bee20a0c96dfa1f4298b",
  "6ad3730cd3c6b65b4a0246611c7131b6",
  "6b5c5ce74085352b476148d9994809fe",
  "6bbcd8d2db39f84d6a0bbff57f65bf42",
  "6bdf531b455b1b274f6dc10efcdf2adc",
  "6bee9821be81e38b6b20f64ba4be6377",
  "6c1b3c2d4cbbe7e049299a4980f09508",
  "6c88499ea37e1d34c76d4d1d4e2bce5c",
  "6c9fb386d1390c404e37a5f41aeae86d",
  "6d2bfd16994af3e902e43d1d1e338bad",
  "6d825a67fb804bb516323d884c17d195",
  "6d8978424eccaaa377dd7e37e7f79679",
  "6d91ea6b1c5c7a153b35ecc87d9450ad",
  "6dd76099c9426fbfde6a26f52d3e7fda",
  "6df11701f3985be56bb026955aba71e7",
  "6e0919898a6e8afe740d067b92eeb437",
  "6e56761ae1e6b1515f6625d7c257e87f",
  "6e57a89e3ae2af14ab4c5da2112c7fd6",
  "6e6bca6840102e81470fa678c82592f7",
  "6e92a7546a6b53741f362aa8b1f2144b",
  "6ef6a743f2560635e031e4894babe8cd",
  "6ef87d8c6bbdfb7ee8e81f14b86d5780",
  "6ef89d92ae89810faabb2d6a043a3eff",
  "6f10752418840819d124c2560ec6f8bb",
  "6f224d49961a0ee3a2bbe0769bcd37a2",
  "6f2ca2ec95aa64f4d65cdd6b6d6c2418",
  "6f5c7b0656bf27d1420c9d5c2def3111",
  "6f852d157d5f6a0aa696945269974968",
  "6fa541721fbfe2f7916d44dc27b231bb",
  "6fd66ac9feb65b5cb3d81fe3f4301122",
  "6ff79e93633f3820e0e2d06955c9d136",
  "70d5dc981c04920f39c5938ed000d47f",
  "70e544254ca2c985a4169cea100d8198",
  "711c51fd13638a837dc6daec28eaccfc",
  "71248710ac88bceb34675d192b92cf6b",
  "71ba05b65b29714368daacdac649ec2f",
  "71f15775659e94024a9afe59a1b54e53",
  "720dd2fdde1311eb4b74c6b9181d3208",
  "7221fb9ede4f6a04e9555a3a5006a48f",
  "724b24709b3213b96a6f84ef9cb7ef37",
  "72564f2a8923177293f751d279bd1a4e",
  "728693817605dfa8d9ae79f6d9d7caba",
  "728c956d9ed862f7c7873bc3907072b4",
  "72947aab55dfd0eacc6919d6ba8f4b67",
  "72cbc040c5cf4445d486ae549dcc002d",
  "730590a277706733a77036db32dbbc7a",
  "731869e29c7ec75669c9f4e690e2f928",
  "738b7c8418b73ee737533b367e9e1966",
  "73a2a7dbff245679799a76bfcdd03af4",
  "73e72e31c2648c6693deb869febcd700",
  "73edcb38933dbce986fcbe963df59ace",
  "73f6e12bc55e8a0a68244db25f1f7734",
  "73ff48729d5c3a4ee841f0fe75a09643",
  "743de378843d426862e41ca9448f8456",
  "747c4f21ca420a8b53ddfac3260ba4e5",
  "74866c378ce250aa36cd58ec10eb5e2c",
  "74b357877a61102fd64b6b0a7b176df8",
  "74cc8ed51dd4d8b04288c2cd4c26bc67",
  "74ee34e98ab7bae72c8928b24d2b1bed",
  "750fbe7bdba9edc79c403c498733f2d9",
  "758bb30c398729835751748da6cbef6f",
  "758d49d5229b8f896a8fedc7e6a7867b",
  "7699c37310d8aeb5f66ab1c453fae077",
  "76ed020de53d13d1b9b2442deb702b4d",
  "76f32b792fd8607168567fc68efd901e",
  "76f55486de61952a8230316fa1486f2a",
  "770da57c4c508c2397e724e31c84170b",
  "77198039c7e4fb42dd4ed1ae5bd37ff5",
  "771ae9a19f60e046e0cb6ad64bca0796",
  "7745abaa8b363ee85df791efcef9e81a",
  "774e9f85dacac34eb25310b1865c8ce0",
  "77b5a15e78307f47ade8647799d89931",
  "77b97f03f03ecad681a86aed99108f6d",
  "77da95d5aa198d9ec0c5db2ceca8cb35",
  "77edc2b5b90cbf8dce4e6edf878143cf",
  "781059ce98493b1b35e6ac35f7da6e9f",
  "78183b384c9ba15eb0787b6949eb269b",
  "7843f81dc93c49f2f95016a86a761c06",
  "788f869592758fce25e780cdad72ae93",
  "7969418d92009c6e66e61fc81173ecaf",
  "79816ca43367010b34f6a25350dd7004",
  "7988e36b4dfb317dc5fdb750dc9c4e62",
  "79ce139a037254d267110705e065a700",
  "79d098527ab5317295c24c1589a16696",
  "7a319ee624d16be5a76866d6259364e0",
  "7a6c79241727681d9bd9660b7e591eea",
  "7a90a8193941561655089cd8e25233bc",
  "7aa5a44a51805a774dac87ae857bfb33",
  "7ab8f187d49ef7f3b708c71e2935f557",
  "7ada96d503d5d85ad75c291d87f69cd1",
  "7b36ae16a44eeb59aa9a49f326c6121b",
  "7b9cd032226fea3381bdd08d7db595cf",
  "7be9f12a0519b6c7d2a3e61bd905926e",
  "7bec406cb7b16eb86793340939a47b34",
  "7c2226d330ae215455ddd1bc81cd4774",
  "7c245cebca6829c7a1e3df2ddb7d8457",
  "7c8c660ded7fe5253d21c84a6a39814f",
  "7c8f846b48d0db14009dbc10b10296b1",
  "7cb5966476c2507d6e3024e23ded0618",
  "7cbc9d3dee75be2fc71b1a70d6e23d75",
  "7cc71c2779db00849308065cd07de9ad",
  "7ccb392566e0a72b7452b3a21cffa89e",
  "7cd5c441701b090cd6471a408f683755",
  "7ce137e3315e8d7ef3c69c6bbca32fd2",
  "7da38bbb44b29670c5e868257dc459f8",
  "7dc37b644a4f232743541597ebbe9da3",
  "7dd98fb9f028dbbde9b7091ebf82baa6",
  "7e27dce11e0549e0ca82d55d02120ded",
  "7e885acdfaddbd5e30b3b490fa260069",
  "7e8fc14db1e740cc6ab10485a9c81cd5",
  "7f1d2e6e40a2db77a4515392f8513839",
  "7f370ee58a1c6f5d3523b98bcd8e13b4",
  "7f5e8f949dc33a9ad069c7d1223f4561",
  "80015abb11e49027eda1493ef7d5ded1",
  "801b960e70113b0024c5757090ed78b8",
  "8040de7f6d4093952350646ddcee96d0",
  "809651c646ae3aec1f31f5935254e2a5",
  "80a8f4774639476c6f7b37551760cdd3",
  "80aebe65f2600214e10c8d9002d74cc0",
  "80b0aaef5830d4ad1e1da46e573b490b",
  "80dfaee119dc993f08541842ff3df35e",
  "8115f1a3658320aff04f555c8f127667",
  "8130ded76b427e40c6053c32220665fc",
  "8141552201e26bd49ebf83a4bcb2ea81",
  "8143179adae1ad5e01755a60a934edf2",
  "814acab02130f87d6f0eda783d6c19d3",
  "818d29e0fabfd2a020da16d7dcd3f651",
  "81d460d1b67d6512f07b2547b7605ce7",
  "820fc52f817012ff50706362b545d47c",
  "824c438dbe6e80b506c6bd474e19047f",
  "82584a4c416c7d1b07a620c8a2ee1c91",
  "825f7fba9cbd9d1d49093e83d490a2ef",
  "8283f3d1b46549b4e38e03f06b833e97",
  "828b558ae6c2e0f3509f4e676fc0d4b7",
  "82a78a2b08dc7b6ad99e7c7987624183",
  "82e05e557b6e8421cbe20da347e5cc85",
  "82eb8d69aaabf2919da1e4ea27dcbec9",
  "835a77b5052ed59d67a786121b751b51",
  "8378cb058d090cd559f585c760045f97",
  "838056a00e03049ef9aab9b59604e1fd",
  "83a46aed19ca320e950635b518921ca9",
  "83c0ed6ad15fc8b2991b2207ce1b4483",
  "83c8bedd256cf88d5e421bcf2f581694",
  "83e1c5e73d39572e779179117cf22390",
  "83f322a901c6ecf1af995ab4a80e2aa8",
  "8426f712821129116b92246de4dc275b",
  "84432eadf4ac9e5d980d465f77972267",
  "844dbd6bfb661fa298d1bd57c6f8d391",
  "848b522ad48921268fd8615606348505",
  "84b55cd81436fe68dba6cbc127b91241",
  "84b975b48a88f4619500e233e001c8fc",
  "85074148fff1f18f31e2fa805647508f",
  "85301581f1819accd2d8ac4377b22c8d",
  "85379734eabbca96144cf6eb9f575dff",
  "853b2818dc1bd0038c1445cc037e1fd4",
  "85a94ba34ee9a4e0dc5e70ae9145987e",
  "85b2784cb6657f80297feaa6d615a1ec",
  "85b6638f7dbd413ffdc28210e445104c",
  "85e6cc45f6e723b1e6acf8dbd15041b0",
  "8641d8eff3c9222aeea15267c7d055bf",
  "86813ff72cafad254cb3ac2469ce4ff8",
  "86986a5938a5ecbe2cbbf5a2ba09d7fa",
  "86d06344d54e8b28870f49046e5fac34",
  "87092fe1438623e49c64138712871394",
  "870dcdce6d956e3eefdac938c919c47d",
  "872e276ef75675fe87c6d55d56d03627",
  "87315b94a28dded6ed524257886f853e",
  "87a9a288991de21cf87e246a267392e3",
  "87ea4b43b7509a82ab8bf765c00c3acb",
  "87f8e5afbcf5ba6a309ed3102d7c87fe",
  "88060fbdf66f340b8910e6310a1eedbf",
  "8828227dde9fbfc7079a1f0c4d405595",
  "88458774464c68f44f0c0cf62192a36f",
  "885344589d486f39ca33dd91e714811d",
  "8976c8166acc61cac2fd619bfb68a3ca",
  "8983dd388077421ae3814d9a46f3559e",
  "899a2116ad19c2b54e1f8ef6edfddb1d",
  "89aa5811d45c60efb79bbb63a0771065",
  "8a160eae937aef5c40e5387935139b5a",
  "8a2783932b279c7276ee6dc85745252d",
  "8a4ffdf77a5ca2e88984f527535a7333",
  "8a508371e0bae1e5ce2c061de09650f8",
  "8a50d3961b15fb2ac3f8f901a94feceb",
  "8a604ec2e77f5a782341e5e586308c8c",
  "8b06ee3047692999ffebe5dc1aba41f2",
  "8b1d3cbbf60e75a91f00a18c688074a5",
  "8b2282a850a31f75907315382fa0603f",
  "8b2f76cd46ced6e4eb4b7329472443d9",
  "8b5d86cefaf1873602890a5ae77359de",
  "8ba28005d5ee7a2a9733416a73cd0b10",
  "8bb0958ec330a26620ab62e33cc4ed63",
  "8bc10e75ab23414befe143d49fdcdee9",
  "8bdaf0c5ed19344fa4b6992df038c9e8",
  "8bdb57b3507ba016fdbd72bc49c0d70a",
  "8be823ce284fbc0aef24a333ef7bd6a2",
  "8bec774e3876301a17a39596b16331b1",
  "8bf6093625030687d9a1a7e945592298",
  "8c06828b2f8a8dbb95cf270d64442520",
  "8c0adfcf882ed4033afd967ba81d66c0",
  "8c14a6d9ad7578600cbb5ca3083bafaf",
  "8c15e55fb919d195c960fba8e5cc2d3b",
  "8c45c40e2187c13845b439e7bf092f3a",
  "8c6ef8b182396ca3f0545da8404b3643",
  "8cb32b073fd2a7f2f28190090d0f620f",
  "8d272cbc2cfd0bdf67bd2200f88a2918",
  "8d359d004721fe763289b5d072b79e69",
  "8d5738fdcd3f1547131830076cb0329e",
  "8d5cdf3130d386048db2d25173e55a0c",
  "8d8d15298da90f48bbd249ffc4c1e04a",
  "8e1c407a2e33d1166963376d32bad14d",
  "8e34b5c8ddc1a8b99fe7876fd5c34f7a",
  "8e42f59f135f78fe0035dca50d6f9747",
  "8e744d2fbed0eb3fd8ff50d48f78e2c9",
  "8e8659369b25f2cd0e4e7d2f5114347f",
  "8eddbb8d23ac252328d4e00738d71c60",
  "8ee4a6494bf619bc18cf12419665fde9",
  "8f2388e6ecbe4851de62e044fe53e023",
  "8f377420db54ab77924ad2e7fefb7f93",
  "8f3e1dbf8caf0cbafed061536d8e0eeb",
  "8f542a9e93948143f3c68b856751bdce",
  "8fd6e1693255d3fca5fa4f44b11da279",
  "9013d9d51a2ac047e66c13fba4f0a1bf",
  "9077269a0f85263e23bd6e9372f9142f",
  "90b61f694f863138888dd8fab80260d9",
  "90bcb10f4960ae9f0136ea99a0f1a6f7",
  "90d62466f719c31b5630b7254c60f380",
  "90f48d912d18ff77329933e1123b9e70",
  "910d552624cc263d7ed9576a4dce0ae8",
  "9178ece92c3c8f04534efb701b893608",
  "9182b7592d0e7fe64844a5bb859deec6",
  "91a45e671cacac2db6b1374876950b06",
  "91ae895206aaabe449c7f824a5089e0d",
  "920414e2fdb0b876de6631791c2deaab",
  "92a308d5ad9309891309ef195a5650f8",
  "92d62740bd3e7fbf599d746735dced5d",
  "92e8d337f59623bf808c67690944dae4",
  "9314787f7c2aaa895576d03e439371b9",
  "932b5d31d517bd1c57171306ca5ed4ed",
  "93336cf9e8126d37d595ec25416fd6f9",
  "933d9f63d3b99657e4e3d03befebcc9f",
  "9360aaf55ad55d9db470afe8df0fa4fa",
  "93643a687006536cf38683df7e94b6a3",
  "93685dab02752088e0e9d20f27714ca0",
  "93888e72dce87a787fe4968b020cdc96",
  "939a6acb350ecf5a2a55de0b78de4719",
  "93abc025173e6186847a50d1b5fc2946",
  "93b9c5876e60a10d071c13fd3d8821c6",
  "93e1bcf8cf8a14d6297765575835c9fb",
  "940631ef1293b7e767fc92be51fc56ce",
  "94261d1b5225d9128a7a87bb23fe7ff0",
  "945e3f44a6a127dda884e6bb3ad92859",
  "945ed66cf1f2db8ef827dba62fa134f1",
  "94f78047e76145987db7ac1406ffaa3c",
  "9530352a311fb86ae89c37e0250dd9fe",
  "956a7203274ca7cef8f4033c576308eb",
  "956b6424d25f17d29e4e1a6580bf0941",
  "95920fc3ea97b53e06744a3090cd8829",
  "9604468cb6c1fc43af53fed6f189c168",
  "96bdd2e9809820c01ef923abcbe02536",
  "96c00ac39e32f1095229117cd80e26d6",
  "96fe02e6c9e98cc9daa7823e356fbe73",
  "97778fbe8ba37237c21da8060de8daa8",
  "978616fae53acbf210f6c41ff9e900b6",
  "9797d7e0cf0caebea8edf017456ad997",
  "98465771a7f58537b3ee7028da6e4018",
  "984ca86f3187a82d1279730756930261",
  "98ce9fb2bffc1c817888b54e26281ddb",
  "98d56af2602afedd6a0beba0fc8e5d4a",
  "98e4325724f2c69a223c7f6898abacb7",
  "98fc316161393e4fe01febbf2bce197c",
  "9902a42e6304c9c6416f1ddbef1c72a7",
  "9914e2adc0de9f842e7f3361fbcf20d0",
  "992449642698316b2b900d8c839dc6d9",
  "9957dd4743070c2144781a3208a6713b",
  "996a8252cd870ffb0c006f42d4d2ba07",
  "99b77e12b51312ef6cb32defa3f02ae2",
  "99b9bb5501f390870acd421815fcebec",
  "99d8b1dce0cf4773e974dc33672d858a",
  "9a31b54b57023ec30bef8ce81293cd90",
  "9a3d73b3a4db8602fa10f16d168365ac",
  "9a6ddbe4faa62ae4ca9d9c9a9020b54a",
  "9ad3a01e0f04115f2a4f425ec613fa23",
  "9b09dfbdd015a7b205acd4c414aa7344",
  "9b18e382f9100e7144c4d13b26e9f33f",
  "9b55ec4f5f99b910c4312b8fc7686255",
  "9b86acb902cffeee95b38f71ee982b03",
  "9bc681915bde0c0c494007d38759a5b8",
  "9bd5745f77660384f4a9cafe1a84fd81",
  "9c04ec3d46fd2fe7b3806e7a83f02b3e",
  "9c06dd2b37a04e471030381b6597cca9",
  "9c084ffd8dbe9de1368f05c58856395d",
  "9c10054459436d8fee89ddeb97420e97",
  "9c3c127f242a45fc6416a892f72653c4",
  "9c458e49c6aa29f56620a549d69b866b",
  "9c7fd176060478c2887f7a216860aa45",
  "9c9cb9768d6fd51807cd5d3b3cf0b7b1",
  "9cc1a2ac6d9be1120bd46e57bdbb473b",
  "9d20be0f57a70213a5ccd1d24990444f",
  "9d3fccdd5229187290bcbcb0b1c154af",
  "9d7dfe98e72e2b4c745ff705b1389554",
  "9db9cd08cd490c286030e368bfabaa42",
  "9de6ba4329c6fdf27a89ca4b12c54b83",
  "9e46a26ffaa813404be5818795608dbe",
  "9e48a0ef8ab6f8fb1e178af2f409e185",
  "9e9ec0d66220241e65668146db981641",
  "9ea46cd148ae43f6572302ab0ac76ef0",
  "9ee43f8577561dad398c2b02acf4bbc1",
  "9f076f95cec5f2d4a517c8833c66c235",
  "9f096e366759caba149448f0102f473f",
  "9f09c990043b3ae3548143fc87463967",
  "9f58edec020466a07500bb0fba18db43",
  "9f61630a0d5c4e3cfd35606772a5197b",
  "9f89a78cbaa4c0e7e08b8e6ebe07ddc1",
  "9fc0b101edd35975bb00fc6b607f9175",
  "9ff9ad9241f5520dd942cd37a2470f98",
  "a0400912f887f36354b369b2c80f1d77",
  "a0d401d3abd189861986bc2ded01f480",
  "a0d5a4a7704160e68f2cdba0c4894748",
  "a10b09b1e290250f1c2dd2e6ee2ec0e8",
  "a125d3abb066b06e18c36955938b680e",
  "a12be4c8cee445480cdae62759958e45",
  "a12cb4376458f969d1e69ce4f2ef4eee",
  "a203bb0e50de965720e24465092287ac",
  "a204a16e740e3b8c313772fefa1be083",
  "a2140a2c5d29451880fd25f837dba624",
  "a2353be52a325ab838a913b64da04c12",
  "a24e5c533c183fad37c07314026b3898",
  "a24f4db24f49a4be757e5327e13cbf77",
  "a28903c4932e40194eb21dcf27534a9a",
  "a2bd8d77c69d79e0d11900d049f16a26",
  "a2d5ed87a140335a487125b3e2911ee8",
  "a324ec91f5ab524155bd90f958173e66",
  "a36a468582d2526619a743eb9c94a8b2",
  "a39727fb02b2ab26d9859407d508f7df",
  "a3e71e4f89d6dcb053f9bc820380d247",
  "a3ee65c5c7649a45fd09e73657179f92",
  "a4297d1ee7ff03a9820f140d50c3911b",
  "a43b3f2ab3239e05d85ae29f1b545631",
  "a45fb8e6ded4e6215cd0c1954032014e",
  "a47901aa8201a39042b238b0b8cfd971",
  "a47aea4f44b1cf61b3665ef7b08ebd2b",
  "a4bce68ca0d54334e13aac23a634574d",
  "a4e2d7252710b9c5297deaaa2fb9164b",
  "a50abea1826b626147973c80201dd8ce",
  "a50f8daf7535d33e1121f6ba946af3a0",
  "a5273e74faf73befc4d2167d76402e33",
  "a545359c99f85e8b0857d95a6a025b83",
  "a5757b2c4eb2c5f0e21e49ec6f2fddc8",
  "a581967eba5c18c3d92c304254054911",
  "a5e7b0abdb4e70f03bdc25242b78549d",
  "a61286015d29d57ce361ca1417291fc3",
  "a623fdb393edff0283e294ab5a23522c",
  "a67a5acfaa4866dc0cd82dee9298390f",
  "a6a73c65e7fe3ac3e76a9f400b256f5e",
  "a6b97bfbf1fcfb7893d37dcbeef88a50",
  "a6dd5dabd35e3a32d45a10246701d9c7",
  "a7074dadd63f6a8bf9d2966c1375d18a",
  "a70bdb869e51180bd15acddbe5395b1c",
  "a70e79100b5e37e24de54c6bf4e0ac1a",
  "a720115e40f8109b3275fb2c8b98f2ce",
  "a7a6256c91d6ddc8d370921c0dd358d8",
  "a7bededa5a22e7887ca388d1ccecfc7c",
  "a7f266e99449f7b09af3f9b8236fe8a4",
  "a820806efdee4f9006b330f7dfe1e3c4",
  "a852b5f96f4c4d03233a9d77b919f618",
  "a85ac68493592fdb714ea13a2da87a8a",
  "a899cba0e323af49591798ae319e21bd",
  "a8c05a0d69a80193c995c71c848fa603",
  "a8c73eb9220ee3c470cad81ef2393b04",
  "a94ca4e7935e6a678482841a29219e09",
  "a960179fd63b3e8ac9523c0673620928",
  "a99fa01459566af6374e7801c30c884d",
  "a9b45877f4ab533d0afe052ba53164af",
  "a9d0971360331115ac3c37e32721f14b",
  "aa122b3317019d398da6266a6a1fd29d",
  "aa31ac56745dc9592ac0189c9ef4ab4e",
  "aa52fd84a273f349a05b2f2ab2b1d66f",
  "aa578867b0421db5f785a72991d41056",
  "aa60de15e2457d84612be22f4e49ddb7",
  "aa6c25b69378bc24691b9dd00dbb7113",
  "aa97273f561c39ec74269ac84ddd160c",
  "ab4cc2a5e85da6cfce2cd37bbfd17894",
  "ab5466830b677c523dd2b9b5088d2944",
  "ab8e8b6e7c0b381cb100a38a16e571e5",
  "ab9ac90ee0713f842c7d39f32b4da666",
  "abb14c7c0e5f926c4ca57a3b7f7c5dd8",
  "abd068ab14ea8d54bbdd9625c4c9913c",
  "ac170badcfe10dfca0b1e4fa1ee5548f",
  "ac5ad363894fac59e141b2fe731d832d",
  "ac961bf7aa29b913d68a38e24793e46b",
  "aca580f9811fb0ec8caad23c4ac7edcc",
  "acf76a7fe8bd5d570673b6c74a8b5741",
  "ad8418c8677ae6a274f08b11e13fd289",
  "ad8776542de159136485b9fc5c46d61d",
  "adabd058da019da6a210c22eb2f22965",
  "add3fa07fce0441fd05085261dc3feed",
  "ae07c259b1668cbaad18da22a0df5208",
  "ae433ad95288aff5940130b572928af7",
  "ae8df90a60f077210700ca65aa60fd22",
  "ae996e3fef6095580e396ca964ab4cf8",
  "aef596d4e0819f8a018278cb6ad92b86",
  "aef69b4240aeeda0fde012ae2453f857",
  "af053330172b7a08082bdda65bed893d",
  "af908f2e7d1170fd8dcf63aa4c03dd80",
  "afa923d32d1989c5e4eeeea4cb43546b",
  "afb70d7e5cfb7523de7e05d26ff5b2d2",
  "b0242abbf44705b579b7e2f6cf2e2a41",
  "b04bed5342ebf44e3b7558a9682066a9",
  "b069b4040ba4815c9d4b038db36ae98b",
  "b09e6a26976b86655695d4e1b6ad81bb",
  "b0ad014be98644eadb82438da0512675",
  "b0b4f1bfb61090ce244706e029f17bc9",
  "b0bcd2892133761c6d1ea8a2c4bf793f",
  "b1210829e673fddcbb435eb3365599c6",
  "b128913814202f1d0a1ac1bbe9b07d1c",
  "b19abaaf25234e3118ca5fa094359703",
  "b1b736ce7bcc2e52798d9fb893c58f7b",
  "b1b7e8063254e98b5c7072ab2ccd3ffd",
  "b1fc8656a7f3a28917c6a3d7cfcba859",
  "b22b0bddc5f3935258360cf6cbc27495",
  "b257a69b5bf2399aa43469f11d23dbaa",
  "b25a9855f3c79179288b7fafeb101185",
  "b2bc2d8618dba132c2cc96a7d9a8b5a7",
  "b2c1a20ae4f2cd990d074c70464c47fd",
  "b2ce4aec5ee5af4f158366096da08854",
  "b2e2af7dd3cb122daa5fdd9b941a40ec",
  "b3292be7fd58fd642e0c3f42186bfc3e",
  "b33d0d1c0925b7402335d0ab0d63f6cb",
  "b36d9bd7ade8043c8f14efedecff41c2",
  "b3beb3acec1936ccbce4fbaa9469c322",
  "b3c9d8b2f5eb79b27066191629f0307d",
  "b3f872d9c5832917b209d4d0c9c0959c",
  "b3f8e62d2bcd4d8ee620cfb3f2c9b5be",
  "b419f708365bcac0cc14ad80ca4254af",
  "b426403edd1bf8491624842761232cd0",
  "b427295ef93442c68de119eea95e2df3",
  "b45832f485bde25a6db5dacede217908",
  "b45ea3f107b3d88d3cdbf309aa2eac5d",
  "b4617bac29161ec289da43f109742020",
  "b479eb18f3dd809acf43ae3477a5dd73",
  "b49c7fcc7f05ebe55fdbe6f273c64318",
  "b518ffff09c65c11bc30adea2a6ba327",
  "b5330efdb3e7c79b843814393edcf726",
  "b56a0a66cb6574487f5aa602954adc3a",
  "b586eb725adeb88938992153dd88bb9e",
  "b5ad4345cd47f14d530c00918bb16c1b",
  "b5b3b8a7929809b20a9e57a8e158951f",
  "b5be69992e1025e1f9027359c93a1a03",
  "b65e8ad1d7fb87e114038af3a09db217",
  "b6c1e4738a1f0bdcb7f8498a53852094",
  "b6d46510c2bf054533e13313e0fc08b5",
  "b6fff208418d9b5be314b7a17acfba43",
  "b70b4e93094f61043cb9128a90c44616",
  "b712cfe0c5cc2233e45f67dc1d4163ab",
  "b7134119e8329d3104de23374199e811",
  "b71367e2c0df0bda019b0a7413112969",
  "b721f00889247fae4d84995c29a9537b",
  "b72812f4baf5beb7aa7e43a8ef308ce0",
  "b7574e756b9cc96078cb22793274b396",
  "b7b9aeb1c668099980ef5d773a8beda0",
  "b7fbb3102a954b2ccffccbb709f85c2a",
  "b83d51d92fd3f204a78ec0cdff41deae",
  "b84b6803094952fd7fd50e6effb9349d",
  "b862b9237b04063d125f06044a817b41",
  "b8b568772aeb49d98f5d2c214d5e4c0c",
  "b8e20f192238ba6ff45b9e36ab585feb",
  "b94b81fbc84624a0fe48ea83d0af350e",
  "b95a3a49d2160f02248009a6aacfb7c2",
  "b96e6da16bfd471ca3f61fa6aa472f09",
  "b9ad7ede4343770edb290ed99a307c9f",
  "b9babfb58f3d5867a2e10856b96d86e9",
  "b9d82d47ecc777c4b0286294e8a854cb",
  "ba2066b44d042b7ce7138ed38f88c2b9",
  "ba394f93b1fe05282aff06ab2f649703",
  "ba44360565434a39fafa0569ffa1f161",
  "ba45062ba5e5d41e7c391ba7c1a54df8",
  "bacbf15938b7fe36c9ccb2d965b3ad15",
  "bb250b167f57f9b44e6bf7a2737b1660",
  "bb4dbbbd213e8cc3bfd6f0abc9c77221",
  "bb60ff93a4220b5229c21216fb1b3d82",
  "bb627862125d0c74c45260439b0af3fe",
  "bbbb578d2e9dee4c2b95fd76a315da29",
  "bbf79be2803a93016f8688c16919540e",
  "bc028c8b3962025165925d74327c5cd4",
  "bc13d8f1bb96d96a84df0f6e173b9f1d",
  "bc308e4e5453e79c00b3b9a51edc601c",
  "bc4a862e6c46e1125aff1dcfc89767c8",
  "bc8e2f0aafb38f3baecb701ada6f2c23",
  "bca4eaee1bdb46af9fb9d8bbfb13ef87",
  "bcb27f97dcf392d277a606a9ca4035d8",
  "bd2a4b12b26381bea5eb7ececb2af613",
  "bd38d6f6f6f3f562b97d6b6e98b68bc1",
  "bd39642534b04f8c78ee3749df60743e",
  "bd8504a29e9136a7b3dc46806cfa282f",
  "bda564b72dd5a914c38926d18193f66f",
  "be2778840b90ba536274b640fd899b8a",
  "be39ef808db9e2b23a9fabaab36fe297",
  "be3e35200b983f800ba8231ae38972f7",
  "be6d4b384e82aa60d030d0c96b37022a",
  "beef0af04a8902c4d74b9ff693abb266",
  "bef01a6889dce632967d1193323328a5",
  "bef5f7048e453478168b69fc59a2c9ca",
  "bf1ef719ec73298fac864834c245b13b",
  "bf21b4e4511e7f62427a92475693c794",
  "bf65ca1a5a23293dbac52b172fcf0941",
  "bf97cccc532501b4fd18b3ec4dff821d",
  "bffa41d8c2f82dd60b14c3f6086c5cf3",
  "c083f6bc0e8ce6169c55bf2f49cf5058",
  "c09a0a3d109e45349448c435402851f3",
  "c09f4b83942d6b356cf61c00e11d739c",
  "c0dd0e3ab4bcfabb3387e846eddff1ea",
  "c0ede95b19d8416dda19892ad69f3f84",
  "c13aae06d3a3dc40b3deb4d145c29924",
  "c15011b7b48bc3b900ae228295d0180a",
  "c1529c61cf733124a39084c7d11f1e32",
  "c189a3c705105ba20cd7ca4b87273846",
  "c1a27545c2a44227e7f4ddcc7de66a8b",
  "c1f2bac53986219e0d460774797d8884",
  "c21f902e462715555fe570075ca7437a",
  "c244c976b0c2e4b19844e0d8704ffe15",
  "c24e232035dc28c3caa2adfca60aaf50",
  "c2549f7159e82c52fac83eb65010ef99",
  "c25f7935aeed84eb8ac076e99bc27119",
  "c283a1ac002b272cb4e6a9b003b8afd7",
  "c2af99b2463e7e177b80b94ad25e60e8",
  "c2f35411c89f641cfd57982a7b9ebab7",
  "c2fbcbe4ba0b8672f70e97340a57ef83",
  "c2fdea38e5cc9b9737e8cca6a2f82c09",
  "c3808cb6287bf01c2c1f888028431bf2",
  "c3ccf251e1b88e73cae8f52cf7f6ab44",
  "c3dcc7a146c319d657539cfa68259d1a",
  "c409961b18f81394c5d6b88a3698a666",
  "c412e79f31a08257f227624cc5f3a1f7",
  "c46b32b13c657d9b60a146d672b8204b",
  "c46c8c3a8694c72b2e8d1b388467f5c9",
  "c4765380cdc6a78d62e4f1571f7d172a",
  "c4a1f2cb705959aff5b767ca0d93d109",
  "c4ccf60343f983a4a5a38df6232f15a1",
  "c504077ef6b725497b7157eb8767a66d",
  "c52640f9edd92bcd1edfbabc20422d1d",
  "c52bb3c14a49d5a3daec0bcd830b8aba",
  "c59034157712c5620f25c8ff69f912bc",
  "c69576b14fb4e606e67a4c1444213971",
  "c6b227badda89b199a53f066debe8cc3",
  "c6d47c784a4812656641406102c6ee1b",
  "c70e177a6b658349dae60dd16cf4c6d0",
  "c72a45a2a119887f933a1b2c968f54bb",
  "c76f6ed3b13ef77151edf11790d16cc7",
  "c783faf31a79faa87ba30e383ef16981",
  "c7b06fd2cb130f982fa2f3a6400f8098",
  "c7cd78202c65526a3847328d266f7ae8",
  "c8265880843a25b306f247561f6646e7",
  "c83d93824f34c5d3196d225574d2b669",
  "c87fdad36119b6ab5b08c6aeed86851e",
  "c8a88f3f02ccec70c9453095d012052e",
  "c8b2f2baf98338c70a40b6db144b27b2",
  "c8bffdbc9891b606b3b4184f07d47fdf",
  "c8c1f1c572f58258693bcfd422a9e137",
  "c8c425743badbf20fb03a0623165a8c0",
  "c90862ad33cf3363a7a185bed00d3b42",
  "c97cc5d8f8734110ed46da096087e594",
  "c9bded56f5f928bfa650bbe68537d8da",
  "c9f64ad2ecd9ba5719e9b02f6f633dcf",
  "ca0dccc82497def141abc5e3a21cb224",
  "ca1efa04b5232133c61089a79a9dce5c",
  "ca4846e569a4433bb59fd94931c2fb10",
  "ca78a8798bfa5b1a45211fe1e3a5dbdb",
  "cb0aecbda434c35a5a54e23d4d9f3b5a",
  "cb4e9234be5fa3bbb47a0f78e3d2b8be",
  "cb5725ea8989e59a41dfccc730b3bb15",
  "cb857cc9066666db5c84ee66451b6067",
  "cbdf8f7d80109ac3543ed727e043c6aa",
  "cbf45810ae968cebcbf7c5b601f72f46",
  "cc373f5b91ce4484c314c65fa834607e",
  "cc5c370c2ed063c8ffec2ac073f93163",
  "cc934d6c41e8b5f0ad56cf6a08f4d586",
  "cc9ebc03c4d76c02d47f04032e1c6cc0",
  "cceb052cce1a4266d1c9ae1079ddfe70",
  "ccef55ee29906973a20b1b442ee550f0",
  "ccf0b2e0d6317733e7dd4cb32b98a287",
  "cd091f311ecfa2b61a9be20de7d791a0",
  "cd1627e521cc914528b57d9e4b89c5a2",
  "cd2bc1b4c2b24f76486e16b67b3e0657",
  "cd4e25d1ea5ce2d687243ed586181285",
  "cd6f99eb4db8f037a5516954258114d1",
  "cdcb8f446251fc8c6c264ef1813a133e",
  "ce04d3cfae8b80c78867b8c2e4856df6",
  "ce17e5ee03a934d083710be254efe093",
  "ce1e22aa10b557991b3c5a669ba76d65",
  "ce35c3d813f4578cbf95faa039e6d813",
  "ce3ef2ba28199f94e79df0f8c3d74da8",
  "ce69197dd86bf07cdbb94aed5fe919e1",
  "ced4ca9d343771587931b861c9f3d412",
  "ceedc9e789b8b68204ea38436e3cebfd",
  "cf07fae817a97c48c8021b8b393fdcbd",
  "cf6a4b0bd170a5516e1838ccd936a66c",
  "cf6e0376002a577148b67174ba432236",
  "cf898a1dbd7f14190237256396f8b8b4",
  "cf9cf377a182b7fdf36ae729461a987c",
  "cfedd163f4f122abef90910e50ea0124",
  "d00642604df516b5b11bea1b9b984c17",
  "d017c6180f221917c73802e1b5b69f34",
  "d03d1444e7c9a43d7a7db71a402fd1af",
  "d097084cf711ae0955d383ac8f4b3a40",
  "d0fe3358e5e49b44aae37bf466cf20a2",
  "d0ff233b78f992b540ba59c307f60da3",
  "d13aae93e6a25b6f2234a01bc1638095",
  "d16a0e3f77688a022cb98246cf5948e9",
  "d1a8b00c6e26c1f4e4f3441f045b93df",
  "d1b918f8ee11ea45f0f93d0a0e7242cd",
  "d1dceb5015ef2a11c622fa517f266f56",
  "d1e0231b6896187a728f7647f0a3101a",
  "d214ab19ab5300db61b7b44b8df53c37",
  "d2257f96be40dab39d4e67ee1b4dc104",
  "d24c9184d7c92ec52bd23512347b0e1f",
  "d256b30c797ee000267d1bd7f06c406e",
  "d26613c01e72465a737aee57b3868512",
  "d271750a26fc21f8676403032d04571f",
  "d27a8485c7b29376e970dea873d19421",
  "d27ae8099fb6652391ce8e8942ee6a32",
  "d2b5c564d357f2e5dac5e5770f41d197",
  "d2d8aafebc4442f0c3f6ad3ec3430f8a",
  "d30c35413850a322c218efc2b0b54666",
  "d39007b7b165431fc38417306bb5001b",
  "d3ac52ea0e2919ea4ca2ca1cf6cd6039",
  "d3e2ea70f97e700feedae2cb0cfabcaa",
  "d3f4998ddf0b15b3926244e121e2d52d",
  "d43c87ba6ce06d37358e295efa028c3f",
  "d44b02e7fc09d177e966c97bfc544f6f",
  "d466928ed63486dc12a6314100d0b99e",
  "d481f223c21262b4658767205cbb3f31",
  "d489e4bfac60a973eea67cefb9761c5c",
  "d4d4a1668ac3d8d66a25fed9b8792a35",
  "d566fe9dc6f1c31f8e6c3f683f5625f3",
  "d58e1b0dc1c51d2154e97ebd05f97363",
  "d5a070871d8a60bf8b3f7fbcd0cf4f00",
  "d5b6637fbc3aa721332cd8fd580f86c7",
  "d5c49163787d1cd06e925f5f062d5156",
  "d5f490a10750e6a7dfdab6c4fc689e0e",
  "d5f7bdb105bacdd0e636318eff526150",
  "d62988cd9784aee31c6d1e563f81c6b3",
  "d6604239683ea2a1e54dd50156730a38",
  "d67f77a995f4d6986137e57eae1c79e9",
  "d68f63d06d396c2b942232293ab95b7c",
  "d6e9065adfb5c545272255cd8146db4b",
  "d6eb61b6b69e50db97551324fa4d41ed",
  "d6ede7d3c6e31f528588da9c66f9e976",
  "d7d6710530431c2b629bb090bb72a75e",
  "d7e9269ef8b9c903fecf8284160c5cde",
  "d806288c14244c3ccbb67bc0d2d8d134",
  "d80a32b91df8fd04dacda295a6b3c6ba",
  "d83dc7f9d5621d36748b8598e00f3ce9",
  "d84b581c1ca9297f33f9751c52dcae30",
  "d886e7b9011dadfba94d471559223b65",
  "d8da4c10b632262ed74e3a4db8f7e3d0",
  "d938d6495b17ebac1db3a24d7c5ac4d7",
  "da35836691462c7dcf51f15058e3a8dc",
  "da6937cec8920b05498ff7eccfd0f9a1",
  "da859f47b6536c0d20197f444e8d7d9b",
  "dab83bca7328d2df210df154a6d6a4cc",
  "daef36996bc10c048b8423f21204896b",
  "db12dc4a92c248e05928d49d31b4a8f3",
  "db2c2168767cef7f3fe543dc1af6b8b0",
  "db3b3d32578411ce8fefb2ffd320cdea",
  "db406adfc225284cf410c4b9f883c976",
  "dbb4e6423e81950cf598a734db0a0583",
  "dbc4c6bebc4be3645d9edfc34fe99b0a",
  "dbf5a229da30c2e207508696c252cb84",
  "dcda235e69e7faaa8aef7086a4204cce",
  "dd022e41b29394f2f673b68f07d727ba",
  "dd3e83eaf8474cda81b287a448087163",
  "dd9ce64fd2aa8af18f8fb69aeed50205",
  "dd9f71d29084b6c8ad22ddd264c6bb9b",
  "de3b1aa9cc0b327be93c102e52ed8e43",
  "de42563d72d639d3b32e9ba9f330d85e",
  "deb431774ff17309cb2749f36425cec3",
  "ded16e6af554cae9e572b7bbb662b2ad",
  "deed736c66d9f15a6b836539f96ac4c8",
  "df1a041f6a639be273e8c0e541b840c6",
  "df4a427ad16ce38ba2a7506aa39e0b09",
  "df72dc8e29e49184c30f8423c3035610",
  "df8143484a0b4c2bac21e67c6dd28620",
  "df8a91683ab20abbe95b6bd259513996",
  "dfb112fd211fe2a92927cda0227b633a",
  "dfb6944da1c89f00c3dd31af78942239",
  "dfc56cfae6842b2105513567be50443f",
  "dfc881913d0a7775cad0f8a3f77557ed",
  "e00a77f8694bfc955916092875251696",
  "e07d7b004433f407f34952044c7bdc3d",
  "e0b08056e5d8c7b13be9691cdd50460d",
  "e0b7fc1886a17fc8d9d7d7b86574c6ba",
  "e0f2a275651b1a7b467c89bf56ec0068",
  "e168347a539c3fe03ae8f622bc6bfed7",
  "e16f62c52443d82456aa70ec5f0edb2c",
  "e17ec46b131509ebb8214509e9526f82",
  "e1bd807fe208f86c024e995606f445a9",
  "e1d48d556628a8632b50988f212613dd",
  "e1e54b6c4739b7266d4d28ce73570b46",
  "e214467f4f5479c391908914a80eb0b1",
  "e25a40a6e4d9173fced22e580dacbb47",
  "e2ab66e3f3f8d8b489f6ccab9fcbb0e4",
  "e2b1a9d755bf2c89fe9dcae2846702ed",
  "e2d191786cdfb52973091c4d77a8fc10",
  "e318710ea20d4380660746420fa14e64",
  "e322c40185b606448d08d9496b271db4",
  "e36be2913825b33bc164ee8f6dc41c1b",
  "e3c211cb84ac367c0b6d095977b5085a",
  "e3d79f4481c1896b06a618263dc785cf",
  "e407e125e18cdb546a50fea0a731bf9a",
  "e43ce1e297def9f42bb987ec4db3289f",
  "e4f9555b7f205c34f987892aed443ed9",
  "e5040f0f7a607f5ebf0571a504018cec",
  "e5779836537ea023beb7d94d5a0724bc",
  "e5904cadc24c90f596a386a2565f8de0",
  "e5af1679939881316be0f9ad9fc34284",
  "e5d6a1c6cf6fdf28b6593e976302df37",
  "e5da33c94990d70035b41f4fc1e6ae73",
  "e5fba608f46502a28e74a830320e5db8",
  "e6371cd07048a2f9edbd814daf1a7f72",
  "e68d544f26494aa8d1bb1e9b6cd098b9",
  "e6b6871bbddeb376148d631d6fa408fa",
  "e73ec7ec8b9997614a1dc78262ff7545",
  "e742a5773cdd731f8e84088ad0d0f755",
  "e742e4b0da5226677ced92300a3c5f92",
  "e755a583c1f2e61d97007c047548845b",
  "e7609f30f8bf47a4e1196fef18ebc4a7",
  "e79761623e91d0551c6bb951b55bc37d",
  "e7a83440d5ad842381a6aa9cb2ef00ad",
  "e7ad86fadc932eeac2097b513f675aee",
  "e7c4c4f750b762b98a324b292952ace7",
  "e7c5927d0d6cd371bd3864412f0b8152",
  "e7f7a949333be1e2763e803e76f3a79e",
  "e81543ccfbdcb5648c77048a0cbc6c20",
  "e8236d76d41047f87c1cbee7e4995ddd",
  "e83c0a23c746b5a90b79a9c6a5176cd9",
  "e8473b4ffafb29af1ae9146c3eeae826",
  "e8e3177c882f8e1c531ff327f4fc4649",
  "e8e4de7874403e4ffc5695d89ef8fc19",
  "e905551e9c9d6c85dcef7d43559d67cb",
  "e91db5f1d0fac9c523563ce6aa716694",
  "e91eb324dee93c5fb95c9f3b4e43ef19",
  "e936144dbcd7cbbe8e2d42d8252c5c84",
  "e94520c0002a242e89cbe0941e6edab4",
  "e9c66c21c13662537fbccaea4a279740",
  "e9e5198f45bf49e6e39bd2f7516e2335",
  "ea47a38c8b65f44d3f1149be3fa60653",
  "ea566b2a4775547d4d7d65713c823999",
  "ea681ad459249a41788f7c54dc44927d",
  "eaacfb504fe75f3203bd9a6fb6aa5898",
  "eab6b0190de4b2849038e082ee8b33e1",
  "eb0efc04b38b0daf9c2c2e0c6e6a7a64",
  "eb2680f4d30e36fa8de36b1d608c8df9",
  "eb3464a41ee4658f205adcaa0262883c",
  "eb7a9eeb2d22b4e6a8bda386773dba44",
  "eb9421ac0b7b0115484890c951d9cee8",
  "ebbe33bdfa39fed6a7e399bf4a3487c0",
  "ebc987ec3394cf7f0679546d49e9da70",
  "ebd493909f85df770f9e56beb17a7e12",
  "ebdf898a2d2241b1aebb0260ed7ddf97",
  "ebf2ce6a39e59de875ccd466860415f7",
  "ec0485a6d91e7d6edd465fbf6d5fcd69",
  "ec77354132552af214a3ffd94b5cd016",
  "eccce2bdb7b9d6719c420f98728fca90",
  "ece71125f2d22dc80967ce3be83c9dee",
  "ecee92856b3e0c1676505b27e20dc18f",
  "ed6d19c52abe2a4ee9ed598e1c9bd4b1",
  "ee05912930ff559c88ce04335404afc4",
  "ee3596170649ec50e8418a87f7d9c650",
  "ee55bf0db0dc7befb0f5bebfa07c9252",
  "eeac3b9566f79e4f10b818f53d8f5b29",
  "eec11a35b61ff0fde4830e2d21a2f2a4",
  "eee2671b0510b3abd75d3ef8bf56f157",
  "ef3ba61cb32901bf1a942a92d2db9e7f",
  "ef91e01e27f8ff67d6a720d0c545f51c",
  "efa69d2aa6469e2a0865ab3195e243c1",
  "f02705fd24500eba6bb49ab867405fd8",
  "f08dcf82e044d6f05125917619f3d101",
  "f1527fa04fcfc3b66bb0fcf8602cd819",
  "f1806018c8838067f79674fb115d1e52",
  "f1a6e61284aa8530234f0567ba4bd17c",
  "f1d13cd7dde853919ad124bb6c45bdc0",
  "f1db7ff01f92bb71b77c8363af73b67a",
  "f2011fddb8057dc684e60f279353bf0f",
  "f22a67fcb52be5b9885e9a32b511eebf",
  "f25871ecb7fb9d0924f9d72f27123c9f",
  "f273d725f427c7038b292ff86421fd80",
  "f27b370d658c21b66f2f5223574cc31d",
  "f27b389d02b7637eeeaa25361f59d164",
  "f3369121ae9122afb5fbc3f1ccdc2641",
  "f33bd261c852e5eed48aaa54b89a7fbd",
  "f365275c407fe023bcc9ba0c5f5672ee",
  "f382f39c39749a74f5e4f697d4572341",
  "f3c2de4e72d4594e4f4ea48340c73104",
  "f3f39d66dd60fa9cedcc1af4c49374b8",
  "f439fd342877ab74decc5f1a38005412",
  "f43cf94e2dfe21ef018e31256b5a95b9",
  "f47de8214bb8dfe3a9c2a3f75b8e5aef",
  "f4a17711bf96452c98c7808217fda1db",
  "f4ca035bce2e03941c6aa7449b6af9b1",
  "f4e0e90539a3a5cdfc94c83f6e1c333f",
  "f4e675f5260b6902370c7191242d2da6",
  "f531a8eacb1773e28b2138148a2a905f",
  "f539a95f92cdecd44f648252b180596a",
  "f5441a72e626dc35b99b4909ea280401",
  "f555642cca643eb8f030ad6d52f6cab3",
  "f55885526592b710051884d6692bcb04",
  "f574a6252b2cb887fc16eec67dfac4dc",
  "f604180bb212cf7466956cd03e572592",
  "f66e858edb5f747e72988d9cbd8b264a",
  "f6ccb534bc99fb885271098c511cb0bd",
  "f7e810e58fc0e7bf534cd5e182c41850",
  "f826a88f77dba5c5499d3b1e36a79c73",
  "f830f29269db048743b69355bea9106e",
  "f83d1f1ec089d7c0dfd549edf78a5243",
  "f841f7f501a585b11aac4808b09541f2",
  "f898f1abed3dead13abc70fb3f038c7d",
  "f95aac94313f7e5a323dc81e70803170",
  "f984ca39e83dee3ebceafcdd3fbbc380",
  "f9aeaaa53c222b0cf73fd886670b257e",
  "f9c4ab482af585db1a74780ff3441121",
  "f9db4d1bf9991a1b2f7a77052c03e634",
  "fa1212e734863a1a64c370be2db6e7f4",
  "fa17f270aa7f210c7ee6ef38f03c4fc7",
  "fa18ff91ea88e5b8e208a1983009c5d8",
  "fab0298cefccef346bcdc4b79e2cdf78",
  "faba463322eadbd227db88c0fd445b4f",
  "facbb42807cb6fe053c0cbd20fc98c47",
  "fad2d2560f2bde8b24bc1bb797e9b5d8",
  "faeb5f6dd58ea38e6ce0912cf5d21c3a",
  "fb399b92de590e7f87655f67ace529c9",
  "fbcb51a7cce182a2b11c008b3f88e20f",
  "fc28e9a839cfdcc059d5d4d88c10f59d",
  "fc29423ad1914340711145863da5443c",
  "fc4dcb451c241f603386eed81023d466",
  "fc64098d0c6209205dd87a32c430f077",
  "fc67b543ecac399693d5f12612fec80a",
  "fc832c8e4d0ecf2baa89d4aa5b2f47af",
  "fce8e088e8ca4c846f6e596d21efed34",
  "fcedbf11cd69a904eaa0403b7b616551",
  "fd0bce6a6bbc01cf73ea2a9b9de996f1",
  "fd13780a05a0d4b86da066e0fb54491c",
  "fd38214f02e707a2de93bffe31b7b514",
  "fda4cdc63234bd675ba65dc040d51aba",
  "fdb2cb70f2fc6cd893c3b795a80de0d2",
  "fe8b385302d4ea7387a8c53a4705a0af",
  "fed36aad82723d58aacce67316fea3ed",
  "ff01979bc426a5097458ed677c1af27d",
  "ff5c2bd69a43f06e19465b1f0e96708e",
  "ff9acbddc8d9ed27128eb2a7f65c0a62",
};

// Freeze all CBVs read by the audited PS at the same GPU execution point.
// Each table is borrowed from the actual graphics binding, remapped to CS b0..3.
[[maybe_unused]] constexpr char DepthConstantsSource[] = R"depthconstants(
cbuffer A:register(b0){uint4 a[33];}
cbuffer B:register(b1){uint4 b[54];}
cbuffer C:register(b2){uint4 c[7];}
cbuffer D:register(b3){uint4 d[157];}
cbuffer Proof:register(b4){uint4 proof;}
RWByteAddressBuffer output:register(u0);
[numthreads(64,1,1)] void main(uint id:SV_DispatchThreadID) {
 if(id==0)output.Store4(0,proof);
 if(id<33)output.Store4(16+id*16,a[id]);
 if(id<54)output.Store4(16+(33+id)*16,b[id]);
 if(id<7)output.Store4(16+(87+id)*16,c[id]);
 if(id<157)output.Store4(16+(94+id)*16,d[id]);
}
)depthconstants";

// Bit-preserving read of a shader-readable source. No source transition: a
// deferred prefix may legally widen its read flags after this list is recorded.
[[maybe_unused]] constexpr char DepthReadSource[]=R"depthread(
Texture2D<float> sourceDepth : register(t0);
RWTexture2D<uint> targetDepth : register(u0);
[numthreads(8,8,1)]
void main(uint3 id : SV_DispatchThreadID) {
  uint width,height;sourceDepth.GetDimensions(width,height);
  if(id.x<width && id.y<height)targetDepth[id.xy]=asuint(sourceDepth.Load(int3(id.xy,0)));
}
)depthread";

// Raw bit copy of the exact selected PS registers. Only the noise variant
// accesses t67; the constants-only variant has no texture binding.
[[maybe_unused]] constexpr char DitherProbeSource[]=R"ditherprobe(
cbuffer Source0 : register(b0) { uint4 source0[31]; }
cbuffer Source7 : register(b1) { uint4 source7[1]; }
cbuffer Marker : register(b2) { uint4 marker; }
Texture2DArray<float4> noiseTexture : register(t0);
RWByteAddressBuffer output : register(u0);
void recordConstants() {
    output.Store4(0,marker);
    output.Store4(16,uint4(source0[30].y,source7[0].z,source7[0].w,0));
}
[numthreads(1,1,1)] void constants() { recordConstants(); }
[numthreads(8,8,1)] void noise(uint3 id : SV_DispatchThreadID) {
    const uint slice=output.Load(16) & 63;
    if (all(id.xy==uint2(0,0))) output.Store(28,0xD17E0362);
    output.Store(32+4*(id.y*64+id.x),asuint(noiseTexture.Load(int4(id.xy,slice,0)).x));
}
)ditherprobe";

struct Pso {
  ComPtr<ID3D12PipelineState> clone;
  ComPtr<ID3D12PipelineState> transparentClone;
  std::shared_ptr<std::atomic<bool>> life; // Source object owns a non-pinning COM observer.
  std::unique_ptr<GeometryDesc> geometry;
  native_id_capture::PipelinePtr nativeId;
  ID3D12RootSignature* nativeIdRoot = nullptr;
  uint64_t nativeIdStamp = 0;
  uint64_t nativeIdObservedFrame = 0;
  uint32_t nativeIdLimits = 0, shaderMask = 0;
  std::array<uint8_t, 16> hash{}, vsHash{};
  uint32_t features = 0;
  uint32_t qualification = 0;
  rg_mask_pso_state state{};
  uint32_t targetCount = 0, depthFormat = 0;
  uint32_t depthWriteMask = 0;
  std::array<uint32_t, 8> targetFormats{};
  std::array<uint32_t, 8> writeMasks{};
  uint32_t reason = RG_MASK_UNKNOWN_PSO;
  bool copyStencil = false;
  bool opaqueReplayCandidate = false, depthReplayCandidate = false, pixelShaderPresent = false, depthVsOnly = false;
  bool materialReplayCandidate = false;
  bool blendedMaterialCandidate = false, ditherAudited = false;
  uint32_t independentBlend = 0, alphaToCoverage = 0, stencilReadMask = 0, stencilWriteMask = 0;
  rg_renderer_id_stencil_face stencilFront{},stencilBack{};
  std::array<rg_coverage_blend_target,8> blend{};
  bool materialWriteRejected = false, splitReplaySafe = false;
  uint32_t paletteSlot=UINT32_MAX,paletteLayoutReason=RG_SKIN_COPY_TRANSFORM_LAYOUT;
  bool paletteAudited=false, cameraAudited=false, depthAudited=false, hairSourceAudited=false;
  uint32_t paletteClass=RG_SKIN_DRAW_UNKNOWN,paletteReason=RG_SKIN_DRAW_SHADER_UNKNOWN,noPaletteSlot=UINT32_MAX;
  DXGI_FORMAT auditDsvFormat=DXGI_FORMAT_UNKNOWN;
  ComPtr<ID3D12RootSignature> auditRoot;
};
std::unordered_map<ID3D12PipelineState*, Pso> g_psos;
// Bound CPU copies and actual clones separately. Clones are created only for
// selected NPC draw states, not for every object in the world.
constexpr size_t MaxPsos = 4096, MaxRegisteredPsos = 32768, MaxDescBytes = 64ull * 1024 * 1024;
size_t g_clones = 0, g_descBytes = 0, g_shaderBytes = 0;
std::unordered_map<std::string, std::shared_ptr<const std::vector<uint8_t>>> g_shaders;
ComPtr<ID3D12Resource> g_depth, g_labels, g_scene, g_heads, g_entries, g_control, g_materialEvidence;
rg_mask_material_recovery_info g_materialRecovery{sizeof(rg_mask_material_recovery_info)};
ComPtr<ID3D12Resource> g_depthOwnerEntries,g_depthOwnerEvidence;
rg_mask_depth_owner_replay_info g_depthOwnerReplay{sizeof(rg_mask_depth_owner_replay_info)};
ComPtr<ID3D12DescriptorHeap> g_views, g_clearViews;
ComPtr<ID3D12RootSignature> g_resolveRoot;
ComPtr<ID3D12PipelineState> g_resolvePso, g_mergePso;
constexpr uint64_t SparsePoolBytes = 128ull * 1024 * 1024;
constexpr uint32_t SparseEntryBytes = 16;
std::unordered_map<const void*, uint32_t> g_targetLabels;
size_t g_targetLabelsCharge=0;
ComPtr<ID3D12DescriptorHeap> g_dsv;
rg_mask_info g_info{sizeof(rg_mask_info)};
std::vector<rg_mask_skip> g_skips;
std::vector<rg_mask_replay> g_replays;
rg_mask_draw_diagnostics g_maskDiagnostics{sizeof(rg_mask_draw_diagnostics)};
size_t g_maskDiagnosticsCharge = 0;
uint64_t g_first = 0;
std::atomic<bool> g_graphHook{false};
ComPtr<ID3D12Device> g_device;
std::unordered_set<const void*> g_allowedNodes;
std::unordered_set<const void*> g_opaqueReplayNodes, g_hairReplayNodes, g_depthReplayNodes;
uint64_t g_opaqueReplayDsvId = 0, g_sceneSourceId = 0;
struct TransparentGraphNode { uint32_t pass, rank, beforeNativeCopy; const void* setter; };
std::unordered_map<const void*,TransparentGraphNode> g_transparentNodes;
std::unordered_set<const void*> g_transparentSetters;
struct TransparentWriter {
  uint64_t resource=0,generation=0,drawId=0;
  const void* node=nullptr;
  ID3D12GraphicsCommandList* list=nullptr;
  uint32_t rank=UINT32_MAX,slot=UINT32_MAX,drawWriter=UINT32_MAX;
  bool joined=false,uavOnly=false;
  bool boundedRtv=false;
  D3D12_RECT scissor{};
};
constexpr uint32_t TransparentWriterCapacity=32768, TransparentOmCapacity=128;
std::atomic<uint64_t> g_transparentMaskFrame{0};
std::mutex g_transparentWriterMutex;
std::vector<TransparentWriter> g_transparentWriters;
std::unordered_map<const void*,uint32_t> g_transparentWriterRanks;
uint32_t g_transparentRank=UINT32_MAX,g_transparentCopyRank=UINT32_MAX;
const void* g_transparentCopyNode=nullptr;
ID3D12GraphicsCommandList* g_transparentCopyList=nullptr;
uint64_t g_transparentCopyGeneration=0;
bool g_transparentWriterOverflow=false;
uint64_t g_transparentNativeColorId=0;
ComPtr<ID3D12Resource> g_transparentNativeColor;
ComPtr<ID3D12DescriptorHeap> g_transparentRtvHeap,g_transparentDsvHeap;
std::vector<ComPtr<ID3D12Resource>> g_transparentOmPins;
uint32_t g_transparentOmCount=0,g_transparentAttempts=0,g_transparentRecorded=0,g_transparentBudgetRejected=0;
std::vector<rg_transparent_mask_attempt> g_transparentAttemptRows;
struct TransparentSlotStates {rg_depth_state_proof color{},depth{};};
std::array<TransparentSlotStates,RG_TRANSPARENT_MASK_CAPACITY> g_transparentSlotStates{};
size_t g_transparentCharge=0;
uint32_t g_transparentMaskReason=RG_TRANSPARENT_MASK_REASON_ALLOC;
struct CoverageGraphNode { CoveragePass pass;uint32_t rank,member;bool beforeNativeCopy; };
std::unordered_map<const void*,CoverageGraphNode> g_coverageNodes;
rg_coverage_diagnostic_info g_coverageInfo{sizeof(g_coverageInfo)};
uint64_t g_coverageSrvEpoch=0;
std::vector<rg_coverage_draw_row_v2> g_coverageRows;
std::vector<rg_coverage_vrs_row> g_coverageVrsRows;
std::vector<rg_coverage_vrs_map_link> g_vrsMapLinks;
struct VrsMapSlot {
  rg_coverage_vrs_map_evidence evidence{};
  vrs_map::Footprint footprint{};
  vrs_map::Marker marker{};
  ComPtr<ID3D12Resource> source;
  uint32_t nativeTexture=0;
  uint64_t transitionSerial=0;
};
std::array<VrsMapSlot,RG_COVERAGE_VRS_MAP_CAPACITY> g_vrsMapSlots;
ComPtr<ID3D12Resource> g_vrsMapReadback,g_vrsMapUpload;
std::atomic<uint64_t> g_vrsMapFrame{0};
std::atomic<uint64_t> g_vrsBarrierSerial{0};
std::array<uint32_t,3> g_vrsMapCounts{};
std::array<uint32_t,3> g_vrsMapNativeAttempts{};
uint32_t g_vrsMapCount=0,g_vrsMapSetupStatus=RG_VRS_MAP_NOT_ATTEMPTED;
size_t g_coverageCharge=0;
uint32_t g_legacyCoverageUnlisted=0,g_legacyDitherOverflow=0;
std::atomic<uint64_t> g_materialProbeFrame{0};
uint64_t g_materialProbeSerial=0;
std::array<uint32_t,3> g_materialProbeAttempts{},g_materialProbeRecorded{};
struct MaterialDrawContext {
  unsigned depth=0;
  rg_draw_info draw{};
  ID3D12GraphicsCommandList* list=nullptr;
  material_probe::Request request{};
  uint32_t label=0,index=UINT32_MAX,pass=0,member=0,drawCalls=0;
  ID3D12PipelineState* pipeline=nullptr;
  D3D12_RESOURCE_STATES depthAfterState=D3D12_RESOURCE_STATE_COMMON;
  bool depthAfterKnown=false;
  material_probe::Status status=material_probe::Status::NotAttempted;
  bool consumed=false,invalid=false;
  uint32_t vrsMapStatus=RG_VRS_MAP_NOT_ATTEMPTED,vrsMapIndex=UINT32_MAX;
  uint64_t vrsFrame=0,vrsGeneration=0,vrsImageId=0;
  uint32_t transparentSlot=UINT32_MAX,transparentWriter=UINT32_MAX,transparentLabel=0;
  uint32_t transparentAttempt=UINT32_MAX;
  uint64_t transparentFrame=0;
  uint64_t transparentGeneration=0,transparentDepthId=0,transparentColorId=0;
  uint64_t transparentBatchGeneration=0;
  rg_instance_owner transparentOwner{};
  ID3D12PipelineState* transparentPipeline=nullptr;
  bool transparentRecorded=false;
};
thread_local MaterialDrawContext t_materialDraw;
struct DitherSlot {
  rg_dither_evidence evidence{};
  rg_dither_state_row state{};
  rg_dither_upload_row upload{};
  uint32_t nativeNoiseHolder=0;
  uint32_t pass=0;
  std::array<uint8_t,16> psHash{};
  ComPtr<ID3D12Resource> gpu,readback,noiseSource;
  ComPtr<ID3D12Device> noiseDevice;
  ComPtr<ID3D12DescriptorHeap> noiseHeap;
  D3D12_CPU_DESCRIPTOR_HANDLE originalNoise{};
  uint64_t noiseRevision=0,noiseSourceRevision=0;
  uint32_t noiseComponentMapping=0,noiseCopyObserved=0;
};
ComPtr<ID3D12DescriptorHeap> g_ditherViews;
std::array<DitherSlot,RG_DITHER_EVIDENCE_CAPACITY> g_ditherSlots;
constexpr uint64_t DitherPayload=32+4ull*RG_DITHER_NOISE_WORDS;
constexpr uint64_t DitherGpuBudget=4ull*1024*1024+D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
ComPtr<ID3D12RootSignature> g_ditherRoot,g_ditherNoiseRoot;
ComPtr<ID3D12PipelineState> g_ditherConstantsPso,g_ditherNoisePso;

std::unordered_map<const void*, native_id_shader::Pass> g_nativeIdNodes;
std::unordered_set<const void*> g_nativeIdDepthOwnerNodes;
const void* g_nativeIdDepthNode = nullptr;
uint64_t g_nativeIdGraphSignature = 0;
constexpr GUID NativeIdPsoKey{0xb77af01f,0x732f,0x4028,{0xb7,0x92,0x85,0xc3,0xd4,0x20,0xfa,0x2d}};
constexpr GUID SourcePsoLifeKey{0x6eaf5a71,0xab9d,0x4792,{0xaf,0x21,0x8f,0x68,0x3e,0x12,0x66,0xe3}};
uint64_t g_nativeIdPsoStamp = 0;
std::atomic<uint64_t> g_psoLifeDeaths{0};
uint64_t g_reapedPsoDeaths = 0, g_retiredSourcePsos = 0, g_psoRegistryLimitHits = 0, g_psoLifeFailures = 0;
uint64_t g_outsideNpcRanges = 0, g_outsideUnknownRanges = 0;
uint64_t g_materialWriteRejectedRanges = 0, g_splitRejectedRanges = 0;
rg_entity_kind_fn g_entityKind = nullptr; // g_mutex protects registration and callback use.
rg_background_owner_tag_fn g_backgroundTag = nullptr;
bool g_entityKindEverRegistered = false;

class PsoLifeObserver final : public IUnknown {
public:
  explicit PsoLifeObserver(std::shared_ptr<std::atomic<bool>> life) : life_(std::move(life)) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id,void** out) override {
    if (!out) return E_POINTER;
    *out=nullptr;
    if (id!=__uuidof(IUnknown)) return E_NOINTERFACE;
    *out=static_cast<IUnknown*>(this);AddRef();return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto refs=--refs_;
    if (!refs) {
      life_->store(false,std::memory_order_release);
      g_psoLifeDeaths.fetch_add(1,std::memory_order_release);
      delete this;
    }
    return refs;
  }
private:
  std::atomic<ULONG> refs_{1};
  std::shared_ptr<std::atomic<bool>> life_;
};

// Every consumer sees the exact registered generation, including legacy
// replay, camera and palette paths. Never dereference a dead source pointer.
auto livePso(ID3D12PipelineState* source) {
  const auto found=g_psos.find(source);
  if (found==g_psos.end() || !found->second.life || !found->second.life->load(std::memory_order_acquire))
    return g_psos.end();
  uint64_t stamp=0;
  UINT bytes=sizeof(stamp);
  if (!found->second.nativeIdStamp || FAILED(source->GetPrivateData(NativeIdPsoKey,&bytes,&stamp)) ||
      bytes!=sizeof(stamp) || stamp!=found->second.nativeIdStamp) return g_psos.end();
  return found;
}

void pruneLegacyShaders() noexcept {
  for (auto it=g_shaders.begin();it!=g_shaders.end();) {
    if (it->second.use_count()==1) {
      g_shaderBytes-=it->second->size();
      it=g_shaders.erase(it);
    } else ++it;
  }
}

// Source lifetime and recorded GPU work are independent. Release CPU copies
// only after their owner is gone, and retire any graphics clones through the
// existing GPU fence mechanism. The async worker owns its in-flight source.
bool retireSourcePso(Pso& p) noexcept {
  try {
    if (p.clone) { gpu_assets::retire(p.clone.Get());p.clone.Detach();--g_clones; }
    if (p.transparentClone) {gpu_assets::retire(p.transparentClone.Detach());--g_clones;}
    if (p.auditRoot) { gpu_assets::retire(p.auditRoot.Get());p.auditRoot.Detach(); }
    if (p.geometry) { g_descBytes-=p.geometry->bytes;p.geometry.reset(); }
    native_id_capture::forget_pipeline(p.nativeId);
    p.nativeId.reset();
    return true;
  } catch (...) { return false; }
}

void reapSourcePsos(bool pressure=false) noexcept {
  const auto deaths=g_psoLifeDeaths.load(std::memory_order_acquire);
  if (!pressure && deaths==g_reapedPsoDeaths) return;
  if (deaths!=g_reapedPsoDeaths) {
    bool pending=false;
    for (auto it=g_psos.begin();it!=g_psos.end();) {
      if (it->second.life && it->second.life->load(std::memory_order_acquire)) { ++it;continue; }
      if (!retireSourcePso(it->second)) { pending=true;++it;continue; }
      ++g_retiredSourcePsos;
      it=g_psos.erase(it);
    }
    if (!pending) g_reapedPsoDeaths=deaths;
  }
  pruneLegacyShaders();
  native_id_capture::reclaim_sources();
}

// Audited from the 2.5 caches and the user's captures. Original PS bytecode
// is replayed unchanged: discard and SV_Depth are allowed, external writes and
// forced early depth are not. Hashes only; no game bytecode is distributed.
constexpr uint32_t ShaderDiscard = 1, ShaderDepth = 2;
struct ShaderInfo {
  const char* hash;
  uint32_t features;
};
constexpr ShaderInfo ReadOnlyPs[] = {
    {"031c67473315860cb705d4c1be4d5a5f", 1}, {"03ce3ffab2c73bc113c3e8cfea755184", 0},
    {"0cc47b1648f76c0803e7031a1d3a7b6e", 0}, {"10cf99659aa32527fd9aad5bb4ef3252", 1},
    {"14343e0ad188284292653806dde2267a", 1}, {"144c7623637e17905942c59578bba9bd", 1},
    {"150f6319ed6063dc4236a5cbbc5f3ac5", 1}, {"1685c0778a36046a4f8d726be1f52314", 1},
    {"1762cfeef8e99ad7c13daf1bb2959e96", 1}, {"1975a88e1d36053bb4d6e0e36f280307", 0},
    {"1c95abf62d32c0fdc9c7a5a72e274e20", 0}, {"1d11ac0501d2282c177d071edb1d7ed1", 1},
    {"1e20f1f588977721863e7d4a482f3e59", 1}, {"22b2b13d1270931d99c38116f9102899", 0},
    {"286187c01767fe9f9c51a7febe3f2cfe", 1}, {"29bcc3f3b0b82c69bee5b071e6138233", 0},
    {"2c8d564dc4870baf35829b9ded5fdc57", 1}, {"30032671bb6c048d65159da6d7d4c828", 3},
    {"30e2290ad271f04c7c38242002f69805", 0}, {"31dea8a9542e6d5fe1af3a97fc896e72", 1},
    {"3234d77efac2c50356fa0a8d22f0f29e", 0}, {"3825b23512a4a576366d05b7d996e86f", 2},
    {"3a6165426d8ccaf7647f82cc532da7f3", 0}, {"3afe2f8f7d7f4dfbe2a4b58f5feb498a", 1},
    {"46bb68c3b7636ae406ee9ae9d466d612", 0}, {"476a23ff00ebac8fdb2db7ce1d155e6c", 3},
    {"4c0c5f0a54b3b21e2039d4c17b26acb6", 0}, {"5180d4f26a1cbb09fcd06240bb3ab28f", 0},
    {"54c02c1ec37ac2568bc97b35d74a7f80", 1}, {"576e7c993051d8f87780553dfbc5ff13", 1},
    {"585859169ff0ed523277312dce1decad", 3}, {"58c9da069011f064e1f37b8eb70dca53", 1},
    {"58fa67bbc6f0ec80a766b9365a148de1", 1}, {"5c4239543c702b5ee513230db9acb660", 0},
    {"5ddc9bdd445dbdcda806d2c1721a45b1", 0}, {"5f9c4910409ac3f8534aa6d689a1fa47", 1},
    {"619ffb0a904e186b261830e51af9cc52", 0}, {"6314c51b75bd2524c8d749b47f59246e", 2},
    {"6404cbe7d364f881df9a3152ca2ab119", 2}, {"68678ca8f79b0b6646827b05ea1af936", 0},
    {"69a26317feaf5e39eccbf4e08f7a2322", 0}, {"6c567bed7d87b9945da7b16b47fdb66e", 1},
    {"74a5a3d5f9c356aaaf117dc19027f8ca", 1}, {"7502937013e3a3aa670fa2aa0105d8c4", 1},
    {"7a660c828b96855b6a45e320459cba2e", 0}, {"7b074258b80a2a41121f4f1111c4476c", 1},
    {"7dda94907e90d99638d7f7b6efcdf507", 0}, {"7e648ed335a7978f939724be1968f2af", 1},
    {"812f4d4be8cbe6da00b2b44df1d7a3d7", 0}, {"830e82c2910b309a14ec99cab23ccc2b", 0},
    {"8daec8d8827bcf1924dfd984a10673ab", 1}, {"94fa93f858a25f5654470350db1583ca", 3},
    {"9e8f1490518a068ed3a79004eb2e4714", 1}, {"9f99722e58340c375cd4783de196c08d", 1},
    {"a029d5f1fe4483549e7b8c81c38be944", 1}, {"a06fa7ecbf413ffbd589f8c4d477a6d5", 0},
    {"a1a0173d7a01df8908fc801bec949456", 0}, {"a4d666a82701606090f087897a674c00", 0},
    {"a9ffa9404ede843dbbc845759fb64d23", 0}, {"ac88793c0e4d8b018c276cfb84806bd1", 1},
    {"b0e03b8d731ecc4a9107825361073f32", 1}, {"b20f5b29c381ba6abd12b38355246be9", 0},
    {"b255e8c756eeb0c477f521a1137565a9", 0}, {"bc8af7a748a55cf81fca06adc3538d37", 0},
    {"bf7116c2ff84247ffe443f7b0d831fbc", 1}, {"bfbd4f5d7cc603d6a3201b55303d0cbb", 1},
    {"c0ff2d3a24131ee2af891f33f8f8240f", 0}, {"c129e361d4850a56924f00649d33354b", 3},
    {"c3238ab1cca6a797878d1bfa33eb129f", 1}, {"ca47339bb501dedb49c9d0d698d0927f", 1},
    {"cff0c6f9d4ced1be1adde14484b85c2a", 1}, {"d11daf58b2bf656c917253e1de59abfb", 0},
    {"d250e859680c25e41f7209d851d0164d", 1}, {"da48ab0a8d0013c0101c233995d4a222", 0},
    {"da5fbc4b49065e6a784de57cfb39c4c5", 1}, {"de4ea5a9d1f10b5401a655727f4ef39f", 1},
    {"e0a3514afaa6f4a3aa960bdf5a23a01b", 1}, {"e15881883e1bebd4252b480d0c074bf2", 0},
    {"e5216b1075d8e6149d5cfc5ac6fbba89", 1}, {"e564768c711e586e8023464ce1dce2bf", 1},
    {"e97ce7bb1c1e9778419752287e5c41bd", 1}, {"ea302bd3816d3bd21ea2a531a7ec1ed0", 1},
    {"f02e2215aa55c449a77b97428baf5645", 1}, {"f1383a0903a61c62c6148cfa94daa07c", 1},
    {"f2ce6806c64541b12ac19bceb7c5745b", 1}, {"f69f977aea9d2e8a4534a96056c3e736", 1},
    {"ffbaffdddcc6329961a191dfb95bb318", 1},
};
constexpr const char* ReadOnlyVs[] = {
    // Audited skinned hair VS: SRV/CBV reads and stage outputs only.
    "08c74c6dfac58beee1303bc21246ea4b", "42fc0fe886055225c25bcdaf0f0e3a30",
    "05e3b70e3bb39d5d0c5611e39e052e41", "0a30a5dec8df07c2f9aa87e6c62b4e83",
    "0ff233d0b00c70bfd21b1e8e74979f25", "10ba3132b67303a994b6df381400bf95",
    "15eacfb404960b839f947a5aa4b3546a", "17a1e4c51f4a6741cdbc080edddadf8f",
    "205ceb6e9e0822fab7c1792a7476d57e", "23897fec27ec362198386bce7c95507d",
    "27db4e3ef083dabb68ec82e76adc8211", "29a6c7337e518bb4f5d2a3ceb4ddac3c",
    "2b806f3a7bc277e007938af07f90027c", "2fe88ef739a9e52a21ed50bf75ecea62",
    "3156a3a4cc3d5a053984af3df743d52e", "32a2d7be8b536977777688a78a3fff79",
    "44b6a2f0b3410973ce68232426ba4bc1", "485193407ffda79ffb00e8699b2d3930",
    "496c70b182a0932df8310ce862c14149", "4a1fc1dc3b230dd72099ab056d55e7c0",
    "4b6312c5df247309cfaaa1b1007f5605", "4cc92930c431e41de80996a8fbe1dc37",
    "4d907e88b3c379e60da5d7a19ad885cf", "561b0b667147c6617339376c8fffaa0e",
    "58f00e914ba817b063fda686fb341209", "63696e6fa16a425f0f311814209debd9",
    "680ce9b9102a55aa38abd79a3582b5b4", "68a74fc308f6392a209637507c22f35a",
    "6b26e573686b19f4b8d7d1e6d3f2ee03", "6ed57f2b592573ac5014d4fb71bbe03d",
    "6ef6a743f2560635e031e4894babe8cd", "79816ca43367010b34f6a25350dd7004",
    "7c2226d330ae215455ddd1bc81cd4774", "80dfaee119dc993f08541842ff3df35e",
    "81d460d1b67d6512f07b2547b7605ce7", "85351a2c8fad6257db9e8299fdeff87b",
    "896eae90da195ef0c229682e628cd2f8", "899a2116ad19c2b54e1f8ef6edfddb1d",
    "8a4ffdf77a5ca2e88984f527535a7333", "8efc220fb17311911787150a32ff09bd",
    "92fcc561d7a102397b6a6a2d94df76f8", "94a190cee8b7aa24213384ccb8667760",
    "94dce959df5b2df54c51426f32e3ef1f", "9f076f95cec5f2d4a517c8833c66c235",
    "a24e5c533c183fad37c07314026b3898", "a7b67e21639fb7463a84abf5d9c7b21c",
    "acc89d583854b59449d1d993ec62edd2", "af048d7543df810c41ec3439c8a74b02",
    "b0242abbf44705b579b7e2f6cf2e2a41", "b25a9855f3c79179288b7fafeb101185",
    "b71367e2c0df0bda019b0a7413112969", "b862b9237b04063d125f06044a817b41",
    "be3e35200b983f800ba8231ae38972f7", "c25f7935aeed84eb8ac076e99bc27119",
    "c2fbcbe4ba0b8672f70e97340a57ef83", "c31af1a07eec7d815588edb4a34c4586",
    "ca78a8798bfa5b1a45211fe1e3a5dbdb", "ca83b6e4211a7b72f63a4e58a4367a55",
    "cbffb6420276743b85782ad133138e91", "cc9ebc03c4d76c02d47f04032e1c6cc0",
    "ced4ca9d343771587931b861c9f3d412", "cf07fae817a97c48c8021b8b393fdcbd",
    "d68ad93a2941cf3c9087590704935249", "d6f29f0c26b91f272a278478465275bc",
    "d7bbbca3b67fe3b3e94ff10705b6a436", "d83d888d7ca5bb54527fd09458c73b5c",
    "d8a2087d229f2c7683ee3dd8c8abe3cb", "da672829339f73f8af4efb4bcf1abea7",
    "de330e40ab5f13501dcbee6fc06f6b72", "e81543ccfbdcb5648c77048a0cbc6c20",
    "eee2671b0510b3abd75d3ef8bf56f157", "f064585a95020f4b1cfa5f38dcb6330d",
    "f1af383eeb479e1c377dab479432bc40", "f25cbbff51c7c99376baba7c381f0977",
    "f9afceb3e29018e01052c60f88db9c4e", "fa029573ed072cfc97e3b76500ae061c",
    "fa17f270aa7f210c7ee6ef38f03c4fc7", "fdf2eb873bb52f1ca66c909aa130e88e",
};
// Observed in mask diagnostics, audited in the pinned 2.5 cache, and linked
// to a compiled regular or solid hair GBuffer technique. Both stages must
// match the same entry. Hair still uses the existing stencil checks below.
struct MaskShaderPair {
  std::string_view vs, ps;
  uint32_t features;
};
constexpr MaskShaderPair AuditedMaskPairs[] = {
    {"00071046c968e8af477be6268d9cdacb", "46bb68c3b7636ae406ee9ae9d466d612", 0},
    {"0e63df33e2f3dc36d9314255c77bbc87", "716281cd2eefb6f4ba8b39acd62506e8", 0},
    {"110a99125d10b8fa6e8661d4bfc5bda6", "baf24b903b337492d53cdcc1ddb295d6", 0},
    {"15dfca8f596ad66e768593d0783dec5f", "8da92d134e0f34f03fcae4f3e38edac0", 1},
    {"180af8086fe1dc9d8e85d2b4ec0cb0c4", "22b2b13d1270931d99c38116f9102899", 0},
    {"180af8086fe1dc9d8e85d2b4ec0cb0c4", "30e2290ad271f04c7c38242002f69805", 0},
    {"180af8086fe1dc9d8e85d2b4ec0cb0c4", "ca47339bb501dedb49c9d0d698d0927f", 1},
    {"1b09b379b47b7d31561a945c845937f5", "b20f5b29c381ba6abd12b38355246be9", 0},
    {"1b09b379b47b7d31561a945c845937f5", "ffbaffdddcc6329961a191dfb95bb318", 1},
    {"1c0279469d81e45c75f20cb3a9b6c528", "f2ce6806c64541b12ac19bceb7c5745b", 1},
    {"1fa6dd0c729944fd030f501aee60f924", "29bcc3f3b0b82c69bee5b071e6138233", 0},
    {"259af6a2dc1dea64a1a1fdcf4061ccbc", "e800f78f8345fa91c584e9dca4d95169", 1},
    {"26acbdef5e86ca79f5967f3a92894226", "5180d4f26a1cbb09fcd06240bb3ab28f", 0},
    {"26acbdef5e86ca79f5967f3a92894226", "c3238ab1cca6a797878d1bfa33eb129f", 1},
    {"28abb319b533551ea054e28a1dee3bb6", "e5c3f5501a12c830e625d3fdf5f97b03", 0},
    {"28abb319b533551ea054e28a1dee3bb6", "f2d096422e37ec0f6968a6a6e9256d0f", 1},
    {"2d3849db331dfacc975c335c15e18855", "462acd7fc5703e4af2d40e9cc16e4598", 1},
    {"2d3849db331dfacc975c335c15e18855", "600b226cfe292c9f51dfc8ac3678fe2f", 0},
    {"2d3849db331dfacc975c335c15e18855", "716281cd2eefb6f4ba8b39acd62506e8", 0},
    {"31f4cb107f5673268f03f8261a124a2b", "90b1fd122a8a727883a5894f38cab4e4", 0},
    {"4411855075a6281c5c9251c93e4f9a8f", "716281cd2eefb6f4ba8b39acd62506e8", 0},
    {"4600ae02dcbc9522dae949507a9f0b7e", "f2ce6806c64541b12ac19bceb7c5745b", 1},
    {"496c70b182a0932df8310ce862c14149", "3582cb444247e1dfacd9518f15c5b567", 0},
    {"496c70b182a0932df8310ce862c14149", "4b7af3c1c10bef4c5f1b5853c27f6355", 1},
    {"4a67e0be0eb03b07a9e8f616572e8681", "4c0c5f0a54b3b21e2039d4c17b26acb6", 0},
    {"4a67e0be0eb03b07a9e8f616572e8681", "74a5a3d5f9c356aaaf117dc19027f8ca", 1},
    {"4d3ab8ca8f7941de8db4797019a78231", "b20f5b29c381ba6abd12b38355246be9", 0},
    {"51742412dd0af37529e60f7f9dffb15a", "37efcfbe690d984d14d89fee7f9ff479", 0},
    {"51742412dd0af37529e60f7f9dffb15a", "5330bfffffe30679cce1f4931a2d2bac", 1},
    {"5798a2e4310aa0ab0b724d1cd98613da", "e5c3f5501a12c830e625d3fdf5f97b03", 0},
    {"5798a2e4310aa0ab0b724d1cd98613da", "f2d096422e37ec0f6968a6a6e9256d0f", 1},
    {"63b953ceda8a5e56c1ab75dbbcac0962", "5be59709a1d6c34d7ef3fcd4e8a1fa87", 1},
    {"66505a112c99d211ca2fb54f8a01981e", "46bb68c3b7636ae406ee9ae9d466d612", 0},
    {"66505a112c99d211ca2fb54f8a01981e", "576e7c993051d8f87780553dfbc5ff13", 1},
    {"6e56761ae1e6b1515f6625d7c257e87f", "b20f5b29c381ba6abd12b38355246be9", 0},
    {"6ef6a743f2560635e031e4894babe8cd", "9aa6a51c349963aa4a56fac3d1fa6cd1", 0},
    {"6ef87d8c6bbdfb7ee8e81f14b86d5780", "716281cd2eefb6f4ba8b39acd62506e8", 0},
    {"738b7c8418b73ee737533b367e9e1966", "3582cb444247e1dfacd9518f15c5b567", 0},
    {"738b7c8418b73ee737533b367e9e1966", "37efcfbe690d984d14d89fee7f9ff479", 0},
    {"738b7c8418b73ee737533b367e9e1966", "4b7af3c1c10bef4c5f1b5853c27f6355", 1},
    {"738b7c8418b73ee737533b367e9e1966", "5330bfffffe30679cce1f4931a2d2bac", 1},
    {"7cd5c441701b090cd6471a408f683755", "2c8d564dc4870baf35829b9ded5fdc57", 1},
    {"7cd5c441701b090cd6471a408f683755", "68678ca8f79b0b6646827b05ea1af936", 0},
    {"7cd5c441701b090cd6471a408f683755", "7dda94907e90d99638d7f7b6efcdf507", 0},
    {"9c458e49c6aa29f56620a549d69b866b", "a06fa7ecbf413ffbd589f8c4d477a6d5", 0},
    {"9c458e49c6aa29f56620a549d69b866b", "c39aa715f6096e24dbb0e66a5c226189", 1},
    {"9f09c990043b3ae3548143fc87463967", "3582cb444247e1dfacd9518f15c5b567", 0},
    {"9f09c990043b3ae3548143fc87463967", "b20f5b29c381ba6abd12b38355246be9", 0},
    {"a3ae9f2e30998f48af0cd9b636b2c797", "7fcd100a5dc56785353cd3f706b967c2", 1},
    {"aa60de15e2457d84612be22f4e49ddb7", "904505f9a66fff9206ac295b24029011", 0},
    {"b128913814202f1d0a1ac1bbe9b07d1c", "74a5a3d5f9c356aaaf117dc19027f8ca", 1},
    {"b5ad4345cd47f14d530c00918bb16c1b", "a06fa7ecbf413ffbd589f8c4d477a6d5", 0},
    {"b71367e2c0df0bda019b0a7413112969", "be09c5594d6b35f28eec3e005bff004e", 1},
    {"bb60ff93a4220b5229c21216fb1b3d82", "5180d4f26a1cbb09fcd06240bb3ab28f", 0},
    {"c15011b7b48bc3b900ae228295d0180a", "70c8b5c32cc0c2d947c0131150f8ef0c", 1},
    {"c15011b7b48bc3b900ae228295d0180a", "bedbb11ab891e9c73c683b823e520500", 0},
    {"c725a3ab8f2893300d9e3e45b5bc311e", "7fcd100a5dc56785353cd3f706b967c2", 1},
    {"d0ab3477845a55acdaefeb0930e7fab0", "476a23ff00ebac8fdb2db7ce1d155e6c", ShaderDiscard | ShaderDepth},
    {"d3d1d7edb81bb349ad9e09cd08145f66", "200a59d30a60c5a9f989ba115e05f96b", 1},
    {"db3b3d32578411ce8fefb2ffd320cdea", "37efcfbe690d984d14d89fee7f9ff479", 0},
    {"db3b3d32578411ce8fefb2ffd320cdea", "5330bfffffe30679cce1f4931a2d2bac", 1},
    {"e407e125e18cdb546a50fea0a731bf9a", "9aa6a51c349963aa4a56fac3d1fa6cd1", 0},
    {"e7c4c4f750b762b98a324b292952ace7", "b20f5b29c381ba6abd12b38355246be9", 0},
    {"e81543ccfbdcb5648c77048a0cbc6c20", "be09c5594d6b35f28eec3e005bff004e", 1},
    {"e836b2a7f9908ff45094eaada4549e62", "476a23ff00ebac8fdb2db7ce1d155e6c", ShaderDiscard | ShaderDepth},
    {"e836b2a7f9908ff45094eaada4549e62", "585859169ff0ed523277312dce1decad", ShaderDiscard | ShaderDepth},
    {"ed3e66e983f4c339ffcad679c3281137", "7fcd100a5dc56785353cd3f706b967c2", 1},
    {"eee2671b0510b3abd75d3ef8bf56f157", "be09c5594d6b35f28eec3e005bff004e", 1},
    {"f20f71d80a99215c75e7928b3665f023", "a77441d91cc5012aad78d0127872b136", 0},
    {"f25871ecb7fb9d0924f9d72f27123c9f", "22b2b13d1270931d99c38116f9102899", 0},
    {"f25871ecb7fb9d0924f9d72f27123c9f", "ca47339bb501dedb49c9d0d698d0927f", 1},
    {"f8f1de20cddcca8eecd4d981510600b7", "4dd39bcd1bd4f3f5353f1cdec48d3ec2", 0},
    {"f8f1de20cddcca8eecd4d981510600b7", "be0f233470f5f85506c812e90a197182", 1},
    {"ff9e8fa3440630ece4a92a327f1944a1", "200a59d30a60c5a9f989ba115e05f96b", 1},
};
constexpr auto pairKey(const MaskShaderPair& row) {
  return std::pair{row.vs, row.ps};
}
static_assert([] {
  for (size_t i = 1; i < std::size(AuditedMaskPairs); ++i)
    if (!(pairKey(AuditedMaskPairs[i - 1]) < pairKey(AuditedMaskPairs[i])))
      return false;
  return true;
}());
#include "mask_cache_250.inc"
const MaskShaderPair* findMaskPair(std::span<const MaskShaderPair> pairs, std::string_view vs, std::string_view ps) {
  const auto key = std::pair{vs, ps};
  const auto end = pairs.end();
  const auto found = std::lower_bound(pairs.begin(), end, key,
      [](const MaskShaderPair& row, const auto& value) { return pairKey(row) < value; });
  return found != end && pairKey(*found) == key ? &*found : nullptr;
}
constexpr const char* SideEffectPs[] = {
    "2031ab51d57ccab5c6af6e93372ea0d6", "3f9e70293ab1ab62f0be3e3d79558b5d",
    "694f8cf1bfd4fdb519bd5262331b5569", "6cb673bd38be48bae786d9bc07e0454d",
    "fb94973b394579951c24faf332d80c38",
};
constexpr std::array<const char*, 0> EarlyDepthPs = {};
template<size_t N>
std::string hex(const std::array<uint8_t, N>& h) {
  const char* digits = "0123456789abcdef";
  std::string s(N * 2, '0');
  for (size_t i = 0; i < N; ++i) {
    s[2 * i] = digits[h[i] >> 4];
    s[2 * i + 1] = digits[h[i] & 15];
  }
  return s;
}

bool matchesCacheShader(std::string_view hash, const D3D12_SHADER_BYTECODE& code) {
  const auto end = std::end(CacheMaskDigests);
  const auto found = std::lower_bound(std::begin(CacheMaskDigests), end, hash,
      [](const MaskShaderDigest& entry, std::string_view value) { return entry.hash < value; });
  if (found == end || found->hash != hash || !code.pShaderBytecode || code.BytecodeLength > ULONG_MAX)
    return false;
  std::array<uint8_t, 32> digest{};
  const auto bytes = static_cast<const uint8_t*>(code.pShaderBytecode);
  return BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<uint8_t*>(bytes),
      static_cast<ULONG>(code.BytecodeLength), digest.data(), static_cast<ULONG>(digest.size())) == 0 &&
      hex(digest) == found->sha256;
}
// Only diagnostic probes use these audited PS identities; mask qualification is structural.
bool auditedDitherShader(std::string_view hash,const D3D12_SHADER_BYTECODE& code) {
  constexpr std::pair<std::string_view,std::string_view> audited[] = {
    {"150f6319ed6063dc4236a5cbbc5f3ac5","0bc3b4452df5e62fcbc203f6ba8d71a447ee54f1b237ce5f0da5234c12ac52e7"},
    {"e564768c711e586e8023464ce1dce2bf","672266256d98d2ca202e61bf7d6b7c70264f7a0f5e77507dc19e4068bc48e2c7"},
    {"f22cb6bb860d1d5c130789661c006455","5520380625fbb728e752bbcde7a2d00a2c977a52b1773b712683e3187a94ec5c"},
    {"bfbd4f5d7cc603d6a3201b55303d0cbb","bd0ced298f68ab7523f06f27b965fdbfff002ddf6751e245d815977fc4308280"},
    {"f2ce6806c64541b12ac19bceb7c5745b","36c7f7435c0277c4f81c9ce843907dd697570faf42dcd5da5e5fff9539eefabc"},
    {"c3238ab1cca6a797878d1bfa33eb129f","0d8006b2fc56d421bd52155c3bec5330a35d20146fbe6a0c128cd8f65a2d8455"},
    {"cdc241e8d1c2ef6059dca6caa0caf8d1","fb8a0c1fc781e0d90ac278802da1fc1b36aeace0811d0fa643ba14d5ab783007"},
    {"efc02428584e5f8a6cfefe4ca99ea5ae","bd64ec9a524c5cfa3980e31386f059296d2d2218704b40506232cd54de354f92"},
    {"fbc2e62d0cf400d8040d0e5a3d79f52e","200e7c167cc9ea8e0ad404c0743db9fb387f70096d8002f021262f8e864f9ec7"},
    {"bf487d4ce6e8f15e5a58825c646ad74b","8521d9f6b54704aa6fa4640b203fa85296e676d3d7f416ddd878e99e0930e252"}
  };
  for (const auto& pair:audited) if (pair.first==hash && code.pShaderBytecode && code.BytecodeLength<=ULONG_MAX) {
    std::array<uint8_t,32> digest{};
    return BCryptHash(BCRYPT_SHA256_ALG_HANDLE,nullptr,0,(PUCHAR)code.pShaderBytecode,
        ULONG(code.BytecodeLength),digest.data(),ULONG(digest.size()))==0 && hex(digest)==pair.second;
  }
  return false;
}
// Deduplicate bytecode across PSOs; retaining both original stages per descriptor
// would exhaust the existing 64 MiB budget on repeated material permutations.
// Called with g_mutex held. The checksum distinguishes different containers even
// when a tooling pass retained the compiler's HASH identifier.
std::shared_ptr<const std::vector<uint8_t>> keepShader(const D3D12_SHADER_BYTECODE& code, size_t reserve) {
  if (!code.BytecodeLength)
    return {};
  const auto hash = dxil_hash::of(code.pShaderBytecode, code.BytecodeLength);
  if (!hash)
    return {};
  std::array<uint8_t, 16> checksum{};
  std::memcpy(checksum.data(), static_cast<const uint8_t*>(code.pShaderBytecode) + 4, 16);
  const auto key = hex(*hash) + hex(checksum) + std::to_string(code.BytecodeLength);
  if (const auto it = g_shaders.find(key); it != g_shaders.end())
    return it->second;
  if (code.BytecodeLength <= MaxDescBytes && g_descBytes + g_shaderBytes + reserve > MaxDescBytes - code.BytecodeLength)
    pruneLegacyShaders();
  if (code.BytecodeLength > MaxDescBytes ||
      g_descBytes + g_shaderBytes + reserve > MaxDescBytes - code.BytecodeLength)
    return {};
  const auto* begin = static_cast<const uint8_t*>(code.pShaderBytecode);
  auto bytes = std::make_shared<const std::vector<uint8_t>>(begin, begin + code.BytecodeLength);
  g_shaders.emplace(key, bytes);
  g_shaderBytes += code.BytecodeLength;
  return bytes;
}
bool stencilAlways(const D3D12_DEPTH_STENCILOP_DESC& s) {
  return s.StencilFunc == D3D12_COMPARISON_FUNC_ALWAYS;
}
bool stencilKeeps(const D3D12_DEPTH_STENCILOP_DESC& s) {
  return s.StencilFailOp == D3D12_STENCIL_OP_KEEP &&
         s.StencilDepthFailOp == D3D12_STENCIL_OP_KEEP && s.StencilPassOp == D3D12_STENCIL_OP_KEEP;
}
uint32_t check(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d, Pso& p) {
  p.state = {static_cast<uint32_t>(d.DepthStencilState.DepthEnable),
             static_cast<uint32_t>(d.DepthStencilState.DepthFunc),
             static_cast<uint32_t>(d.DepthStencilState.StencilEnable),
             static_cast<uint32_t>(d.DepthStencilState.FrontFace.StencilFunc),
             static_cast<uint32_t>(d.DepthStencilState.BackFace.StencilFunc),
             d.SampleDesc.Count,
             d.SampleMask,
             static_cast<uint32_t>(d.BlendState.AlphaToCoverageEnable),
             static_cast<uint32_t>(d.RasterizerState.FillMode),
             d.RasterizerState.ForcedSampleCount,
             static_cast<uint32_t>(d.RasterizerState.ConservativeRaster),
             d.RasterizerState.DepthBias,
             d.RasterizerState.SlopeScaledDepthBias};
  for (UINT i = 0; i < d.NumRenderTargets; ++i) {
    const auto& b = d.BlendState.RenderTarget[d.BlendState.IndependentBlendEnable ? i : 0];
    p.state.blend_enabled |= b.BlendEnable;
    p.state.logic_op_enabled |= b.LogicOpEnable;
  }
  const auto vs = dxil_hash::of(d.VS.pShaderBytecode, d.VS.BytecodeLength);
  if (vs) {
    p.vsHash = *vs;
    p.shaderMask |= 1;
  }
  const auto vsName = vs ? hex(*vs) : std::string();
  const bool legacyVs = vs && std::any_of(std::begin(ReadOnlyVs), std::end(ReadOnlyVs),
      [&](auto v) { return vsName == v; });
  if (d.PS.BytecodeLength) {
    const auto h = dxil_hash::of(d.PS.pShaderBytecode, d.PS.BytecodeLength);
    if (!h)
      return RG_MASK_UNKNOWN_SHADER;
    p.hash = *h;
    p.shaderMask |= 2;
    const auto name = hex(*h);
    if (std::any_of(std::begin(SideEffectPs), std::end(SideEffectPs), [&](auto v) { return name == v; }))
      return RG_MASK_UAV_WRITES;
    if (std::any_of(EarlyDepthPs.begin(), EarlyDepthPs.end(), [&](auto v) { return name == v; }))
      return RG_MASK_EARLY_DEPTH;
    if (const auto* pair = findMaskPair(AuditedMaskPairs, vsName, name)) {
      p.features = pair->features;
      p.qualification = RG_MASK_SHADER_OBSERVED_PAIR;
    } else {
      const auto found = std::find_if(std::begin(ReadOnlyPs), std::end(ReadOnlyPs),
                                      [&](const auto& info) { return name == info.hash; });
      if (legacyVs && found != std::end(ReadOnlyPs)) {
        p.features = found->features;
        p.qualification = RG_MASK_SHADER_LEGACY;
      } else if (const auto* cachePair = findMaskPair(CacheMaskPairs, vsName, name)) {
        if (!matchesCacheShader(vsName, d.VS) || !matchesCacheShader(name, d.PS))
          return RG_MASK_SHADER_BYTECODE;
        p.features = cachePair->features;
        p.qualification = RG_MASK_SHADER_CACHE_PAIR;
      } else if (found == std::end(ReadOnlyPs)) {
        return RG_MASK_UNKNOWN_SHADER;
      }
    }
  } else if (legacyVs) {
    p.qualification = RG_MASK_SHADER_LEGACY;
  }
  if (!p.qualification)
    return RG_MASK_UNKNOWN_SHADER;
  if (!d.VS.BytecodeLength || d.GS.BytecodeLength || d.HS.BytecodeLength || d.DS.BytecodeLength ||
      d.StreamOutput.NumEntries || d.StreamOutput.NumStrides ||
      d.PrimitiveTopologyType != D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE)
    return RG_MASK_GEOMETRY;
  if (d.SampleDesc.Count != 1 || d.SampleMask != UINT_MAX || d.BlendState.AlphaToCoverageEnable ||
      !d.DepthStencilState.DepthEnable ||
      d.RasterizerState.ConservativeRaster != D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF ||
      d.RasterizerState.DepthBias || d.RasterizerState.SlopeScaledDepthBias ||
      d.RasterizerState.ForcedSampleCount || d.RasterizerState.FillMode != D3D12_FILL_MODE_SOLID)
    return RG_MASK_STATE;
  if (d.DepthStencilState.DepthFunc != D3D12_COMPARISON_FUNC_GREATER &&
      d.DepthStencilState.DepthFunc != D3D12_COMPARISON_FUNC_GREATER_EQUAL &&
      d.DepthStencilState.DepthFunc != D3D12_COMPARISON_FUNC_EQUAL)
    return RG_MASK_STATE;
  if (d.DepthStencilState.StencilEnable &&
      (!stencilAlways(d.DepthStencilState.FrontFace) || !stencilAlways(d.DepthStencilState.BackFace))) {
    // Only the audited non-blended hair GBuffer passes. Copy the ORIGINAL
    // stencil at this draw, rather than assuming its EQUAL predicate is redundant.
    const auto name = hex(p.hash);
    const auto& st = d.DepthStencilState;
    if ((name != "476a23ff00ebac8fdb2db7ce1d155e6c" && name != "585859169ff0ed523277312dce1decad") ||
        st.FrontFace.StencilFunc != D3D12_COMPARISON_FUNC_EQUAL ||
        st.BackFace.StencilFunc != D3D12_COMPARISON_FUNC_EQUAL ||
        (st.StencilWriteMask && (!stencilKeeps(st.FrontFace) || !stencilKeeps(st.BackFace))))
      return RG_MASK_STATE;
    p.copyStencil = true;
  }
  for (UINT i = 0; i < d.NumRenderTargets; ++i) {
    const auto& b = d.BlendState.RenderTarget[d.BlendState.IndependentBlendEnable ? i : 0];
    if (b.BlendEnable)
      return RG_MASK_BLEND;
    if (b.LogicOpEnable)
      return RG_MASK_STATE;
  }
  return 0;
}

// Only slots we mutate/use are intercepted. Per-thread recordings must have a
// known OM binding. Reset/ClearState invalidate it; query scopes prohibit replay.
// Same-frame depth write journal. It spans the entire recording window, because
// CPU worker order is unrelated to submission order. Pins prevent COM reuse.
struct DepthTraceEntry { rg_depth_write_event data{}; ID3D12Resource* resource=nullptr; const void* node=nullptr; };
constexpr size_t DepthTraceBytes=4ull*1024*1024;
constexpr size_t DepthTraceCapacity=DepthTraceBytes/sizeof(DepthTraceEntry);
constexpr size_t DepthGraphCapacity=DepthTraceGraphCapacity;
std::mutex g_traceMutex;
std::unique_ptr<DepthTraceEntry[]> g_traceEntries;
std::unique_ptr<DepthTraceGraphNode[]> g_traceNodes;
size_t g_traceCharge=0,g_traceCount=0,g_traceNodeCount=0;
std::array<ComPtr<ID3D12Resource>,1024> g_traceResources;size_t g_traceResourceCount=0;
std::atomic<uint64_t> g_traceFrame{0};
std::atomic<uint32_t> g_captureWork{0};
bool g_traceOverflow=false;
uint64_t g_traceSignature=0,g_traceProducer=0,g_traceSnapshot=0;
thread_local unsigned g_privateDepthWork=0;
struct PrivateDepthWork { PrivateDepthWork(){++g_privateDepthWork;} ~PrivateDepthWork(){--g_privateDepthWork;} };
void clearDepthTrace() {
  g_traceFrame=0;
  std::lock_guard lock(g_traceMutex);
  for(size_t i=0;i<g_traceResourceCount;++i)gpu_assets::retire(g_traceResources[i].Detach());
  g_traceResourceCount=0;
  g_traceEntries.reset();g_traceNodes.reset();g_traceCount=g_traceNodeCount=0;
  if(g_traceCharge)instance_owners::release_diagnostic_bytes(g_traceCharge);
  g_traceCharge=0;g_traceOverflow=false;g_traceProducer=g_traceSnapshot=g_traceSignature=0;
}
bool armDepthTrace(uint64_t frame) {
  // Include the graph walk's temporary vector as well as the retained map.
  const size_t charge=DepthTraceCapacity*sizeof(DepthTraceEntry)+2*DepthGraphCapacity*sizeof(DepthTraceGraphNode)+sizeof(g_traceResources);
  if(!instance_owners::reserve_diagnostic_bytes(charge))return false;
  g_traceCharge=charge;
  try {g_traceEntries=std::make_unique<DepthTraceEntry[]>(DepthTraceCapacity);g_traceNodes=std::make_unique<DepthTraceGraphNode[]>(DepthGraphCapacity);}
  catch(...){clearDepthTrace();return false;}
  (void)frame;return true; // Publish only the final frame, after all arm allocations.
}
// kind: 1 draw, 2 indexed, 3 clear, 4 copy texture, 5 copy resource,
// 6 resolve, 7 discard, 8 indirect, 9 bundle, 10 alias, 11 tiles,
// 12 render-pass begin, 13 render-pass end, 14 resolve-region,
// 100 producer baseline, 101 saved-geometry snapshot.
void traceDepthCommand(ID3D12GraphicsCommandList* list,ID3D12Resource* resource,uint32_t kind,uint32_t sub=UINT32_MAX,uint32_t detail=0);
uint32_t noteTransparentWriter(ID3D12GraphicsCommandList* list,bool graphics,ID3D12Resource* resource=nullptr,bool uavOnly=false);

struct Binding {
  ID3D12GraphicsCommandList* list = nullptr;
  uint64_t generation=0;
  bool stateHistoryInvalidated=false,wildcardAliasHistory=false,pipelineKnown=false,topologyKnown=false,recordingStartKnown=false,computeRootKnown=false;
  ID3D12PipelineState* pipeline=nullptr;
  D3D12_PRIMITIVE_TOPOLOGY topology{};
  bool known = false;
  UINT count = 0;
  BOOL range = FALSE;
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 8> rt{};
  D3D12_CPU_DESCRIPTOR_HANDLE ds{};
  bool hasDs = false;
  bool insideRenderPass = false;
  uint64_t probeBindingFrame = 0;
  renderer_id_probe::Targets probeTargets;
  render_flow::TransparentDepthBinding transparentDepth;
  uint64_t transparentFrozenFrame=0;
  native_id_capture::TargetViews transparentFrozen;
  uint64_t nativeTargetsFrame = 0;
  uint32_t nativeTargetsReason = RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT;
  uint32_t nativeTargetChecks = 0;
  native_id_capture::TargetViews nativeTargets;
  uint64_t depthOwnerTargetFrame=0,depthOwnerTargetRevision=0;
  native_id_capture::TargetViews depthOwnerTargets;
  renderer_id_probe::Targets nativeProbeTargets;
  uint32_t queries = 0;
  bool queriesKnown=false;
  std::vector<std::array<uint64_t,3>> activeQueries;
  bool predicationKnown=false,predicated=false;
  bool viewportKnown = false;
  D3D12_VIEWPORT viewport{};
  bool scissorKnown=false;D3D12_RECT scissor{};
  bool blendFactorKnown=false,stencilRefKnown=false;
  std::array<uint32_t,4> blendFactorBits{};UINT stencilFrontRef=0,stencilBackRef=0;
  rg_coverage_vrs_row vrs{};
  // Keep the actual setter resource alive only on the capture recording.
  ComPtr<ID3D12Resource> vrsImage;
  uint64_t vrsImageFrame=0;
  bool vrsEnhancedBarrier=false,vrsNativeSetter=false;
  bool heapsKnown = false, rootKnown = false;
  UINT heapCount = 0;
  std::array<ID3D12DescriptorHeap*, 2> heaps{};
  ID3D12RootSignature* graphicsRoot = nullptr;
  ID3D12RootSignature* computeRoot = nullptr;
  uint64_t computeTableMask=0;
  std::array<D3D12_GPU_DESCRIPTOR_HANDLE,64> computeTables{};
  uint64_t tableMask = 0;
  std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 64> tables{};
  std::array<D3D12_VERTEX_BUFFER_VIEW,32> vertexBuffers{};
  uint32_t vertexMask=0;
  D3D12_VERTEX_BUFFER_VIEW nativeSlot{};
  bool nativeSlotKnown=false;
  // Recording-local states only: another worker's CPU order is not GPU order.
  struct States {
    bool allKnown = false;
    bool plane0Blocked=false,aliasUnknown=false;
    D3D12_RESOURCE_STATES all{};
    uint64_t vrsIdentity=0;
    uint64_t vrsTransition=0;
    std::unordered_map<UINT, D3D12_RESOURCE_STATES> subresources;
  };
  std::unordered_map<ID3D12Resource*, States> states;
};
// Command-list state belongs to a recording, not to the thread currently
// recording it. Keep stable entries across worker hand-offs; retaining the COM
// identity prevents pointer reuse. Unused pins are reclaimed before arming and
// before declaring the registry full: 256 slots bound LIVE lists, not the session.
// Reset starts a new recording generation.
struct TrackedList { ComPtr<ID3D12GraphicsCommandList> pin; Binding binding; };
std::mutex g_bindingsMutex;
std::array<TrackedList,256> g_bindings;
std::atomic<uint64_t> g_recordingGeneration{0};
std::atomic<bool> g_registryFull{false};
std::atomic<uint32_t> g_bindingFailure{0};
void bindingFailure(uint32_t reason) {
  uint32_t empty=0;g_bindingFailure.compare_exchange_strong(empty,reason);
}
std::atomic<uint64_t> g_stateEntries{0};
constexpr uint64_t MaxStateEntries=131072;
bool reserveStateEntry() {
  auto count=g_stateEntries.load();
  while(count<MaxStateEntries){if(g_stateEntries.compare_exchange_weak(count,count+1))return true;}
  return false;
}
void forgetStates(Binding& b) {
  uint64_t count=b.states.size();for(const auto& item:b.states)count+=item.second.subresources.size();
  g_stateEntries.fetch_sub(count);b.states={};
}
void forgetSubresources(Binding::States& s) {
  g_stateEntries.fetch_sub(s.subresources.size());s.subresources={};
}

// Our pin protects identity while recording. Sweep only objects for which the
// host is the sole remaining owner, as pso::frame_tick already does for PSOs.
// AddRef/Release cannot destroy a pinned object. Final releases happen after
// unlocking, so destruction never runs under the registry mutex.
void reclaimBindings() {
  std::array<ComPtr<ID3D12GraphicsCommandList>,256> unused;
  size_t count=0,live=0;
  {
    std::lock_guard lock(g_bindingsMutex);
    for(auto& entry:g_bindings)if(entry.pin) {
      entry.pin->AddRef();
      if(entry.pin->Release()!=1){++live;continue;}
      forgetStates(entry.binding);entry.binding={};
      unused[count++].Attach(entry.pin.Detach());
    }
    // Reaching capacity is valid; only a failed NEW registration sets full.
    if(live<g_bindings.size())g_registryFull=false;
  }
}
Binding& binding(ID3D12GraphicsCommandList* list) {
  // A newly seen list may arrive after 256 earlier lists have been destroyed
  // by the game. Reclaim their pins, never a live list's recording history.
  for(unsigned attempt=0;attempt<2;++attempt) {
    {
      std::lock_guard lock(g_bindingsMutex);
      for(auto& e:g_bindings)if(e.pin.Get()==list && list)return e.binding;
      for(auto& e:g_bindings)if(!e.pin && list) {
        e.pin=list;e.binding.list=list;e.binding.generation=++g_recordingGeneration;return e.binding;
      }
      if(attempt || !list) {
        g_registryFull=true;bindingFailure(RG_DEPTH_AUDIT_LIST_REGISTRY_FULL);break;
      }
    }
    reclaimBindings();
  }
  thread_local Binding unavailable;forgetStates(unavailable);unavailable={};return unavailable;
}
using OmFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*,
                                      BOOL, const D3D12_CPU_DESCRIPTOR_HANDLE*);
using BlendFactorFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,const FLOAT*);
using StencilRefFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,UINT);
using StencilRefsFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList8*,UINT,UINT);
BlendFactorFn g_blendFactor=nullptr;StencilRefFn g_stencilRef=nullptr;StencilRefsFn g_stencilRefs=nullptr;
bool g_list8=false,g_untrackedList8=false;
using ShadingRateFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList5*,D3D12_SHADING_RATE,const D3D12_SHADING_RATE_COMBINER*);
using ShadingRateImageFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList5*,ID3D12Resource*);
ShadingRateFn g_shadingRate=nullptr;
ShadingRateImageFn g_shadingRateImage=nullptr;
bool g_list5=false,g_untrackedList6=false,g_untrackedList9=false,g_untrackedList10=false;
bool g_list6=false,g_list10=false;
bool g_list7=false,g_untrackedList7=false;
vrs_map::EnhancedBarrierFn g_enhancedBarrier=nullptr;
constexpr GUID VrsImageKey{0x2fcdd7f1,0x821b,0x49b8,{0xb7,0xa0,0x27,0xd4,0x9f,0x9d,0x6a,0xe9}};
std::mutex g_vrsIdentityMutex;
uint64_t g_vrsImageSerial=0;

bool knownShadingRate(uint32_t rate) noexcept {
  return rate==D3D12_SHADING_RATE_1X1 || rate==D3D12_SHADING_RATE_1X2 || rate==D3D12_SHADING_RATE_2X1 ||
         rate==D3D12_SHADING_RATE_2X2 || rate==D3D12_SHADING_RATE_2X4 || rate==D3D12_SHADING_RATE_4X2 ||
         rate==D3D12_SHADING_RATE_4X4;
}
uint64_t vrsImageIdentity(ID3D12Resource* image) noexcept {
  if (!image) return 0;
  static const uint64_t session=[] {
    uint64_t value=0;
    return BCryptGenRandom(nullptr,reinterpret_cast<PUCHAR>(&value),sizeof(value),BCRYPT_USE_SYSTEM_PREFERRED_RNG)==0?value:0;
  }();
  if (!session) return 0;
  std::lock_guard lock(g_vrsIdentityMutex);
  struct Marker {uint64_t session,id;} marker{};
  UINT bytes=sizeof(marker);
  if (SUCCEEDED(image->GetPrivateData(VrsImageKey,&bytes,&marker)) && bytes==sizeof(marker) &&
      marker.session==session && marker.id) return marker.id;
  if (g_vrsImageSerial==UINT64_MAX) return 0;
  marker={session,++g_vrsImageSerial};
  return SUCCEEDED(image->SetPrivateData(VrsImageKey,sizeof(marker),&marker))?marker.id:0;
}
void STDMETHODCALLTYPE shadingRate(ID3D12GraphicsCommandList5* list,D3D12_SHADING_RATE rate,const D3D12_SHADING_RATE_COMBINER* combiners) {
  auto& vrs=binding(list).vrs;
  vrs.flags&=~(RG_VRS_RATE_KNOWN|RG_VRS_COMBINERS_KNOWN);
  vrs.base_rate=0;vrs.combiners[0]=vrs.combiners[1]=0;
  if (knownShadingRate(uint32_t(rate))) {vrs.flags|=RG_VRS_RATE_KNOWN;vrs.base_rate=uint32_t(rate);}
  if (combiners && uint32_t(combiners[0])<=D3D12_SHADING_RATE_COMBINER_SUM && uint32_t(combiners[1])<=D3D12_SHADING_RATE_COMBINER_SUM) {
    vrs.flags|=RG_VRS_COMBINERS_KNOWN;
    vrs.combiners[0]=uint32_t(combiners[0]);vrs.combiners[1]=uint32_t(combiners[1]);
  }
  g_shadingRate(list,rate,combiners);
}
void STDMETHODCALLTYPE shadingRateImage(ID3D12GraphicsCommandList5* list,ID3D12Resource* image) {
  auto& b=binding(list);auto& vrs=b.vrs;
  vrs.flags=(vrs.flags&~RG_VRS_IMAGE_PRESENT)|RG_VRS_IMAGE_KNOWN;
  if (image) vrs.flags|=RG_VRS_IMAGE_PRESENT;
  vrs.image_resource_id=vrsImageIdentity(image);
  b.vrsNativeSetter=reinterpret_cast<uintptr_t>(_ReturnAddress())-g_base==e250::VrsImageSetterReturn;
  b.vrsImage.Reset();b.vrsImageFrame=0;
  const auto frame=g_vrsMapFrame.load(std::memory_order_relaxed);
  if (image && vrs.image_resource_id && frame && frame==gpu_assets::current_frame()) {
    b.vrsImage=image;b.vrsImageFrame=frame;
  }
  g_shadingRateImage(list,image);
}
void STDMETHODCALLTYPE enhancedBarrier(ID3D12GraphicsCommandList7* list,UINT count,const D3D12_BARRIER_GROUP* groups) {
  // We have not audited enhanced layout transitions for these resources. A
  // recording containing any such barrier cannot prove a VRS copy state.
  binding(list).vrsEnhancedBarrier=true;
  if (count) noteTransparentWriter(list,false);
  g_enhancedBarrier(list,count,groups);
}
bool sameList5(ID3D12GraphicsCommandList* list) {
  ComPtr<ID3D12GraphicsCommandList5> extended;
  return SUCCEEDED(list->QueryInterface(IID_PPV_ARGS(&extended))) && extended.Get()==reinterpret_cast<ID3D12GraphicsCommandList5*>(list);
}
void installVrsHooks(void** vt) noexcept {
  g_shadingRate=reinterpret_cast<ShadingRateFn>(vt[77]);
  g_shadingRateImage=reinterpret_cast<ShadingRateImageFn>(vt[78]);
  vt[77]=reinterpret_cast<void*>(&shadingRate);vt[78]=reinterpret_cast<void*>(&shadingRateImage);
}
void uninstallVrsHooks(void** vt) noexcept {
  if (vt[77]==reinterpret_cast<void*>(&shadingRate)) vt[77]=reinterpret_cast<void*>(g_shadingRate);
  if (vt[78]==reinterpret_cast<void*>(&shadingRateImage)) vt[78]=reinterpret_cast<void*>(g_shadingRateImage);
}
using ViewportFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_VIEWPORT*);
using ResetFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12CommandAllocator*,
                                            ID3D12PipelineState*);
using ClearFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12PipelineState*);
using QueryFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12QueryHeap*, D3D12_QUERY_TYPE,
                                         UINT);
using BarrierFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
using HeapsFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, ID3D12DescriptorHeap* const*);
using GraphicsRootFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12RootSignature*);
using GraphicsTableFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_DESCRIPTOR_HANDLE);
using BundleFn = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, ID3D12GraphicsCommandList*);
using PipelineFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12PipelineState*);
using Pipeline1Fn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12StateObject*);
using TopologyFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,D3D12_PRIMITIVE_TOPOLOGY);
PipelineFn g_pipeline=nullptr;Pipeline1Fn g_pipeline1=nullptr;TopologyFn g_topology=nullptr;
bool g_extendedList=false;
void STDMETHODCALLTYPE pipeline(ID3D12GraphicsCommandList* list,ID3D12PipelineState* p) {
  auto& b=binding(list);b.pipeline=p;b.pipelineKnown=p!=nullptr;g_pipeline(list,p);
}
void STDMETHODCALLTYPE pipeline1(ID3D12GraphicsCommandList* list,ID3D12StateObject* p) {
  binding(list).pipelineKnown=false;g_pipeline1(list,p);
}
void STDMETHODCALLTYPE topology(ID3D12GraphicsCommandList* list,D3D12_PRIMITIVE_TOPOLOGY t) {
  auto& b=binding(list);b.topology=t;b.topologyKnown=true;g_topology(list,t);
}
void** g_vt = nullptr;
OmFn g_om = nullptr;
ViewportFn g_viewport = nullptr;
using ScissorFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,UINT,const D3D12_RECT*);
ScissorFn g_scissor=nullptr;
void STDMETHODCALLTYPE scissors(ID3D12GraphicsCommandList* list,UINT count,const D3D12_RECT* rects) {
  auto& b=binding(list);b.scissorKnown=count==1 && rects;if(b.scissorKnown)b.scissor=*rects;
  g_scissor(list,count,rects);
}
ResetFn g_reset = nullptr;
ClearFn g_clear = nullptr;
QueryFn g_bq = nullptr, g_eq = nullptr;
BarrierFn g_barrier = nullptr;
HeapsFn g_heaps = nullptr;
GraphicsRootFn g_graphicsRoot = nullptr,g_computeRoot=nullptr;
GraphicsTableFn g_graphicsTable = nullptr,g_computeTable=nullptr;
BundleFn g_bundle = nullptr;
using PredicationFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12Resource*,UINT64,D3D12_PREDICATION_OP);
PredicationFn g_predication=nullptr;
void STDMETHODCALLTYPE predication(ID3D12GraphicsCommandList* l,ID3D12Resource* res,UINT64 off,D3D12_PREDICATION_OP op) {
  auto& b=binding(l);b.predicationKnown=true;b.predicated=res!=nullptr;g_predication(l,res,off,op);
}
using VertexBuffersFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,UINT,UINT,const D3D12_VERTEX_BUFFER_VIEW*);
VertexBuffersFn g_vertexBuffers=nullptr;
void STDMETHODCALLTYPE vertexBuffers(ID3D12GraphicsCommandList* l,UINT start,UINT count,const D3D12_VERTEX_BUFFER_VIEW* views) {
  auto& b=binding(l);
  if (start <= native_id_capture::LabelSlot && count > native_id_capture::LabelSlot - start) {
    b.nativeSlotKnown = count <= 32 - start && views;
    if (b.nativeSlotKnown) b.nativeSlot = views[native_id_capture::LabelSlot - start];
  }
  if(start<=32 && count<=32-start && views) for(UINT i=0;i<count;++i) {
    b.vertexBuffers[start+i]=views[i]; b.vertexMask|=1u<<(start+i);
  } else b.vertexMask=0;
  g_vertexBuffers(l,start,count,views);
}
std::mutex g_hookMutex;
// Freeze descriptor metadata and the actual descriptor bytes together. Device
// proxy methods may enter the native hook on the same thread.
std::recursive_mutex g_nativeDescriptorMutex;
std::atomic<bool> g_hooksReady{false};
using CopySimpleFn = native_id_capture::CopyDescriptor;
thread_local bool g_copyPrivateDescriptors = false;
void STDMETHODCALLTYPE copyPrivateDescriptor(ID3D12Device* device, UINT count, D3D12_CPU_DESCRIPTOR_HANDLE dst,
    D3D12_CPU_DESCRIPTOR_HANDLE src, D3D12_DESCRIPTOR_HEAP_TYPE type) {
  const bool previous = std::exchange(g_copyPrivateDescriptors,true);
  device->CopyDescriptorsSimple(count,dst,src,type);
  g_copyPrivateDescriptors = previous;
  if (g_materialProbeFrame.load(std::memory_order_relaxed) &&
      (type==D3D12_DESCRIPTOR_HEAP_TYPE_RTV || type==D3D12_DESCRIPTOR_HEAP_TYPE_DSV)) {
    // The private OM descriptors actually consumed by the game need their
    // own revisions, independent of the original CPU slots that can be reused.
    const auto identity=renderer_id_probe::device_identity(device);
    const auto stride=device->GetDescriptorHandleIncrementSize(type);
    if (identity && stride) for (UINT i=0;i<count;++i)
      renderer_id_probe::copy(identity,type,dst.ptr+SIZE_T(i)*stride,src.ptr+SIZE_T(i)*stride);
  }
}

constexpr uint32_t bindingCheck(unsigned index) { return 1u << index; }
static_assert(RG_ID_BINDING_COUNT <= 32);

uint32_t nativeIdViewChecks(const rg_renderer_probe_view& target, uint32_t format, bool depth) {
  uint32_t checks = 0;
  if (target.format != format)
    checks |= bindingCheck(depth ? RG_ID_BINDING_DSV_FORMAT : RG_ID_BINDING_RTV_FORMAT);
  if (target.width != g_info.width || target.height != g_info.height)
    checks |= bindingCheck(depth ? RG_ID_BINDING_DSV_EXTENT : RG_ID_BINDING_RTV_EXTENT);
  if (target.samples != 1 || target.mip != 0 || target.first_slice != 0 || target.slices != 1)
    checks |= bindingCheck(depth ? RG_ID_BINDING_DSV_SUBRESOURCE : RG_ID_BINDING_RTV_SUBRESOURCE);
  return checks;
}

uint32_t freezeNativeTargets(Binding& b, uint64_t frame, const D3D12_CPU_DESCRIPTOR_HANDLE* rt,
                             const D3D12_CPU_DESCRIPTOR_HANDLE* ds) {
  auto& checks = b.nativeTargetChecks;
  if (!b.known) checks |= bindingCheck(RG_ID_BINDING_OM_UNKNOWN);
  if (!ds) checks |= bindingCheck(RG_ID_BINDING_DSV_UNBOUND);
  if (b.count != 3 && b.count != 4) checks |= bindingCheck(RG_ID_BINDING_RTV_COUNT);
  // Caller holds g_mutex and g_nativeDescriptorMutex through the actual OM.
  if (frame != b.probeBindingFrame || frame != native_id_capture::frame() || frame != gpu_assets::current_frame())
    checks |= bindingCheck(RG_ID_BINDING_WRONG_FRAME);
  if (!g_info.graph_validated) checks |= bindingCheck(RG_ID_BINDING_GRAPH_UNVERIFIED);
  const auto& targets = b.probeTargets;
  constexpr std::array<DXGI_FORMAT,4> formats{DXGI_FORMAT_R10G10B10A2_UNORM,DXGI_FORMAT_R10G10B10A2_UNORM,
                                            DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R16G16B16A16_FLOAT};
  if (!targets.rangeKnown) checks |= bindingCheck(RG_ID_BINDING_RTV_RANGE_UNKNOWN);
  if (targets.count == b.count && b.count <= formats.size()) {
    for (UINT i = 0; i < b.count; ++i) {
      if (!targets.rangeKnown && i) break;
      if (!(targets.knownMask & (1u << i)) || !targets.color[i].resource_id)
        checks |= bindingCheck((targets.heapMask & (1u << i) ? RG_ID_BINDING_RTV0_UNOBSERVED
                                                            : RG_ID_BINDING_RTV0_HEAP_UNKNOWN) + i);
      else
        checks |= nativeIdViewChecks(targets.color[i],formats[i],false);
    }
  }
  if (targets.hasDepth) {
    if (!targets.depth.resource_id)
      checks |= bindingCheck(targets.depthHeapKnown ? RG_ID_BINDING_DSV_UNOBSERVED : RG_ID_BINDING_DSV_HEAP_UNKNOWN);
    else
      checks |= nativeIdViewChecks(targets.depth,DXGI_FORMAT_D32_FLOAT_S8X24_UINT,true);
  }
  if (checks) return RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT;
  if (targets.count != b.count || !targets.hasDepth) {
    checks = bindingCheck(RG_ID_BINDING_SNAPSHOT_UNAVAILABLE);
    return RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT;
  }
  // The actual engine bind uses these same snapshots. Later descriptor reuse
  // cannot retarget either the instrumented draw or the restored binding.
  const auto result = native_id_capture::freeze_targets(b.count,rt,b.range,*ds,&copyPrivateDescriptor,b.nativeTargets);
  if (result) checks = bindingCheck(result == RG_RENDERER_ID_SKIP_TARGET_BINDING_LIMIT
      ? RG_ID_BINDING_TARGET_LIMIT : RG_ID_BINDING_SNAPSHOT_UNAVAILABLE);
  return result;
}

bool freezeTransparentTargets(Binding& b,uint64_t frame,const D3D12_CPU_DESCRIPTOR_HANDLE* rt,
                              const D3D12_CPU_DESCRIPTOR_HANDLE* ds) {
  const auto& t=b.probeTargets;
  if (!g_transparentRtvHeap || !g_transparentDsvHeap || g_transparentOmCount>=TransparentOmCapacity ||
      b.transparentDepth.reason || b.transparentDepth.colorReason || !b.known || b.count!=3 || b.range || !rt || !ds ||
      t.count!=3 || t.knownMask!=5 || !t.boundColors[0].live() || !t.boundColors[2].live() || !t.boundDepth.live() ||
      !t.colorRevision[0] || !t.colorRevision[2] || !t.depthRevision ||
      nativeIdViewChecks(t.color[0],DXGI_FORMAT_R16G16B16A16_FLOAT,false) ||
      nativeIdViewChecks(t.color[2],DXGI_FORMAT_R8_UNORM,false) ||
      nativeIdViewChecks(t.depth,DXGI_FORMAT_D32_FLOAT,true)) return false;
  const auto* setter=render_flow::current_node();
  if (!g_transparentSetters.contains(setter) || b.transparentDepth.node!=setter ||
      b.transparentDepth.frame!=frame || b.transparentDepth.generation!=b.generation) return false;
  const auto rtvStride=g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  const auto dsvStride=g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
  const auto index=g_transparentOmCount++;
  for (UINT i=0;i<3;++i) {
    b.transparentFrozen.colors[i]={g_transparentRtvHeap->GetCPUDescriptorHandleForHeapStart().ptr+SIZE_T(3*index+i)*rtvStride};
    copyPrivateDescriptor(g_device.Get(),1,b.transparentFrozen.colors[i],rt[i],D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
  }
  b.transparentFrozen.depth={g_transparentDsvHeap->GetCPUDescriptorHandleForHeapStart().ptr+SIZE_T(index)*dsvStride};
  copyPrivateDescriptor(g_device.Get(),1,b.transparentFrozen.depth,*ds,D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
  g_transparentOmPins.emplace_back(t.boundColors[0].resource);
  g_transparentOmPins.emplace_back(t.boundColors[2].resource);
  g_transparentOmPins.emplace_back(t.boundDepth.view.resource);
  b.transparentFrozenFrame=frame;
  return true;
}

void STDMETHODCALLTYPE om(ID3D12GraphicsCommandList* l, UINT n, const D3D12_CPU_DESCRIPTOR_HANDLE* rt,
                          BOOL range, const D3D12_CPU_DESCRIPTOR_HANDLE* ds) {
  auto& b = binding(l);
  b.known = n <= 8 && (!n || rt);
  b.count = n;
  b.range = range;
  b.hasDs = ds != nullptr;
  if (ds)
    b.ds = *ds;
  if (b.known && n)
    std::copy_n(rt, range ? 1 : n, b.rt.begin());
  const auto armed = native_id_capture::frame();
  const auto nativeFrame = armed && armed == gpu_assets::current_frame() ? armed : 0;
  b.probeBindingFrame = renderer_id_probe::current_frame();
  if (!b.probeBindingFrame) b.probeBindingFrame = nativeFrame;
  if (!b.probeBindingFrame && (g_captureWork.load() & RG_CAPTURE_MASK)) b.probeBindingFrame = gpu_assets::current_frame();
  b.nativeTargetsFrame = 0;
  b.depthOwnerTargetFrame=0;b.depthOwnerTargetRevision=0;
  b.nativeTargetChecks = 0;
  b.probeTargets = {};
  b.nativeProbeTargets = {};
  b.transparentDepth = {};
  b.transparentFrozenFrame=0;
  const auto transparentFrame=g_transparentMaskFrame.load(std::memory_order_relaxed);
  const bool transparentActive=transparentFrame && transparentFrame==gpu_assets::current_frame();
  if (!nativeFrame && !b.probeBindingFrame && !g_captureWork.load() && !g_traceFrame.load()) {
    g_om(l,n,rt,range,ds);
    return;
  }
  // Capture metadata before OM consumes the CPU descriptors. Keep writes
  // serialized through that actual bind (including the private ID copies).
  std::unique_lock captureLock(g_mutex,std::defer_lock);
  if (nativeFrame || transparentActive) captureLock.lock();
  std::lock_guard descriptorLock(g_nativeDescriptorMutex);
  b.probeTargets = renderer_id_probe::targets(l,n,rt,range,ds);
  if ((g_captureWork.load(std::memory_order_relaxed)&(RG_CAPTURE_COVERAGE_DIAGNOSTICS|RG_CAPTURE_TRANSPARENT_MASK)) && b.probeBindingFrame && b.generation && ds) {
    const auto& targets=b.probeTargets;
    b.transparentDepth=render_flow::transparent_depth_om(b.probeBindingFrame,l,b.generation,_ReturnAddress(),n,range!=FALSE,rt,ds,
        targets.boundDepth.live()?targets.boundDepth.view.resource:nullptr,targets.depthRevision,
        targets.boundColor0.live()?targets.boundColor0.resource:nullptr,targets.colorRevision[0]);
  }
  if (transparentActive && b.probeBindingFrame==transparentFrame && g_info.graph_validated &&
      freezeTransparentTargets(b,transparentFrame,rt,ds)) {
    g_om(l,n,b.transparentFrozen.colors.data(),FALSE,&b.transparentFrozen.depth);
    return;
  }
  if (nativeFrame) {
    b.nativeTargetsReason = freezeNativeTargets(b,nativeFrame,rt,ds);
    captureLock.unlock();
    if (b.nativeTargetsReason == RG_RENDERER_ID_SKIP_NONE) {
      b.nativeTargetsFrame = nativeFrame;
      if (g_materialProbeFrame.load(std::memory_order_relaxed)==nativeFrame)
        b.nativeProbeTargets=renderer_id_probe::targets(l,n,b.nativeTargets.colors.data(),FALSE,&b.nativeTargets.depth);
      g_om(l,n,n?b.nativeTargets.colors.data():nullptr,FALSE,&b.nativeTargets.depth);
      return;
    }
  }
  g_om(l, n, rt, range, ds);
}
// For legacy replay, require that the original CPU descriptors still contain
// the observed slots before changing OM. The caller holds the descriptor lock
// through replay and restoration. ID replay already uses private snapshots.
bool outputMergerRestorable(ID3D12GraphicsCommandList* l, const Binding& b) {
  if (!b.known) return false;
  if (b.nativeTargetsFrame) return b.nativeTargetsFrame==g_info.frame &&
      b.nativeTargetsFrame==native_id_capture::frame() && b.nativeTargetsFrame==gpu_assets::current_frame();
  const auto current=renderer_id_probe::targets(l,b.count,b.count?b.rt.data():nullptr,b.range,b.hasDs?&b.ds:nullptr);
  for (UINT i=0;i<b.count;++i)
    if (!current.colorRevision[i] || current.colorRevision[i]!=b.probeTargets.colorRevision[i]) return false;
  return !b.hasDs || (current.depthRevision && current.depthRevision==b.probeTargets.depthRevision);
}
void restoreOutputMerger(ID3D12GraphicsCommandList* l, const Binding& b) {
  if (b.nativeTargetsFrame)
    g_om(l,b.count,b.count?b.nativeTargets.colors.data():nullptr,FALSE,&b.nativeTargets.depth);
  else
    g_om(l,b.count,b.count?b.rt.data():nullptr,b.range,b.hasDs?&b.ds:nullptr);
}
void STDMETHODCALLTYPE viewport(ID3D12GraphicsCommandList* l, UINT count, const D3D12_VIEWPORT* values) {
  auto& b = binding(l);
  b.viewportKnown = count == 1 && values;
  if (b.viewportKnown)
    b.viewport = *values;
  g_viewport(l, count, values);
}
void STDMETHODCALLTYPE heaps(ID3D12GraphicsCommandList* l, UINT count, ID3D12DescriptorHeap* const* values) {
  auto& b = binding(l);
  const bool valid = count <= 2 && (!count || values);
  bool changed = !b.heapsKnown || !valid || count != b.heapCount;
  if (valid && !changed) for (UINT i=0;i<count;++i) changed |= b.heaps[i] != values[i];
  if (changed){b.tableMask=0;b.computeTableMask=0;}
  b.heapsKnown = valid; b.heapCount = valid ? count : 0;
  if (valid && count) std::copy_n(values,count,b.heaps.begin());
  g_heaps(l,count,values);
}
void STDMETHODCALLTYPE graphicsRoot(ID3D12GraphicsCommandList* l, ID3D12RootSignature* root) {
  auto& b=binding(l);
  if (!b.rootKnown || b.graphicsRoot!=root) b.tableMask=0;
  b.rootKnown=true; b.graphicsRoot=root;
  g_graphicsRoot(l,root);
}
void STDMETHODCALLTYPE graphicsTable(ID3D12GraphicsCommandList* l, UINT index, D3D12_GPU_DESCRIPTOR_HANDLE table) {
  auto& b=binding(l);
  if (index<64 && b.rootKnown && b.heapsKnown) { b.tables[index]=table; b.tableMask|=uint64_t(1)<<index; }
  g_graphicsTable(l,index,table);
}
void STDMETHODCALLTYPE computeRoot(ID3D12GraphicsCommandList* list,ID3D12RootSignature* root) {
  auto& b=binding(list);if(!b.computeRootKnown || b.computeRoot!=root)b.computeTableMask=0;
  b.computeRootKnown=true;b.computeRoot=root;g_computeRoot(list,root);
}
void STDMETHODCALLTYPE computeTable(ID3D12GraphicsCommandList* list,UINT index,D3D12_GPU_DESCRIPTOR_HANDLE table) {
  auto& b=binding(list);if(index<64 && b.computeRootKnown && b.heapsKnown){b.computeTables[index]=table;b.computeTableMask|=uint64_t(1)<<index;}
  g_computeTable(list,index,table);
}
void STDMETHODCALLTYPE blendFactor(ID3D12GraphicsCommandList* list,const FLOAT* values) {
  auto& b=binding(list);b.blendFactorKnown=values!=nullptr;
  if (b.blendFactorKnown) std::memcpy(b.blendFactorBits.data(),values,sizeof(b.blendFactorBits));
  g_blendFactor(list,values);
}
void STDMETHODCALLTYPE stencilRef(ID3D12GraphicsCommandList* list,UINT value) {
  auto& b=binding(list);b.stencilRefKnown=true;b.stencilFrontRef=value;b.stencilBackRef=value;
  g_stencilRef(list,value);
}
void STDMETHODCALLTYPE stencilRefs(ID3D12GraphicsCommandList8* list,UINT front,UINT back) {
  auto& b=binding(list);b.stencilRefKnown=true;b.stencilFrontRef=front;b.stencilBackRef=back;
  g_stencilRefs(list,front,back);
}
void STDMETHODCALLTYPE bundle(ID3D12GraphicsCommandList* l, ID3D12GraphicsCommandList* commands) {
  if (t_materialDraw.depth && !g_privateDepthWork) t_materialDraw.invalid=true;
  noteTransparentWriter(l,false);
  g_bundle(l,commands);
  traceDepthCommand(l,nullptr,9);
  // A bundle can change inherited graphics-root state. Do not restore stale
  // parent-list arguments after it; require explicit engine bindings again.
  auto& b=binding(l); b.rootKnown=false; b.tableMask=0; b.vertexMask=0;b.predicationKnown=false;b.nativeSlotKnown=false;
  b.pipelineKnown=false;b.topologyKnown=false;b.heapsKnown=false;b.blendFactorKnown=false;b.stencilRefKnown=false;
  b.vrs={};b.vrsImage.Reset();b.vrsImageFrame=0;b.vrsNativeSetter=false;
  b.computeRootKnown=false;b.computeTableMask=0;b.recordingStartKnown=false;
  b.probeBindingFrame=0;
  b.transparentDepth={};
}
HRESULT STDMETHODCALLTYPE reset(ID3D12GraphicsCommandList* l, ID3D12CommandAllocator* a,
                                ID3D12PipelineState* p) {
  auto& b=binding(l);forgetStates(b);b={};b.list=l;b.generation=++g_recordingGeneration;
  const auto result=g_reset(l,a,p);
  if(SUCCEEDED(result)){b.recordingStartKnown=true;b.predicationKnown=true;b.queriesKnown=true;b.nativeSlotKnown=true;b.pipeline=p;b.pipelineKnown=p!=nullptr;}
  return result;
}
void STDMETHODCALLTYPE clear(ID3D12GraphicsCommandList* l, ID3D12PipelineState* p) {
  // ClearState resets bindings, NOT resource states or the recording lifetime.
  auto& b=binding(l);auto states=std::move(b.states);auto queries=std::move(b.activeQueries);const bool queriesKnown=b.queriesKnown;const auto generation=b.generation;const auto invalidated=b.stateHistoryInvalidated;const auto alias=b.wildcardAliasHistory;const bool enhanced=b.vrsEnhancedBarrier;
  b={};b.list=l;b.generation=generation;b.states=std::move(states);b.activeQueries=std::move(queries);b.queries=UINT(b.activeQueries.size());b.queriesKnown=queriesKnown;b.predicationKnown=true;b.stateHistoryInvalidated=invalidated;b.wildcardAliasHistory=alias;b.recordingStartKnown=true;b.pipeline=p;b.pipelineKnown=p!=nullptr;
  b.nativeSlotKnown=true;
  b.vrsEnhancedBarrier=enhanced;
  g_clear(l,p);
}
void STDMETHODCALLTYPE bq(ID3D12GraphicsCommandList* l, ID3D12QueryHeap* h, D3D12_QUERY_TYPE t, UINT i) {
  auto& b=binding(l);const std::array<uint64_t,3> key={uint64_t(reinterpret_cast<uintptr_t>(h)),uint64_t(t),i};
  try {
    if(t==D3D12_QUERY_TYPE_TIMESTAMP || b.activeQueries.size()>=128 ||
       std::find(b.activeQueries.begin(),b.activeQueries.end(),key)!=b.activeQueries.end())b.queriesKnown=false;
    else b.activeQueries.push_back(key);
    b.queries=UINT(b.activeQueries.size());
  }catch(...){b.queriesKnown=false;}
  g_bq(l,h,t,i);
}
void STDMETHODCALLTYPE eq(ID3D12GraphicsCommandList* l, ID3D12QueryHeap* h, D3D12_QUERY_TYPE t, UINT i) {
  auto& b=binding(l);const std::array<uint64_t,3> key={uint64_t(reinterpret_cast<uintptr_t>(h)),uint64_t(t),i};
  const auto found=std::find(b.activeQueries.begin(),b.activeQueries.end(),key);
  if(found!=b.activeQueries.end())b.activeQueries.erase(found);
  else if(t!=D3D12_QUERY_TYPE_TIMESTAMP)b.queriesKnown=false;
  b.queries=UINT(b.activeQueries.size());g_eq(l,h,t,i);
}

// DSVs and SRVs share the heap- and resource-lifetime registry in renderer_id_probe.

void traceDepthCommand(ID3D12GraphicsCommandList* list,ID3D12Resource* resource,uint32_t kind,uint32_t sub,uint32_t detail) {
  const auto frame=g_traceFrame.load();if(!frame || g_privateDepthWork || gpu_assets::current_frame()!=frame)return;
  if(resource && !(resource->GetDesc().Flags&D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL))return;
  const auto& b=binding(list);
  std::lock_guard lock(g_traceMutex);
  if(g_traceFrame!=frame || !g_traceEntries)return;
  if(g_traceCount==DepthTraceCapacity){g_traceOverflow=true;return;}
  if(resource) {
    bool pinned=false;for(size_t i=0;i<g_traceResourceCount;++i)if(g_traceResources[i].Get()==resource){pinned=true;break;}
    if(!pinned){if(g_traceResourceCount==g_traceResources.size()){g_traceOverflow=true;return;}g_traceResources[g_traceResourceCount++]=resource;}
  }
  auto& e=g_traceEntries[g_traceCount++];e.resource=resource;e.node=render_flow::current_node();
  auto& d=e.data;d.record_id=g_traceCount;d.list_id=b.generation;d.recording_generation=b.generation;
  d.kind=kind;d.subresource=sub;d.detail=detail;d.graph_node=d.submission_rank=d.member_order=UINT32_MAX;
  uint32_t view=UINT32_MAX;uint64_t hash=0;render_flow::owner_context(&view,&hash);d.view=view;d.node_hash=hash;
  // Unknown PSO is not evidence of a non-writing draw.
  d.depth_write=0;d.viewport_known=b.viewportKnown;d.scissor_known=b.scissorKnown;
  if(b.viewportKnown)std::memcpy(d.viewport,&b.viewport,sizeof(d.viewport));
  if(b.scissorKnown)std::memcpy(d.scissor,&b.scissor,sizeof(d.scissor));
  graph_probe::PsoShaders shaders{};
  if((kind==1 || kind==2) && b.recordingStartKnown && b.pipelineKnown && graph_probe::pso_shaders(b.pipeline,&shaders)) {
    d.depth_write=shaders.depth_write;d.depth_func=shaders.depth_func;
    d.shader_hash_known_mask=shaders.has&3;
    if(shaders.has&(1u<<RG_STAGE_VS))std::memcpy(d.vs_hash,shaders.h[RG_STAGE_VS],16);
    if(shaders.has&(1u<<RG_STAGE_PS))std::memcpy(d.ps_hash,shaders.h[RG_STAGE_PS],16);
  }
  if(kind==100)g_traceProducer=d.record_id;
  if(kind==101)g_traceSnapshot=d.record_id;
}
void traceDepthDraw(ID3D12GraphicsCommandList* list,uint32_t kind) {
  if(!g_traceFrame.load() || g_privateDepthWork)return;
  const auto& b=binding(list);
  const auto& depth=b.probeTargets.boundDepth;
  const auto& view=depth.view;
  const bool found=b.known && b.hasDs && depth.live();
  if(found && !(view.desc.Flags&D3D12_DSV_FLAG_READ_ONLY_DEPTH))traceDepthCommand(list,view.resource,kind,0,uint32_t(view.desc.Flags));
  else if(!b.known || (b.hasDs && !found))traceDepthCommand(list,nullptr,kind,UINT32_MAX,1);
}
using DrawFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,UINT,UINT,UINT,UINT);
using DispatchFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,UINT,UINT,UINT);
using DispatchRaysFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList4*,const D3D12_DISPATCH_RAYS_DESC*);
using DispatchMeshFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList6*,UINT,UINT,UINT);
using DispatchGraphFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList10*,const D3D12_DISPATCH_GRAPH_DESC*);
using ClearRtvFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,D3D12_CPU_DESCRIPTOR_HANDLE,const FLOAT*,UINT,const D3D12_RECT*);
using ClearUavUintFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,D3D12_GPU_DESCRIPTOR_HANDLE,D3D12_CPU_DESCRIPTOR_HANDLE,ID3D12Resource*,const UINT*,UINT,const D3D12_RECT*);
using ClearUavFloatFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,D3D12_GPU_DESCRIPTOR_HANDLE,D3D12_CPU_DESCRIPTOR_HANDLE,ID3D12Resource*,const FLOAT*,UINT,const D3D12_RECT*);
using IndexedFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,UINT,UINT,UINT,INT,UINT);
using CopyTextureFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,const D3D12_TEXTURE_COPY_LOCATION*,UINT,UINT,UINT,const D3D12_TEXTURE_COPY_LOCATION*,const D3D12_BOX*);
using CopyResourceFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12Resource*,ID3D12Resource*);
using ResolveFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12Resource*,UINT,ID3D12Resource*,UINT,DXGI_FORMAT);
using ClearDsvFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,D3D12_CPU_DESCRIPTOR_HANDLE,D3D12_CLEAR_FLAGS,FLOAT,UINT8,UINT,const D3D12_RECT*);
using DiscardFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12Resource*,const D3D12_DISCARD_REGION*);
using IndirectFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12CommandSignature*,UINT,ID3D12Resource*,UINT64,ID3D12Resource*,UINT64);
using TilesFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*,ID3D12Resource*,const D3D12_TILED_RESOURCE_COORDINATE*,const D3D12_TILE_REGION_SIZE*,ID3D12Resource*,UINT64,D3D12_TILE_COPY_FLAGS);
using PassBeginFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList4*,UINT,const D3D12_RENDER_PASS_RENDER_TARGET_DESC*,const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC*,D3D12_RENDER_PASS_FLAGS);
using PassEndFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList4*);
using ResolveRegionFn=void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList1*,ID3D12Resource*,UINT,UINT,UINT,ID3D12Resource*,UINT,const D3D12_RECT*,DXGI_FORMAT,D3D12_RESOLVE_MODE);
DrawFn g_traceDraw=nullptr;IndexedFn g_traceIndexed=nullptr;CopyTextureFn g_traceTexture=nullptr;CopyResourceFn g_traceResource=nullptr;
DispatchFn g_transparentDispatch=nullptr;ClearRtvFn g_transparentClearRtv=nullptr;
DispatchRaysFn g_transparentDispatchRays=nullptr;DispatchMeshFn g_transparentDispatchMesh=nullptr;
DispatchGraphFn g_transparentDispatchGraph=nullptr;
ClearUavUintFn g_transparentClearUavUint=nullptr;ClearUavFloatFn g_transparentClearUavFloat=nullptr;
ResolveFn g_traceResolve=nullptr;ClearDsvFn g_traceClear=nullptr;DiscardFn g_traceDiscard=nullptr;IndirectFn g_traceIndirect=nullptr;TilesFn g_traceTiles=nullptr;
PassBeginFn g_tracePassBegin=nullptr;PassEndFn g_tracePassEnd=nullptr;ResolveRegionFn g_traceResolveRegion=nullptr;
struct NativeIdDraw {
  ID3D12PipelineState* original = nullptr;
  D3D12_CPU_DESCRIPTOR_HANDLE depth{};
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE,8> targets{};
  UINT count = 0;
  native_id_capture::StagedDraw staged;
};

bool nativeIdNode(uint64_t frame) {
  uint32_t view = UINT32_MAX;
  uint64_t hash = 0;
  return frame && !g_privateDepthWork && gpu_assets::current_frame() == frame &&
         render_flow::owner_context(&view, &hash) && view == 0;
}

uint32_t noteTransparentWriter(ID3D12GraphicsCommandList* list,bool graphics,ID3D12Resource* resource,bool uavOnly) {
  const auto frame=g_transparentMaskFrame.load(std::memory_order_relaxed);
  if (!frame || g_privateDepthWork || frame!=gpu_assets::current_frame() || !list) return UINT32_MAX;
  const auto node=render_flow::current_node();
  uint32_t rank=UINT32_MAX;
  {
    std::lock_guard writers(g_transparentWriterMutex);
    if (g_transparentCopyRank==UINT32_MAX) return UINT32_MAX;
    const auto found=g_transparentWriterRanks.find(node);
    if (found!=g_transparentWriterRanks.end()) {
      rank=found->second;
      if (rank<g_transparentRank || rank>g_transparentCopyRank) return UINT32_MAX;
    }
  }
  std::array<uint64_t,8> resources{};
  UINT count=1;
  uint64_t generation=0;
  bool knownGraphics=false;
  bool scissorKnown=false;D3D12_RECT scissor{};
  if (!graphics && resource) resources[0]=renderer_id_probe::resource_identity(resource);
  {
    std::lock_guard tracked(g_bindingsMutex);
    for (const auto& entry:g_bindings) if (entry.pin.Get()==list) {
      const auto& b=entry.binding;
      generation=b.generation;
      if (graphics && b.known && !b.insideRenderPass && b.probeBindingFrame==frame && b.count<=8) {
        knownGraphics=true;count=b.count;
        scissorKnown=b.scissorKnown;scissor=b.scissor;
        for (UINT i=0;i<count;++i) {
          if (b.probeTargets.boundColors[i].live()) resources[i]=b.probeTargets.color[i].resource_id;
          // The verified native transparent OM has an intentional null RTV1.
          else if (i==1 && b.transparentFrozenFrame==frame && !b.transparentDepth.reason) resources[i]=UINT64_MAX;
        }
      }
      break;
    }
  }
  std::lock_guard writers(g_transparentWriterMutex);
  if (g_transparentMaskFrame!=frame || g_transparentWriterOverflow) return UINT32_MAX;
  // The trusted collector's before-wrapper takes the native image on this
  // recording. Observe other wrappers recorded before it, and treat writes
  // from a different recording on this graph group as unordered.
  if (node==g_transparentCopyNode && list==g_transparentCopyList && generation && generation==g_transparentCopyGeneration)
    return UINT32_MAX;
  uint32_t first=UINT32_MAX;
  for (UINT i=0;i<count;++i) {
    if (resources[i]==UINT64_MAX) continue;
    if (g_transparentWriters.size()==TransparentWriterCapacity) {g_transparentWriterOverflow=true;return UINT32_MAX;}
    if (i==0) first=uint32_t(g_transparentWriters.size());
    g_transparentWriters.push_back({resources[i],generation,0,node,list,rank,UINT32_MAX,UINT32_MAX,false,uavOnly,
        knownGraphics && scissorKnown && resources[i]!=0,scissor});
  }
  // An OM binding alone does not establish that the shader has no UAV or
  // feedback writes. This potential writer is dismissed only when the
  // original draw is later joined to a structurally qualified PSO, or the
  // actual native colour resource cannot be bound as a UAV.
  if (knownGraphics) {
    if (g_transparentWriters.size()==TransparentWriterCapacity) {g_transparentWriterOverflow=true;return UINT32_MAX;}
    g_transparentWriters.push_back({0,generation,0,node,list,rank,UINT32_MAX,first,false,true});
  }
  return first;
}

void nativeIdSkip(const rg_draw_info& draw) {
  const auto frame = native_id_capture::frame();
  if (!nativeIdNode(frame)) return;
  std::lock_guard lock(g_mutex);
  if (native_id_capture::frame() == frame && gpu_assets::current_frame() == frame) {
    if (g_nativeIdDepthOwnerNodes.contains(render_flow::current_node()))
      native_id_capture::depth_owner_skip(RG_RENDERER_ID_SKIP_DRAW_KIND,draw);
    else if (g_nativeIdNodes.contains(render_flow::current_node()))
      native_id_capture::skip(RG_RENDERER_ID_SKIP_DRAW_KIND,draw,false);
  }
}

bool stageNativeId(ID3D12GraphicsCommandList* list, const rg_draw_info& draw, NativeIdDraw& out) {
  const auto frame = native_id_capture::frame();
  if (!nativeIdNode(frame)) return false;
  std::lock_guard lock(g_mutex);
  if (native_id_capture::frame() != frame || gpu_assets::current_frame() != frame)
    return false;
  const auto node = g_nativeIdNodes.find(render_flow::current_node());
  const bool depthOwner=g_nativeIdDepthOwnerNodes.contains(render_flow::current_node());
  if (!depthOwner && node == g_nativeIdNodes.end()) return false;
  const auto pass=depthOwner?native_id_shader::Pass::DepthPrepass:node->second;
  const bool matched = native_id_capture::consume(draw,list);
  native_id_capture::VariantIdentity variant;
  const auto reject = [&](uint32_t reason, uint32_t limits = 0, uint32_t checks = 0) {
    if (depthOwner) native_id_capture::depth_owner_skip(reason,draw);
    else native_id_capture::skip(reason,draw,matched,variant,limits,checks);
    return false;
  };
  if (!matched) return reject(RG_RENDERER_ID_SKIP_DRAW_UNMATCHED);
  if (list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) return reject(RG_RENDERER_ID_SKIP_COMMAND_LIST);
  Binding* state = nullptr;
  {
    std::lock_guard tracked(g_bindingsMutex);
    for (auto& entry : g_bindings)
      if (entry.pin.Get() == list) { state = &entry.binding; break; }
  }
  if (!state) return reject(RG_RENDERER_ID_SKIP_BINDING,0,bindingCheck(RG_ID_BINDING_LIST_UNTRACKED));
  const auto pso = state->pipelineKnown ? livePso(state->pipeline) : g_psos.end();
  if (pso != g_psos.end()) {
    const auto& p = pso->second;
    variant = {p.nativeIdStamp,p.shaderMask,p.vsHash,p.hash};
    const auto count=(std::min)(p.targetCount,4u);
    variant.writeMasksKnown=(1u<<count)-1u;
    std::copy_n(p.writeMasks.begin(),count,variant.writeMasks.begin());
  }
  if (!state->generation || !state->recordingStartKnown || !state->pipelineKnown)
    return reject(RG_RENDERER_ID_SKIP_RECORDING_STATE);
  if (!state->known)
    return reject(RG_RENDERER_ID_SKIP_BINDING,0,bindingCheck(state->insideRenderPass
        ? RG_ID_BINDING_RENDER_PASS : RG_ID_BINDING_OM_UNKNOWN));
  const bool expectedTargets=depthOwner?state->count==0:(state->count==3 || state->count==4);
  if (!state->hasDs || !expectedTargets)
    return reject(RG_RENDERER_ID_SKIP_BINDING,0,
        (!state->hasDs ? bindingCheck(RG_ID_BINDING_DSV_UNBOUND) : 0) |
        (!expectedTargets ? bindingCheck(RG_ID_BINDING_RTV_COUNT) : 0));
  if (!state->rootKnown || !state->graphicsRoot) return reject(RG_RENDERER_ID_SKIP_ROOT);
  if (!state->nativeSlotKnown || state->nativeSlot.BufferLocation ||
      state->nativeSlot.SizeInBytes || state->nativeSlot.StrideInBytes)
    return reject(RG_RENDERER_ID_SKIP_VERTEX_SLOT);
  if (!state->topologyKnown || state->topology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
    return reject(RG_RENDERER_ID_SKIP_TOPOLOGY);
  if (!state->predicationKnown || state->predicated) return reject(RG_RENDERER_ID_SKIP_PREDICATION);
  if (!state->queriesKnown || state->queries) return reject(RG_RENDERER_ID_SKIP_QUERY);
  if (!state->viewportKnown) return reject(RG_RENDERER_ID_SKIP_VIEWPORT);
  if (!depthOwner && state->nativeTargetsFrame != frame) {
    if (state->probeBindingFrame != frame)
      return reject(RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT,0,bindingCheck(RG_ID_BINDING_WRONG_FRAME));
    const auto checks = state->nativeTargetChecks ? state->nativeTargetChecks : bindingCheck(RG_ID_BINDING_SNAPSHOT_UNAVAILABLE);
    return reject(state->nativeTargetsReason == RG_RENDERER_ID_SKIP_TARGET_BINDING_LIMIT
        ? RG_RENDERER_ID_SKIP_TARGET_BINDING_LIMIT : RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT,0,checks);
  }
  if (pso == g_psos.end()) return reject(state->pipelineKnown && g_psos.contains(state->pipeline) ?
      RG_RENDERER_ID_SKIP_PIPELINE_IDENTITY : RG_RENDERER_ID_SKIP_PIPELINE_UNKNOWN);
  if (!variant.pipelineId) return reject(pso->second.nativeIdStamp ? RG_RENDERER_ID_SKIP_PIPELINE_IDENTITY
                                                                   : RG_RENDERER_ID_SKIP_PIPELINE_UNSUPPORTED);
  if (pso->second.nativeIdLimits)
    return reject(RG_RENDERER_ID_SKIP_PIPELINE_CACHE_LIMIT,pso->second.nativeIdLimits);
  if (!pso->second.nativeId) return reject(RG_RENDERER_ID_SKIP_PIPELINE_UNSUPPORTED);
  if (pso->second.nativeIdRoot != state->graphicsRoot) return reject(RG_RENDERER_ID_SKIP_ROOT);
  if (pso->second.targetCount != state->count)
    return reject(RG_RENDERER_ID_SKIP_TARGET_MISMATCH,0,bindingCheck(RG_ID_BINDING_RTV_COUNT));
  const auto& v = state->viewport;
  if (v.TopLeftX != 0 || v.TopLeftY != 0 || v.Width != float(g_info.width) ||
      v.Height != float(g_info.height) || v.MinDepth != 0 || v.MaxDepth != 1)
    return reject(RG_RENDERER_ID_SKIP_VIEWPORT);
  const auto& targets = state->probeTargets;
  if (depthOwner) {
    // This diagnostic is restricted to the real, writable scene depth and
    // an observed VRS configuration. Never transition the game's DSV here.
    const auto& rate=state->vrs;
    constexpr uint32_t known=RG_VRS_RATE_KNOWN|RG_VRS_COMBINERS_KNOWN;
    if (state->probeBindingFrame!=frame || !targets.boundDepth.live() || !targets.depthRevision ||
        (targets.boundDepth.view.desc.Flags&D3D12_DSV_FLAG_READ_ONLY_DEPTH) ||
        pso->second.depthWriteMask!=D3D12_DEPTH_WRITE_MASK_ALL ||
        !state->scissorKnown || !g_list5 || !sameList5(list) || state->vrsEnhancedBarrier ||
        g_untrackedList6 || g_untrackedList7 || g_untrackedList8 || g_untrackedList9 || g_untrackedList10 ||
        (rate.flags&known)!=known ||
        (rate.combiners[1]!=D3D12_SHADING_RATE_COMBINER_PASSTHROUGH &&
         (!(rate.flags&RG_VRS_IMAGE_KNOWN) || ((rate.flags&RG_VRS_IMAGE_PRESENT) && !rate.image_resource_id))))
      return reject(RG_RENDERER_ID_SKIP_BINDING);
    const auto observed=state->states.find(targets.boundDepth.view.resource);
    if (state->stateHistoryInvalidated || state->wildcardAliasHistory || observed==state->states.end() ||
        observed->second.aliasUnknown || observed->second.plane0Blocked)
      return reject(RG_RENDERER_ID_SKIP_BINDING);
    const auto plane=observed->second.subresources.find(0);
    if ((plane==observed->second.subresources.end() && !observed->second.allKnown) ||
        (plane==observed->second.subresources.end()?observed->second.all:plane->second)!=D3D12_RESOURCE_STATE_DEPTH_WRITE)
      return reject(RG_RENDERER_ID_SKIP_BINDING);
    // Do not change unrelated zero-RT OM calls or consume their snapshot
    // budget. The original slot must still match its observed revision at
    // this specific original draw, before taking the private DSV copy.
    std::lock_guard descriptors(g_nativeDescriptorMutex);
    const auto current=renderer_id_probe::targets(list,0,nullptr,FALSE,&state->ds);
    if (!current.boundDepth.live() || current.depthRevision!=targets.depthRevision ||
        current.depth.resource_id!=targets.depth.resource_id ||
        current.boundDepth.view.resource!=targets.boundDepth.view.resource)
      return reject(RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT);
    if (state->depthOwnerTargetFrame!=frame || state->depthOwnerTargetRevision!=targets.depthRevision) {
      if (const auto reason=native_id_capture::freeze_targets(0,nullptr,FALSE,state->ds,&copyPrivateDescriptor,state->depthOwnerTargets))
        return reject(reason);
      state->depthOwnerTargetFrame=frame;
      state->depthOwnerTargetRevision=targets.depthRevision;
    }
  }
  auto checks = nativeIdViewChecks(targets.depth,pso->second.depthFormat,true);
  for (UINT i = 0; i < state->count; ++i)
    checks |= nativeIdViewChecks(targets.color[i],pso->second.targetFormats[i],false);
  if (checks) return reject(RG_RENDERER_ID_SKIP_TARGET_MISMATCH,0,checks);
  if (const auto reason = native_id_capture::stage(pso->second.nativeId,pass,draw,targets.depth.resource_id,out.staged,variant))
    return reject(reason,0,reason == RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT
        ? bindingCheck(RG_ID_BINDING_SNAPSHOT_UNAVAILABLE) : 0);
  out.original = state->pipeline;
  out.depth = depthOwner?state->depthOwnerTargets.depth:state->nativeTargets.depth;
  out.count = state->count;
  out.targets = depthOwner?state->depthOwnerTargets.colors:state->nativeTargets.colors;
  return true;
}

void STDMETHODCALLTYPE depthDraw(ID3D12GraphicsCommandList* l,UINT a,UINT b,UINT c,UINT d){
  if (t_materialDraw.depth && !g_privateDepthWork) t_materialDraw.invalid=true;
  noteTransparentWriter(l,true);
  if (native_id_capture::frame()) nativeIdSkip({RG_DRAW_INSTANCED,0,a,b,c,0,d});
  g_traceDraw(l,a,b,c,d);traceDepthDraw(l,1);
}
bool sameMaterialDraw(const rg_draw_info& a,const rg_draw_info& b) {
  return a.kind==b.kind && a.flags==b.flags && a.count==b.count && a.instances==b.instances &&
      a.start==b.start && a.base_vertex==b.base_vertex && a.start_instance==b.start_instance;
}
bool materialTextureState(const Binding& binding,ID3D12Resource* resource,D3D12_RESOURCE_STATES& value) {
  const auto state=binding.states.find(resource);
  if (!resource || binding.stateHistoryInvalidated || binding.wildcardAliasHistory || state==binding.states.end() ||
      state->second.aliasUnknown || state->second.plane0Blocked) return false;
  const auto sub=state->second.subresources.find(0);
  if (sub==state->second.subresources.end() && !state->second.allKnown) return false;
  value=sub!=state->second.subresources.end()?sub->second:state->second.all;
  return true;
}
bool materialBindingSnapshot(ID3D12GraphicsCommandList* list,Binding& out) {
  std::lock_guard tracked(g_bindingsMutex);
  for (const auto& entry:g_bindings) if(entry.pin.Get()==list) {out=entry.binding;return true;}
  return false;
}
ID3D12PipelineState* materialBoundPipeline(ID3D12GraphicsCommandList* list) {
  std::lock_guard tracked(g_bindingsMutex);
  for (const auto& entry:g_bindings) if(entry.pin.Get()==list) return entry.binding.pipelineKnown?entry.binding.pipeline:nullptr;
  return nullptr;
}
material_probe::Status materialProbeRequest(ID3D12GraphicsCommandList* list,const Binding& b,uint64_t frame,
                                           material_probe::Request& request) {
  if (!b.generation || !b.recordingStartKnown || !b.pipelineKnown || !b.pipeline || !b.known || b.insideRenderPass ||
      !b.rootKnown || !b.graphicsRoot || !b.heapsKnown || !b.viewportKnown || !b.scissorKnown ||
      !b.predicationKnown || b.predicated || !b.queriesKnown || b.queries || !b.topologyKnown ||
      b.topology!=D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST || b.probeBindingFrame!=frame || !b.count || b.count>8)
    return material_probe::Status::BindingUnknown;
  request.recording_generation=b.generation;request.safe_recording=true;
  request.has_depth=b.hasDs;request.contiguous=b.range!=FALSE;request.colors=b.rt;request.depth=b.ds;
  const renderer_id_probe::Targets* frozen=&b.probeTargets;
  if (b.nativeTargetsFrame==frame) {
    request.contiguous=false;request.colors=b.nativeTargets.colors;request.depth=b.nativeTargets.depth;
    frozen=&b.nativeProbeTargets;
  }
  request.targets=renderer_id_probe::targets(list,b.count,request.colors.data(),request.contiguous,request.has_depth?&request.depth:nullptr);
  request.render_target_state_mask=0;request.depth_state_known=false;
  for (UINT i=0;i<b.count;++i) {
    if (!(request.target_mask&(1u<<i))) continue;
    const auto& original=b.probeTargets.boundColors[i];const auto& current=request.targets.boundColors[i];
    if (!original.live() || !current.live() || original.resource!=current.resource ||
        b.probeTargets.color[i].resource_id!=request.targets.color[i].resource_id ||
        !frozen->boundColors[i].live() || frozen->boundColors[i].resource!=current.resource ||
        !frozen->colorRevision[i] || frozen->colorRevision[i]!=request.targets.colorRevision[i])
      return material_probe::Status::DescriptorChanged;
    D3D12_RESOURCE_STATES state{};
    if (materialTextureState(b,current.resource,state) && state==D3D12_RESOURCE_STATE_RENDER_TARGET) request.render_target_state_mask|=1u<<i;
  }
  if (request.has_depth) {
    if (!request.targets.boundDepth.live() || !b.probeTargets.boundDepth.live() || !frozen->boundDepth.live() ||
        request.targets.boundDepth.view.resource!=b.probeTargets.boundDepth.view.resource ||
        request.targets.boundDepth.view.resource!=frozen->boundDepth.view.resource || !frozen->depthRevision ||
        frozen->depthRevision!=request.targets.depthRevision) return material_probe::Status::DescriptorChanged;
    request.depth_state_known=materialTextureState(b,request.targets.boundDepth.view.resource,request.depth_state);
  }
  return (request.target_mask&request.render_target_state_mask)==request.target_mask?
      material_probe::Status::BeforeRecorded:material_probe::Status::StateUnknown;
}
bool materialTransparentBinding(ID3D12GraphicsCommandList* list,const Binding& binding,const material_probe::Request& request) {
  constexpr auto readStates=D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|
      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_COPY_SOURCE;
  if (!request.depth_state_known || !(request.depth_state&D3D12_RESOURCE_STATE_DEPTH_READ) || (request.depth_state&~readStates) ||
      !request.targets.boundDepth.live() || !(request.targets.boundDepth.view.desc.Flags&D3D12_DSV_FLAG_READ_ONLY_DEPTH) ||
      !request.targets.boundColor0.live()) return false;
  const auto& depth=request.targets.depth;
  if (depth.format!=DXGI_FORMAT_D32_FLOAT || depth.dimension!=D3D12_DSV_DIMENSION_TEXTURE2D ||
      depth.mip!=0 || depth.first_slice!=0 || depth.slices!=1 || depth.samples!=1 ||
      depth.width!=g_info.width || depth.height!=g_info.height) return false;
  render_flow::TransparentDepthIdentity identity{};uint32_t tag=0;rg_depth_state_proof proof{};
  const auto status=render_flow::transparent_depth_source(request.frame,list,request.targets.boundDepth.view.resource,
      request.recording_generation,binding.transparentDepth,request.targets.depthRevision,request.targets.boundColor0.resource,
      request.targets.colorRevision[0],&identity,false,false,&tag,&proof);
  return status==1 && !identity.reason && !identity.color_reason;
}
bool materialProbeJoinBinding(ID3D12GraphicsCommandList* list,const Binding& binding,const MaterialDrawContext& observed) {
  if (!binding.known || !binding.pipelineKnown || binding.pipeline!=observed.pipeline ||
      binding.generation!=observed.request.recording_generation || binding.probeBindingFrame!=observed.request.frame ||
      binding.count!=observed.request.targets.count || binding.hasDs!=observed.request.has_depth) return false;
  const bool frozen=binding.nativeTargetsFrame==observed.request.frame;
  const auto& handles=frozen?binding.nativeTargets.colors:binding.rt;
  const auto depth=frozen?binding.nativeTargets.depth:binding.ds;
  const bool contiguous=!frozen && binding.range!=FALSE;
  if (contiguous!=observed.request.contiguous || (binding.hasDs && depth.ptr!=observed.request.depth.ptr)) return false;
  for (UINT i=0;i<(contiguous?1u:binding.count);++i) if(handles[i].ptr!=observed.request.colors[i].ptr) return false;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  const auto current=renderer_id_probe::targets(list,binding.count,handles.data(),contiguous,binding.hasDs?&depth:nullptr);
  const auto& expected=observed.request.targets;
  if (binding.hasDs && (!current.boundDepth.live() || !expected.boundDepth.live() ||
      current.boundDepth.view.resource!=expected.boundDepth.view.resource || current.depthRevision!=expected.depthRevision)) return false;
  for(UINT i=0;i<binding.count;++i) if(observed.request.target_mask&(1u<<i)) {
    if (!current.boundColors[i].live() || !expected.boundColors[i].live() ||
        current.boundColors[i].resource!=expected.boundColors[i].resource || current.colorRevision[i]!=expected.colorRevision[i] ||
        current.color[i].resource_id!=expected.color[i].resource_id) return false;
  }
  return true;
}
bool nativeComputeTables(const Binding& saved);
void restoreMaterialDepthBindings(ID3D12GraphicsCommandList* list,void* context) noexcept {
  const auto& saved=*static_cast<const Binding*>(context);
  g_heaps(list,saved.heapCount,saved.heapCount?saved.heaps.data():nullptr);
  g_computeRoot(list,saved.computeRootKnown?saved.computeRoot:nullptr);
  for(UINT i=0;i<64;++i)if(saved.computeTableMask&(uint64_t(1)<<i))g_computeTable(list,i,saved.computeTables[i]);
  for(UINT i=0;i<64;++i)if(saved.tableMask&(uint64_t(1)<<i))g_graphicsTable(list,i,saved.tables[i]);
  g_pipeline(list,saved.pipeline);
}
void materialDepthBindings(material_probe::Request& request,Binding& binding) {
  request.depth_bindings={};
  if (!request.depth_roi_requested || !binding.rootKnown || !binding.heapsKnown || !binding.pipelineKnown ||
      !binding.graphicsRoot || !binding.pipeline || !nativeComputeTables(binding) ||
      !g_heaps || !g_computeRoot || !g_computeTable || !g_graphicsTable || !g_pipeline) return;
  const auto* device=*reinterpret_cast<const uint8_t* const*>(g_base+e231::kDeviceData);
  if (!device || binding.graphicsRoot!=*reinterpret_cast<ID3D12RootSignature* const*>(device+e250::DeviceGraphicsRoot)) return;
  request.depth_bindings={g_heaps,g_computeRoot,g_computeTable,g_pipeline,&restoreMaterialDepthBindings,&binding};
}

uint32_t transparentBindingReason(ID3D12GraphicsCommandList* list,const Binding& b,const Pso& p,uint64_t frame) {
  const auto& t=b.probeTargets;
  const auto& v=b.viewport;
  if (!frame || b.probeBindingFrame!=frame || !b.generation || !b.recordingStartKnown ||
      !b.pipelineKnown || !b.known || b.insideRenderPass || !b.predicationKnown || b.predicated || !b.queriesKnown || b.queries)
    return RG_TRANSPARENT_ATTEMPT_RECORDING;
  if (!b.rootKnown || !b.heapsKnown || b.graphicsRoot!=p.nativeIdRoot || !nativeComputeTables(b))
    return RG_TRANSPARENT_ATTEMPT_ROOT;
  if (!b.scissorKnown ||
      !b.viewportKnown || v.TopLeftX!=0 || v.TopLeftY!=0 || v.Width!=float(g_info.width) || v.Height!=float(g_info.height) ||
      v.MinDepth!=0 || v.MaxDepth!=1 || !b.topologyKnown || b.topology!=D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
      !b.recordingStartKnown) return RG_TRANSPARENT_ATTEMPT_RASTER;
  if (b.count!=3 || !b.hasDs || t.count!=3 || t.knownMask!=5 || !t.boundColor0.live() || !t.boundDepth.live() ||
      t.boundDepth.view.desc.Flags!=D3D12_DSV_FLAG_READ_ONLY_DEPTH) return RG_TRANSPARENT_ATTEMPT_TARGETS;
  if (b.transparentDepth.reason || b.transparentDepth.colorReason) return RG_TRANSPARENT_ATTEMPT_FLOW_IDENTITY;
  const auto node=g_transparentNodes.find(render_flow::current_node());
  if (b.transparentFrozenFrame!=frame || node==g_transparentNodes.end() || !node->second.setter ||
      node->second.setter!=b.transparentDepth.node) return RG_TRANSPARENT_ATTEMPT_FROZEN_OM;
  constexpr auto rateFlags=RG_VRS_RATE_KNOWN|RG_VRS_COMBINERS_KNOWN;
  if (!g_list5 || !sameList5(list) || (b.vrs.flags&rateFlags)!=rateFlags || b.vrs.base_rate!=D3D12_SHADING_RATE_1X1 ||
      b.vrs.combiners[0]!=D3D12_SHADING_RATE_COMBINER_PASSTHROUGH || b.vrs.combiners[1]!=D3D12_SHADING_RATE_COMBINER_PASSTHROUGH ||
      g_untrackedList6 || g_untrackedList7 || g_untrackedList8 || g_untrackedList9 || g_untrackedList10 || b.vrsEnhancedBarrier)
    return RG_TRANSPARENT_ATTEMPT_VRS;
  render_flow::TransparentDepthIdentity identity{};uint32_t tag=0;rg_depth_state_proof proof{};
  const auto status=render_flow::transparent_depth_source(frame,list,t.boundDepth.view.resource,b.generation,b.transparentDepth,
      t.depthRevision,t.boundColor0.resource,t.colorRevision[0],&identity,false,false,&tag,&proof);
  return status==1 && !identity.reason && !identity.color_reason?0:RG_TRANSPARENT_ATTEMPT_FLOW_IDENTITY;
}

bool transparentState(ID3D12GraphicsCommandList* list,const Binding& b,uint64_t frame,bool color,
                      rg_depth_state_proof& proof,const rg_depth_state_proof* previous=nullptr) {
  auto* resource=color?b.probeTargets.boundColor0.resource:b.probeTargets.boundDepth.view.resource;
  D3D12_RESOURCE_STATES state{};
  proof={};proof.recording_generation=b.generation;
  if (materialTextureState(b,resource,state)) {
    proof.state_source=1;proof.local_state=uint32_t(state);
    const bool valid=transparent_mask::source_state_valid(proof.local_state,color);
    if (!valid || (previous && (previous->state_source!=1 || previous->local_state!=proof.local_state))) {
      proof.status=3;proof.reason=24;return false;
    }
    proof.status=2;return true;
  }
  // Only a genuinely absent state can use the native tracker. An alias,
  // split barrier, conflicting state or unknown recording is never reseeded.
  if (previous && previous->state_source==1) {proof.status=3;proof.reason=23;return false;}
  if (!noise_recording_untracked(list,b.generation,resource)) {proof.status=3;proof.reason=48;return false;}
  return render_flow::transparent_mask_state(frame,list,resource,b.generation,
      color?b.transparentDepth.colorId:b.transparentDepth.depthId,color,previous?previous->proof_id:0,&proof);
}

rg_transparent_mask_attempt* transparentAttempt() {
  const auto index=t_materialDraw.transparentAttempt;
  return t_materialDraw.transparentFrame==g_transparentMaskFrame && index<g_transparentAttemptRows.size()?
      &g_transparentAttemptRows[index]:nullptr;
}
void transparentAttemptReason(uint32_t reason) {
  if (auto* row=transparentAttempt()) row->reason=reason;
}

void transparentBefore(ID3D12GraphicsCommandList* list,const rg_draw_info& draw,uint32_t writer) {
  const auto frame=g_transparentMaskFrame.load(std::memory_order_relaxed);
  auto& observed=t_materialDraw;
  if (!nativeIdNode(frame) || observed.depth!=1 || observed.invalid || observed.drawCalls!=1 ||
      observed.list!=list || !sameMaterialDraw(draw,observed.draw) || !draw.count || !draw.instances || draw.instances>256) return;
  std::lock_guard lock(g_mutex);
  const auto node=g_transparentNodes.find(render_flow::current_node());
  if (frame!=g_transparentMaskFrame || g_transparentMaskReason!=RG_TRANSPARENT_MASK_REASON_NONE || node==g_transparentNodes.end() ||
      node->second.pass!=RG_ID_GLASS_TRANSPARENT || node->second.beforeNativeCopy!=1) return;
  struct OwnerProof {rg_instance_owner owner{};uint32_t count=0;} ownerProof;
  std::array<uint32_t,256> labels{};
  const auto batchGeneration=instance_owners::current_owner_batch_generation();
  if (!batchGeneration || !instance_owners::label_owner_ranges(draw,frame,std::span<uint32_t>{labels.data(),draw.instances},
      [](const rg_instance_owner& owner,void* context) noexcept -> uint32_t {
        auto& proof=*static_cast<OwnerProof*>(context);++proof.count;proof.owner=owner;
        const auto label=g_targetLabels.find(owner.entity);return label==g_targetLabels.end()?UINT32_MAX:label->second;
      },&ownerProof) || ownerProof.count!=1 || batchGeneration!=instance_owners::current_owner_batch_generation() || !labels[0] || labels[0]==UINT32_MAX ||
      !std::all_of(labels.begin(),labels.begin()+draw.instances,[&](uint32_t label){return label==labels[0];})) return;
  ++g_transparentAttempts;
  observed.transparentFrame=frame;
  observed.transparentLabel=labels[0];observed.transparentBatchGeneration=batchGeneration;observed.transparentOwner=ownerProof.owner;
  if (g_transparentAttemptRows.size()<RG_TRANSPARENT_MASK_DIAGNOSTIC_CAPACITY) {
    observed.transparentAttempt=uint32_t(g_transparentAttemptRows.size());
    rg_transparent_mask_attempt row{};row.label=labels[0];row.reason=RG_TRANSPARENT_ATTEMPT_PENDING;
    row.writer_id=writer==UINT32_MAX?0:uint64_t(writer)+1;row.slot=UINT32_MAX;row.analysis_status=UINT32_MAX;
    row.later_writer_rank=UINT32_MAX;
    g_transparentAttemptRows.push_back(row);
  }
  Binding saved;
  if (!materialBindingSnapshot(list,saved) || !saved.pipelineKnown) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_BINDING_SNAPSHOT);return;}
  const auto& t=saved.probeTargets;
  if (auto* row=transparentAttempt()) {
    row->generation=saved.generation;row->depth_resource_id=t.depth.resource_id;row->color_resource_id=t.color[0].resource_id;
    if(t.boundDepth.live())row->depth_resource_format=t.boundDepth.view.resource->GetDesc().Format;
    if(t.boundColor0.live())row->color_resource_format=t.boundColor0.resource->GetDesc().Format;
  }
  const auto entry=livePso(saved.pipeline);
  // The actual owned draw may write only RTV2. A verified zero mask for
  // RTV0 cannot erase a previous contribution there. Its separate possible
  // UAV writer is retained and will still be considered during resolution.
  if (entry!=g_psos.end() && entry->second.targetCount==saved.count && saved.count==3 && !entry->second.writeMasks[0] &&
      t.boundColor0.live()) {
    std::lock_guard writers(g_transparentWriterMutex);
    if (writer<g_transparentWriters.size()) {
      auto& event=g_transparentWriters[writer];
      if(event.list==list && event.generation==saved.generation && event.node==render_flow::current_node() &&
         event.resource==t.color[0].resource_id) event.resource=UINT64_MAX;
    }
  }
  if (entry==g_psos.end() || !entry->second.blendedMaterialCandidate || !entry->second.nativeId) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_PSO_SOURCE);return;}
  if (writer==UINT32_MAX) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_WRITER);return;}
  auto& p=entry->second;
  D3D12_GRAPHICS_PIPELINE_STATE_DESC replay{};
  native_id_shader::MaterialClass materialClass{};
  const auto analysis=native_id_capture::transparent_replay_desc(p.nativeId,frame,replay,materialClass);
  if (auto* row=transparentAttempt()) {row->analysis_status=uint32_t(analysis);row->material_class=uint32_t(materialClass);}
  if (analysis!=native_id_capture::ReplayResult::Ready) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_SHADER_ANALYSIS);return;}
  if (const auto reason=transparentBindingReason(list,saved,p,frame)) {transparentAttemptReason(reason);return;}
  material_probe::Request request{};request.depth_roi_requested=true;materialDepthBindings(request,saved);
  if (!request.depth_bindings.restore) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_COMPUTE_BINDINGS);return;}
  const auto stats=transparent_mask::stats();
  if (stats.slots>=stats.capacity) {++g_transparentBudgetRejected;transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_SLOT_BUDGET);return;}
  if (!p.transparentClone) {
    if (g_clones>=MaxPsos || FAILED(g_device->CreateGraphicsPipelineState(&replay,IID_PPV_ARGS(&p.transparentClone)))) {
      transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_CLONE);return;
    }
    ++g_clones;
  }
  {
    std::lock_guard writers(g_transparentWriterMutex);
    if (writer>=g_transparentWriters.size() || g_transparentWriterOverflow ||
        g_transparentWriters[writer].resource!=t.color[0].resource_id || g_transparentWriters[writer].generation!=saved.generation) {
      transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_WRITER);return;
    }
  }
  TransparentSlotStates states{};
  const bool colorValid=transparentState(list,saved,frame,true,states.color);
  // Avoid consuming a second bounded claim for an already-rejected draw.
  const bool depthValid=colorValid && transparentState(list,saved,frame,false,states.depth);
  if (auto* row=transparentAttempt()) {row->color_state=states.color;row->depth_state=states.depth;}
  if (!colorValid) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_COLOR_STATE);return;}
  if (!depthValid) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_DEPTH_STATE);return;}
  PrivateDepthWork privateWork;
  const auto slot=transparent_mask::before(list,t.boundColor0.resource,t.boundDepth.view.resource,uint64_t(writer)+1,
      saved.generation,labels[0],uint32_t(materialClass),g_barrier);
  if (slot==UINT32_MAX) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_GPU_RESOURCE);return;}
  g_transparentSlotStates[slot]=states;
  if (auto* row=transparentAttempt()) row->slot=slot;
  observed.transparentSlot=slot;observed.transparentWriter=writer;observed.transparentLabel=labels[0];
  observed.transparentGeneration=saved.generation;observed.transparentPipeline=saved.pipeline;
  observed.transparentDepthId=t.depth.resource_id;observed.transparentColorId=t.color[0].resource_id;
}

void transparentAfter(ID3D12GraphicsCommandList* list) {
  auto& observed=t_materialDraw;
  if (observed.transparentSlot==UINT32_MAX || observed.invalid || observed.drawCalls!=1 || observed.list!=list) return;
  std::lock_guard lock(g_mutex);
  const auto frame=g_transparentMaskFrame.load(std::memory_order_relaxed);
  if (observed.transparentFrame!=frame || observed.transparentSlot>=g_transparentSlotStates.size()) return;
  Binding saved;
  if (!nativeIdNode(frame) || !materialBindingSnapshot(list,saved) || saved.generation!=observed.transparentGeneration ||
      saved.pipeline!=observed.transparentPipeline || saved.probeTargets.depth.resource_id!=observed.transparentDepthId ||
      saved.probeTargets.color[0].resource_id!=observed.transparentColorId) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_AFTER_BINDING);return;}
  const auto entry=livePso(saved.pipeline);
  if (entry==g_psos.end() || !entry->second.transparentClone || transparentBindingReason(list,saved,entry->second,frame)) {
    transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_AFTER_BINDING);return;
  }
  const auto& states=g_transparentSlotStates[observed.transparentSlot];
  rg_depth_state_proof checkedColor{},checkedDepth{};
  const bool colorValid=transparentState(list,saved,frame,true,checkedColor,&states.color);
  const bool depthValid=transparentState(list,saved,frame,false,checkedDepth,&states.depth);
  if(auto* row=transparentAttempt()) {row->after_color_state=checkedColor;row->after_depth_state=checkedDepth;}
  if (!colorValid) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_AFTER_COLOR_STATE);return;}
  if (!depthValid) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_AFTER_DEPTH_STATE);return;}
  material_probe::Request request{};request.depth_roi_requested=true;materialDepthBindings(request,saved);
  const auto privateDsv=transparent_mask::private_dsv(observed.transparentSlot);
  if (!request.depth_bindings.restore || !privateDsv.ptr) {transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_AFTER_COPY);return;}
  PrivateDepthWork privateWork;
  const auto& d=observed.draw;
  g_traceClear(list,privateDsv,D3D12_CLEAR_FLAG_DEPTH,0,0,0,nullptr);
  g_om(list,0,nullptr,FALSE,&privateDsv);
  g_pipeline(list,entry->second.transparentClone.Get());
  g_traceIndexed(list,d.count,d.instances,d.start,d.base_vertex,d.start_instance);
  g_pipeline(list,saved.pipeline);
  g_om(list,saved.count,saved.transparentFrozen.colors.data(),FALSE,&saved.transparentFrozen.depth);
  observed.transparentRecorded=transparent_mask::after(list,observed.transparentSlot,request.depth_bindings,g_barrier);
  transparentAttemptReason(observed.transparentRecorded?RG_TRANSPARENT_ATTEMPT_OWNER_JOIN:RG_TRANSPARENT_ATTEMPT_AFTER_COPY);
}
void materialProbeBefore(ID3D12GraphicsCommandList* list,const rg_draw_info& draw) {
  auto& observed=t_materialDraw;
  if (observed.depth!=1 || observed.invalid || observed.drawCalls!=1 || observed.consumed || observed.list!=list || !sameMaterialDraw(draw,observed.draw) ||
      g_privateDepthWork || !g_materialProbeFrame.load(std::memory_order_relaxed)) return;
  observed.consumed=true;
  std::lock_guard lock(g_mutex);
  const auto frame=g_materialProbeFrame.load(std::memory_order_relaxed);
  if (!nativeIdNode(frame) || g_coverageInfo.frame!=frame || !g_info.graph_validated || !g_allowedNodes.contains(render_flow::current_node())) return;
  const auto node=g_coverageNodes.find(render_flow::current_node());
  if (node==g_coverageNodes.end() || !node->second.beforeNativeCopy) return;
  const auto pass=node->second.pass;
  if (pass!=CoverageDeferredDecals && pass!=CoveragePostGBuffer && pass!=CoverageHairOpaque && pass!=CoverageTransparent) return;
  auto* pipeline=materialBoundPipeline(list);
  if (!pipeline) return;
  const auto pso=livePso(pipeline);
  if (pso==g_psos.end()) return;
  auto& p=pso->second;
  const bool transparent=pass==CoverageTransparent,hair=pass==CoverageHairOpaque;
  if (transparent) {
    if (!p.targetCount || p.targetFormats[0]!=DXGI_FORMAT_R16G16B16A16_FLOAT || !p.state.blend_enabled ||
        !p.state.depth_enabled || p.depthWriteMask || p.depthFormat!=DXGI_FORMAT_D32_FLOAT ||
        p.state.depth_func!=D3D12_COMPARISON_FUNC_GREATER_EQUAL || p.alphaToCoverage) return;
  } else {
    if (!p.blendedMaterialCandidate || (hair && p.targetCount!=1) || !p.nativeId) return;
  }
  observed.pass=pass;observed.member=node->second.member;observed.request.frame=frame;
  observed.pipeline=pipeline;
  const uint32_t category=transparent?2u:hair?1u:0u;
  const uint32_t maxRecorded=category==0?2u:1u;
  if (g_materialProbeRecorded[category]>=maxRecorded || g_materialProbeAttempts[category]>=64) {
    observed.status=material_probe::Status::Budget;return;
  }
  if (!transparent) {
    native_id_shader::MaterialClass materialClass=native_id_shader::MaterialClass::None;
    if (native_id_capture::inspect_blended_material(p.nativeId,frame,nullptr,&materialClass)!=native_id_capture::ReplayResult::Ready ||
        (hair && materialClass!=native_id_shader::MaterialClass::HairBaseColor)) return;
  }
  ++g_materialProbeAttempts[category];
  Binding binding;
  if (!materialBindingSnapshot(list,binding) || !binding.pipelineKnown || binding.pipeline!=observed.pipeline) {
    observed.status=material_probe::Status::BindingUnknown;return;
  }
  // Whole-draw ownership, sampled at the actual COM invocation and checked
  // again against the owner callback for this exact wrapper after the draw.
  std::array<uint32_t,256> labels{};
  if (!draw.instances || draw.instances>labels.size() || !instance_owners::label_instances(draw,frame,
      std::span<uint32_t>{labels.data(),draw.instances},[](const void* entity,void*) noexcept -> uint32_t {
        const auto label=g_targetLabels.find(entity);return label==g_targetLabels.end()?UINT32_MAX:label->second;
      },nullptr) || !labels[0] || labels[0]==UINT32_MAX ||
      !std::all_of(labels.begin(),labels.begin()+draw.instances,[&](uint32_t label){return label==labels[0];})) {
    observed.status=material_probe::Status::InvalidRequest;return;
  }
  observed.label=labels[0];
  if (transparent && (binding.transparentDepth.reason || binding.transparentDepth.colorReason)) {
    observed.status=material_probe::Status::BindingUnknown;return;
  }
  const auto& v=binding.viewport;const auto& sc=binding.scissor;
  if (!binding.viewportKnown || !binding.scissorKnown || v.TopLeftX!=0 || v.TopLeftY!=0 ||
      v.Width!=float(g_info.width) || v.Height!=float(g_info.height) || v.MinDepth!=0 || v.MaxDepth!=1) {
    observed.status=material_probe::Status::InvalidRequest;return;
  }
  const auto left=std::max<LONG>(0,sc.left),top=std::max<LONG>(0,sc.top);
  const auto right=std::min<LONG>(LONG(g_info.width),sc.right),bottom=std::min<LONG>(LONG(g_info.height),sc.bottom);
  if (left>=right || top>=bottom) {observed.status=material_probe::Status::InvalidRequest;return;}
  auto& request=observed.request;
  request.draw_id=++g_materialProbeSerial;
  request.depth_roi_requested=transparent;
  request.width=std::min<uint32_t>(uint32_t(right-left),material_probe::Extent);
  request.height=std::min<uint32_t>(uint32_t(bottom-top),material_probe::Extent);
  request.left=uint32_t(left)+(uint32_t(right-left)-request.width)/2;
  request.top=uint32_t(top)+(uint32_t(bottom-top)-request.height)/2;
  for (UINT i=0;i<p.targetCount;++i) if(p.writeMasks[i] && (!transparent || !i)) request.target_mask|=1u<<i;
  if(!request.target_mask){observed.status=material_probe::Status::InvalidRequest;return;}
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  observed.status=materialProbeRequest(list,binding,frame,request);
  if (observed.status!=material_probe::Status::BeforeRecorded) return;
  if (transparent && !materialTransparentBinding(list,binding,request)) {observed.status=material_probe::Status::BindingUnknown;return;}
  PrivateDepthWork privateWork;
  auto depthRequest=request;
  materialDepthBindings(depthRequest,binding);
  const auto result=material_probe::before(list,depthRequest,g_barrier);
  observed.status=result.status;observed.index=result.index;
  if (result.index!=UINT32_MAX) ++g_materialProbeRecorded[category];
}
void materialProbeAfter(ID3D12GraphicsCommandList* list) {
  auto& observed=t_materialDraw;
  if (observed.depth!=1 || observed.list!=list || observed.index==UINT32_MAX || observed.status!=material_probe::Status::BeforeRecorded) return;
  if (observed.invalid || observed.drawCalls!=1) {observed.status=material_probe::Status::InvalidRequest;return;}
  std::lock_guard lock(g_mutex);
  const auto frame=g_materialProbeFrame.load(std::memory_order_relaxed);
  const auto node=g_coverageNodes.find(render_flow::current_node());
  Binding binding;
  if (frame!=observed.request.frame || node==g_coverageNodes.end() || node->second.pass!=observed.pass ||
      node->second.member!=observed.member || !materialBindingSnapshot(list,binding) ||
      binding.generation!=observed.request.recording_generation || !binding.pipelineKnown || binding.pipeline!=observed.pipeline) {observed.status=material_probe::Status::BindingUnknown;return;}
  auto request=observed.request;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  observed.status=materialProbeRequest(list,binding,frame,request);
  if (observed.status==material_probe::Status::BeforeRecorded) {
    if (observed.pass==CoverageTransparent && !materialTransparentBinding(list,binding,request)) {
      observed.status=material_probe::Status::BindingUnknown;return;
    }
    PrivateDepthWork privateWork;
    materialDepthBindings(request,binding);
    observed.status=material_probe::after(list,observed.index,request,g_barrier);
    observed.depthAfterState=request.depth_state;observed.depthAfterKnown=request.depth_state_known;
  }
}

void vrsProbeBefore(ID3D12GraphicsCommandList* list,const rg_draw_info& draw) {
  auto& observed=t_materialDraw;
  const auto frame=g_vrsMapFrame.load(std::memory_order_relaxed);
  if (!frame || observed.depth!=1 || observed.invalid || observed.drawCalls!=1 ||
      observed.list!=list || !sameMaterialDraw(draw,observed.draw) ||
      !nativeIdNode(frame)) return;
  std::lock_guard lock(g_mutex);
  if (frame!=g_vrsMapFrame || g_coverageInfo.frame!=frame || !g_info.graph_validated ||
      g_coverageInfo.graph_status!=RG_ID_TRANSPARENT_GRAPH_OBSERVED) return;
  const auto node=g_coverageNodes.find(render_flow::current_node());
  if (node==g_coverageNodes.end()) return;
  const auto labels=instance_owners::classify_instance_labels(draw,frame,[](const void* entity,void*) noexcept -> uint32_t {
    const auto found=g_targetLabels.find(entity);return found==g_targetLabels.end()?UINT32_MAX:found->second;
  },nullptr);
  if (!labels.npc) return;
  observed.vrsFrame=frame;
  observed.vrsMapStatus=RG_VRS_MAP_BINDING_UNKNOWN;
  ComPtr<ID3D12Resource> source;
  uint64_t generation=0,imageId=0,transitionSerial=0;
  uint32_t stateSource=0;
  ID3D12PipelineState* pipeline=nullptr;
  {
    std::lock_guard tracked(g_bindingsMutex);
    const Binding* state=nullptr;
    for (const auto& entry:g_bindings) if(entry.pin.Get()==list) {state=&entry.binding;break;}
    if (!state || !state->generation || !g_list5 || !g_vt || *reinterpret_cast<void***>(list)!=g_vt) return;
    const auto& b=*state;
    observed.vrsGeneration=b.generation;observed.vrsImageId=b.vrs.image_resource_id;
    if (!(b.vrs.flags&RG_VRS_IMAGE_KNOWN)) return;
    if (!(b.vrs.flags&RG_VRS_IMAGE_PRESENT)) {observed.vrsMapStatus=RG_VRS_MAP_NO_IMAGE;return;}
    if (!b.vrsImage || b.vrsImageFrame!=frame || !b.vrs.image_resource_id) return;
    observed.vrsMapStatus=RG_VRS_MAP_UNSAFE_CONTEXT;
    const auto& v=b.viewport;
    if (!g_extendedList || g_untrackedList7 || b.vrsEnhancedBarrier || !b.recordingStartKnown ||
        !b.pipelineKnown || !b.known || b.insideRenderPass ||
        !b.queriesKnown || b.queries || !b.predicationKnown || b.predicated || !b.viewportKnown ||
        b.probeBindingFrame!=frame || g_bindingFailure.load() ||
        v.TopLeftX!=0 || v.TopLeftY!=0 || v.MinDepth!=0 || v.MaxDepth!=1 ||
        v.Width!=float(g_info.width) || v.Height!=float(g_info.height)) return;
    const auto found=b.states.find(b.vrsImage.Get());
    if (b.wildcardAliasHistory || (found!=b.states.end() && found->second.aliasUnknown)) {
      observed.vrsMapStatus=RG_VRS_MAP_ALIAS_UNKNOWN;return;
    }
    observed.vrsMapStatus=RG_VRS_MAP_STATE_UNKNOWN;
    if (b.stateHistoryInvalidated || (found!=b.states.end() && found->second.plane0Blocked)) return;
    if (found!=b.states.end()) {
      const auto plane=found->second.subresources.find(0);
      if (plane!=found->second.subresources.end() || found->second.allKnown) {
        const auto current=plane!=found->second.subresources.end()?plane->second:found->second.all;
        if (current!=D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE) {
          observed.vrsMapStatus=RG_VRS_MAP_STATE_MISMATCH;return;
        }
        if (found->second.vrsIdentity && found->second.vrsIdentity!=b.vrs.image_resource_id) return;
        if (found->second.vrsIdentity==b.vrs.image_resource_id) {
          stateSource=1;transitionSerial=found->second.vrsTransition;
        }
      }
    }
    if (!stateSource && !b.vrsNativeSetter) return;
    source=b.vrsImage;generation=b.generation;imageId=b.vrs.image_resource_id;pipeline=b.pipeline;
  }
  observed.vrsMapStatus=RG_VRS_MAP_BINDING_UNKNOWN;
  if (imageId!=vrsImageIdentity(source.Get())) return;
  observed.vrsMapStatus=RG_VRS_MAP_UNSAFE_CONTEXT;
  if (list->GetType()!=D3D12_COMMAND_LIST_TYPE_DIRECT || livePso(pipeline)==g_psos.end()) return;
  if (!g_vrsMapReadback || !g_vrsMapUpload) {observed.vrsMapStatus=g_vrsMapSetupStatus;return;}
  const auto pass=node->second.pass;
  const uint32_t category=pass==CoverageDepthPrepass?0u:pass==CoverageGBuffer?1u:2u;
  constexpr std::array<uint32_t,3> limits{8,16,8};
  if (g_vrsMapCount>=g_vrsMapSlots.size() || g_vrsMapCounts[category]>=limits[category]) {
    observed.vrsMapStatus=RG_VRS_MAP_BUDGET;return;
  }
  // Retain distinct actual draws while leaving room for other recordings or
  // image updates. A shared texture identity never shares its payload.
  uint32_t repeated=0;
  for (uint32_t i=0;i<g_vrsMapCount;++i) {
    const auto& prior=g_vrsMapSlots[i];
    if (prior.evidence.pass==pass && prior.evidence.recording_generation==generation &&
        prior.evidence.image_resource_id==imageId && prior.transitionSerial==transitionSerial) ++repeated;
  }
  if (repeated>=2) {observed.vrsMapStatus=RG_VRS_MAP_BUDGET;return;}
  if (!g_barrier || !g_traceTexture) return;
  const auto device=renderer_id_probe::command_device(list);
  ComPtr<ID3D12Device> sourceDevice;
  const auto identity=renderer_id_probe::srv_device_identity(device.Get());
  observed.vrsMapStatus=RG_VRS_MAP_UNSUPPORTED_IMAGE;
  if (!identity || identity!=renderer_id_probe::srv_device_identity(g_device.Get()) ||
      FAILED(source->GetDevice(IID_PPV_ARGS(&sourceDevice))) ||
      identity!=renderer_id_probe::srv_device_identity(sourceDevice.Get())) return;
  vrs_map::Footprint footprint;
  const auto index=g_vrsMapCount;
  if (!vrs_map::describe(device.Get(),source.Get(),index,g_info.width,g_info.height,footprint)) return;
  auto& slot=g_vrsMapSlots[index];
  const vrs_map::Marker marker{frame,uint64_t(index)+1,generation,imageId};
  const auto uploadOffset=uint64_t(index)*vrs_map::MarkerBytes;
  D3D12_RANGE noRead{0,0},written{SIZE_T(uploadOffset),SIZE_T(uploadOffset+sizeof(marker))};
  void* data=nullptr;
  if (FAILED(g_vrsMapUpload->Map(0,&noRead,&data)) || !data) {
    observed.vrsMapStatus=RG_VRS_MAP_READBACK_FAILED;return;
  }
  std::memcpy(static_cast<uint8_t*>(data)+uploadOffset,&marker,sizeof(marker));
  g_vrsMapUpload->Unmap(0,&written);
  rg_depth_state_proof nativeProof{};
  uint32_t nativeTexture=0;
  if (!stateSource) {
    if (g_vrsMapNativeAttempts[category]>=4*limits[category]) {
      observed.vrsMapStatus=RG_VRS_MAP_BUDGET;return;
    }
    ++g_vrsMapNativeAttempts[category];
    observed.vrsMapStatus=RG_VRS_MAP_STATE_UNKNOWN;
    // The audited native setter requested this exact whole-resource state
    // before setting the image. Some lists defer it to a reconciled prefix.
    // The existing submission journal must certify the prefix before bytes
    // from this candidate are returned to the client.
    if (!render_flow::native_vrs_state(frame,list,source.Get(),generation,&nativeTexture,&nativeProof)) return;
    stateSource=2;
  }
  slot.footprint=footprint;slot.marker=marker;slot.source=std::move(source);
  slot.nativeTexture=nativeTexture;
  slot.transitionSerial=transitionSerial;
  auto& out=slot.evidence;
  out.frame=frame;out.recording_generation=generation;out.image_resource_id=imageId;
  out.status=RG_VRS_MAP_DRAW_UNMATCHED;out.pass=pass;out.submission_rank=node->second.rank;
  out.member_order=node->second.member;out.view=0;out.tile_size=footprint.tileSize;
  out.width=footprint.width;out.height=footprint.height;out.viewport_width=g_info.width;out.viewport_height=g_info.height;
  out.source_state=D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
  out.state_source=stateSource;out.state_proof=nativeProof;
  // The actual draw immediately follows this read-only copy. No VRS, PSO,
  // OM or descriptor setter is needed. Restore the exact observed state first.
  if (!vrs_map::copy(list,slot.source.Get(),g_vrsMapReadback.Get(),footprint,D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE,g_barrier,g_traceTexture)) {
    slot={};observed.vrsMapStatus=RG_VRS_MAP_UNSAFE_CONTEXT;return;
  }
  ++g_vrsMapCount;++g_vrsMapCounts[category];
  observed.vrsMapIndex=index;observed.vrsMapStatus=RG_VRS_MAP_DRAW_UNMATCHED;
}
void vrsProbeAfter(ID3D12GraphicsCommandList* list) {
  if (g_privateDepthWork) return;
  auto& observed=t_materialDraw;
  if (observed.vrsMapIndex==UINT32_MAX || observed.depth!=1 || observed.invalid || observed.list!=list ||
      observed.drawCalls!=1) return;
  std::lock_guard lock(g_mutex);
  if (g_vrsMapFrame!=observed.vrsFrame || gpu_assets::current_frame()!=observed.vrsFrame ||
      observed.vrsMapIndex>=g_vrsMapCount) return;
  const auto index=observed.vrsMapIndex;
  const auto& slot=g_vrsMapSlots[index];
  const auto node=g_coverageNodes.find(render_flow::current_node());
  if (!nativeIdNode(observed.vrsFrame) || node==g_coverageNodes.end() || node->second.pass!=slot.evidence.pass ||
      node->second.rank!=slot.evidence.submission_rank || node->second.member!=slot.evidence.member_order ||
      slot.marker.resourceId!=vrsImageIdentity(slot.source.Get())) return;
  {
    std::lock_guard tracked(g_bindingsMutex);
    const Binding* state=nullptr;
    for (const auto& entry:g_bindings) if(entry.pin.Get()==list) {state=&entry.binding;break;}
    if (!state || state->generation!=slot.marker.generation || state->vrsImageFrame!=slot.marker.frame ||
        state->vrsImage.Get()!=slot.source.Get() || state->vrs.image_resource_id!=slot.marker.resourceId ||
        state->stateHistoryInvalidated || state->wildcardAliasHistory || state->vrsEnhancedBarrier) return;
    if (slot.evidence.state_source==1) {
      const auto found=state->states.find(slot.source.Get());
      if (found==state->states.end() || found->second.aliasUnknown || found->second.plane0Blocked ||
          found->second.vrsIdentity!=slot.marker.resourceId || found->second.vrsTransition!=slot.transitionSerial) return;
      const auto plane=found->second.subresources.find(0);
      if (plane==found->second.subresources.end() && !found->second.allKnown) return;
      const auto current=plane!=found->second.subresources.end()?plane->second:found->second.all;
      if (current!=D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE) return;
    } else if (slot.evidence.state_source!=2 || !state->vrsNativeSetter) return;
  }
  if (slot.evidence.state_source==2 && !render_flow::native_vrs_state_current(observed.vrsFrame,list,slot.source.Get(),
      slot.marker.generation,slot.nativeTexture)) return;
  // Stamp only after recording the actual original/ID draw on the same list.
  list->CopyBufferRegion(g_vrsMapReadback.Get(),slot.footprint.markerOffset,g_vrsMapUpload.Get(),
                         uint64_t(index)*vrs_map::MarkerBytes,vrs_map::MarkerBytes);
  observed.vrsMapStatus=RG_VRS_MAP_RECORDING;
}
void STDMETHODCALLTYPE depthIndexed(ID3D12GraphicsCommandList* l,UINT a,UINT b,UINT c,INT d,UINT e){
  if (g_privateDepthWork) { g_traceIndexed(l,a,b,c,d,e);return; }
  if (t_materialDraw.depth) {
    ++t_materialDraw.drawCalls;
    if (t_materialDraw.depth!=1 || t_materialDraw.list!=l ||
        reinterpret_cast<uintptr_t>(_ReturnAddress())-g_base!=e250::MaterialIndexedDrawReturn ||
        std::memcmp(reinterpret_cast<const void*>(g_base+e250::MaterialIndexedDrawReturn-sizeof(e250::MaterialIndexedDrawCall)),
                    e250::MaterialIndexedDrawCall,sizeof(e250::MaterialIndexedDrawCall))) t_materialDraw.invalid=true;
  }
  const auto writer=noteTransparentWriter(l,true);
  if (native_id_capture::frame()) {
    NativeIdDraw id;
    if (stageNativeId(l,{RG_DRAW_INDEXED,0,a,b,c,d,e},id)) {
      try {vrsProbeBefore(l,{RG_DRAW_INDEXED,0,a,b,c,d,e});} catch (...) {}
      id.targets[id.count] = id.staged.target;
      g_om(l,id.count+1,id.targets.data(),FALSE,&id.depth);
      g_pipeline(l,id.staged.pipeline);
      g_vertexBuffers(l,native_id_capture::LabelSlot,1,&id.staged.vertex);
      g_traceIndexed(l,a,b,c,d,e);
      constexpr D3D12_VERTEX_BUFFER_VIEW unbound{};
      g_vertexBuffers(l,native_id_capture::LabelSlot,1,&unbound);
      g_pipeline(l,id.original);
      g_om(l,id.count,id.count?id.targets.data():nullptr,FALSE,&id.depth);
      try {vrsProbeAfter(l);} catch (...) {}
      traceDepthDraw(l,2);
      return;
    }
  }
  if (t_materialDraw.depth==1) {
    try {materialProbeBefore(l,{RG_DRAW_INDEXED,0,a,b,c,d,e});} catch (...) {t_materialDraw.status=material_probe::Status::InvalidRequest;}
    try {transparentBefore(l,{RG_DRAW_INDEXED,0,a,b,c,d,e},writer);} catch (...) {}
  }
  try {vrsProbeBefore(l,{RG_DRAW_INDEXED,0,a,b,c,d,e});} catch (...) {}
  g_traceIndexed(l,a,b,c,d,e);
  try {vrsProbeAfter(l);} catch (...) {}
  if (t_materialDraw.depth==1) {
    try {transparentAfter(l);} catch (...) {}
    try {materialProbeAfter(l);} catch (...) {t_materialDraw.status=material_probe::Status::InvalidRequest;}
  }
  traceDepthDraw(l,2);
}
void STDMETHODCALLTYPE transparentDispatch(ID3D12GraphicsCommandList* l,UINT x,UINT y,UINT z) {
  noteTransparentWriter(l,false,nullptr,true);g_transparentDispatch(l,x,y,z);
}
void STDMETHODCALLTYPE transparentDispatchRays(ID3D12GraphicsCommandList4* l,const D3D12_DISPATCH_RAYS_DESC* desc) {
  noteTransparentWriter(l,false,nullptr,true);g_transparentDispatchRays(l,desc);
}
void STDMETHODCALLTYPE transparentDispatchMesh(ID3D12GraphicsCommandList6* l,UINT x,UINT y,UINT z) {
  noteTransparentWriter(l,false);g_transparentDispatchMesh(l,x,y,z);
}
void STDMETHODCALLTYPE transparentDispatchGraph(ID3D12GraphicsCommandList10* l,const D3D12_DISPATCH_GRAPH_DESC* desc) {
  noteTransparentWriter(l,false);g_transparentDispatchGraph(l,desc);
}
void STDMETHODCALLTYPE transparentClearRtv(ID3D12GraphicsCommandList* l,D3D12_CPU_DESCRIPTOR_HANDLE rtv,const FLOAT* values,UINT count,const D3D12_RECT* rects) {
  const auto frame=g_transparentMaskFrame.load(std::memory_order_relaxed);
  if (frame && frame==gpu_assets::current_frame() && !g_privateDepthWork) {
    ComPtr<ID3D12Resource> resource;
    {
      std::lock_guard descriptors(g_nativeDescriptorMutex);
      const auto targets=renderer_id_probe::targets(l,1,&rtv,FALSE,nullptr);
      if (targets.boundColor0.live()) resource=targets.boundColor0.resource;
      g_transparentClearRtv(l,rtv,values,count,rects);
    }
    noteTransparentWriter(l,false,resource.Get());
    return;
  }
  g_transparentClearRtv(l,rtv,values,count,rects);
}
void STDMETHODCALLTYPE transparentClearUavUint(ID3D12GraphicsCommandList* l,D3D12_GPU_DESCRIPTOR_HANDLE gpu,D3D12_CPU_DESCRIPTOR_HANDLE cpu,ID3D12Resource* resource,const UINT* values,UINT count,const D3D12_RECT* rects) {
  noteTransparentWriter(l,false,resource);g_transparentClearUavUint(l,gpu,cpu,resource,values,count,rects);
}
void STDMETHODCALLTYPE transparentClearUavFloat(ID3D12GraphicsCommandList* l,D3D12_GPU_DESCRIPTOR_HANDLE gpu,D3D12_CPU_DESCRIPTOR_HANDLE cpu,ID3D12Resource* resource,const FLOAT* values,UINT count,const D3D12_RECT* rects) {
  noteTransparentWriter(l,false,resource);g_transparentClearUavFloat(l,gpu,cpu,resource,values,count,rects);
}
void STDMETHODCALLTYPE depthTexture(ID3D12GraphicsCommandList* l,const D3D12_TEXTURE_COPY_LOCATION* d,UINT x,UINT y,UINT z,const D3D12_TEXTURE_COPY_LOCATION* s,const D3D12_BOX* box) {
  noteTransparentWriter(l,false,d?d->pResource:nullptr);
  void* previous=noise_upload::forwarded_copy_caller(_ReturnAddress());
  g_traceTexture(l,d,x,y,z,s,box);
  noise_upload::forwarded_copy_caller(previous);
  if(d)traceDepthCommand(l,d->pResource,4,d->Type==D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX?d->SubresourceIndex:UINT32_MAX);
}
void observeStreamlineTagCopy(ID3D12GraphicsCommandList* list,ID3D12Resource* destination,ID3D12Resource* source,const void* caller) noexcept;
void STDMETHODCALLTYPE depthResource(ID3D12GraphicsCommandList* l,ID3D12Resource* d,ID3D12Resource* s){
  observeStreamlineTagCopy(l,d,s,_ReturnAddress());
  noteTransparentWriter(l,false,d);g_traceResource(l,d,s);traceDepthCommand(l,d,5);
}
void STDMETHODCALLTYPE depthResolve(ID3D12GraphicsCommandList* l,ID3D12Resource* d,UINT di,ID3D12Resource* s,UINT si,DXGI_FORMAT f){noteTransparentWriter(l,false,d);g_traceResolve(l,d,di,s,si,f);traceDepthCommand(l,d,6,di,uint32_t(f));}
void STDMETHODCALLTYPE depthClear(ID3D12GraphicsCommandList* l,D3D12_CPU_DESCRIPTOR_HANDLE h,D3D12_CLEAR_FLAGS f,FLOAT z,UINT8 s,UINT n,const D3D12_RECT* rects) {
  if(!(f&D3D12_CLEAR_FLAG_DEPTH) || !g_traceFrame.load() || g_privateDepthWork){g_traceClear(l,h,f,z,s,n,rects);return;}
  renderer_id_probe::BoundDepth depth;
  {std::lock_guard descriptors(g_nativeDescriptorMutex);depth=renderer_id_probe::depth_view(l,h);g_traceClear(l,h,f,z,s,n,rects);}
  traceDepthCommand(l,depth.live()?depth.view.resource:nullptr,3,0,n);
}
void STDMETHODCALLTYPE depthDiscard(ID3D12GraphicsCommandList* l,ID3D12Resource* r,const D3D12_DISCARD_REGION* region){noteTransparentWriter(l,false,r);g_traceDiscard(l,r,region);traceDepthCommand(l,r,7,region?region->FirstSubresource:UINT32_MAX,region?region->NumSubresources:UINT32_MAX);}
void STDMETHODCALLTYPE depthIndirect(ID3D12GraphicsCommandList* l,ID3D12CommandSignature* s,UINT n,ID3D12Resource* a,UINT64 off,ID3D12Resource* c,UINT64 co){
  noteTransparentWriter(l,false);
  if (t_materialDraw.depth && !g_privateDepthWork) t_materialDraw.invalid=true;
  if (native_id_capture::frame()) nativeIdSkip({RG_DRAW_INDIRECT});
  g_traceIndirect(l,s,n,a,off,c,co);traceDepthDraw(l,8);
}
void STDMETHODCALLTYPE depthTiles(ID3D12GraphicsCommandList* l,ID3D12Resource* tiled,const D3D12_TILED_RESOURCE_COORDINATE* coord,const D3D12_TILE_REGION_SIZE* size,ID3D12Resource* buf,UINT64 off,D3D12_TILE_COPY_FLAGS f){
  if (!(f&D3D12_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER)) noteTransparentWriter(l,false,tiled);
  g_traceTiles(l,tiled,coord,size,buf,off,f);if(!(f&D3D12_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER))traceDepthCommand(l,tiled,11);
}
void STDMETHODCALLTYPE depthPassBegin(ID3D12GraphicsCommandList4* l,UINT n,const D3D12_RENDER_PASS_RENDER_TARGET_DESC* rt,const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC* ds,D3D12_RENDER_PASS_FLAGS flags) {
  noteTransparentWriter(l,false);
  const auto probeFrame=renderer_id_probe::current_frame();
  const bool trace=ds && g_traceFrame.load() && !g_privateDepthWork;
  renderer_id_probe::Targets targets;
  if(probeFrame || trace) {
    std::lock_guard descriptors(g_nativeDescriptorMutex);
    targets=renderer_id_probe::targets(l,n,rt,ds);
    g_tracePassBegin(l,n,rt,ds,flags);
  } else g_tracePassBegin(l,n,rt,ds,flags);
  if(trace)traceDepthCommand(l,targets.boundDepth.live()?targets.boundDepth.view.resource:nullptr,12,0,uint32_t(flags));
  auto& b = binding(l);
  b.known = false;
  b.insideRenderPass = true;
  b.nativeTargetsFrame = 0;
  b.nativeTargetsReason = RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT;
  b.probeBindingFrame = probeFrame;
  b.probeTargets = std::move(targets);
  b.transparentDepth={};
}
void STDMETHODCALLTYPE depthPassEnd(ID3D12GraphicsCommandList4* l) {
  noteTransparentWriter(l,false);
  g_tracePassEnd(l);
  traceDepthCommand(l,nullptr,13);
  auto& b = binding(l);
  b.known = false;
  b.insideRenderPass = false;
  b.nativeTargetsFrame = 0;
  b.nativeTargetsReason = RG_RENDERER_ID_SKIP_TARGET_SNAPSHOT;
  b.probeBindingFrame = 0;
  b.transparentDepth={};
}
void STDMETHODCALLTYPE depthResolveRegion(ID3D12GraphicsCommandList1* l,ID3D12Resource* d,UINT di,UINT x,UINT y,ID3D12Resource* s,UINT si,const D3D12_RECT* rect,DXGI_FORMAT f,D3D12_RESOLVE_MODE mode){noteTransparentWriter(l,false,d);g_traceResolveRegion(l,d,di,x,y,s,si,rect,f,mode);traceDepthCommand(l,d,14,di,uint32_t(mode));}

using SrvFn=void(STDMETHODCALLTYPE*)(ID3D12Device*,ID3D12Resource*,const D3D12_SHADER_RESOURCE_VIEW_DESC*,D3D12_CPU_DESCRIPTOR_HANDLE);
using CbvFn=void(STDMETHODCALLTYPE*)(ID3D12Device*,const D3D12_CONSTANT_BUFFER_VIEW_DESC*,D3D12_CPU_DESCRIPTOR_HANDLE);
using UavFn=void(STDMETHODCALLTYPE*)(ID3D12Device*,ID3D12Resource*,ID3D12Resource*,const D3D12_UNORDERED_ACCESS_VIEW_DESC*,D3D12_CPU_DESCRIPTOR_HANDLE);
// ID3D12Device order from the Windows SDK. Slot 22 is CreateSampler.
constexpr size_t DeviceHeapSlot=14,DeviceCbvSlot=17,DeviceSrvSlot=18,DeviceUavSlot=19,DeviceRtvSlot=20;
constexpr size_t DeviceDsvSlot=21,DeviceCopySlot=23,DeviceCopySimpleSlot=24;
constexpr size_t DeviceHookSpan=DeviceCopySimpleSlot-DeviceHeapSlot+1;
struct DeviceHooks {
  std::atomic<void**> vtable{nullptr};
  std::array<void*,DeviceHookSpan> originals{};
};
std::array<DeviceHooks,8> g_deviceHooks;
std::atomic<bool> g_deviceHooksStopping{false};
std::atomic<bool> g_engineSrvLayoutVerified{false};
struct EngineSrvPoolTicket {
  renderer_id_probe::SrvHeapObservation observation;
  uintptr_t interfaceToken=0;
  UINT slots=0;
};
// Non-owning observations published only at the successful native init
// boundary. All accesses are serialized by g_nativeDescriptorMutex.
struct EngineSrvMutationProof {
  uintptr_t deviceData=0,deviceToken=0;
  std::array<EngineSrvPoolTicket,2> pools;
  bool layoutVerified=false;
} g_engineSrvMutationProof;
bool deviceHooks(ID3D12Device* dev,bool early);

bool readableGameValue(uintptr_t address,void* out,size_t bytes) {
  SIZE_T read=0;
  return address && ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(address),out,bytes,&read) && read==bytes;
}
template<size_t N> bool srvLayoutBytes(uintptr_t rva,const uint8_t (&expected)[N]) {
  std::array<uint8_t,N> actual{};
  MEMORY_BASIC_INFORMATION memory{};
  return g_base && VirtualQuery(reinterpret_cast<const void*>(g_base+rva),&memory,sizeof(memory)) &&
      memory.AllocationBase==reinterpret_cast<void*>(g_base) && readableGameValue(g_base+rva,actual.data(),N) &&
      std::equal(actual.begin(),actual.end(),std::begin(expected));
}
bool verifyEngineSrvLayout() {
  return srvLayoutBytes(e250::SrvDeviceInit,e250::SrvDeviceInitBytes) &&
      srvLayoutBytes(e250::SrvCpuInit,e250::SrvCpuInitBytes) && srvLayoutBytes(e250::SrvVisibleInit,e250::SrvVisibleInitBytes) &&
      srvLayoutBytes(e250::SrvCpuCreate,e250::SrvCpuCreateBytes) && srvLayoutBytes(e250::SrvVisibleSize,e250::SrvVisibleSizeBytes) &&
      srvLayoutBytes(e250::SrvVisibleCreate,e250::SrvVisibleCreateBytes) && srvLayoutBytes(e250::SrvInitReady,e250::SrvInitReadyBytes);
}
bool verifySrvMutationProofLayout() {
  IMAGE_DOS_HEADER dos{};IMAGE_NT_HEADERS64 nt{};
  if (!readableGameValue(g_base,&dos,sizeof(dos)) || dos.e_magic!=IMAGE_DOS_SIGNATURE ||
      dos.e_lfanew<static_cast<LONG>(sizeof(dos)) || dos.e_lfanew>=0x10000 ||
      !readableGameValue(g_base+dos.e_lfanew,&nt,sizeof(nt)) || nt.Signature!=IMAGE_NT_SIGNATURE ||
      nt.FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 || nt.OptionalHeader.Magic!=IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
      nt.FileHeader.TimeDateStamp!=e250::ImageTimestamp || nt.OptionalHeader.SizeOfImage!=e250::ImageSize) return false;
  std::array<UINT,e250::SrvCopyUnitSizeCount> units{};
  return srvLayoutBytes(e250::SrvCopyCaller,e250::SrvCopyHeadBytes) &&
      srvLayoutBytes(e250::SrvCopyHeapBase,e250::SrvCopyHeapBaseBytes) &&
      srvLayoutBytes(e250::SrvCopyCall,e250::SrvCopyCallBytes) &&
      srvLayoutBytes(e250::SrvCopyCpuGpuGetters,e250::SrvCopyCpuGpuGettersBytes) &&
      srvLayoutBytes(e250::SrvCopyUnwind,e250::SrvCopyUnwindBytes) &&
      srvLayoutBytes(e250::SrvCreateCaller,e250::SrvCreateHeadBytes) &&
      srvLayoutBytes(e250::SrvCreateCall,e250::SrvCreateCallBytes) &&
      srvLayoutBytes(e250::SrvCreateAllocator,e250::SrvCreateAllocatorBytes) &&
      srvLayoutBytes(e250::SrvCreateUnwind,e250::SrvCreateUnwindBytes) &&
      readableGameValue(g_base+e250::SrvCopyUnitSizes,units.data(),sizeof(units)) &&
      std::all_of(units.begin(),units.end(),[](UINT n){return n==1;});
}
// In the local Streamline interposer the audited CreateSRV and CopyDescriptors
// forwarding thunks tail-jump to the native device, preserving the game's
// return address. Refuse an intervening unproved caller. The return address is
// only a filter: unwind the active stack to recover the actual game frame.
__declspec(noinline) bool srvMutationFrame(const void* caller,uintptr_t ret,uintptr_t begin,uintptr_t end,
                                         uintptr_t unwind,CONTEXT& result) {
  if (reinterpret_cast<uintptr_t>(caller)!=g_base+ret) return false;
  __try {
    CONTEXT c{};RtlCaptureContext(&c);
    ULONG_PTR low=0,high=0;GetCurrentThreadStackLimits(&low,&high);
    for (unsigned i=0;i<16;++i) {
      if (c.Rsp<low || c.Rsp>high-sizeof(uintptr_t)) return false;
      DWORD64 image=0,establisher=0;PVOID data=nullptr;
      const auto entry=RtlLookupFunctionEntry(c.Rip,&image,nullptr);
      if (c.Rip==g_base+ret) {
        if (!entry || image!=g_base || entry->BeginAddress!=begin || entry->EndAddress!=end || entry->UnwindData!=unwind)
          return false;
        result=c;return true;
      }
      const auto previous=c.Rsp;
      if (entry) RtlVirtualUnwind(UNW_FLAG_NHANDLER,image,c.Rip,entry,&c,&data,&establisher,nullptr);
      else {c.Rip=*reinterpret_cast<const uintptr_t*>(c.Rsp);c.Rsp+=sizeof(uintptr_t);}
      if (c.Rsp<=previous) return false;
    }
  } __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
  return false;
}
template<class T> bool readSrvValue(uintptr_t address,T& out) {
  return readableGameValue(address,&out,sizeof(out));
}
bool srvPoolContains(const EngineSrvPoolTicket& pool,uintptr_t device,SIZE_T handle,UINT count) {
  const auto& obs=pool.observation;
  if (!pool.interfaceToken || !obs.ready() || !device || obs.device!=device || !obs.stride ||
      !count || handle<obs.start || (handle-obs.start)%obs.stride) return false;
  const auto index=(handle-obs.start)/obs.stride;
  return index<pool.slots && count<=pool.slots-index;
}
bool proveSrvCreatePayload(const CONTEXT& c,uintptr_t device,ID3D12Resource* resource,
                           const D3D12_SHADER_RESOURCE_VIEW_DESC* view,D3D12_CPU_DESCRIPTOR_HANDLE handle,
                           D3D12_SHADER_RESOURCE_VIEW_DESC* frozen=nullptr) {
  const auto& proof=g_engineSrvMutationProof;const auto& pool=proof.pools[0];
  if (!proof.layoutVerified || c.Rip!=g_base+e250::SrvCreateReturn || c.Rbp!=c.Rsp+0x99 ||
      !proof.deviceData || c.R13!=proof.deviceData || c.R15!=proof.deviceToken ||
      !resource || c.Rbx!=reinterpret_cast<uintptr_t>(resource) || !view ||
      reinterpret_cast<uintptr_t>(view)!=c.Rbp-0x61 || !srvPoolContains(pool,device,handle.ptr,1)) return false;
  uintptr_t data=0,engineDevice=0,source=0,holderResource=0,holderToken=0;
  SIZE_T allocated=0,published=0;UINT stride=0;
  D3D12_SHADER_RESOURCE_VIEW_DESC actual{};
  // Only after proving the active caller, read its allocator's raw interface
  // value. No COM call is made through that value or any global holder.
  const bool valid=readSrvValue(c.Rbp-0x69,data) && data==c.R13 &&
      readSrvValue(c.Rbp+0x07,engineDevice) && engineDevice==c.R15 &&
      readSrvValue(c.Rbp-0x39,source) && source==c.Rbx &&
      readSrvValue(c.Rdi,holderResource) && holderResource==c.Rbx &&
      readSrvValue(c.Rbp+0x67,allocated) && allocated==handle.ptr &&
      readSrvValue(c.Rdi+0x30,published) && published==handle.ptr &&
      readSrvValue(c.R13+e250::SrvCpuHeap,holderToken) && holderToken==pool.interfaceToken &&
      readSrvValue(c.R13+e250::SrvCpuHeap+0xa0100,stride) && stride==pool.observation.stride &&
      readSrvValue(reinterpret_cast<uintptr_t>(view),actual) &&
      (actual.ViewDimension==D3D12_SRV_DIMENSION_TEXTURE2D || actual.ViewDimension==D3D12_SRV_DIMENSION_TEXTURE2DARRAY);
  if (valid && frozen) *frozen=actual;
  return valid;
}
struct NativeSrvCopyHolder {
  uintptr_t heap;
  UINT firstSlot,capacity,stride,usedSlots;
  uintptr_t samplerSources,unknown,sourceHandles;
  uint8_t unused[0x20];
  SIZE_T cpuStart,gpuStart;
  uint8_t cpuKnown,gpuKnown,padding[6];
  uintptr_t definition;
};
static_assert(offsetof(NativeSrvCopyHolder,sourceHandles)==0x28 && offsetof(NativeSrvCopyHolder,cpuStart)==0x50 &&
              offsetof(NativeSrvCopyHolder,definition)==0x68);
struct NativeSrvCopyRange {
  UINT unknown,sourceIndex;
  uint16_t baseRegister,count;
  uint8_t rest[4];
};
static_assert(sizeof(NativeSrvCopyRange)==16 && offsetof(NativeSrvCopyRange,count)==0xa);
struct VerifiedSrvCopyPayload {
  D3D12_CPU_DESCRIPTOR_HANDLE destination;
  UINT count;
  std::array<D3D12_CPU_DESCRIPTOR_HANDLE,e250::SrvCopyUnitSizeCount> sources;
};
bool proveSrvCopyPayload(const CONTEXT& c,uintptr_t device,UINT nd,const D3D12_CPU_DESCRIPTOR_HANDLE* dst,const UINT* dn,
                         UINT ns,const D3D12_CPU_DESCRIPTOR_HANDLE* src,const UINT* sn,D3D12_DESCRIPTOR_HEAP_TYPE type,
                         VerifiedSrvCopyPayload* frozen=nullptr) {
  const auto& proof=g_engineSrvMutationProof;const auto& pool=proof.pools[1];
  if (!proof.layoutVerified || c.Rip!=g_base+e250::SrvCopyReturn || c.Rbp!=c.Rsp+0x69 ||
      !proof.deviceData || !proof.deviceToken || type!=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV ||
      nd!=1 || !dst || !dn || !src || !ns || ns>e250::SrvCopyUnitSizeCount ||
      reinterpret_cast<uintptr_t>(dst)!=c.Rbp+0x6f || reinterpret_cast<uintptr_t>(dn)!=c.Rbp+0x77 ||
      reinterpret_cast<uintptr_t>(sn)!=g_base+e250::SrvCopyUnitSizes) return false;
  uintptr_t data=0,engineDevice=0;D3D12_CPU_DESCRIPTOR_HANDLE handle{};UINT count=0;
  if (!readSrvValue(c.Rbp+0x7f,data) || data!=proof.deviceData ||
      !readSrvValue(c.Rbp-0x29,engineDevice) || engineDevice!=proof.deviceToken ||
      !readSrvValue(reinterpret_cast<uintptr_t>(dst),handle) || !readSrvValue(reinterpret_cast<uintptr_t>(dn),count) ||
      count!=ns || !srvPoolContains(pool,device,handle.ptr,count)) return false;
  NativeSrvCopyHolder holder{};NativeSrvCopyRange range{};
  if (!readSrvValue(c.Rsi,holder) || holder.heap!=pool.interfaceToken || holder.cpuKnown!=1 || holder.gpuKnown!=1 ||
      !holder.gpuStart || holder.cpuStart!=pool.observation.start || holder.cpuStart!=c.R12 || holder.gpuStart!=c.R15 ||
      holder.stride!=pool.observation.stride || holder.usedSlots>holder.capacity || count>holder.capacity-holder.usedSlots ||
      !holder.definition || holder.definition>UINTPTR_MAX-0x38 || c.Rdi<holder.definition+0x38 ||
      c.Rdi-(holder.definition+0x38)>=64*sizeof(range) || (c.Rdi-(holder.definition+0x38))%sizeof(range) ||
      !readSrvValue(c.Rdi,range) || range.count!=count || !holder.sourceHandles) return false;
  const uint64_t slot=uint64_t(holder.firstSlot)+holder.usedSlots;
  const uint64_t byteOffset=slot*holder.stride;
  if (slot>=pool.slots || count>pool.slots-slot || byteOffset>UINT32_MAX || c.R14!=byteOffset ||
      byteOffset>SIZE_MAX-holder.cpuStart || handle.ptr!=holder.cpuStart+byteOffset ||
      range.sourceIndex>(UINTPTR_MAX-holder.sourceHandles)/sizeof(*src) ||
      reinterpret_cast<uintptr_t>(src)!=holder.sourceHandles+SIZE_T(range.sourceIndex)*sizeof(*src)) return false;
  std::array<UINT,e250::SrvCopyUnitSizeCount> sizes{};
  if (!readableGameValue(reinterpret_cast<uintptr_t>(sn),sizes.data(),size_t(ns)*sizeof(UINT)) ||
      !std::all_of(sizes.begin(),sizes.begin()+ns,[](UINT n){return n==1;})) return false;
  if (frozen) {
    if (!readableGameValue(reinterpret_cast<uintptr_t>(src),frozen->sources.data(),size_t(ns)*sizeof(*src))) return false;
    frozen->destination=handle;frozen->count=count;
  }
  return true;
}
const renderer_id_probe::SrvHeapObservation* verifiedSrvCreateDestination(const void* caller,ID3D12Device* dev,ID3D12Resource* resource,
                  const D3D12_SHADER_RESOURCE_VIEW_DESC* view,D3D12_CPU_DESCRIPTOR_HANDLE handle,D3D12_SHADER_RESOURCE_VIEW_DESC& frozen) {
  const auto& pool=g_engineSrvMutationProof.pools[0];
  if (!g_engineSrvMutationProof.layoutVerified || reinterpret_cast<uintptr_t>(caller)!=g_base+e250::SrvCreateReturn ||
      !renderer_id_probe::srv_shared_slots_observed() || !renderer_id_probe::srv_destination_conflict(pool.observation,handle.ptr,1)) return nullptr;
  CONTEXT frame{};
  if (!srvMutationFrame(caller,e250::SrvCreateReturn,e250::SrvCreateCaller,e250::SrvCreateEnd,e250::SrvCreateUnwind,frame) ||
      !proveSrvCreatePayload(frame,renderer_id_probe::srv_device_identity(dev),resource,view,handle,&frozen)) return nullptr;
  return &g_engineSrvMutationProof.pools[0].observation;
}
const renderer_id_probe::SrvHeapObservation* verifiedSrvCopyDestination(const void* caller,ID3D12Device* dev,UINT nd,
    const D3D12_CPU_DESCRIPTOR_HANDLE* dst,const UINT* dn,UINT ns,const D3D12_CPU_DESCRIPTOR_HANDLE* src,const UINT* sn,
    D3D12_DESCRIPTOR_HEAP_TYPE type,VerifiedSrvCopyPayload& frozen) {
  if (!g_engineSrvMutationProof.layoutVerified || reinterpret_cast<uintptr_t>(caller)!=g_base+e250::SrvCopyReturn ||
      !renderer_id_probe::srv_shared_slots_observed()) return nullptr;
  D3D12_CPU_DESCRIPTOR_HANDLE first{};
  const auto& pool=g_engineSrvMutationProof.pools[1];
  if (nd!=1 || !dst || !ns || ns>e250::SrvCopyUnitSizeCount || !readSrvValue(reinterpret_cast<uintptr_t>(dst),first) ||
      !renderer_id_probe::srv_destination_conflict(pool.observation,first.ptr,ns)) return nullptr;
  CONTEXT frame{};
  if (!srvMutationFrame(caller,e250::SrvCopyReturn,e250::SrvCopyCaller,e250::SrvCopyEnd,e250::SrvCopyUnwind,frame) ||
      !proveSrvCopyPayload(frame,renderer_id_probe::srv_device_identity(dev),nd,dst,dn,ns,src,sn,type,&frozen)) return nullptr;
  return &g_engineSrvMutationProof.pools[1].observation;
}
bool liveComVtable(IUnknown* object) {
  void** vtable=nullptr;
  MEMORY_BASIC_INFORMATION memory{};
  return object && readableGameValue(reinterpret_cast<uintptr_t>(object),&vtable,sizeof(vtable)) && vtable &&
      VirtualQuery(vtable,&memory,sizeof(memory)) && memory.Type==MEM_IMAGE && memory.State==MEM_COMMIT &&
      !(memory.Protect&(PAGE_NOACCESS|PAGE_GUARD));
}
// Only called synchronously after successful GpuApi::InitDevice. The audited
// initializer owns these live COM objects and has published its ready flag.
// No engine pool pointer is read in an arbitrary descriptor mutation hook.
void observeInitializedEngineSrvPools() {
  if (g_deviceHooksStopping) return;
  {std::lock_guard descriptors(g_nativeDescriptorMutex);g_engineSrvMutationProof={};}
  const auto statusBoth=[](uint32_t status) {
    renderer_id_probe::srv_engine_pool_status(0,status);renderer_id_probe::srv_engine_pool_status(1,status);
  };
  if (!g_engineSrvLayoutVerified.load(std::memory_order_acquire)) {statusBoth(RG_SRV_POOL_LAYOUT_UNVERIFIED);return;}
  uintptr_t data=0;ID3D12Device* engineDevice=nullptr;uint8_t ready=0;
  if (!readableGameValue(g_base+e231::kDeviceData,&data,sizeof(data)) || !data ||
      !readableGameValue(data,&ready,sizeof(ready)) || ready!=1) {statusBoth(RG_SRV_POOL_INIT_NOT_READY);return;}
  if (!readableGameValue(data+e250::SrvPoolDevice,&engineDevice,sizeof(engineDevice)) || !liveComVtable(engineDevice)) {
    statusBoth(RG_SRV_POOL_DEVICE_UNAVAILABLE);return;
  }
  ComPtr<ID3D12Device> device;
  if (FAILED(engineDevice->QueryInterface(IID_PPV_ARGS(&device))) || !device) {statusBoth(RG_SRV_POOL_DEVICE_UNAVAILABLE);return;}
  // The actual engine device is known at this point, even when an earlier
  // temporary device was the one intercepted by D3D12CreateDevice.
  ComPtr<IUnknown> base;
  ComPtr<ID3D12Device> native;
  const HRESULT baseResult=device->QueryInterface(renderer_id_probe::StreamlineBaseInterface,reinterpret_cast<void**>(base.GetAddressOf()));
  const bool hooksReady=baseResult==E_NOINTERFACE?deviceHooks(device.Get(),false):
      SUCCEEDED(baseResult) && base && SUCCEEDED(base.As(&native)) && deviceHooks(native.Get(),false);
  if(hooksReady)noise_upload::observe_device(native?native.Get():device.Get());
  if (!hooksReady && !g_deviceHooksStopping) renderer_id_probe::srv_device_observation_failed();
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  if (g_deviceHooksStopping) return;
  g_engineSrvMutationProof.deviceData=data;
  g_engineSrvMutationProof.deviceToken=reinterpret_cast<uintptr_t>(engineDevice);
  g_engineSrvMutationProof.layoutVerified=verifySrvMutationProofLayout();
  constexpr uintptr_t offsets[]={e250::SrvCpuHeap,e250::SrvVisibleHeap};
  constexpr UINT expectedCounts[]={e250::SrvCpuHeapSlots,e250::SrvVisibleHeapSlots};
  for (size_t i=0;i<std::size(offsets);++i) {
    ID3D12DescriptorHeap* raw=nullptr;
    const auto setStatus=[i](uint32_t status){renderer_id_probe::srv_engine_pool_status(static_cast<uint32_t>(i),status);};
    if (!readableGameValue(data+offsets[i],&raw,sizeof(raw)) || !liveComVtable(raw)) {setStatus(RG_SRV_POOL_HEAP_UNAVAILABLE);continue;}
    ComPtr<ID3D12DescriptorHeap> heap;
    if (FAILED(raw->QueryInterface(IID_PPV_ARGS(&heap))) || !heap) {setStatus(RG_SRV_POOL_HEAP_INTERFACE);continue;}
    const auto desc=heap->GetDesc();
    const auto flags=i?D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE:D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (desc.Type!=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || desc.Flags!=flags || desc.NumDescriptors!=expectedCounts[i]) {setStatus(RG_SRV_POOL_DESCRIPTION);continue;}
    const auto observed=renderer_id_probe::observe_srv_heap(device.Get(),heap.Get(),renderer_id_probe::SrvHeapOrigin::EnginePool);
    g_engineSrvMutationProof.pools[i]={observed,reinterpret_cast<uintptr_t>(raw),desc.NumDescriptors};
    using Status=renderer_id_probe::NoiseLookupStatus;
    switch(observed.status) {
      case Status::Ready:setStatus(RG_SRV_POOL_READY);break;
      case Status::RegistryLimit:setStatus(RG_SRV_POOL_REGISTRY_LIMIT);break;
      case Status::IdentityFailed:setStatus(RG_SRV_POOL_IDENTITY_FAILED);break;
      case Status::DeviceUnknown:setStatus(RG_SRV_POOL_DEVICE_UNKNOWN);break;
      default:setStatus(RG_SRV_POOL_HEAP_UNKNOWN);break;
    }
  }
}

const DeviceHooks* findDeviceHooks(void** vtable) {
  for (const auto& hooks : g_deviceHooks) {
    const auto known = hooks.vtable.load(std::memory_order_acquire);
    if (known == vtable) return &hooks;
    if (!known) break;
  }
  return nullptr;
}

template<class Fn>
Fn originalDeviceMethod(ID3D12Device* device, size_t slot) {
  const auto* hooks = findDeviceHooks(*reinterpret_cast<void***>(device));
  return hooks ? reinterpret_cast<Fn>(hooks->originals[slot-DeviceHeapSlot]) : nullptr;
}
void STDMETHODCALLTYPE createSrv(ID3D12Device* dev,ID3D12Resource* res,const D3D12_SHADER_RESOURCE_VIEW_DESC* desc,D3D12_CPU_DESCRIPTOR_HANDLE h) {
  const auto original = originalDeviceMethod<SrvFn>(dev,DeviceSrvSlot);
  if (!original) return;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  renderer_id_probe::SrvHeapObservation destination;
  D3D12_SHADER_RESOURCE_VIEW_DESC frozenView;
  bool proved=false;
  if (!g_deviceHooksStopping)
    if (const auto* proof=verifiedSrvCreateDestination(_ReturnAddress(),dev,res,desc,h,frozenView)) {destination=*proof;proved=true;}
  original(dev,res,desc,h);
  if (g_deviceHooksStopping) return;
  renderer_id_probe::describe_noise(dev,res,proved?&frozenView:desc,h,proved?&destination:nullptr);
}
void STDMETHODCALLTYPE createCbv(ID3D12Device* dev,const D3D12_CONSTANT_BUFFER_VIEW_DESC* desc,D3D12_CPU_DESCRIPTOR_HANDLE h) {
  const auto original = originalDeviceMethod<CbvFn>(dev,DeviceCbvSlot);
  if (!original) return;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  original(dev,desc,h);
  if (!g_deviceHooksStopping) renderer_id_probe::forget_noise(dev,h);
}
void STDMETHODCALLTYPE createUav(ID3D12Device* dev,ID3D12Resource* res,ID3D12Resource* counter,const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc,D3D12_CPU_DESCRIPTOR_HANDLE h) {
  const auto original = originalDeviceMethod<UavFn>(dev,DeviceUavSlot);
  if (!original) return;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  original(dev,res,counter,desc,h);
  if (!g_deviceHooksStopping) renderer_id_probe::forget_noise(dev,h);
}
using DsvFn = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*,
                                       const D3D12_DEPTH_STENCIL_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
using RtvFn = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*,
                                       const D3D12_RENDER_TARGET_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
using CopyDescriptorsFn = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*,
    const UINT*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE);
using CreateHeapFn = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void**);
using CreateDeviceFn = decltype(&D3D12CreateDevice);
void** g_createDeviceDispatch = nullptr;
CreateDeviceFn g_createDevice = nullptr;
void STDMETHODCALLTYPE createDsv(ID3D12Device* dev, ID3D12Resource* res,
    const D3D12_DEPTH_STENCIL_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
  const auto original = originalDeviceMethod<DsvFn>(dev,DeviceDsvSlot);
  if (!original) return;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  original(dev,res,desc,handle);
  if (g_deviceHooksStopping) return;
  renderer_id_probe::describe(dev, res, desc, handle);
}
void STDMETHODCALLTYPE createRtv(ID3D12Device* dev, ID3D12Resource* res,
    const D3D12_RENDER_TARGET_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE handle) {
  const auto original = originalDeviceMethod<RtvFn>(dev,DeviceRtvSlot);
  if (!original) return;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  original(dev,res,desc,handle);
  if (!g_deviceHooksStopping) renderer_id_probe::describe(dev,res,desc,handle);
}
HRESULT STDMETHODCALLTYPE createHeap(ID3D12Device* dev, const D3D12_DESCRIPTOR_HEAP_DESC* desc,
    REFIID id, void** out) {
  const auto original = originalDeviceMethod<CreateHeapFn>(dev,DeviceHeapSlot);
  if (!original) return E_UNEXPECTED;
  std::unique_lock descriptors(g_nativeDescriptorMutex,std::defer_lock);
  if(desc && (desc->Type==D3D12_DESCRIPTOR_HEAP_TYPE_RTV || desc->Type==D3D12_DESCRIPTOR_HEAP_TYPE_DSV ||
      desc->Type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV))descriptors.lock();
  const HRESULT result = original(dev,desc,id,out);
  if (!g_deviceHooksStopping && SUCCEEDED(result) && out && *out && desc &&
      (desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV || desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV ||
       desc->Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)) {
    ComPtr<ID3D12DescriptorHeap> heap;
    if (SUCCEEDED(static_cast<IUnknown*>(*out)->QueryInterface(IID_PPV_ARGS(&heap))))
      renderer_id_probe::register_heap(dev,heap.Get());
    else if (desc->Type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
      renderer_id_probe::observe_srv_heap(dev,nullptr,renderer_id_probe::SrvHeapOrigin::Creation);
  }
  return result;
}
void STDMETHODCALLTYPE copySimple(ID3D12Device* dev, UINT count, D3D12_CPU_DESCRIPTOR_HANDLE dst,
    D3D12_CPU_DESCRIPTOR_HANDLE src, D3D12_DESCRIPTOR_HEAP_TYPE type) {
  const auto original = originalDeviceMethod<CopySimpleFn>(dev,DeviceCopySimpleSlot);
  if (!original) return;
  std::unique_lock descriptors(g_nativeDescriptorMutex,std::defer_lock);
  if(type==D3D12_DESCRIPTOR_HEAP_TYPE_RTV || type==D3D12_DESCRIPTOR_HEAP_TYPE_DSV || type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)descriptors.lock();
  original(dev,count,dst,src,type);
  if (g_deviceHooksStopping || g_copyPrivateDescriptors) return;
  if (type == D3D12_DESCRIPTOR_HEAP_TYPE_RTV || type == D3D12_DESCRIPTOR_HEAP_TYPE_DSV) {
    const auto stride = dev->GetDescriptorHandleIncrementSize(type);
    const auto identity = renderer_id_probe::device_identity(dev);
    for (UINT i = 0; i < count; ++i)
      renderer_id_probe::copy(identity,type,dst.ptr+SIZE_T(i)*stride,src.ptr+SIZE_T(i)*stride);
  }
  if (type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) return;
  renderer_id_probe::copy_noise(dev,1,&dst,&count,1,&src,&count);
}
void STDMETHODCALLTYPE copyDescriptors(ID3D12Device* dev, UINT nd,
    const D3D12_CPU_DESCRIPTOR_HANDLE* dst, const UINT* dn, UINT ns,
    const D3D12_CPU_DESCRIPTOR_HANDLE* src, const UINT* sn, D3D12_DESCRIPTOR_HEAP_TYPE type) {
  const auto original = originalDeviceMethod<CopyDescriptorsFn>(dev,DeviceCopySlot);
  if (!original) return;
  std::unique_lock descriptors(g_nativeDescriptorMutex,std::defer_lock);
  if(type==D3D12_DESCRIPTOR_HEAP_TYPE_RTV || type==D3D12_DESCRIPTOR_HEAP_TYPE_DSV || type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)descriptors.lock();
  renderer_id_probe::SrvHeapObservation destination;
  VerifiedSrvCopyPayload frozen;
  bool proved=false;
  if (type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV && !g_deviceHooksStopping && !g_copyPrivateDescriptors)
    if (const auto* proof=verifiedSrvCopyDestination(_ReturnAddress(),dev,nd,dst,dn,ns,src,sn,type,frozen)) {destination=*proof;proved=true;}
  original(dev,nd,dst,dn,ns,src,sn,type);
  if (g_deviceHooksStopping || g_copyPrivateDescriptors) return;
  if (type != D3D12_DESCRIPTOR_HEAP_TYPE_DSV && type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV &&
      type != D3D12_DESCRIPTOR_HEAP_TYPE_RTV) return;
  if (type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
    // The audited call's source range sizes are all one. Reuse its frozen
    // argument values even if the caller's scratch table changes later.
    if (proved) renderer_id_probe::copy_noise(dev,1,&frozen.destination,&frozen.count,frozen.count,frozen.sources.data(),nullptr,&destination);
    else renderer_id_probe::copy_noise(dev,nd,dst,dn,ns,src,sn);
    return;
  }
  const auto identity=renderer_id_probe::device_identity(dev);
  const auto stride=dev->GetDescriptorHandleIncrementSize(type);
  UINT s=0,offset=0;
  for (UINT d=0;d<nd;++d) for (UINT i=0;i<(dn?dn[d]:1);++i) {
    while (s<ns && offset>=(sn?sn[s]:1)) {++s;offset=0;}
    const SIZE_T address=dst[d].ptr+SIZE_T(i)*stride;
    const SIZE_T source=s<ns?src[s].ptr+SIZE_T(offset++)*stride:0;
    renderer_id_probe::copy(identity,type,address,source);
  }
}
const std::pair<size_t,void*> g_deviceDetours[]{
    {DeviceHeapSlot,reinterpret_cast<void*>(&createHeap)},
    {DeviceCbvSlot,reinterpret_cast<void*>(&createCbv)},
    {DeviceSrvSlot,reinterpret_cast<void*>(&createSrv)},
    {DeviceUavSlot,reinterpret_cast<void*>(&createUav)},
    {DeviceRtvSlot,reinterpret_cast<void*>(&createRtv)},
    {DeviceDsvSlot,reinterpret_cast<void*>(&createDsv)},
    {DeviceCopySlot,reinterpret_cast<void*>(&copyDescriptors)},
    {DeviceCopySimpleSlot,reinterpret_cast<void*>(&copySimple)},
};

bool deviceHooks(ID3D12Device* dev, bool early = false) {
  if (!dev) {renderer_id_probe::device_hooks_failed();return false;}
  auto** vt=*reinterpret_cast<void***>(dev);
  std::lock_guard lock(g_hookMutex);
  if (g_deviceHooksStopping) return false;
  MEMORY_BASIC_INFORMATION memory{};
  if (!VirtualQuery(vt,&memory,sizeof(memory)) || memory.Type != MEM_IMAGE ||
      memory.State != MEM_COMMIT || (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
    renderer_id_probe::device_hooks_failed();
    return false;
  }
  const auto installed=[vt] {
    return std::all_of(std::begin(g_deviceDetours),std::end(g_deviceDetours),[vt](const auto& detour){return vt[detour.first]==detour.second;});
  };
  if (findDeviceHooks(vt)) {
    const bool ready=installed();
    if (!ready) renderer_id_probe::device_hooks_failed();
    return ready;
  }
  for (auto& hooks : g_deviceHooks) {
    if (hooks.vtable.load(std::memory_order_relaxed)) continue;
    DWORD old;
    if (VirtualProtect(vt+DeviceHeapSlot,DeviceHookSpan*sizeof(void*),PAGE_EXECUTE_READWRITE,&old)) {
      for (const auto& [slot,detour] : g_deviceDetours) {
        const auto original=vt[slot];
        if (!original || original==detour) {
          VirtualProtect(vt+DeviceHeapSlot,DeviceHookSpan*sizeof(void*),old,&old);
          renderer_id_probe::device_hooks_failed();return false;
        }
        hooks.originals[slot-DeviceHeapSlot]=original;
      }
      hooks.vtable.store(vt,std::memory_order_release);
      bool ready=true;
      size_t patched=0;
      for (const auto& [slot,detour] : g_deviceDetours) {
        const auto original=hooks.originals[slot-DeviceHeapSlot];
        if (InterlockedCompareExchangePointer(vt+slot,detour,original)!=original) {ready=false;break;}
        ++patched;
      }
      ready=ready && installed();
      if (!ready) for (size_t i=0;i<patched;++i) {
        const auto& [slot,detour]=g_deviceDetours[i];
        InterlockedCompareExchangePointer(vt+slot,hooks.originals[slot-DeviceHeapSlot],detour);
      }
      VirtualProtect(vt+DeviceHeapSlot,DeviceHookSpan*sizeof(void*),old,&old);
      if (ready) renderer_id_probe::device_hooks_ready(early);
      else renderer_id_probe::device_hooks_failed();
      return ready;
    } else {
      renderer_id_probe::device_hooks_failed();
    }
    return false;
  }
  renderer_id_probe::device_hooks_failed();
  return false;
}

void detachDeviceHooks() {
  g_deviceHooksStopping.store(true,std::memory_order_release);
  // Keep the original calls published for threads that already fetched a detour.
  for (const auto& hooks : g_deviceHooks) {
    auto** vt = hooks.vtable.load(std::memory_order_acquire);
    if (!vt) break;
    DWORD old;
    if (!VirtualProtect(vt+DeviceHeapSlot,DeviceHookSpan*sizeof(void*),PAGE_EXECUTE_READWRITE,&old)) continue;
    for (const auto& [slot,detour] : g_deviceDetours)
      InterlockedCompareExchangePointer(vt+slot,hooks.originals[slot-DeviceHeapSlot],detour);
    VirtualProtect(vt+DeviceHeapSlot,DeviceHookSpan*sizeof(void*),old,&old);
  }
  {std::lock_guard descriptors(g_nativeDescriptorMutex);g_engineSrvMutationProof={};}
}

HRESULT WINAPI observeCreateDevice(IUnknown* adapter, D3D_FEATURE_LEVEL level, REFIID id, void** out) {
  const HRESULT result = g_createDevice(adapter,level,id,out);
  if (SUCCEEDED(result) && out && *out) {
    auto* created = static_cast<IUnknown*>(*out);
    ComPtr<IUnknown> base;
    if (SUCCEEDED(created->QueryInterface(renderer_id_probe::StreamlineBaseInterface,
                                         reinterpret_cast<void**>(base.GetAddressOf()))) && base)
      created = base.Get();
    ComPtr<ID3D12Device> device;
    if (SUCCEEDED(created->QueryInterface(IID_PPV_ARGS(&device)))) {
      deviceHooks(device.Get(),true);
      noise_upload::observe_device(device.Get());
    }
  }
  return result;
}

void patchDeviceCreationDispatch() {
  std::lock_guard lock(g_hookMutex);
  if (g_createDeviceDispatch) return;
  renderer_id_probe::device_dispatch_status(RG_ID_DEVICE_DISPATCH_UNVERIFIED);
  auto** slot = reinterpret_cast<void**>(g_base + e250::CreateDeviceDispatch);
  const auto* load = reinterpret_cast<const uint8_t*>(g_base + e250::CreateDeviceDispatchLoad);
  MEMORY_BASIC_INFORMATION memory{};
  if (!VirtualQuery(slot,&memory,sizeof(memory)) || memory.AllocationBase != reinterpret_cast<void*>(g_base) ||
      memory.State != MEM_COMMIT || (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return;
  if (!VirtualQuery(load,&memory,sizeof(memory)) || memory.AllocationBase != reinterpret_cast<void*>(g_base) ||
      memory.State != MEM_COMMIT || (memory.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
      std::memcmp(load,"\x48\x8b\x3d",3) != 0) return;
  int32_t displacement = 0;
  std::memcpy(&displacement,load+3,sizeof(displacement));
  if (reinterpret_cast<uintptr_t>(load)+7+displacement != reinterpret_cast<uintptr_t>(slot)) return;
  auto* original = *slot;
  if (!original) {
    renderer_id_probe::device_dispatch_status(RG_ID_DEVICE_DISPATCH_UNRESOLVED);
    return;
  }
  const auto matchesExport = [original](const wchar_t* name) {
    const auto module = GetModuleHandleW(name);
    return module && reinterpret_cast<void*>(GetProcAddress(module,"D3D12CreateDevice")) == original;
  };
  if (!matchesExport(L"sl.interposer.dll") && !matchesExport(L"d3d12.dll")) {
    renderer_id_probe::device_dispatch_status(RG_ID_DEVICE_DISPATCH_EXPORT_MISMATCH);
    return;
  }
  renderer_id_probe::device_dispatch_status(RG_ID_DEVICE_DISPATCH_WRITE_FAILED);
  DWORD old;
  if (!VirtualProtect(slot,sizeof(*slot),PAGE_READWRITE,&old)) return;
  g_createDevice = reinterpret_cast<CreateDeviceFn>(original);
  if (InterlockedCompareExchangePointer(slot,reinterpret_cast<void*>(&observeCreateDevice),original) == original) {
    g_createDeviceDispatch = slot;
    renderer_id_probe::device_dispatch_status(RG_ID_DEVICE_DISPATCH_INSTALLED);
  }
  VirtualProtect(slot,sizeof(*slot),old,&old);
}
void STDMETHODCALLTYPE barriers(ID3D12GraphicsCommandList* l, UINT n, const D3D12_RESOURCE_BARRIER* values) {
  const bool nativeFlush=reinterpret_cast<uintptr_t>(_ReturnAddress())-g_base==e250::FlushBarriersReturn;
  if (g_transparentMaskFrame.load(std::memory_order_relaxed) && !g_privateDepthWork) for (UINT i=0;i<n;++i) {
    if (values[i].Type!=D3D12_RESOURCE_BARRIER_TYPE_ALIASING) continue;
    noteTransparentWriter(l,false,values[i].Aliasing.pResourceBefore);
    if (values[i].Aliasing.pResourceBefore!=values[i].Aliasing.pResourceAfter)
      noteTransparentWriter(l,false,values[i].Aliasing.pResourceAfter);
  }
  g_barrier(l, n, values);
  const auto epoch = g_stencilEpoch.load(std::memory_order_acquire);
  try {
    auto& b = binding(l);
    auto& states = b.states;
    // Invalidate the affected OM holder before any allocation or early exit
    // in the resource-state journal. A later reseed establishes a state, not
    // the lifetime of the earlier native D32/color binding.
    for (UINT i=0;i<n;++i) {
      const auto& barrier=values[i];
      if (barrier.Type==D3D12_RESOURCE_BARRIER_TYPE_ALIASING &&
          (!barrier.Aliasing.pResourceBefore || !barrier.Aliasing.pResourceAfter ||
           barrier.Aliasing.pResourceBefore==b.transparentDepth.depthResource || barrier.Aliasing.pResourceAfter==b.transparentDepth.depthResource ||
           barrier.Aliasing.pResourceBefore==b.transparentDepth.colorResource || barrier.Aliasing.pResourceAfter==b.transparentDepth.colorResource))
        b.transparentDepth={};
    }
    std::vector<uint8_t> scopedAliases(n,0);
    for(UINT i=0;i<n;++i)if(values[i].Type==D3D12_RESOURCE_BARRIER_TYPE_ALIASING)
      scopedAliases[i]=render_flow::native_alias_barrier(l,b.generation,n,values,i,nativeFlush);
    for (UINT i = 0; i < n; ++i) {
      const auto& v = values[i];
      if (v.Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
        traceDepthCommand(l,v.Aliasing.pResourceBefore,10);
        if(v.Aliasing.pResourceAfter!=v.Aliasing.pResourceBefore)traceDepthCommand(l,v.Aliasing.pResourceAfter,10);
        // Null endpoints have an unknown overlap domain. A later observed
        // native reseed can establish ONE texture's new lifetime, never the
        // validity of the whole list. Explicit endpoints invalidate only them.
        if(!scopedAliases[i] && (!v.Aliasing.pResourceBefore || !v.Aliasing.pResourceAfter)) {
          forgetStates(b);b.wildcardAliasHistory=true;
        } else for(auto* resource:{v.Aliasing.pResourceBefore,v.Aliasing.pResourceAfter}) {
          if(!resource)continue;
          if(!states.contains(resource)) {
            if(states.size()>=1024){if(epoch)bindingFailure(RG_DEPTH_AUDIT_LIST_RESOURCE_LIMIT);forgetStates(b);b.stateHistoryInvalidated=true;return;}
            if(!reserveStateEntry()){if(epoch)bindingFailure(RG_DEPTH_AUDIT_GLOBAL_STATE_LIMIT);forgetStates(b);b.stateHistoryInvalidated=true;return;}
            try{states.try_emplace(resource);}catch(...){g_stateEntries.fetch_sub(1);throw;}
          }
          const auto found=states.find(resource);
          forgetSubresources(found->second);found->second.allKnown=false;
          found->second.aliasUnknown=true;found->second.plane0Blocked=false;found->second.vrsIdentity=0;found->second.vrsTransition=0;
        }
        continue;
      }
      if (v.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) continue;
      const auto& t = v.Transition;
      if(!states.contains(t.pResource)) {
        if(states.size()>=1024) {
          if(epoch)bindingFailure(RG_DEPTH_AUDIT_LIST_RESOURCE_LIMIT);forgetStates(b);b.stateHistoryInvalidated=true;return;
        }
        if(!reserveStateEntry()) {
          if(epoch)bindingFailure(RG_DEPTH_AUDIT_GLOBAL_STATE_LIMIT);forgetStates(b);b.stateHistoryInvalidated=true;return;
        }
        try{states.try_emplace(t.pResource);}catch(...){g_stateEntries.fetch_sub(1);throw;}
      }
      auto& s=states.at(t.pResource);
      if (t.Subresource==0 || t.Subresource==D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
        s.vrsIdentity=0;s.vrsTransition=0;
        const auto frame=g_vrsMapFrame.load(std::memory_order_relaxed);
        if (v.Flags==D3D12_RESOURCE_BARRIER_FLAG_NONE && t.StateAfter==D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE &&
            t.pResource && frame && frame==gpu_assets::current_frame()) {
          s.vrsIdentity=vrsImageIdentity(t.pResource);s.vrsTransition=++g_vrsBarrierSerial;
        }
      }
      if (v.Flags != D3D12_RESOURCE_BARRIER_FLAG_NONE) {
        // A split on stencil does not erase the known depth plane. Preserve
        // plane0 explicitly before discarding the all-subresource statement.
        const bool preserve0=t.Subresource!=0 && t.Subresource!=D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES && s.allKnown;
        const auto plane0=s.all;
        if(t.Subresource==D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)forgetSubresources(s);
        else if(s.subresources.erase(t.Subresource))g_stateEntries.fetch_sub(1);
        s.allKnown=false;
        if(t.Subresource==0 || t.Subresource==D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)s.plane0Blocked=true;
        if(preserve0 && !s.subresources.contains(0)) {
          if(s.subresources.size()>=64){if(epoch)bindingFailure(RG_DEPTH_AUDIT_SUBRESOURCE_LIMIT);forgetSubresources(s);s.plane0Blocked=true;continue;}
          if(!reserveStateEntry()){if(epoch)bindingFailure(RG_DEPTH_AUDIT_GLOBAL_STATE_LIMIT);forgetStates(b);b.stateHistoryInvalidated=true;return;}
          try{s.subresources.emplace(0,plane0);}catch(...){g_stateEntries.fetch_sub(1);throw;}
        }
        continue;
      }
      if (t.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
        forgetSubresources(s);s.allKnown = true; s.all = t.StateAfter;
        s.plane0Blocked=false;s.aliasUnknown=false;
      } else if (s.subresources.size() < 64 || s.subresources.contains(t.Subresource)) {
        if(!s.subresources.contains(t.Subresource)) {
          if(!reserveStateEntry()){if(epoch)bindingFailure(RG_DEPTH_AUDIT_GLOBAL_STATE_LIMIT);forgetStates(b);b.stateHistoryInvalidated=true;return;}
          try{s.subresources.emplace(t.Subresource,t.StateAfter);}catch(...){g_stateEntries.fetch_sub(1);throw;}
        } else s.subresources[t.Subresource]=t.StateAfter;
        if(t.Subresource==0){s.plane0Blocked=false;s.aliasUnknown=false;}
      } else {
        if(epoch)bindingFailure(RG_DEPTH_AUDIT_SUBRESOURCE_LIMIT);
        forgetSubresources(s);s.allKnown=false;
      }
    }
    render_flow::native_state_barriers(l,b.generation,n,values,scopedAliases.data());
  } catch (...) { auto& lost=binding(l);forgetStates(lost);lost.transparentDepth={};lost.stateHistoryInvalidated=true;if(epoch)bindingFailure(RG_DEPTH_AUDIT_STATE_ALLOCATION_FAILED); }
}
uint32_t copyStencil(ID3D12GraphicsCommandList* l, const Binding& b) {
  const auto epoch = g_stencilEpoch.load(std::memory_order_acquire);
  if (!epoch || !b.generation || !b.recordingStartKnown || b.stateHistoryInvalidated ||
      b.wildcardAliasHistory || b.vrsEnhancedBarrier || g_untrackedList7)
    return RG_MASK_STENCIL_STATE;
  if (!b.hasDs) return RG_MASK_STENCIL_DESCRIPTOR;
  const auto& depth = b.probeTargets.boundDepth;
  if (!depth.live()) return RG_MASK_STENCIL_DESCRIPTOR;
  const auto& view = depth.view;
  const auto& vd = view.desc;
  const bool singleView =
      (vd.ViewDimension == D3D12_DSV_DIMENSION_TEXTURE2D && vd.Texture2D.MipSlice == 0) ||
      (vd.ViewDimension == D3D12_DSV_DIMENSION_TEXTURE2DARRAY && vd.Texture2DArray.MipSlice == 0 &&
       vd.Texture2DArray.FirstArraySlice == 0 && vd.Texture2DArray.ArraySize == 1);
  if (!view.resource || vd.Format != DXGI_FORMAT_D32_FLOAT_S8X24_UINT ||
      !singleView)
    return RG_MASK_STENCIL_DESCRIPTOR;
  // The engine owns a live, bound DSV here. Reject arrays/mips/MSAA instead of
  // guessing a plane index or copying a differently sized stencil surface.
  const auto rd = view.resource->GetDesc();
  if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || rd.Width != g_info.width ||
      rd.Height != g_info.height || rd.DepthOrArraySize != 1 || rd.MipLevels != 1 ||
      rd.SampleDesc.Count != 1 ||
      (rd.Format != DXGI_FORMAT_R32G8X24_TYPELESS && rd.Format != DXGI_FORMAT_D32_FLOAT_S8X24_UINT))
    return RG_MASK_STENCIL_DESCRIPTOR;
  const auto found = b.states.find(view.resource);
  if (found == b.states.end() || found->second.aliasUnknown) return RG_MASK_STENCIL_STATE;
  const auto& states = found->second;
  const auto stencil = states.subresources.find(1);
  if (stencil == states.subresources.end() && !states.allKnown) return RG_MASK_STENCIL_STATE;
  const auto before = stencil == states.subresources.end() ? states.all : stencil->second;
  if (!(before & (D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_DEPTH_WRITE)))
    return RG_MASK_STENCIL_STATE;
  D3D12_RESOURCE_BARRIER bs[2]{};
  for (auto& v : bs) v.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  bs[0].Transition = {view.resource, 1, before, D3D12_RESOURCE_STATE_COPY_SOURCE};
  bs[1].Transition = {g_depth.Get(), 1, D3D12_RESOURCE_STATE_DEPTH_WRITE,
                      D3D12_RESOURCE_STATE_COPY_DEST};
  // Do not mutate the engine tracker: both planes return to the exact states
  // observed on this command list, including combined read/SRV states.
  g_om(l, 0, nullptr, FALSE, nullptr);
  g_barrier(l, 2, bs);
  D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
  src.pResource = view.resource; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  src.SubresourceIndex = 1;
  dst.pResource = g_depth.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  dst.SubresourceIndex = 1;
  l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  for (auto& v : bs) std::swap(v.Transition.StateBefore, v.Transition.StateAfter);
  g_barrier(l, 2, bs);
  ++g_info.stencil_copied_ranges;
  return 0;
}
void uavBarrier(ID3D12GraphicsCommandList* list) {
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;
  list->ResourceBarrier(1,&barrier);
}
void dispatch(ID3D12GraphicsCommandList* list, ID3D12PipelineState* pso, uint32_t label, bool preserveGraphics = false,
              bool material = false,bool depthOwner=false) {
  ID3D12DescriptorHeap* heap=g_views.Get();
  // Bypass our tracking hooks: the caller restores the real graphics heaps and
  // every known graphics root table, while compute-root state stays separate.
  if (preserveGraphics && g_heaps) g_heaps(list,1,&heap); else list->SetDescriptorHeaps(1,&heap);
  list->SetComputeRootSignature(g_resolveRoot.Get());
  list->SetPipelineState(pso);
  auto gpu=g_views->GetGPUDescriptorHandleForHeapStart();
  list->SetComputeRootDescriptorTable(0,gpu);
  gpu.ptr+=2*g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  list->SetComputeRootDescriptorTable(1,gpu);
  const uint32_t shape[]={g_info.width,g_info.height,label,g_info.sparse_entry_capacity,g_info.target_count,
      (g_materialEvidence?2u:0u)|(material?1u:0u)|(g_depthOwnerEvidence?8u:0u)|(depthOwner?4u:0u)};
  list->SetComputeRoot32BitConstants(2,6,shape,0);
  list->Dispatch((g_info.width+7)/8,(g_info.height+7)/8,1);
  uavBarrier(list); // Serialize per-pixel lists across all draw/merge pairs.
}
rg_camera_evidence g_camera{sizeof(rg_camera_evidence)};
ComPtr<ID3D12Resource> g_cameraGpu,g_cameraReadback;
ComPtr<ID3D12RootSignature> g_cameraRoot;
ComPtr<ID3D12PipelineState> g_cameraPso;

rg_camera_depth g_dlssDepth{sizeof(rg_camera_depth)};
ComPtr<ID3D12Resource> g_dlssDepthSource,g_dlssDepthReadback,g_dlssDepthMarker;
D3D12_PLACED_SUBRESOURCE_FOOTPRINT g_dlssDepthFootprint{};
uint64_t g_dlssDepthMarkerOffset=0;
uint32_t g_weaponDepthDraws=0;
void* g_dlssDepthCommand=nullptr;
struct StreamlineTagCopyScope {
  uint64_t token=0,frame=0,generation=0;
  const void* node=nullptr;
  ID3D12GraphicsCommandList* list=nullptr;
  const void* source=nullptr;
};
thread_local StreamlineTagCopyScope t_streamlineTagCopy;
uint64_t g_tagCopySerial=0,g_tagCopyToken=0;
// A completion can certify only its own unique evaluation. The serial survives
// cancellation/rearm; a late old callback must never certify a new window.
uint64_t g_depthEvaluationSerial=0,g_depthEvaluationToken=0;
uint32_t g_depthEvaluationAttempts=0;

// One producer per selected frame. These resources are owned until the frame
// fence, including failed/ambiguous attempts. No writer receives engine pointers.
struct AuditImage {
  ComPtr<ID3D12Resource> rb;D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
  uint64_t markerOffset=0,bytes=0;
};
struct PendingTagCopy {
  ComPtr<ID3D12Resource> source,marker;
  AuditImage image;
};
PendingTagCopy g_tagCopyPending;
struct DepthReadTarget {
  ComPtr<ID3D12Resource> texture;
  ComPtr<ID3D12DescriptorHeap> srv;
};
ComPtr<ID3D12RootSignature> g_depthReadRoot;
ComPtr<ID3D12PipelineState> g_depthReadPso;
DepthReadTarget g_dlssDepthRead;
struct DepthProducer {
  uint64_t frame=0,draw=0,generation=0;uint32_t status=0,reason=0,width=0,height=0;
  uint64_t srvEpoch=0;
  ID3D12GraphicsCommandList* list=nullptr;const void* node=nullptr;
  ComPtr<ID3D12Resource> input,target,replay,marker,constantsGpu,constantsRb;
  ComPtr<ID3D12DescriptorHeap> dsv;std::array<ComPtr<ID3D12DescriptorHeap>,2> heaps;
  ComPtr<ID3D12PipelineState> pso;ComPtr<ID3D12RootSignature> graphicsRoot;
  AuditImage inputCopy,targetCopy,replayCopy;
  DepthReadTarget inputRead;
  std::array<rg_depth_state_proof,2> states;
  rg_depth_read_conditions readConditions{};
  bool sourceReadRecorded=false;
  uint32_t bindingReason=0,setupStep=0;
};
DepthProducer g_depthProducer;
struct HairSourceProbe {
  rg_renderer_hair_source info{sizeof(rg_renderer_hair_source), RG_HAIR_DRAW_NOT_OBSERVED};
  rg_depth_state_proof state{};
  uint64_t srvEpoch=0;
  ComPtr<ID3D12Resource> source, nativeScene, marker;
  DepthReadTarget privateRead;
  AuditImage image;
  bool recorded = false;
};
HairSourceProbe g_hairSource;
constexpr uint64_t HairSourceBudget = 32ull * 1024 * 1024;
constexpr uint64_t HairSourceMarker = 0x4356444348414952ull;

void retireHairSource() {
  auto retire = [](auto& object) { if (object) gpu_assets::retire(object.Detach()); };
  retire(g_hairSource.source);
  retire(g_hairSource.nativeScene);
  retire(g_hairSource.marker);
  retire(g_hairSource.privateRead.texture);
  retire(g_hairSource.privateRead.srv);
  retire(g_hairSource.image.rb);
  g_hairSource = {};
}
ComPtr<ID3D12RootSignature> g_depthConstantsRoot;
ComPtr<ID3D12PipelineState> g_depthConstantsPso;
uint64_t g_depthDrawSequence=0;
void retireProducer() {
  auto retire=[](auto& p){if(p)gpu_assets::retire(p.Detach());};
  retire(g_depthProducer.input);retire(g_depthProducer.target);retire(g_depthProducer.replay);retire(g_depthProducer.marker);
  retire(g_depthProducer.constantsGpu);retire(g_depthProducer.constantsRb);retire(g_depthProducer.dsv);
  for(auto& heap:g_depthProducer.heaps)retire(heap);
  retire(g_depthProducer.pso);retire(g_depthProducer.graphicsRoot);
  retire(g_depthProducer.inputCopy.rb);retire(g_depthProducer.targetCopy.rb);retire(g_depthProducer.replayCopy.rb);
  retire(g_depthProducer.inputRead.texture);retire(g_depthProducer.inputRead.srv);
  g_depthProducer={};g_depthDrawSequence=0;
}
bool auditBudget(uint64_t bytes) {
  constexpr uint64_t limit=512ull*1024*1024;
  if(bytes>limit || g_info.gpu_resource_bytes>limit-bytes) {g_info.status=4;return false;}
  g_info.gpu_resource_bytes+=bytes;return true;
}
bool auditImage(ID3D12Device* dev,const D3D12_RESOURCE_DESC& source,AuditImage& out,bool chargeAudit=true) {
  UINT rows=0;UINT64 rowBytes=0,bytes=0;
  dev->GetCopyableFootprints(&source,0,1,0,&out.footprint,&rows,&rowBytes,&bytes);
  if(rows!=source.Height || rowBytes!=source.Width*4 || out.footprint.Footprint.Depth!=1)return false;
  out.markerOffset=(bytes+7)&~uint64_t(7);out.bytes=out.markerOffset+32;
  const auto allocation=(out.bytes+65535)&~uint64_t(65535);
  if(chargeAudit && !auditBudget(allocation))return false;
  D3D12_RESOURCE_DESC b{};b.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;b.Width=out.bytes;b.Height=1;
  b.DepthOrArraySize=1;b.MipLevels=1;b.SampleDesc.Count=1;b.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_READBACK;
  if(FAILED(dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&b,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&out.rb))))return false;
  void* data=nullptr;D3D12_RANGE none{0,0};if(FAILED(out.rb->Map(0,&none,&data)))return false;
  std::memset(static_cast<uint8_t*>(data)+out.markerOffset,0,32);
  D3D12_RANGE tail{SIZE_T(out.markerOffset),SIZE_T(out.bytes)};out.rb->Unmap(0,&tail);return true;
}

bool depthReadPipeline(ID3D12Device* dev) {
  if(g_depthReadPso)return true;
  D3D12_DESCRIPTOR_RANGE ranges[2]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0},{D3D12_DESCRIPTOR_RANGE_TYPE_UAV,1,0,0,1}};
  D3D12_ROOT_PARAMETER parameter{};parameter.ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  parameter.ShaderVisibility=D3D12_SHADER_VISIBILITY_ALL;parameter.DescriptorTable={2,ranges};
  D3D12_ROOT_SIGNATURE_DESC root{1,&parameter,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};ComPtr<ID3DBlob> blob,error;
  if(FAILED(D3D12SerializeRootSignature(&root,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
     FAILED(dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&g_depthReadRoot))))return false;
  D3D12_COMPUTE_PIPELINE_STATE_DESC p{};p.pRootSignature=g_depthReadRoot.Get();p.CS={CVDCDepthRead,sizeof(CVDCDepthRead)};
  return SUCCEEDED(dev->CreateComputePipelineState(&p,IID_PPV_ARGS(&g_depthReadPso)));
}
bool depthComputeReadable(D3D12_RESOURCE_STATES state) {
  constexpr uint32_t reads=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|
    D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_COPY_SOURCE|D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
  return (state&D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)!=0 && !(uint32_t(state)&~reads);
}
bool nativeComputeTables(const Binding& saved) {
  if(!saved.computeRootKnown)return saved.recordingStartKnown && !saved.computeTableMask;
  if(!saved.computeRoot)return !saved.computeTableMask;
  const auto* device=*reinterpret_cast<const uint8_t* const*>(g_base+e231::kDeviceData);
  return device && saved.computeRoot==*reinterpret_cast<ID3D12RootSignature* const*>(device+e250::DeviceComputeRoot);
}
void restoreComputeTables(ID3D12GraphicsCommandList* list,const Binding& saved) {
  // Both native compute-root variants were audited as tables-only. Callers
  // reject other roots before recording a dispatch; no root argument is guessed.
  list->SetComputeRootSignature(saved.computeRootKnown?saved.computeRoot:nullptr);
  for(UINT i=0;i<64;++i)if(saved.computeTableMask&(uint64_t(1)<<i))list->SetComputeRootDescriptorTable(i,saved.computeTables[i]);
}
// Evaluate every applicable condition before recording anything. Graphics-only
// state is deliberately absent: Dispatch neither consumes nor modifies it.
uint32_t depthReadConditions(const Binding& saved,const D3D12_RESOURCE_DESC& desc,
                            bool stateKnown,D3D12_RESOURCE_STATES state,rg_depth_read_conditions& result,bool descriptorKnown=true) {
  result={};if(descriptorKnown){result.source_width=desc.Width;result.source_height=desc.Height;result.source_format=desc.Format;
  result.source_flags=desc.Flags;result.mip_levels=desc.MipLevels;result.array_size=desc.DepthOrArraySize;
  result.sample_count=desc.SampleDesc.Count;result.source_state=state;}
  auto check=[&](unsigned id,bool valid){const auto bit=uint64_t(1)<<id;result.evaluated|=bit;if(!valid)result.failed|=bit;};
  check(1,g_extendedList);check(2,saved.pipelineKnown && saved.pipeline);
  check(3,saved.rootKnown || (saved.recordingStartKnown && !saved.tableMask));
  check(4,saved.computeRootKnown || saved.recordingStartKnown);check(6,saved.heapsKnown);
  check(10,saved.predicationKnown);check(11,!saved.predicated);check(12,saved.queriesKnown);check(13,!saved.queries);
  check(15,nativeComputeTables(saved));
  if(descriptorKnown){check(16,desc.Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D);
  check(17,desc.Width && desc.Height && desc.Width==g_info.width && desc.Height==g_info.height && desc.Width<=16384 && desc.Height<=16384);
  check(18,desc.Format==DXGI_FORMAT_R32_FLOAT || desc.Format==DXGI_FORMAT_R32_TYPELESS || desc.Format==DXGI_FORMAT_R32G8X24_TYPELESS);
  check(19,desc.MipLevels==1 && desc.DepthOrArraySize==1 && desc.SampleDesc.Count==1);
  check(20,!(desc.Flags&D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE));check(21,stateKnown && depthComputeReadable(state));}
  for(uint32_t id=1;id<=21;++id)if(result.failed&(uint64_t(1)<<id))return id;
  return 0;
}
bool prepareDepthRead(ID3D12Device* dev,ID3D12Resource* source,DepthReadTarget& target,bool chargeAudit=true) {
  const auto desc=source->GetDesc();
  if(desc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.MipLevels!=1 || desc.DepthOrArraySize!=1 ||
     desc.SampleDesc.Count!=1 || (desc.Flags&D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) ||
     (desc.Format!=DXGI_FORMAT_R32_FLOAT && desc.Format!=DXGI_FORMAT_R32_TYPELESS && desc.Format!=DXGI_FORMAT_R32G8X24_TYPELESS) ||
     !depthReadPipeline(dev))return false;
  auto color=desc;color.Format=DXGI_FORMAT_R32_UINT;color.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  const auto allocation=dev->GetResourceAllocationInfo(0,1,&color);
  if(allocation.SizeInBytes==UINT64_MAX || (chargeAudit && !auditBudget(allocation.SizeInBytes+65536)))return false;
  D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
  if(FAILED(dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&color,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,IID_PPV_ARGS(&target.texture))))return false;
  D3D12_DESCRIPTOR_HEAP_DESC h{};h.NumDescriptors=2;h.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;h.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if(FAILED(dev->CreateDescriptorHeap(&h,IID_PPV_ARGS(&target.srv))))return false;
  D3D12_SHADER_RESOURCE_VIEW_DESC srv{};srv.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D;
  srv.Format=desc.Format==DXGI_FORMAT_R32G8X24_TYPELESS?DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:DXGI_FORMAT_R32_FLOAT;
  srv.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;srv.Texture2D.MipLevels=1;
  dev->CreateShaderResourceView(source,&srv,target.srv->GetCPUDescriptorHandleForHeapStart());
  auto cpu=target.srv->GetCPUDescriptorHandleForHeapStart();cpu.ptr+=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};uav.Format=DXGI_FORMAT_R32_UINT;uav.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
  dev->CreateUnorderedAccessView(target.texture.Get(),nullptr,&uav,cpu);return true;
}
void recordDepthRead(ID3D12GraphicsCommandList* list,const Binding& saved,const DepthReadTarget& target,UINT width,UINT height) {
  // Bypass our observers: their snapshots continue to describe the game. The
  // native tables-only compute root was qualified before recording commands.
  ID3D12DescriptorHeap* heap=target.srv.Get();
  g_computeRoot(list,g_depthReadRoot.Get());g_heaps(list,1,&heap);
  g_computeTable(list,0,target.srv->GetGPUDescriptorHandleForHeapStart());g_pipeline(list,g_depthReadPso.Get());
  list->Dispatch((width+7)/8,(height+7)/8,1);
  g_heaps(list,saved.heapCount,saved.heaps.data());
  g_computeRoot(list,saved.computeRootKnown?saved.computeRoot:nullptr);
  for(UINT i=0;i<64;++i)if(saved.computeTableMask&(uint64_t(1)<<i))g_computeTable(list,i,saved.computeTables[i]);
  for(UINT i=0;i<64;++i)if(saved.tableMask&(uint64_t(1)<<i))g_graphicsTable(list,i,saved.tables[i]);
  g_pipeline(list,saved.pipeline);
}

void auditCopy(ID3D12GraphicsCommandList* list,ID3D12Resource* source,D3D12_RESOURCE_STATES before,AuditImage& out,unsigned kind) {
  D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition={source,0,before,D3D12_RESOURCE_STATE_COPY_SOURCE};
  if(before!=D3D12_RESOURCE_STATE_COPY_SOURCE)g_barrier(list,1,&barrier);
  D3D12_TEXTURE_COPY_LOCATION src{},dst{};src.pResource=source;src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  dst.pResource=out.rb.Get();dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;dst.PlacedFootprint=out.footprint;
  list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
  list->CopyBufferRegion(out.rb.Get(),out.markerOffset,g_depthProducer.marker.Get(),uint64_t(kind-1)*32,32);
  if(before!=D3D12_RESOURCE_STATE_COPY_SOURCE){std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);g_barrier(list,1,&barrier);}
}
bool auditState(const Binding& b,ID3D12Resource* resource,D3D12_RESOURCE_STATES& out) {
  if(!b.generation)return false;
  const auto f=b.states.find(resource);if(f==b.states.end())return false;
  const auto plane=f->second.subresources.find(0);
  if(plane!=f->second.subresources.end())out=plane->second;
  else if(f->second.allKnown)out=f->second.all;else return false;
  return true;
}

template<size_t N> bool exactTagCopyCode(uintptr_t address,const uint8_t (&expected)[N]) {
  std::array<uint8_t,N> actual{};SIZE_T read=0;
  return address && ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(address),actual.data(),N,&read) &&
         read==N && !std::memcmp(actual.data(),expected,N);
}

bool prepareStreamlineTagCopy(const StreamlineTagCopyScope& scope) {
  // Allocate before entering the SDK, outside its own tag/clone locks. The
  // CopyResource observer only records the already prepared private copy.
  auto* source=static_cast<ID3D12Resource*>(const_cast<void*>(scope.source));
  const auto desc=source->GetDesc();
  if (!tagged_depth_copy::texture(desc,g_info.width,g_info.height)) {
    g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_RESOURCE;return false;
  }
  ComPtr<ID3D12Device> device;PendingTagCopy pending;
  g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_SETUP;
  if (FAILED(source->GetDevice(IID_PPV_ARGS(&device))) || !g_traceTexture) return false;
  if (!auditBudget(65536) || !auditImage(device.Get(),desc,pending.image)) {
    if(g_info.status==4)g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_BUDGET;
    return false;
  }
  if (!tagged_depth_copy::footprint(pending.image.footprint,UINT(desc.Width),desc.Height)) return false;
  D3D12_RESOURCE_DESC buffer{};buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;buffer.Width=tagged_depth_copy::MarkerBytes;buffer.Height=1;
  buffer.DepthOrArraySize=1;buffer.MipLevels=1;buffer.SampleDesc.Count=1;buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_UPLOAD;
  if (FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&pending.marker)))) return false;
  void* data=nullptr;D3D12_RANGE noRead{0,0},written{0,tagged_depth_copy::MarkerBytes};
  if (FAILED(pending.marker->Map(0,&noRead,&data))) return false;
  const uint64_t proof[4]={scope.frame,tagged_depth_copy::Marker,scope.generation,tagged_depth_copy::CloneMarker};
  std::memcpy(data,proof,sizeof(proof));pending.marker->Unmap(0,&written);
  pending.source=source;g_tagCopyPending=std::move(pending);return true;
}

bool streamlineTagCopyState(ID3D12GraphicsCommandList* list,uint64_t generation,ID3D12Resource* source,D3D12_RESOURCE_STATES& state) {
  if (g_untrackedList7 || g_bindingFailure.load() || !g_stencilEpoch.load()) return false;
  std::lock_guard tracked(g_bindingsMutex);
  for (const auto& entry:g_bindings) if (entry.pin.Get()==list) {
    const auto& b=entry.binding;
    return b.generation==generation && b.recordingStartKnown && !b.insideRenderPass && b.predicationKnown && !b.predicated &&
      b.queriesKnown && !b.queries && !b.vrsEnhancedBarrier && materialTextureState(b,source,state) && tagged_depth_copy::readable(state);
  }
  return false;
}

void observeStreamlineTagCopy(ID3D12GraphicsCommandList* list,ID3D12Resource* destination,ID3D12Resource* source,const void* caller) noexcept {
  const auto scope=t_streamlineTagCopy;
  if (!scope.token || source!=scope.source) return;
  try {
    std::lock_guard lock(g_mutex);
    if (g_tagCopyToken!=scope.token || g_dlssDepth.frame!=scope.frame || g_info.frame!=scope.frame) return;
    if (++g_dlssDepth.tag_copy_attempts!=1) {
      g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_AMBIGUOUS;
      if (g_dlssDepth.status==1) g_dlssDepth.status=3;
      return;
    }
    if (g_dlssDepth.status!=0 || g_dlssDepth.tag_copy_status!=RG_TAG_DEPTH_COPY_ARMED ||
        scope.list!=list || scope.node!=render_flow::current_node() || gpu_assets::current_frame()!=scope.frame ||
        !g_info.graph_validated || g_info.status<1 || g_info.status>3) {
      g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_SCOPE;return;
    }
    const auto common=reinterpret_cast<uintptr_t>(GetModuleHandleW(L"sl.common.dll"));
    if (!common || reinterpret_cast<uintptr_t>(caller)!=common+e250::StreamlineCloneCopyReturn ||
        !exactTagCopyCode(common+e250::StreamlineCloneCopyReturn-sizeof(e250::StreamlineCloneCopyCall),e250::StreamlineCloneCopyCall)) {
      g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_CALLSITE;return;
    }
    void* resolved=nullptr;
    if (!destination || destination==source || g_tagCopyPending.source.Get()!=source || !g_tagCopyPending.image.rb || !g_tagCopyPending.marker ||
        !render_flow::resolve_here(e250::ModifiedSceneDepthHash,&resolved) || resolved!=source ||
        !tagged_depth_copy::texture(source->GetDesc(),g_info.width,g_info.height) ||
        !tagged_depth_copy::texture(destination->GetDesc(),g_info.width,g_info.height)) {
      g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_RESOURCE;return;
    }
    // The original SDK transition is observed by the existing barrier hook.
    // Require an explicit state of this same recording and no lost history.
    D3D12_RESOURCE_STATES state{};
    if (!streamlineTagCopyState(list,scope.generation,source,state)) {
      g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_STATE;
      g_dlssDepth.dlss_binding_reason=22;
      g_dlssDepth.read_conditions[1].evaluated|=uint64_t(1)<<22;
      g_dlssDepth.read_conditions[1].failed|=uint64_t(1)<<22;
      return;
    }
    const auto desc=source->GetDesc();
    auto pending=std::exchange(g_tagCopyPending,{});
    auto& image=pending.image;
    g_dlssDepthSource=std::move(pending.source);g_dlssDepthCommand=list;g_dlssDepthReadback=std::move(image.rb);g_dlssDepthMarker=std::move(pending.marker);
    g_dlssDepthFootprint=image.footprint;g_dlssDepthMarkerOffset=image.markerOffset;
    g_dlssDepth.status=1;g_dlssDepth.reason=0;g_dlssDepth.width=UINT(desc.Width);g_dlssDepth.height=desc.Height;
    g_dlssDepth.format=desc.Format;g_dlssDepth.readback_bytes=image.bytes;g_dlssDepth.snapshot_timing=3;
    g_dlssDepth.dlss_binding_reason=0;g_dlssDepth.dlss_setup_step=8;
    auto& conditions=g_dlssDepth.read_conditions[1];conditions={};
    conditions.source_width=desc.Width;conditions.source_height=desc.Height;conditions.source_format=desc.Format;
    conditions.source_flags=desc.Flags;conditions.mip_levels=desc.MipLevels;conditions.array_size=desc.DepthOrArraySize;
    conditions.sample_count=desc.SampleDesc.Count;conditions.source_state=state;
    conditions.evaluated=(uint64_t(1)<<10)|(uint64_t(1)<<11)|(uint64_t(1)<<12)|(uint64_t(1)<<13)|
      (uint64_t(1)<<16)|(uint64_t(1)<<17)|(uint64_t(1)<<18)|(uint64_t(1)<<19)|(uint64_t(1)<<22);
    auto& stateProof=g_dlssDepth.state_proofs[2];stateProof={};stateProof.recording_generation=scope.generation;
    stateProof.status=2;stateProof.state_source=1;stateProof.local_state=stateProof.first_state=stateProof.resolved_state=state;
    stateProof.submission_verified=1;stateProof.anchor_source=1;
    // Same subresource, same original recording, immediately before the SDK
    // CopyResource. The original source remains in COPY_SOURCE throughout.
    PrivateDepthWork privateWork;
    tagged_depth_copy::record(list,source,g_dlssDepthReadback.Get(),g_dlssDepthFootprint,
        g_dlssDepthMarker.Get(),g_dlssDepthMarkerOffset,g_traceTexture);
    g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_RECORDED;
  } catch (...) {
    // The original CopyResource is still forwarded by its hook.
  }
}

bool captureTextureState(const Binding& b,uint64_t frame,uint32_t hash,ID3D12Resource* resource,
                         D3D12_RESOURCE_STATES& state,rg_depth_state_proof& proof) {
  if(auditState(b,resource,state)) {
    proof={};proof.recording_generation=b.generation;proof.status=2;proof.state_source=1;
    proof.local_state=proof.first_state=proof.resolved_state=state;proof.submission_verified=1;proof.anchor_source=1;return true;
  }
  proof={};proof.recording_generation=b.generation;proof.status=3;
  if(g_bindingFailure.load()){proof.reason=27;return false;}
  if(b.stateHistoryInvalidated){proof.reason=36;return false;}
  const auto entry=b.states.find(resource);
  if(entry!=b.states.end() && entry->second.plane0Blocked){proof.reason=28;return false;}
  const bool requireReseed=b.wildcardAliasHistory || (entry!=b.states.end() && entry->second.aliasUnknown);
  if(!render_flow::native_texture_state(frame,hash,b.list,resource,b.generation,requireReseed,&proof)) {
    if(proof.reason==31 && !b.wildcardAliasHistory)proof.reason=34;
    return false;
  }
  constexpr uint32_t reads=D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|
    D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_COPY_SOURCE|D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
  if(proof.first_state!=proof.local_state && ((proof.first_state&~reads) || (proof.local_state&~reads) ||
     (proof.first_state&proof.local_state)!=proof.local_state)){proof.status=3;proof.reason=24;return false;}
  state=static_cast<D3D12_RESOURCE_STATES>(proof.local_state);return true;
}

// Resolve an actual register through the observed graphics root tables, then
// map its GPU handle to a CPU handle in the SAME bound heap. No handle decoding.
// A scalar Texture2D<float> consumes only the first mapped channel. Accept
// valid component maps with x=memory channel 0; other channels are unused.
bool scalarDepthMapping(uint32_t mapping) {
  if((mapping&~0x1fffu) || !(mapping&0x1000u) || (mapping&7u))return false;
  for(unsigned i=0;i<4;++i)if(((mapping>>(i*3))&7u)>5)return false;
  return true;
}
bool auditTable(const uint8_t* def,const Binding& b,ID3D12Device* dev,bool cbv,unsigned reg,D3D12_GPU_DESCRIPTOR_HANDLE& gpu,
                D3D12_CPU_DESCRIPTOR_HANDLE* cpu=nullptr,ID3D12DescriptorHeap** boundHeap=nullptr) {
  const size_t map=cbv?e231::kDefCbvMap+e231::kDefCbvStride:e231::kDefSrvMap+e231::kDefSrvStride;
  const uint8_t bucket=def[map+reg*2];
  if(bucket>=64 || !(b.tableMask&(uint64_t(1)<<bucket)))return false;
  uint16_t base=0;std::memcpy(&base,def+0x38+size_t(bucket)*16+8,2);if(base>reg)return false;
  const auto stride=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  gpu=b.tables[bucket];const uint64_t offset=uint64_t(reg-base)*stride;
  if (!stride || !gpu.ptr || offset>UINT64_MAX-gpu.ptr) return false;
  gpu.ptr+=offset;
  ID3D12DescriptorHeap* match=nullptr;
  D3D12_CPU_DESCRIPTOR_HANDLE handle{};
  for(UINT i=0;i<b.heapCount;++i) if(b.heaps[i]) {
    auto* heap=b.heaps[i];const auto desc=heap->GetDesc();
    if(desc.Type!=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || !(desc.Flags&D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)) continue;
    const auto start=heap->GetGPUDescriptorHandleForHeapStart().ptr;
    const auto size=uint64_t(desc.NumDescriptors)*stride;
    if (!start || gpu.ptr<start || gpu.ptr-start>=size || (gpu.ptr-start)%stride) continue;
    if (match) return false;
    if (cpu) {
      handle=heap->GetCPUDescriptorHandleForHeapStart();
      if (!handle.ptr || gpu.ptr-start>SIZE_MAX-handle.ptr) return false;
      handle.ptr+=SIZE_T(gpu.ptr-start);
    }
    match=heap;
  }
  if (!match) return false;
  if (cpu) *cpu=handle;
  if (boundHeap) *boundHeap=match;
  return true;
}
bool auditConstantsSetup(ID3D12Device* dev) {
  if(g_depthConstantsPso)return true;
  D3D12_DESCRIPTOR_RANGE ranges[4]{};D3D12_ROOT_PARAMETER params[6]{};
  for(UINT i=0;i<4;++i){ranges[i]={D3D12_DESCRIPTOR_RANGE_TYPE_CBV,1,i,0,0};params[i].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;params[i].DescriptorTable={1,&ranges[i]};}
  params[4].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;params[4].Descriptor={0,0};
  params[5].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;params[5].Constants={4,0,4};
  D3D12_ROOT_SIGNATURE_DESC desc{6,params,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};ComPtr<ID3DBlob> blob,error;
  if(FAILED(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
     FAILED(dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&g_depthConstantsRoot))))return false;
  D3D12_COMPUTE_PIPELINE_STATE_DESC cs{};cs.pRootSignature=g_depthConstantsRoot.Get();cs.CS={CVDCDepthConstants,sizeof(CVDCDepthConstants)};
  return SUCCEEDED(dev->CreateComputePipelineState(&cs,IID_PPV_ARGS(&g_depthConstantsPso)));
}

bool prepareDitherResources(ID3D12Device* device) {
  if (!g_ditherRoot || !g_ditherNoiseRoot || !g_ditherConstantsPso || !g_ditherNoisePso) {
    D3D12_DESCRIPTOR_RANGE ranges[3]{};
    ranges[0]={D3D12_DESCRIPTOR_RANGE_TYPE_CBV,1,0,0,0};
    ranges[1]={D3D12_DESCRIPTOR_RANGE_TYPE_CBV,1,1,0,0};
    ranges[2]={D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0};
    D3D12_ROOT_PARAMETER params[5]{};
    for (UINT i=0;i<3;++i) {
      params[i].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      params[i].DescriptorTable={1,&ranges[i]};
    }
    params[3].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;params[3].Descriptor={0,0};
    params[4].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;params[4].Constants={2,0,4};
    const D3D12_ROOT_SIGNATURE_DESC desc{5,params,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob,error;
    ComPtr<ID3D12RootSignature> root,noiseRoot;
    ComPtr<ID3D12PipelineState> constants,noise;
    if (FAILED(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
        FAILED(device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root)))) return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC cs{};cs.pRootSignature=root.Get();
    cs.CS={CVDCDitherConstants,sizeof(CVDCDitherConstants)};
    if (FAILED(device->CreateComputePipelineState(&cs,IID_PPV_ARGS(&constants)))) return false;
    const D3D12_ROOT_PARAMETER noiseParams[2]={params[2],params[3]};
    const D3D12_ROOT_SIGNATURE_DESC noiseDesc{2,noiseParams,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
    blob.Reset();error.Reset();
    if (FAILED(D3D12SerializeRootSignature(&noiseDesc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
        FAILED(device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&noiseRoot)))) return false;
    cs.pRootSignature=noiseRoot.Get();cs.CS={CVDCDitherNoise,sizeof(CVDCDitherNoise)};
    if (FAILED(device->CreateComputePipelineState(&cs,IID_PPV_ARGS(&noise)))) return false;
    g_ditherRoot=std::move(root);g_ditherNoiseRoot=std::move(noiseRoot);
    g_ditherConstantsPso=std::move(constants);g_ditherNoisePso=std::move(noise);
  }
  D3D12_RESOURCE_DESC gpu{};gpu.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;gpu.Width=DitherPayload;
  gpu.Height=1;gpu.DepthOrArraySize=1;gpu.MipLevels=1;gpu.SampleDesc.Count=1;
  gpu.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;gpu.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  auto readback=gpu;readback.Flags=D3D12_RESOURCE_FLAG_NONE;
  const auto a=device->GetResourceAllocationInfo(0,1,&gpu).SizeInBytes;
  const auto b=device->GetResourceAllocationInfo(0,1,&readback).SizeInBytes;
  if (!a || !b || a>DitherGpuBudget || b>DitherGpuBudget || a+b>(DitherGpuBudget-D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT)/RG_DITHER_EVIDENCE_CAPACITY) return false;
  D3D12_DESCRIPTOR_HEAP_DESC views{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,RG_DITHER_EVIDENCE_CAPACITY,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,0};
  device->CreateDescriptorHeap(&views,IID_PPV_ARGS(&g_ditherViews));
  D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
  D3D12_HEAP_PROPERTIES rbHeap{};rbHeap.Type=D3D12_HEAP_TYPE_READBACK;
  for (auto& slot:g_ditherSlots) {
    ComPtr<ID3D12Resource> output,rb;
    // Buffers in COMMON promote on the first UAV access on the recording.
    if (FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&gpu,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&output))) ||
        FAILED(device->CreateCommittedResource(&rbHeap,D3D12_HEAP_FLAG_NONE,&readback,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&rb)))) return false;
    void* data=nullptr;D3D12_RANGE noRead{0,0},written{0,SIZE_T(DitherPayload)};
    if (FAILED(rb->Map(0,&noRead,&data))) return false;
    std::memset(data,0,SIZE_T(DitherPayload));rb->Unmap(0,&written);
    slot.gpu=std::move(output);slot.readback=std::move(rb);
  }
  return true;
}
void prepareVrsMaps(ID3D12Device* device) {
  g_vrsMapSetupStatus=RG_VRS_MAP_UNSUPPORTED_IMAGE;
  D3D12_FEATURE_DATA_D3D12_OPTIONS6 options{};
  if (!device || FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6,&options,sizeof(options))) ||
      options.VariableShadingRateTier!=D3D12_VARIABLE_SHADING_RATE_TIER_2) return;
  g_vrsMapSetupStatus=RG_VRS_MAP_BUDGET;
  D3D12_RESOURCE_DESC buffer{};
  buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;buffer.Width=vrs_map::ReadbackBytes;
  buffer.Height=1;buffer.DepthOrArraySize=1;buffer.MipLevels=1;buffer.SampleDesc.Count=1;
  buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  auto upload=buffer;upload.Width=vrs_map::UploadBytes;
  const auto rbAlloc=device->GetResourceAllocationInfo(0,1,&buffer).SizeInBytes;
  const auto upAlloc=device->GetResourceAllocationInfo(0,1,&upload).SizeInBytes;
  if (!rbAlloc || !upAlloc || rbAlloc>vrs_map::ReadbackBytes || upAlloc>D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT) return;
  D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_READBACK;
  ComPtr<ID3D12Resource> readback,markers;
  if (FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&readback)))) return;
  heap.Type=D3D12_HEAP_TYPE_UPLOAD;
  if (FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&upload,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&markers)))) return;
  D3D12_RANGE noRead{0,0},written{0,SIZE_T(vrs_map::ReadbackBytes)};
  void* data=nullptr;
  if (FAILED(readback->Map(0,&noRead,&data)) || !data) return;
  for (uint32_t i=0;i<RG_COVERAGE_VRS_MAP_CAPACITY;++i)
    std::memset(static_cast<uint8_t*>(data)+uint64_t(i+1)*vrs_map::SlotBytes-vrs_map::MarkerBytes,0,vrs_map::MarkerBytes);
  readback->Unmap(0,&written);
  g_vrsMapReadback=std::move(readback);g_vrsMapUpload=std::move(markers);
  g_vrsMapSetupStatus=RG_VRS_MAP_NOT_ATTEMPTED;
}
bool armCoverage(uint64_t frame,bool dither) {
  const size_t charge=2ull*RG_COVERAGE_DIAGNOSTIC_CAPACITY*(sizeof(rg_coverage_draw_row_v2)+sizeof(rg_coverage_vrs_row)+sizeof(rg_coverage_vrs_map_link))+
      RG_COVERAGE_VRS_MAP_CAPACITY*(sizeof(VrsMapSlot)+sizeof(rg_coverage_vrs_map_evidence))+
      (dither?2ull*RG_DITHER_EVIDENCE_CAPACITY*sizeof(rg_dither_evidence)+
              RG_DITHER_EVIDENCE_CAPACITY*(sizeof(DitherSlot)-sizeof(rg_dither_evidence))+
              RG_DITHER_EVIDENCE_CAPACITY*sizeof(rg_dither_state_row)+
              2ull*RG_COVERAGE_MATERIAL_PROBE_CAPACITY*sizeof(rg_coverage_material_probe_summary):0);
  if (!instance_owners::reserve_diagnostic_bytes(charge)) return false;
  g_coverageCharge=charge;
  try {
    g_coverageRows.reserve(RG_COVERAGE_DIAGNOSTIC_CAPACITY);
    g_coverageVrsRows.reserve(RG_COVERAGE_DIAGNOSTIC_CAPACITY);
    g_vrsMapLinks.reserve(RG_COVERAGE_DIAGNOSTIC_CAPACITY);
    if (g_coverageRows.capacity()!=RG_COVERAGE_DIAGNOSTIC_CAPACITY || g_coverageVrsRows.capacity()!=RG_COVERAGE_DIAGNOSTIC_CAPACITY ||
        g_vrsMapLinks.capacity()!=RG_COVERAGE_DIAGNOSTIC_CAPACITY) return false;
    g_coverageInfo={sizeof(g_coverageInfo),RG_COVERAGE_DIAGNOSTIC_VERSION,0,0,0,0,0,0,frame};
    g_coverageSrvEpoch=renderer_id_probe::srv_provenance_epoch();
    if (dither) prepareDitherResources(g_device.Get());
    if (!g_targetLabels.empty()) prepareVrsMaps(g_device.Get());
    return true;
  } catch (...) { return false; }
}
void retireCoverage() {
  g_vrsMapFrame=0;
  g_materialProbeFrame=0;
  material_probe::cancel(gpu_assets::retire);
  g_materialProbeAttempts.fill(0);g_materialProbeRecorded.fill(0);g_materialProbeSerial=0;
  g_legacyCoverageUnlisted=g_legacyDitherOverflow=0;
  if (!g_coverageInfo.frame && !g_coverageCharge) return;
  g_coverageNodes.clear();
  std::vector<rg_coverage_draw_row_v2>().swap(g_coverageRows);
  std::vector<rg_coverage_vrs_row>().swap(g_coverageVrsRows);
  std::vector<rg_coverage_vrs_map_link>().swap(g_vrsMapLinks);
  for (auto& slot:g_vrsMapSlots) {
    if (slot.source) gpu_assets::retire(slot.source.Detach());
    slot={};
  }
  if (g_vrsMapReadback) gpu_assets::retire(g_vrsMapReadback.Detach());
  if (g_vrsMapUpload) gpu_assets::retire(g_vrsMapUpload.Detach());
  g_vrsMapCount=0;g_vrsMapCounts.fill(0);g_vrsMapNativeAttempts.fill(0);g_vrsMapSetupStatus=RG_VRS_MAP_NOT_ATTEMPTED;
  if (g_coverageCharge) instance_owners::release_diagnostic_bytes(std::exchange(g_coverageCharge,0));
  for (auto& slot:g_ditherSlots) {
    if (slot.gpu) gpu_assets::retire(slot.gpu.Detach());
    if (slot.readback) gpu_assets::retire(slot.readback.Detach());
    if (slot.noiseSource) gpu_assets::retire(slot.noiseSource.Detach());
    if (slot.noiseHeap) gpu_assets::retire(slot.noiseHeap.Detach());
    slot.noiseDevice.Reset();slot.originalNoise={};slot.noiseRevision=slot.noiseSourceRevision=0;
    slot.noiseComponentMapping=slot.noiseCopyObserved=0;slot.evidence={};slot.state={};
    slot.pass=0;slot.psHash={};
  }
  if (g_ditherViews) gpu_assets::retire(g_ditherViews.Detach());
  g_coverageInfo={sizeof(g_coverageInfo)};
  g_coverageSrvEpoch=0;
}
void retireTransparentMask() {
  g_transparentMaskFrame=0;
  std::lock_guard writers(g_transparentWriterMutex);
  transparent_mask::cancel(gpu_assets::retire);
  if (g_transparentRtvHeap) gpu_assets::retire(g_transparentRtvHeap.Detach());
  if (g_transparentDsvHeap) gpu_assets::retire(g_transparentDsvHeap.Detach());
  if (g_transparentNativeColor) gpu_assets::retire(g_transparentNativeColor.Detach());
  for (auto& resource:g_transparentOmPins) if (resource) gpu_assets::retire(resource.Detach());
  std::vector<ComPtr<ID3D12Resource>>().swap(g_transparentOmPins);
  std::vector<TransparentWriter>().swap(g_transparentWriters);
  std::vector<rg_transparent_mask_attempt>().swap(g_transparentAttemptRows);
  g_transparentSlotStates={};
  std::unordered_map<const void*,uint32_t>().swap(g_transparentWriterRanks);
  if (g_transparentCharge) instance_owners::release_diagnostic_bytes(std::exchange(g_transparentCharge,0));
  g_transparentRank=g_transparentCopyRank=UINT32_MAX;
  g_transparentCopyNode=nullptr;
  g_transparentCopyList=nullptr;g_transparentCopyGeneration=0;
  g_transparentNativeColorId=0;g_transparentWriterOverflow=false;
  g_transparentOmCount=g_transparentAttempts=g_transparentRecorded=g_transparentBudgetRejected=0;
  g_transparentMaskReason=RG_TRANSPARENT_MASK_REASON_ALLOC;
}
void armTransparentMask(uint64_t frame,uint32_t width,uint32_t height) {
  constexpr auto charge=TransparentWriterCapacity*sizeof(TransparentWriter)+TransparentOmCapacity*3*sizeof(ComPtr<ID3D12Resource>)+
      DepthTraceGraphCapacity*(64+2*sizeof(DepthTraceGraphNode))+
      RG_TRANSPARENT_MASK_DIAGNOSTIC_CAPACITY*sizeof(rg_transparent_mask_attempt);
  if (!instance_owners::reserve_diagnostic_bytes(charge)) return;
  g_transparentCharge=charge;
  try {
    g_transparentWriters.reserve(TransparentWriterCapacity);
    g_transparentAttemptRows.reserve(RG_TRANSPARENT_MASK_DIAGNOSTIC_CAPACITY);
    g_transparentOmPins.reserve(TransparentOmCapacity*3);
    g_transparentWriterRanks.reserve(DepthTraceGraphCapacity);
    const D3D12_DESCRIPTOR_HEAP_DESC rtv{D3D12_DESCRIPTOR_HEAP_TYPE_RTV,TransparentOmCapacity*3,D3D12_DESCRIPTOR_HEAP_FLAG_NONE,0};
    const D3D12_DESCRIPTOR_HEAP_DESC dsv{D3D12_DESCRIPTOR_HEAP_TYPE_DSV,TransparentOmCapacity,D3D12_DESCRIPTOR_HEAP_FLAG_NONE,0};
    if (SUCCEEDED(g_device->CreateDescriptorHeap(&rtv,IID_PPV_ARGS(&g_transparentRtvHeap))) &&
        SUCCEEDED(g_device->CreateDescriptorHeap(&dsv,IID_PPV_ARGS(&g_transparentDsvHeap))) &&
        transparent_mask::prepare(g_device.Get(),frame,width,height)) {
      g_transparentMaskReason=RG_TRANSPARENT_MASK_REASON_GRAPH;
      g_transparentMaskFrame=frame;
      return;
    }
  } catch (...) {}
  retireTransparentMask();
}
void retireResources() {
  g_captureWork=0;
  retireCoverage();
  retireTransparentMask();
  native_id_capture::cancel();
  std::unordered_map<const void*,uint32_t>().swap(g_targetLabels);
  if (g_targetLabelsCharge) instance_owners::release_diagnostic_bytes(std::exchange(g_targetLabelsCharge,0));
  g_nativeIdNodes.clear();
  g_nativeIdDepthOwnerNodes.clear();
  g_opaqueReplayNodes.clear(); g_hairReplayNodes.clear(); g_depthReplayNodes.clear();
  g_opaqueReplayDsvId = g_sceneSourceId = 0;
  g_outsideNpcRanges = g_outsideUnknownRanges = 0;
  g_materialWriteRejectedRanges = g_splitRejectedRanges = 0;
  g_transparentNodes.clear();g_transparentSetters.clear();
  g_nativeIdDepthNode = nullptr;
  g_nativeIdGraphSignature = 0;
  renderer_id_probe::cancel();
  retireHairSource();
  std::vector<rg_mask_skip>().swap(g_skips);
  std::vector<rg_mask_replay>().swap(g_replays);
  g_maskDiagnostics = {sizeof(g_maskDiagnostics)};
  if (g_maskDiagnosticsCharge)
    instance_owners::release_diagnostic_bytes(std::exchange(g_maskDiagnosticsCharge, 0));
  g_stencilEpoch.store(0,std::memory_order_release);
  clearDepthTrace();
  render_flow::native_state_cancel();
  retireProducer();
  if(g_dlssDepthSource)gpu_assets::retire(g_dlssDepthSource.Detach());
  if(g_dlssDepthReadback)gpu_assets::retire(g_dlssDepthReadback.Detach());
  if(g_dlssDepthMarker)gpu_assets::retire(g_dlssDepthMarker.Detach());
  if(g_dlssDepthRead.texture)gpu_assets::retire(g_dlssDepthRead.texture.Detach());
  if(g_dlssDepthRead.srv)gpu_assets::retire(g_dlssDepthRead.srv.Detach());
  g_dlssDepthCommand=nullptr;
  g_dlssDepthFootprint={};g_dlssDepthMarkerOffset=0;
  g_dlssDepth={sizeof(g_dlssDepth)};g_weaponDepthDraws=0;
  g_tagCopyToken=0;g_tagCopyPending={};
  g_depthEvaluationToken=0;g_depthEvaluationAttempts=0;
  engine_blocks::camera_window(0);
  if(g_cameraGpu)gpu_assets::retire(g_cameraGpu.Detach());
  if(g_cameraReadback)gpu_assets::retire(g_cameraReadback.Detach());
  g_camera={sizeof(g_camera)};
  if (g_depth)
    gpu_assets::retire(g_depth.Detach());
  if (g_labels)
    gpu_assets::retire(g_labels.Detach());
  if (g_materialEvidence) gpu_assets::retire(g_materialEvidence.Detach());
  g_materialRecovery={sizeof(g_materialRecovery)};
  if (g_depthOwnerEntries) gpu_assets::retire(g_depthOwnerEntries.Detach());
  if (g_depthOwnerEvidence) gpu_assets::retire(g_depthOwnerEvidence.Detach());
  g_depthOwnerReplay={sizeof(g_depthOwnerReplay)};
  if (g_scene)
    gpu_assets::retire(g_scene.Detach());
  if (g_heads) gpu_assets::retire(g_heads.Detach());
  if (g_entries) gpu_assets::retire(g_entries.Detach());
  if (g_control) gpu_assets::retire(g_control.Detach());
  g_dsv.Reset();
  if (g_views)
    gpu_assets::retire(g_views.Detach());
  if (g_clearViews) gpu_assets::retire(g_clearViews.Detach());
}
rg_mask_skip maskDraw(const rg_owned_draw& d, const rg_instance_owner& r, const Pso& p, uint32_t why) {
  rg_mask_skip draw{};
  draw.draw_id = d.draw_id;
  draw.mesh_hash = r.mesh_hash;
  std::copy(p.hash.begin(), p.hash.end(), draw.ps_hash);
  std::copy(p.vsHash.begin(), p.vsHash.end(), draw.vs_hash);
  draw.reason = why;
  draw.instances = r.instance_count;
  draw.npc_label = g_targetLabels.at(r.entity);
  draw.state = p.state;
  return draw;
}
void coverageReplay(const rg_owned_draw& d,const rg_instance_owner& r,uint32_t status,uint32_t reason,uint32_t qualification) {
  if (g_coverageRows.empty()) return;
  const auto target=g_targetLabels.find(r.entity);
  if (target==g_targetLabels.end()) return;
  for (auto it=g_coverageRows.rbegin();it!=g_coverageRows.rend() && it->legacy.draw_id==d.draw_id;++it) {
    auto& row=it->legacy;
    if (row.npc_label==target->second && row.mesh_hash==r.mesh_hash && row.first_instance==r.first_instance && row.instances==r.instance_count) {
      row.replay_status=status;row.replay_reason=reason;row.replay_qualification=qualification;
    }
  }
}
void coverageGeometry(const rg_owned_draw& d,const rg_instance_owner& r,uint32_t analysis,bool qualified=false,bool recorded=false) {
  const auto target=g_targetLabels.find(r.entity);
  if (target==g_targetLabels.end() || g_coverageInfo.frame!=d.host_frame) return;
  if (qualified) ++g_coverageInfo.reserved; // v2 geometry-only ranges, including unlisted rows
  for (auto it=g_coverageRows.rbegin();it!=g_coverageRows.rend() && it->legacy.draw_id==d.draw_id;++it) {
    auto& row=it->legacy;
    if (row.npc_label!=target->second || row.mesh_hash!=r.mesh_hash || row.first_instance!=r.first_instance || row.instances!=r.instance_count) continue;
    it->depth_replay_analysis=analysis;
    if (qualified) {
      row.replay_status=RG_COVERAGE_REPLAY_GEOMETRY_ONLY;row.replay_reason=0;row.replay_qualification=RG_MASK_SHADER_DEPTH_VS_ONLY;
      it->geometry_recorded=recorded;
    }
  }
}
void skip(const rg_owned_draw& d, const rg_instance_owner& r, const Pso& p, uint32_t why) {
  ++g_info.skipped_ranges;
  coverageReplay(d,r,2,why,0);
  if (g_captureWork.load() & RG_CAPTURE_MASK_DETAILS) {
    ++g_maskDiagnostics.omissions_by_reason[why < RG_MASK_REASON_COUNT ? why : 0];
    if (g_skips.size() < RG_MASK_DRAW_DIAGNOSTIC_CAPACITY) {
      g_skips.push_back(maskDraw(d, r, p, why));
      return;
    }
  }
  g_info.skips_truncated = 1;
}
}  // namespace

void observe_device_creation() {
  const bool verified=verifyEngineSrvLayout();
  g_engineSrvLayoutVerified.store(verified,std::memory_order_release);
  renderer_id_probe::srv_engine_layout_verified(verified);
  patchDeviceCreationDispatch();
}
void observe_device_initialized() { observeInitializedEngineSrvPools(); }
bool material_probe_needed() noexcept {
  const auto frame=g_materialProbeFrame.load(std::memory_order_relaxed);
  const auto vrsFrame=g_vrsMapFrame.load(std::memory_order_relaxed);
  const auto transparentFrame=g_transparentMaskFrame.load(std::memory_order_relaxed);
  if (!frame && !vrsFrame && !transparentFrame) return false;
  const auto current=gpu_assets::current_frame();
  return (frame && frame==current) || (vrsFrame && vrsFrame==current) || (transparentFrame && transparentFrame==current);
}
void material_draw_begin(const rg_draw_info& draw,void* list) noexcept {
  if (t_materialDraw.depth++) {t_materialDraw.invalid=true;return;}
  t_materialDraw={};t_materialDraw.depth=1;t_materialDraw.draw=draw;
  t_materialDraw.list=static_cast<ID3D12GraphicsCommandList*>(list);
}
void material_draw_end() noexcept {
  if (t_materialDraw.depth && !--t_materialDraw.depth) t_materialDraw={};
}

namespace {
ComPtr<ID3D12RootSignature> g_paletteRoot;
ComPtr<ID3D12PipelineState> g_palettePso;
HRESULT paletteSetup(ID3D12Device* device) {
  if(g_palettePso)return S_OK;
  D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0};
  D3D12_ROOT_PARAMETER params[4]{};
  params[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[0].DescriptorTable={1,&range};
  params[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister=1;
  params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;
  params[3].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[3].Constants.Num32BitValues=1;
  D3D12_ROOT_SIGNATURE_DESC desc{4,params,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
  ComPtr<ID3DBlob> blob,error;
  auto hr=D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error);
  if(FAILED(hr))return hr;
  hr=device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&g_paletteRoot));
  if(FAILED(hr))return hr;
  D3D12_COMPUTE_PIPELINE_STATE_DESC cs{}; cs.pRootSignature=g_paletteRoot.Get(); cs.CS={CVDCPaletteCopy,sizeof(CVDCPaletteCopy)};
  return device->CreateComputePipelineState(&cs,IID_PPV_ARGS(&g_palettePso));
}
// Resolve only live engine-owned buffers containing the actual IA view. Retain
// the matched resource through GPU completion; never infer a resource from a VA.
ID3D12Resource* instanceResource(uint64_t va,uint64_t bytes) {
  thread_local std::vector<uint32_t> cached;
  thread_local uint64_t cacheFrame=UINT64_MAX;
  const auto frame=gpu_assets::current_frame();
  if(frame!=cacheFrame) {cached.clear();cacheFrame=frame;}
  const auto match=[&](uint32_t id)->ID3D12Resource* {
    uint64_t size=0;auto* r=static_cast<ID3D12Resource*>(render_flow::engine_buffer(id,&size));
    if(!r)return nullptr;
    const auto base=r->GetGPUVirtualAddress();
    return va>=base && va-base<=size && bytes<=size-(va-base)?r:nullptr;
  };
  for(auto id:cached)if(auto* r=match(id)) {r->AddRef();return r;}
  for(uint32_t id=1;id<=e231::kTexSlots;++id)if(auto* r=match(id)) {
    if(cached.size()<32)cached.push_back(id);r->AddRef();return r;
  }
  return nullptr;
}
}
bool palette_frame(uint64_t frame) {
  std::lock_guard lock(g_mutex);
  return g_enabled && g_info.frame==frame && g_info.status>=1 && g_info.status<=3;
}
PaletteCopy copy_palette(uint8_t* context,const rg_owned_draw& draw,const rg_instance_owner& range,uint32_t count) {
  PaletteCopy out;out.status=2;
  if(!context) {out.reason=RG_SKIN_COPY_NO_CONTEXT;return out;}
  if(!count || count>1024) {out.reason=RG_SKIN_COPY_INVALID_COUNT;return out;}
  if(range.instance_count!=1) {out.reason=RG_SKIN_COPY_NOT_SINGLE_INSTANCE;return out;}
  if(draw.draw.kind!=RG_DRAW_INDEXED) {out.reason=RG_SKIN_COPY_NOT_INDEXED;return out;}
  auto* list=*reinterpret_cast<ID3D12GraphicsCommandList**>(context+e231::kCtxCmdList);
  auto* bound=*reinterpret_cast<ID3D12PipelineState**>(context+e231::kCtxPso);
  if(!list) {out.reason=RG_SKIN_COPY_NO_COMMAND_LIST;return out;}
  std::lock_guard lock(g_mutex);
  auto p=livePso(bound);
  if(p==g_psos.end()) {out.reason=RG_SKIN_COPY_PSO_NOT_OBSERVED;return out;}
  // Record identity BEFORE rejecting a shader/layout. Never imply audit success.
  std::copy(p->second.vsHash.begin(),p->second.vsHash.end(),out.vsHash);
  out.instanceSlot=p->second.paletteSlot;
  const auto& observed=binding(list);
  if(out.instanceSlot<32 && (observed.vertexMask&(1u<<out.instanceSlot)))
    out.instanceStride=observed.vertexBuffers[out.instanceSlot].StrideInBytes;
  if(std::all_of(p->second.vsHash.begin(),p->second.vsHash.end(),[](uint8_t b){return b==0;})) {
    out.reason=RG_SKIN_COPY_VS_HASH_UNAVAILABLE;return out;
  }
  if(!p->second.paletteAudited) {out.reason=RG_SKIN_COPY_VS_NOT_AUDITED;return out;}
  if(p->second.paletteSlot>=32) {out.reason=p->second.paletteLayoutReason;return out;}
  out.status=3;
  const Binding saved=binding(list);
  if(!saved.heapsKnown || !saved.rootKnown || !saved.pipelineKnown || saved.pipeline!=bound ||
     saved.graphicsRoot!=p->second.nativeIdRoot || !nativeComputeTables(saved)) {out.reason=RG_SKIN_COPY_UNKNOWN_ROOT_OR_HEAPS;return out;}
  if(!g_info.graph_validated || g_info.frame!=draw.host_frame ||
     !g_allowedNodes.contains(render_flow::current_node()) || draw.flags || draw.draw.flags) {out.reason=RG_SKIN_COPY_UNVERIFIED_SUBMISSION;return out;}
  if(!(saved.vertexMask&(1u<<p->second.paletteSlot))) {out.reason=RG_SKIN_COPY_INSTANCE_VB_NOT_BOUND;return out;}
  auto* fr=*reinterpret_cast<const uint8_t* const*>(context+e231::kCtxFrameRes);
  const auto* def=fr?*reinterpret_cast<const uint8_t* const*>(fr+e231::kFrDef):nullptr;
  if(!def) {out.reason=RG_SKIN_COPY_NO_FRAME_DEFINITION;return out;}
  const uint8_t bucket=def[e231::kDefSrvMap+10*2]; // VS stage 0, t10
  if(bucket>=64 || !(saved.tableMask&(uint64_t(1)<<bucket))) {out.reason=RG_SKIN_COPY_UNKNOWN_T10_TABLE;return out;}
  uint16_t baseRegister=0; std::memcpy(&baseRegister,def+0x38+size_t(bucket)*16+8,2);
  if(baseRegister>10) {out.reason=RG_SKIN_COPY_T10_BEFORE_TABLE_BASE;return out;}
  ComPtr<ID3D12Device> device; if(FAILED(list->GetDevice(IID_PPV_ARGS(&device)))) {out.reason=RG_SKIN_COPY_NO_DEVICE;return out;}
  const auto stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  auto table=saved.tables[bucket]; table.ptr+=uint64_t(10-baseRegister)*stride;
  bool descriptorInHeap=false;
  for(UINT i=0;i<saved.heapCount;++i) if(saved.heaps[i] && saved.heaps[i]->GetDesc().Type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
    const auto start=saved.heaps[i]->GetGPUDescriptorHandleForHeapStart().ptr;
    const auto size=uint64_t(saved.heaps[i]->GetDesc().NumDescriptors)*stride;
    descriptorInHeap=table.ptr>=start && table.ptr-start<size && (table.ptr-start)%stride==0;
  }
  if(!descriptorInHeap) {out.reason=RG_SKIN_COPY_T10_OUTSIDE_HEAP;return out;}
  const auto& vb=saved.vertexBuffers[p->second.paletteSlot];
  out.instanceStride=vb.StrideInBytes;
  const uint64_t at=uint64_t(range.first_instance)*vb.StrideInBytes;
  if(vb.StrideInBytes!=64) {out.reason=RG_SKIN_COPY_STRIDE_NOT_64;return out;}
  if(at>vb.SizeInBytes || 64>vb.SizeInBytes-at) {out.reason=RG_SKIN_COPY_INSTANCE_OUTSIDE_VB;return out;}
  out.status=4;
  ComPtr<ID3D12Resource> source; source.Attach(instanceResource(vb.BufferLocation+at,64));
  if(!source) {out.reason=RG_SKIN_COPY_INSTANCE_RESOURCE_UNKNOWN;return out;}
  D3D12_HEAP_PROPERTIES heap{}; D3D12_HEAP_FLAGS heapFlags{};
  if(FAILED(source->GetHeapProperties(&heap,&heapFlags))) {out.reason=RG_SKIN_COPY_INSTANCE_HEAP_UNKNOWN;return out;}
  // UPLOAD/GPU_UPLOAD have immutable GENERIC_READ. Other heap types require
  // an observed NPSR state on THIS recording list; no guessed transitions.
  const auto st=saved.states.find(source.Get());
  if(heap.Type!=D3D12_HEAP_TYPE_UPLOAD && uint32_t(heap.Type)!=5 &&
     (st==saved.states.end() || !st->second.allKnown || !(st->second.all&D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))) {out.reason=RG_SKIN_COPY_INSTANCE_STATE_UNVERIFIED;return out;}
  out.status=5;
  auto hr=paletteSetup(device.Get());
  if(FAILED(hr)) {out.reason=RG_SKIN_COPY_PIPELINE_UNAVAILABLE;out.failureHresult=hr;return out;}
  const uint64_t bytes=96+uint64_t(count)*48;
  D3D12_RESOURCE_DESC buffer{};buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;buffer.Width=bytes;buffer.Height=1;
  buffer.DepthOrArraySize=1;buffer.MipLevels=1;buffer.SampleDesc.Count=1;buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  buffer.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  auto readbackDesc=buffer;readbackDesc.Flags=D3D12_RESOURCE_FLAG_NONE;
  const auto gpuAllocation=device->GetResourceAllocationInfo(0,1,&buffer).SizeInBytes;
  const auto readbackAllocation=device->GetResourceAllocationInfo(0,1,&readbackDesc).SizeInBytes;
  if (!gpuAllocation || !readbackAllocation || gpuAllocation==UINT64_MAX || readbackAllocation==UINT64_MAX ||
      gpuAllocation>UINT64_MAX-readbackAllocation) {
    out.reason=RG_SKIN_COPY_ALLOCATION_INFO_FAILED;return out;
  }
  // Charge only a fully qualified copy, using the device's committed sizes.
  constexpr uint64_t minimum=D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
  const uint64_t gpuCharge=(std::max)(gpuAllocation,minimum), readbackCharge=(std::max)(readbackAllocation,minimum);
  if (gpuCharge>UINT64_MAX-readbackCharge) {out.reason=RG_SKIN_COPY_ALLOCATION_INFO_FAILED;return out;}
  struct Reservation {
    uint32_t slot;
    ~Reservation() {if(slot)gpu_assets::release_palette(slot);}
  } reservation{gpu_assets::reserve_palette(gpuCharge+readbackCharge)};
  if (!reservation.slot) {out.reason=RG_SKIN_COPY_GPU_BUDGET_EXHAUSTED;return out;}
  D3D12_HEAP_PROPERTIES props{};props.Type=D3D12_HEAP_TYPE_DEFAULT;
  ComPtr<ID3D12Resource> gpu,rb;
  out.reason=RG_SKIN_COPY_GPU_ALLOCATION_FAILED;
  hr=device->CreateCommittedResource(&props,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,IID_PPV_ARGS(&gpu));
  if(FAILED(hr)) {out.failureHresult=hr;return out;}
  out.reason=RG_SKIN_COPY_READBACK_ALLOCATION_FAILED;props.Type=D3D12_HEAP_TYPE_READBACK;
  hr=device->CreateCommittedResource(&props,D3D12_HEAP_FLAG_NONE,&readbackDesc,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&rb));
  if(FAILED(hr)) {out.failureHresult=hr;return out;}
  out.reason=RG_SKIN_COPY_READBACK_MAP_FAILED;void* mapped=nullptr;D3D12_RANGE noRead{0,0},written{0,16};
  hr=rb->Map(0,&noRead,&mapped);
  if(FAILED(hr) || !mapped) {out.failureHresult=FAILED(hr)?hr:E_POINTER;return out;}
  std::memset(mapped,0,16);rb->Unmap(0,&written);
  // No allocations or fallible setup after touching command-list state.
  out.gpu=gpu.Detach();out.readback=rb.Detach();out.instance=source.Detach();out.bytes=bytes;out.status=1;out.reason=RG_SKIN_COPY_RECORDED;
  out.reservation=std::exchange(reservation.slot,0u);
  list->SetComputeRootSignature(g_paletteRoot.Get());list->SetPipelineState(g_palettePso.Get());
  list->SetComputeRootDescriptorTable(0,table);
  list->SetComputeRootShaderResourceView(1,vb.BufferLocation+at);
  list->SetComputeRootUnorderedAccessView(2,out.gpu->GetGPUVirtualAddress());
  list->SetComputeRoot32BitConstant(3,count,0);
  list->Dispatch((count*12+63)/64,1,1);
  D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition={out.gpu,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};
  g_barrier(list,1,&barrier);
  list->CopyBufferRegion(out.readback,0,out.gpu,0,bytes);
  // Direct COM work never changed native root caches. Restore exact roots and
  // arguments instead of asking the engine to select a different compute root.
  list->SetGraphicsRootSignature(saved.graphicsRoot);
  g_heaps(list,saved.heapCount,saved.heaps.data());
  restoreComputeTables(list,saved);
  for(UINT i=0;i<64;++i)if(saved.tableMask&(uint64_t(1)<<i))g_graphicsTable(list,i,saved.tables[i]);
  list->SetPipelineState(bound);
  return out;
}

int32_t enable() {
  g_enabled = true;
  return 0;
}
bool needed() {
  return g_enabled.load();
}
// Two original 2.5 VS audited from shader_final.cache: MeshStatic decal/metal,
// CBVs only, POSITION + INSTANCE_TRANSFORM, no palette SRV or skinning inputs.
// This does not establish absence of an earlier compute deformation.
void classifyPalettePso(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d,Pso& p) {
  if(p.paletteAudited && p.paletteSlot<32) {p.paletteClass=RG_SKIN_DRAW_PALETTE;p.paletteReason=RG_SKIN_DRAW_AUDITED;return;}
  const auto name=hex(p.vsHash);
  if(name!="4b6312c5df247309cfaaa1b1007f5605" && name!="63b953ceda8a5e56c1ab75dbbcac0962")return;
  p.paletteReason=RG_SKIN_DRAW_GEOMETRY_STAGE;
  if(!d.VS.BytecodeLength || d.GS.BytecodeLength || d.HS.BytecodeLength || d.DS.BytecodeLength ||
     d.StreamOutput.NumEntries || d.StreamOutput.NumStrides || d.PrimitiveTopologyType!=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE)return;
  p.paletteReason=RG_SKIN_DRAW_LAYOUT;
  if(!d.InputLayout.pInputElementDescs || !d.InputLayout.NumElements || d.InputLayout.NumElements>64)return;
  uint32_t slot=UINT32_MAX,transforms=0;bool position=false;
  for(UINT i=0;i<d.InputLayout.NumElements;++i) {
    const auto& e=d.InputLayout.pInputElementDescs[i];if(!e.SemanticName)return;
    if(std::strcmp(e.SemanticName,"INSTANCE_SKINNING_DATA")==0 || std::strcmp(e.SemanticName,"BLENDINDICES")==0 ||
       std::strcmp(e.SemanticName,"BLENDWEIGHT")==0 || std::strcmp(e.SemanticName,"BLENDWEIGHTS")==0)return;
    if(std::strcmp(e.SemanticName,"POSITION")==0) {
      if(position || e.SemanticIndex || e.InputSlot>=32 || e.Format==DXGI_FORMAT_UNKNOWN ||
         e.InputSlotClass!=D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA || e.InstanceDataStepRate)return;
      position=true;
    }
    if(std::strcmp(e.SemanticName,"INSTANCE_TRANSFORM")==0) {
      if(e.SemanticIndex>2 || (transforms&(1u<<e.SemanticIndex)) || e.InputSlot>=32 ||
         e.AlignedByteOffset!=16*e.SemanticIndex || e.Format!=DXGI_FORMAT_R32G32B32A32_FLOAT ||
         e.InputSlotClass!=D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA || e.InstanceDataStepRate!=1)return;
      if(slot==UINT32_MAX)slot=e.InputSlot;if(slot!=e.InputSlot)return;
      transforms|=1u<<e.SemanticIndex;
    }
  }
  if(position && transforms==7) {p.paletteClass=RG_SKIN_DRAW_NO_PALETTE;p.paletteReason=RG_SKIN_DRAW_AUDITED;p.noPaletteSlot=slot;}
}
rg_skinning_draw_status classify_skinning_draw(uint8_t* context,const rg_owned_draw& draw) {
  rg_skinning_draw_status out{sizeof(out)};out.frame=draw.host_frame;out.draw_id=draw.draw_id;out.instance_slot=UINT32_MAX;
  out.reason=RG_SKIN_DRAW_SCOPE;
  std::lock_guard lock(g_mutex);
  if(!context || draw.view || draw.node_hash!=15253558024475347786ull || draw.flags ||
     draw.host_frame!=g_info.frame || !g_info.graph_validated || !g_allowedNodes.contains(render_flow::current_node()) ||
     g_info.status<1 || g_info.status>3 || draw.draw.flags || draw.draw.kind!=RG_DRAW_INDEXED || !draw.draw.count || !draw.draw.instances)return out;
  out.reason=RG_SKIN_DRAW_CONTEXT;
  if(context[e231::kCtxGraphicsDirty])return out;
  auto* list=*reinterpret_cast<ID3D12GraphicsCommandList**>(context+e231::kCtxCmdList);
  auto* pipeline=*reinterpret_cast<ID3D12PipelineState**>(context+e231::kCtxPso);
  if(!list || !g_vt || *reinterpret_cast<void***>(list)!=g_vt)return out;
  std::lock_guard bindings(g_bindingsMutex);
  const Binding* saved=nullptr;
  for(const auto& b:g_bindings)if(b.pin.Get()==list){saved=&b.binding;break;}
  if(!saved || !saved->generation || !saved->pipelineKnown || saved->pipeline!=pipeline)return out;
  out.recording_generation=saved->generation;out.reason=RG_SKIN_DRAW_PSO_UNKNOWN;
  const auto it=livePso(pipeline);if(it==g_psos.end() || !saved->rootKnown || saved->graphicsRoot!=it->second.nativeIdRoot)return out;
  const auto& p=it->second;std::copy(p.vsHash.begin(),p.vsHash.end(),out.vs_hash);
  out.reason=p.paletteReason;if(p.paletteClass==RG_SKIN_DRAW_UNKNOWN)return out;
  if(p.paletteClass==RG_SKIN_DRAW_NO_PALETTE) {
    const auto slot=p.noPaletteSlot;out.reason=RG_SKIN_DRAW_INSTANCE_STREAM;
    if(slot>=32 || !(saved->vertexMask&(1u<<slot)))return out;
    const auto& vb=saved->vertexBuffers[slot];
    if(!vb.BufferLocation || vb.SizeInBytes<48 || (vb.StrideInBytes!=48 && vb.StrideInBytes!=64))return out;
    out.instance_slot=slot;out.instance_stride=vb.StrideInBytes;
  }
  out.classification=p.paletteClass;out.reason=RG_SKIN_DRAW_AUDITED;return out;
}
void on_pso(ID3D12PipelineState* source, const D3D12_GRAPHICS_PIPELINE_STATE_DESC& d) {
  if (!needed() || !source)
    return;
  try {
    ComPtr<ID3D12Device> device;
    if (SUCCEEDED(source->GetDevice(IID_PPV_ARGS(&device)))) {
      ComPtr<IUnknown> base;
      ComPtr<ID3D12Device> native;
      const auto hr=device->QueryInterface(renderer_id_probe::StreamlineBaseInterface,
                                           reinterpret_cast<void**>(base.GetAddressOf()));
      const bool ready=hr==E_NOINTERFACE?deviceHooks(device.Get()):
          SUCCEEDED(hr) && base && SUCCEEDED(base.As(&native)) && deviceHooks(native.Get());
      if (!ready && !g_deviceHooksStopping) renderer_id_probe::srv_device_observation_failed();
    }
    std::lock_guard lock(g_mutex);
    if (!g_device)
      source->GetDevice(IID_PPV_ARGS(&g_device));
    if (g_psos.size()>=MaxRegisteredPsos || (g_nativeIdPsoStamp%64)==0)
      reapSourcePsos();
    auto old = g_psos.find(source);
    if (old != g_psos.end()) {
      if (!retireSourcePso(old->second)) {
        if (old->second.life) old->second.life->store(false,std::memory_order_release);
        g_psoLifeDeaths.fetch_add(1,std::memory_order_release);
        return;
      }
      g_psos.erase(old);
      pruneLegacyShaders();
      native_id_capture::reclaim_sources();
    }
    if (g_psos.size() >= MaxRegisteredPsos) {
      ++g_psoRegistryLimitHits;
      return;
    }
    // Engine-owned PSOs can release their private COM observers after logical
    // host detachment, even if descriptor-heap registration never ran.
    static const bool modulePinned=[] {
      HMODULE module{};
      return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
          reinterpret_cast<LPCWSTR>(&on_pso),&module)!=FALSE;
    }();
    if (!modulePinned) { ++g_psoLifeFailures;return; }
    auto life=std::make_shared<std::atomic<bool>>(true);
    ComPtr<IUnknown> observer;
    observer.Attach(new PsoLifeObserver(life));
    const uint64_t stamp=++g_nativeIdPsoStamp;
    if (!stamp || FAILED(source->SetPrivateData(NativeIdPsoKey,sizeof(stamp),&stamp)) ||
        FAILED(source->SetPrivateDataInterface(SourcePsoLifeKey,observer.Get()))) {
      ++g_psoLifeFailures;
      return;
    }
    const auto entry=g_psos.try_emplace(source).first;
    Pso& p=entry->second;
    p.life=std::move(life);
    p.nativeIdStamp=stamp;
    p.nativeIdRoot=d.pRootSignature;
    try {
    p.reason = check(d, p);
    bool anyColorWrites=false;
    for (UINT i=0;i<d.NumRenderTargets;++i)
      anyColorWrites |= (d.BlendState.RenderTarget[d.BlendState.IndependentBlendEnable?i:0].RenderTargetWriteMask &
                         D3D12_COLOR_WRITE_ENABLE_ALL)!=0;
    const bool depthWrites=d.DepthStencilState.DepthEnable && d.DepthStencilState.DepthWriteMask==D3D12_DEPTH_WRITE_MASK_ALL;
    p.materialWriteRejected = (native_id_capture::is_gbuffer_layout(d) && !native_id_shader::has_material_writes(d)) ||
                              (!anyColorWrites && !depthWrites);
    if (p.materialWriteRejected && (!p.reason || p.reason==RG_MASK_UNKNOWN_SHADER)) p.reason=RG_MASK_STATE;
    p.splitReplaySafe = native_id_shader::split_replay_safe(d);
    p.materialReplayCandidate = !p.materialWriteRejected && native_id_shader::opaque_replay_candidate(d);
    // A historically recognized pair can fail the old state gate (e.g. an
    // EQUAL/KEEP hair PSO with a different PS). A compatible actual PSO is
    // eligible for the independent asynchronous DXIL inspection. Do not
    // retain the legacy qualification or bypass other rejection reasons.
    if (p.reason == RG_MASK_STATE && p.materialReplayCandidate) {
      p.reason = RG_MASK_UNKNOWN_SHADER;
      p.qualification = 0;
      p.features = 0;
      p.copyStencil = false;
    }
    p.pixelShaderPresent=d.PS.BytecodeLength!=0;
    p.depthVsOnly=!p.pixelShaderPresent && native_id_shader::depth_replay_candidate(d);
    // Historical read-only VS lists also admitted some null-PS pipelines.
    // Apply the same structural inspection and geometry-only policy to all
    // such draws, independent of the legacy hash classification.
    if (p.depthVsOnly) {p.reason=RG_MASK_UNKNOWN_SHADER;p.qualification=0;}
    else if (!p.pixelShaderPresent && !p.reason) {p.reason=RG_MASK_STATE;p.qualification=0;}
    p.depthReplayCandidate = p.depthVsOnly || (p.reason == RG_MASK_UNKNOWN_SHADER && native_id_shader::depth_replay_candidate(d));
    p.ditherAudited = auditedDitherShader(hex(p.hash),d.PS);
    p.blendedMaterialCandidate = native_id_shader::blended_material_candidate(d);
    const bool blendAudit = p.blendedMaterialCandidate;
    p.nativeId = native_id_capture::remember(d,device.Get(),p.nativeIdLimits,p.depthReplayCandidate,blendAudit);
    if (!p.nativeId && (p.nativeIdLimits & (1u<<RG_RENDERER_ID_LIMIT_PIPELINE_BYTES))) {
      // The descriptor is still borrowed here. Make one immediate attempt
      // after reclaiming dead sources; later draws cannot reconstruct it.
      reapSourcePsos(true);
      p.nativeId=native_id_capture::remember(d,device.Get(),p.nativeIdLimits,p.depthReplayCandidate,blendAudit);
    }
    p.opaqueReplayCandidate = p.reason == RG_MASK_UNKNOWN_SHADER && p.materialReplayCandidate;
    p.targetCount = std::min<UINT>(d.NumRenderTargets, 8);
    p.depthFormat = d.DSVFormat;
    p.depthWriteMask = d.DepthStencilState.DepthWriteMask;
    p.independentBlend=d.BlendState.IndependentBlendEnable!=FALSE;
    p.alphaToCoverage=d.BlendState.AlphaToCoverageEnable!=FALSE;
    p.stencilReadMask=d.DepthStencilState.StencilReadMask;p.stencilWriteMask=d.DepthStencilState.StencilWriteMask;
    const auto stencilFace=[](const D3D12_DEPTH_STENCILOP_DESC& f) {
      return rg_renderer_id_stencil_face{uint32_t(f.StencilFunc),uint32_t(f.StencilFailOp),uint32_t(f.StencilDepthFailOp),uint32_t(f.StencilPassOp)};
    };
    p.stencilFront=stencilFace(d.DepthStencilState.FrontFace);p.stencilBack=stencilFace(d.DepthStencilState.BackFace);
    for (UINT i = 0; i < p.targetCount; ++i) {
      p.targetFormats[i] = d.RTVFormats[i];
      const auto& blend=d.BlendState.RenderTarget[d.BlendState.IndependentBlendEnable ? i : 0];
      p.writeMasks[i] = blend.RenderTargetWriteMask;
      p.blend[i]={uint8_t(blend.BlendEnable!=FALSE),uint8_t(blend.LogicOpEnable!=FALSE),uint8_t(blend.SrcBlend),
          uint8_t(blend.DestBlend),uint8_t(blend.BlendOp),uint8_t(blend.SrcBlendAlpha),uint8_t(blend.DestBlendAlpha),
          uint8_t(blend.BlendOpAlpha),uint8_t(blend.LogicOp),blend.RenderTargetWriteMask};
    }
    p.depthAudited=hex(p.hash)==e250::WeaponDepthPixelShader && hex(p.vsHash)==e250::WeaponDepthVertexShader &&
      !d.GS.BytecodeLength && !d.HS.BytecodeLength && !d.DS.BytecodeLength && !d.StreamOutput.NumEntries &&
      d.StreamOutput.RasterizedStream==0 &&
      (d.RasterizerState.CullMode==D3D12_CULL_MODE_NONE ||
       (d.RasterizerState.CullMode==D3D12_CULL_MODE_BACK && !d.RasterizerState.FrontCounterClockwise) ||
       (d.RasterizerState.CullMode==D3D12_CULL_MODE_FRONT && d.RasterizerState.FrontCounterClockwise)) &&
      d.PrimitiveTopologyType==D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE &&
      d.NumRenderTargets==0 && d.SampleDesc.Count==1 && d.SampleMask==UINT_MAX &&
      d.DepthStencilState.DepthEnable && d.DepthStencilState.DepthWriteMask==D3D12_DEPTH_WRITE_MASK_ALL &&
      d.DepthStencilState.DepthFunc==D3D12_COMPARISON_FUNC_ALWAYS && !d.DepthStencilState.StencilEnable &&
      d.RasterizerState.FillMode==D3D12_FILL_MODE_SOLID && !d.RasterizerState.ForcedSampleCount &&
      d.RasterizerState.ConservativeRaster==D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF &&
      !d.RasterizerState.DepthBias && !d.RasterizerState.SlopeScaledDepthBias &&
      !d.BlendState.AlphaToCoverageEnable &&
      (d.DSVFormat==DXGI_FORMAT_D32_FLOAT || d.DSVFormat==DXGI_FORMAT_D32_FLOAT_S8X24_UINT);
    p.hairSourceAudited=hex(p.hash)==e250::HairFullscreenPixelShader && hex(p.vsHash)==e250::HairFullscreenVertexShader &&
      d.NumRenderTargets==1 && d.RTVFormats[0]==DXGI_FORMAT_R32_UINT && d.SampleDesc.Count==1 &&
      !d.DepthStencilState.DepthEnable && !d.DepthStencilState.StencilEnable &&
      !d.BlendState.RenderTarget[0].BlendEnable && !d.BlendState.RenderTarget[0].LogicOpEnable &&
      !d.GS.BytecodeLength && !d.HS.BytecodeLength && !d.DS.BytecodeLength;
    p.auditDsvFormat=d.DSVFormat;if(p.depthAudited || p.hairSourceAudited)p.auditRoot=d.pRootSignature;
    if (!p.reason) {
      const size_t estimate =
          d.InputLayout.NumElements * (sizeof(D3D12_INPUT_ELEMENT_DESC) + 128) + sizeof(GeometryDesc);
      const auto vs = keepShader(d.VS, estimate);
      const auto ps = keepShader(d.PS, estimate);
      if (estimate > MaxDescBytes || g_descBytes + g_shaderBytes > MaxDescBytes - estimate || !vs ||
          (d.PS.BytecodeLength && !ps))
        p.reason = RG_MASK_BUDGET;
      else {
        auto g = std::make_unique<GeometryDesc>();
        g->desc = d;
        g->root = d.pRootSignature;
        g->bytes = estimate;
        g->vs = vs;
        g->ps = ps;
        if (d.InputLayout.NumElements)
          g->layout.assign(d.InputLayout.pInputElementDescs,
                           d.InputLayout.pInputElementDescs + d.InputLayout.NumElements);
        g->names.reserve(g->layout.size());
        for (auto& item : g->layout) {
          g->names.emplace_back(item.SemanticName ? item.SemanticName : "");
          item.SemanticName = g->names.back().c_str();
        }
        g->desc.VS = {g->vs->data(), g->vs->size()};
        g->desc.InputLayout = {g->layout.data(), static_cast<UINT>(g->layout.size())};
        g->desc.PS = ps ? D3D12_SHADER_BYTECODE{ps->data(), ps->size()} : D3D12_SHADER_BYTECODE{};
        g->desc.CachedPSO = {};
        g->desc.NumRenderTargets = 0;
        for (auto& f : g->desc.RTVFormats)
          f = DXGI_FORMAT_UNKNOWN;
        g->desc.DSVFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        g->desc.DepthStencilState.StencilEnable = p.copyStencil;
        g->desc.DepthStencilState.StencilWriteMask = 0;
        g->desc.DepthStencilState.DepthEnable = TRUE;
        g->desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        g->desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
        // Original PS outputs remain intact; color outputs are unbound. Its
        // discard and shader depth control writes to our private DSV.
        g_descBytes += g->bytes;
        p.geometry = std::move(g);
      }
    }
    char vsText[33]{};
    for(size_t i=0;i<16;++i) sprintf_s(vsText+i*2,3,"%02x",p.vsHash[i]);
    p.paletteAudited=std::binary_search(std::begin(PaletteVertexShaders),std::end(PaletteVertexShaders),vsText,
      [](const char* a,const char* b){return std::strcmp(a,b)<0;});
    p.cameraAudited=std::binary_search(std::begin(CameraVertexShaders),std::end(CameraVertexShaders),vsText,
      [](const char* a,const char* b){return std::strcmp(a,b)<0;});
    uint32_t instanceSlot=UINT32_MAX; unsigned transforms=0;
    for(UINT i=0;i<d.InputLayout.NumElements;++i) {
      const auto& e=d.InputLayout.pInputElementDescs[i];
      if(e.SemanticName && std::strcmp(e.SemanticName,"INSTANCE_TRANSFORM")==0 && e.SemanticIndex<3 &&
         e.AlignedByteOffset==e.SemanticIndex*16 && e.Format==DXGI_FORMAT_R32G32B32A32_FLOAT &&
         e.InputSlotClass==D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA && e.InstanceDataStepRate==1) {
        if(instanceSlot==UINT32_MAX)instanceSlot=e.InputSlot;
        if(instanceSlot==e.InputSlot)transforms|=1u<<e.SemanticIndex;
      }
    }
    if(transforms==7)p.paletteLayoutReason=RG_SKIN_COPY_NO_SKINNING_SEMANTIC;
    for(UINT i=0;i<d.InputLayout.NumElements;++i) {
      const auto& e=d.InputLayout.pInputElementDescs[i];
      if(transforms==7 && e.SemanticName && std::strcmp(e.SemanticName,"INSTANCE_SKINNING_DATA")==0 && e.SemanticIndex==0) {
        p.paletteLayoutReason=e.Format!=DXGI_FORMAT_R32G32B32A32_UINT?RG_SKIN_COPY_SKINNING_FORMAT:
          e.AlignedByteOffset!=48?RG_SKIN_COPY_SKINNING_OFFSET:e.InputSlot!=instanceSlot?RG_SKIN_COPY_SKINNING_STREAM:
          e.InputSlotClass!=D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA || e.InstanceDataStepRate!=1?RG_SKIN_COPY_SKINNING_STEP:RG_SKIN_COPY_SLOT_OUT_OF_RANGE;
      }
      if(transforms==7 && e.SemanticName && std::strcmp(e.SemanticName,"INSTANCE_SKINNING_DATA")==0 &&
         e.SemanticIndex==0 && e.AlignedByteOffset==48 && e.InputSlot==instanceSlot &&
         e.Format==DXGI_FORMAT_R32G32B32A32_UINT && e.InputSlotClass==D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA &&
         e.InstanceDataStepRate==1) {p.paletteSlot=e.InputSlot;p.paletteLayoutReason=e.InputSlot<32?RG_SKIN_COPY_RECORDED:RG_SKIN_COPY_SLOT_OUT_OF_RANGE;}
    }
    classifyPalettePso(d,p);
    native_id_capture::register_pipeline(p.nativeId,gpu_assets::current_frame(),p.opaqueReplayCandidate || p.depthReplayCandidate ||
        (p.blendedMaterialCandidate && p.depthFormat==DXGI_FORMAT_D32_FLOAT));
    } catch (...) {
      if (p.life) p.life->store(false,std::memory_order_release);
      if (retireSourcePso(p)) g_psos.erase(entry);
      else g_psoLifeDeaths.fetch_add(1,std::memory_order_release);
    }
  } catch (...) { /* Missing entries are explicit omissions; never unwind through the engine. */
  }
}
bool reserve_state_evidence(){return reserveStateEntry();}
void release_state_evidence(uint32_t entries){g_stateEntries.fetch_sub(entries);}
uint64_t recording_generation(void* list,bool create) {
  if(!list || !g_hooksReady.load() || *reinterpret_cast<void***>(list)!=g_vt)return 0;
  try {
    if(create)return binding(static_cast<ID3D12GraphicsCommandList*>(list)).generation;
    std::lock_guard lock(g_bindingsMutex);for(const auto& entry:g_bindings)if(entry.pin.Get()==list)return entry.binding.generation;
  }catch(...){}return 0;
}
bool recorded_texture_state(void* list,uint64_t generation,void* resource,uint32_t* state) {
  if(!list || !resource || !state)return false;
  std::lock_guard lock(g_bindingsMutex);
  for(const auto& entry:g_bindings)if(entry.pin.Get()==list && entry.binding.generation==generation) {
    const auto& b=entry.binding;if(b.stateHistoryInvalidated)return false;
    const auto found=b.states.find(static_cast<ID3D12Resource*>(resource));if(found==b.states.end())return false;
    const auto plane=found->second.subresources.find(0);
    if(plane!=found->second.subresources.end()){*state=plane->second;return true;}
    if(found->second.allKnown){*state=found->second.all;return true;}return false;
  }return false;
}
bool whole_noise_recording_safe(void* list,uint64_t generation,void* resource) {
  if(!list || !generation || !resource || g_untrackedList7)return false;
  std::lock_guard lock(g_bindingsMutex);
  for(const auto& entry:g_bindings)if(entry.pin.Get()==list && entry.binding.generation==generation) {
    const auto& b=entry.binding;
    if(!b.recordingStartKnown || b.stateHistoryInvalidated || b.wildcardAliasHistory || b.vrsEnhancedBarrier)return false;
    const auto found=b.states.find(static_cast<ID3D12Resource*>(resource));
    return found==b.states.end() || (!found->second.aliasUnknown && !found->second.plane0Blocked && found->second.subresources.empty());
  }
  return false;
}
bool noise_recording_untracked(void* list,uint64_t generation,void* resource) {
  if(!list || !generation || !resource || g_untrackedList7)return false;
  std::lock_guard lock(g_bindingsMutex);
  for(const auto& entry:g_bindings)if(entry.pin.Get()==list && entry.binding.generation==generation) {
    const auto& b=entry.binding;
    return b.recordingStartKnown && !b.stateHistoryInvalidated && !b.wildcardAliasHistory &&
      !b.vrsEnhancedBarrier && b.states.find(static_cast<ID3D12Resource*>(resource))==b.states.end();
  }
  return false;
}
bool transparent_state_recording_safe(void* list,uint64_t generation,void* resource) {
  if(!list || !generation || !resource || g_untrackedList7)return false;
  std::lock_guard tracked(g_bindingsMutex);
  for(const auto& entry:g_bindings)if(entry.pin.Get()==list && entry.binding.generation==generation) {
    const auto& b=entry.binding;
    if(!b.recordingStartKnown || b.stateHistoryInvalidated || b.wildcardAliasHistory || b.vrsEnhancedBarrier)return false;
    const auto found=b.states.find(static_cast<ID3D12Resource*>(resource));
    if(found==b.states.end())return true;
    const auto& state=found->second;
    return !state.aliasUnknown && !state.plane0Blocked &&
      (state.subresources.empty() || (state.subresources.size()==1 && state.subresources.contains(0)));
  }
  return false;
}
bool whole_vrs_recording_safe(void* list,uint64_t generation,void* resource) {
  if(!list || !generation || !resource || g_untrackedList7)return false;
  std::lock_guard tracked(g_bindingsMutex);
  for(const auto& entry:g_bindings)if(entry.pin.Get()==list && entry.binding.generation==generation) {
    const auto& b=entry.binding;
    if(!b.recordingStartKnown || b.stateHistoryInvalidated || b.wildcardAliasHistory || b.vrsEnhancedBarrier)return false;
    const auto found=b.states.find(static_cast<ID3D12Resource*>(resource));
    return found==b.states.end() || (!found->second.aliasUnknown && !found->second.plane0Blocked && found->second.subresources.empty());
  }
  return false;
}
bool recorded_whole_noise_state(void* list,uint64_t generation,void* resource,uint32_t* state) {
  if(!list || !resource || !state || g_untrackedList7)return false;
  std::lock_guard lock(g_bindingsMutex);
  for(const auto& entry:g_bindings)if(entry.pin.Get()==list && entry.binding.generation==generation) {
    const auto& b=entry.binding;
    if(!b.recordingStartKnown || b.stateHistoryInvalidated || b.wildcardAliasHistory || b.vrsEnhancedBarrier)return false;
    const auto found=b.states.find(static_cast<ID3D12Resource*>(resource));
    if(found==b.states.end() || found->second.aliasUnknown || found->second.plane0Blocked ||
       !found->second.allKnown || !found->second.subresources.empty())return false;
    *state=found->second.all;return true;
  }
  return false;
}
void observe_list(uint8_t* ctx) {
  if (g_hooksReady.load(std::memory_order_acquire))
    return;
  if (!needed() || !ctx)
    return;
  auto* l = *reinterpret_cast<ID3D12GraphicsCommandList**>(ctx + e231::kCtxCmdList);
  if (!l)
    return;
  std::lock_guard lock(g_hookMutex);
  if (g_vt)
    return;
  auto** vt = *reinterpret_cast<void***>(l);
  ComPtr<ID3D12GraphicsCommandList4> extended;
  g_extendedList=SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&extended))) && extended.Get()==reinterpret_cast<ID3D12GraphicsCommandList4*>(l);
  ComPtr<ID3D12GraphicsCommandList8> list8;
  const bool supportsList8=SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&list8)));
  g_list8=supportsList8 && list8.Get()==reinterpret_cast<ID3D12GraphicsCommandList8*>(l);
  g_untrackedList8=supportsList8 && !g_list8;
  g_list5=sameList5(l);
  ComPtr<ID3D12GraphicsCommandList6> list6;
  const bool supportsList6=SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&list6)));
  g_list6=supportsList6 && list6.Get()==reinterpret_cast<ID3D12GraphicsCommandList6*>(l);
  g_untrackedList6=supportsList6 && !g_list6;
  ComPtr<ID3D12GraphicsCommandList7> list7;
  const bool supportsList7=SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&list7)));
  g_list7=supportsList7 && list7.Get()==reinterpret_cast<ID3D12GraphicsCommandList7*>(l);
  g_untrackedList7=supportsList7 && !g_list7;
  ComPtr<ID3D12GraphicsCommandList9> list9;
  g_untrackedList9=SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&list9))) && list9.Get()!=reinterpret_cast<ID3D12GraphicsCommandList9*>(l);
  ComPtr<ID3D12GraphicsCommandList10> list10;
  const bool supportsList10=SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&list10)));
  g_list10=supportsList10 && list10.Get()==reinterpret_cast<ID3D12GraphicsCommandList10*>(l);
  g_untrackedList10=supportsList10 && !g_list10;
  const size_t slots=g_list10?76:g_list8?72:g_list7?71:g_list6?70:g_list5?69:g_extendedList?67:50;
  DWORD old;
  if (!VirtualProtect(vt + 10, slots * sizeof(void*), PAGE_EXECUTE_READWRITE, &old))
    return;
  g_traceDraw=reinterpret_cast<DrawFn>(vt[12]);vt[12]=reinterpret_cast<void*>(&depthDraw);
  g_traceIndexed=reinterpret_cast<IndexedFn>(vt[13]);vt[13]=reinterpret_cast<void*>(&depthIndexed);
  g_transparentDispatch=reinterpret_cast<DispatchFn>(vt[14]);vt[14]=reinterpret_cast<void*>(&transparentDispatch);
  g_traceTexture=reinterpret_cast<CopyTextureFn>(vt[16]);vt[16]=reinterpret_cast<void*>(&depthTexture);
  g_traceResource=reinterpret_cast<CopyResourceFn>(vt[17]);vt[17]=reinterpret_cast<void*>(&depthResource);
  g_traceTiles=reinterpret_cast<TilesFn>(vt[18]);vt[18]=reinterpret_cast<void*>(&depthTiles);
  g_traceResolve=reinterpret_cast<ResolveFn>(vt[19]);vt[19]=reinterpret_cast<void*>(&depthResolve);
  g_traceClear=reinterpret_cast<ClearDsvFn>(vt[47]);vt[47]=reinterpret_cast<void*>(&depthClear);
  g_transparentClearRtv=reinterpret_cast<ClearRtvFn>(vt[48]);vt[48]=reinterpret_cast<void*>(&transparentClearRtv);
  g_transparentClearUavUint=reinterpret_cast<ClearUavUintFn>(vt[49]);vt[49]=reinterpret_cast<void*>(&transparentClearUavUint);
  g_transparentClearUavFloat=reinterpret_cast<ClearUavFloatFn>(vt[50]);vt[50]=reinterpret_cast<void*>(&transparentClearUavFloat);
  g_traceDiscard=reinterpret_cast<DiscardFn>(vt[51]);vt[51]=reinterpret_cast<void*>(&depthDiscard);
  g_traceIndirect=reinterpret_cast<IndirectFn>(vt[59]);vt[59]=reinterpret_cast<void*>(&depthIndirect);
  if(g_extendedList){
    g_traceResolveRegion=reinterpret_cast<ResolveRegionFn>(vt[64]);vt[64]=reinterpret_cast<void*>(&depthResolveRegion);
    g_tracePassBegin=reinterpret_cast<PassBeginFn>(vt[68]);vt[68]=reinterpret_cast<void*>(&depthPassBegin);
    g_tracePassEnd=reinterpret_cast<PassEndFn>(vt[69]);vt[69]=reinterpret_cast<void*>(&depthPassEnd);
    g_transparentDispatchRays=reinterpret_cast<DispatchRaysFn>(vt[76]);vt[76]=reinterpret_cast<void*>(&transparentDispatchRays);
  }
  if(g_list6){g_transparentDispatchMesh=reinterpret_cast<DispatchMeshFn>(vt[79]);vt[79]=reinterpret_cast<void*>(&transparentDispatchMesh);}
  if(g_list10){g_transparentDispatchGraph=reinterpret_cast<DispatchGraphFn>(vt[85]);vt[85]=reinterpret_cast<void*>(&transparentDispatchGraph);}
  g_topology=reinterpret_cast<TopologyFn>(vt[20]);g_pipeline=reinterpret_cast<PipelineFn>(vt[25]);
  if(g_extendedList)g_pipeline1=reinterpret_cast<Pipeline1Fn>(vt[75]);
  g_reset = reinterpret_cast<ResetFn>(vt[10]);
  g_clear = reinterpret_cast<ClearFn>(vt[11]);
  g_viewport = reinterpret_cast<ViewportFn>(vt[21]);
  g_scissor=reinterpret_cast<ScissorFn>(vt[22]);
  g_blendFactor=reinterpret_cast<BlendFactorFn>(vt[23]);g_stencilRef=reinterpret_cast<StencilRefFn>(vt[24]);
  if(g_list8)g_stencilRefs=reinterpret_cast<StencilRefsFn>(vt[81]);
  g_barrier = reinterpret_cast<BarrierFn>(vt[26]);
  g_heaps = reinterpret_cast<HeapsFn>(vt[28]);
  g_bundle = reinterpret_cast<BundleFn>(vt[27]);
  g_computeRoot=reinterpret_cast<GraphicsRootFn>(vt[29]);g_computeTable=reinterpret_cast<GraphicsTableFn>(vt[31]);
  g_graphicsRoot = reinterpret_cast<GraphicsRootFn>(vt[30]);
  g_graphicsTable = reinterpret_cast<GraphicsTableFn>(vt[32]);
  g_vertexBuffers=reinterpret_cast<VertexBuffersFn>(vt[44]);
  g_om = reinterpret_cast<OmFn>(vt[46]);
  g_bq = reinterpret_cast<QueryFn>(vt[52]);
  g_eq = reinterpret_cast<QueryFn>(vt[53]);
  g_predication=reinterpret_cast<PredicationFn>(vt[55]);
  vt[20]=reinterpret_cast<void*>(&topology);vt[25]=reinterpret_cast<void*>(&pipeline);
  if(g_extendedList)vt[75]=reinterpret_cast<void*>(&pipeline1);
  vt[10] = reinterpret_cast<void*>(&reset);
  vt[11] = reinterpret_cast<void*>(&clear);
  vt[21] = reinterpret_cast<void*>(&viewport);
  vt[22]=reinterpret_cast<void*>(&scissors);
  vt[23]=reinterpret_cast<void*>(&blendFactor);vt[24]=reinterpret_cast<void*>(&stencilRef);
  if(g_list5)installVrsHooks(vt);
  if(g_list7)vrs_map::installEnhancedBarrier(vt,&enhancedBarrier,g_enhancedBarrier);
  if(g_list8)vt[81]=reinterpret_cast<void*>(&stencilRefs);
  vt[26] = reinterpret_cast<void*>(&barriers);
  vt[28] = reinterpret_cast<void*>(&heaps);
  vt[27] = reinterpret_cast<void*>(&bundle);
  vt[29]=reinterpret_cast<void*>(&computeRoot);vt[31]=reinterpret_cast<void*>(&computeTable);
  vt[30] = reinterpret_cast<void*>(&graphicsRoot);
  vt[32] = reinterpret_cast<void*>(&graphicsTable);
  vt[44]=reinterpret_cast<void*>(&vertexBuffers);
  vt[46] = reinterpret_cast<void*>(&om);
  vt[52] = reinterpret_cast<void*>(&bq);
  vt[53] = reinterpret_cast<void*>(&eq);
  vt[55]=reinterpret_cast<void*>(&predication);
  g_vt = vt;
  VirtualProtect(vt + 10, slots * sizeof(void*), old, &old);
  g_hooksReady.store(true, std::memory_order_release);
}
// Allocate before the next graph starts: CPU workers may record their draws
// before the StartRender worker records the clear. The submission chain orders
// that clear on the GPU; resources must already exist for either CPU order.
int32_t arm(const rg_mask_target* targets, uint32_t count, uint64_t firstFrame) {
  return capture_arm(targets,count,firstFrame,RG_CAPTURE_MASK|RG_CAPTURE_CAMERA|RG_CAPTURE_DLSS_INPUT|
    RG_CAPTURE_DEPTH_AUDIT|RG_CAPTURE_DEPTH_JOURNAL|RG_CAPTURE_PROJECTION|RG_CAPTURE_MASK_DETAILS);
}
int32_t capture_arm(const rg_mask_target* targets, uint32_t count, uint64_t firstFrame,uint32_t work) {
  constexpr uint32_t valid=RG_CAPTURE_MASK|RG_CAPTURE_CAMERA|RG_CAPTURE_DLSS_INPUT|RG_CAPTURE_DEPTH_AUDIT|RG_CAPTURE_DEPTH_JOURNAL|RG_CAPTURE_PROJECTION|RG_CAPTURE_MASK_DETAILS|RG_CAPTURE_RENDERER_ID|RG_CAPTURE_COVERAGE_DIAGNOSTICS|RG_CAPTURE_EXCLUDED_CROWD|RG_CAPTURE_MATERIAL_RECOVERY|RG_CAPTURE_DEPTH_OWNER_DIAGNOSTICS|RG_CAPTURE_TRANSPARENT_MASK;
  if(!work || (work&~valid) || (count && !(work&(RG_CAPTURE_MASK|RG_CAPTURE_RENDERER_ID))) ||
      ((work&RG_CAPTURE_EXCLUDED_CROWD) && !(work&(RG_CAPTURE_MASK|RG_CAPTURE_RENDERER_ID))) ||
      ((work&RG_CAPTURE_MATERIAL_RECOVERY) && (work&(RG_CAPTURE_MASK|RG_CAPTURE_RENDERER_ID))!=(RG_CAPTURE_MASK|RG_CAPTURE_RENDERER_ID)) ||
      ((work&RG_CAPTURE_DEPTH_OWNER_DIAGNOSTICS) && (work&(RG_CAPTURE_MASK|RG_CAPTURE_RENDERER_ID))!=(RG_CAPTURE_MASK|RG_CAPTURE_RENDERER_ID)) ||
      ((work&RG_CAPTURE_TRANSPARENT_MASK) && !(work&RG_CAPTURE_MASK)) ||
      ((work&RG_CAPTURE_COVERAGE_DIAGNOSTICS) && !(work&(RG_CAPTURE_MASK|RG_CAPTURE_RENDERER_ID))))return RG_E_ARG;
  reclaimBindings();
  std::lock_guard lock(g_mutex);
  if ((work&RG_CAPTURE_EXCLUDED_CROWD) && !g_backgroundTag) return RG_E_UNAVAILABLE;
  if (!needed() || !firstFrame || !g_device || !g_graphHook.load() || (count && !targets) || count==UINT_MAX)
    return RG_E_UNAVAILABLE;
  reapSourcePsos();
  std::array<float,628> cb{}; uint32_t bytes=0;
  if (!engine_blocks::latest(RG_ENGINE_CB12,cb.data(),sizeof(cb),&bytes) || bytes!=sizeof(cb)) return RG_E_UNAVAILABLE;
  const float wf=cb[108],hf=cb[109];
  if (!std::isfinite(wf) || !std::isfinite(hf) || wf<1 || hf<1 || wf>16384 || hf>16384 ||
      wf!=std::floor(wf) || hf!=std::floor(hf)) return RG_E_ARG;
  const auto width=static_cast<uint32_t>(wf),height=static_cast<uint32_t>(hf);
  const uint64_t pixels=uint64_t(width)*height;
  const uint64_t poolBytes=count ? SparsePoolBytes : SparseEntryBytes;
  const uint64_t payload=pixels*24+poolBytes+16; // D32S8 scratch, heads, labels, worst-case scene snapshot, status.
  if ((work&RG_CAPTURE_MASK) && payload>512ull*1024*1024) return RG_E_FULL;
  const uint64_t labelCharge=uint64_t(count)*128; // Map node, buckets, and allocation overhead.
  if ((work&(RG_CAPTURE_MASK|RG_CAPTURE_COVERAGE_DIAGNOSTICS)) && labelCharge>RG_SKINNING_CPU_BUDGET_BYTES) return RG_E_FULL;
  retireResources();
  g_bindingFailure.store(g_registryFull.load()?RG_DEPTH_AUDIT_LIST_REGISTRY_FULL:0); // Per-attempt overflow is not a permanent failure.
  g_info={sizeof(rg_mask_info),1}; g_info.frame=firstFrame; g_info.width=width; g_info.height=height;
  if (work&(RG_CAPTURE_MASK|RG_CAPTURE_COVERAGE_DIAGNOSTICS)) {
    if (labelCharge && !instance_owners::reserve_diagnostic_bytes(size_t(labelCharge))) { g_info.status=4;return RG_E_FULL; }
    g_targetLabelsCharge=size_t(labelCharge);
    try {
      if (count) g_targetLabels.reserve(count);
      for (uint32_t i=0;i<count;++i) {
        if (!targets[i].entity || targets[i].label!=i+1 || !g_targetLabels.emplace(targets[i].entity,i+1).second) {
          g_info.status=4;retireResources();return RG_E_ARG;
        }
      }
    } catch (...) { g_info.status=4;retireResources();return RG_E_FULL; }
  }
  if((work&RG_CAPTURE_DEPTH_JOURNAL) && !armDepthTrace(firstFrame)){g_info.status=4;retireResources();return RG_E_FULL;}
  if ((work&RG_CAPTURE_COVERAGE_DIAGNOSTICS) && !armCoverage(firstFrame,(work&RG_CAPTURE_MASK_DETAILS)!=0 && count!=0)) {
    g_info.status=4;retireResources();return RG_E_FULL;
  }
  const auto activate = [&]() -> int32_t {
    g_first=std::max(firstFrame,gpu_assets::current_frame()+1);
    g_info.frame=g_first;
    if (work&RG_CAPTURE_MATERIAL_RECOVERY) g_materialRecovery.frame=g_first;
    if (work&RG_CAPTURE_DEPTH_OWNER_DIAGNOSTICS) g_depthOwnerReplay.frame=g_first;
    g_captureWork=work;
    if (work & (RG_CAPTURE_RENDERER_ID|RG_CAPTURE_EXCLUDED_CROWD)) {
      const auto status=native_id_capture::arm(g_device.Get(),g_first,width,height,{targets,count},
          (work&RG_CAPTURE_MASK_DETAILS)!=0 && g_backgroundTag,(work&RG_CAPTURE_EXCLUDED_CROWD)!=0,
          (work&RG_CAPTURE_DEPTH_OWNER_DIAGNOSTICS)!=0);
      if (status && (work&RG_CAPTURE_RENDERER_ID)) {g_info.status=4;retireResources();return status;}
      if (!status) g_captureWork=work|RG_CAPTURE_RENDERER_ID;
    }
    if (work & RG_CAPTURE_MASK) native_id_capture::begin_scheduler_capture(g_first);
    if ((work&RG_CAPTURE_TRANSPARENT_MASK) && count) armTransparentMask(g_first,width,height);
    if (work&RG_CAPTURE_COVERAGE_DIAGNOSTICS) {
      g_coverageInfo.frame=g_first;
      if (count) g_vrsMapFrame=g_first;
      if ((work&RG_CAPTURE_MASK_DETAILS) && count && material_probe::prepare(g_device.Get(),g_first)) g_materialProbeFrame=g_first;
    }
    if (work & RG_CAPTURE_MASK_DETAILS) {
      renderer_id_probe::arm(g_first);
      g_hairSource.info.frame = g_first;
    }
    if(work&RG_CAPTURE_DEPTH_JOURNAL)g_traceFrame=g_first;
    if(work&(RG_CAPTURE_PROJECTION|RG_CAPTURE_DLSS_INPUT|RG_CAPTURE_DEPTH_AUDIT))engine_blocks::camera_window(g_first);
    if(work&(RG_CAPTURE_MASK|RG_CAPTURE_DLSS_INPUT|RG_CAPTURE_DEPTH_AUDIT|RG_CAPTURE_DEPTH_JOURNAL)) {
      if (!++g_nextStencilEpoch) ++g_nextStencilEpoch;
      g_stencilEpoch.store(g_nextStencilEpoch,std::memory_order_release);
    }
    if(work&(RG_CAPTURE_MASK|RG_CAPTURE_DLSS_INPUT|RG_CAPTURE_DEPTH_AUDIT|RG_CAPTURE_MASK_DETAILS|RG_CAPTURE_COVERAGE_DIAGNOSTICS|RG_CAPTURE_TRANSPARENT_MASK))render_flow::native_state_begin(g_first);
    if(work&(RG_CAPTURE_COVERAGE_DIAGNOSTICS|RG_CAPTURE_TRANSPARENT_MASK))render_flow::transparent_depth_begin(g_first);
    return 0;
  };
  if(!(work&RG_CAPTURE_MASK)) return activate();
  g_info.target_count=count; g_info.working_depth_bytes=pixels*8;
  g_info.sparse_pool_bytes=poolBytes; g_info.sparse_entry_capacity=static_cast<uint32_t>(poolBytes/SparseEntryBytes);
  g_info.gpu_resource_bytes=3*D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT; // DSV + shader heap + ClearUAV CPU heap.
  g_allowedNodes.clear();g_first=firstFrame;
  if (work & RG_CAPTURE_MASK_DETAILS) {
    // Account for host and client copies. The recording path never grows these vectors.
    constexpr size_t charge = 2ull * RG_MASK_DRAW_DIAGNOSTIC_CAPACITY * (sizeof(rg_mask_skip) + sizeof(rg_mask_replay));
    if (!instance_owners::reserve_diagnostic_bytes(charge)) {
      g_info.status = 4;
      retireResources();
      return RG_E_FULL;
    }
    g_maskDiagnosticsCharge = charge;
    try {
      g_skips.reserve(RG_MASK_DRAW_DIAGNOSTIC_CAPACITY);
      g_replays.reserve(RG_MASK_DRAW_DIAGNOSTIC_CAPACITY);
      if (g_skips.capacity() != RG_MASK_DRAW_DIAGNOSTIC_CAPACITY ||
          g_replays.capacity() != RG_MASK_DRAW_DIAGNOSTIC_CAPACITY)
        throw std::bad_alloc();
    } catch (...) {
      g_info.status = 4;
      retireResources();
      return RG_E_FULL;
    }
  }
  D3D12_HEAP_PROPERTIES heap{}; heap.Type=D3D12_HEAP_TYPE_DEFAULT;
  D3D12_RESOURCE_DESC d{}; d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width=width; d.Height=height;
  d.DepthOrArraySize=1; d.MipLevels=1; d.SampleDesc.Count=1; d.Format=DXGI_FORMAT_R32G8X24_TYPELESS;
  d.Flags=D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
  D3D12_CLEAR_VALUE clear{}; clear.Format=DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  const auto create=[&](const D3D12_RESOURCE_DESC& desc,D3D12_RESOURCE_STATES state,const D3D12_CLEAR_VALUE* value,ComPtr<ID3D12Resource>& out) {
    const auto alloc=g_device->GetResourceAllocationInfo(0,1,&desc);
    if(alloc.SizeInBytes==UINT64_MAX || !auditBudget(alloc.SizeInBytes))return E_OUTOFMEMORY;
    return g_device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,value,IID_PPV_ARGS(&out));
  };
  HRESULT hr=create(d,D3D12_RESOURCE_STATE_DEPTH_WRITE,&clear,g_depth);
  D3D12_DESCRIPTOR_HEAP_DESC hd{}; hd.NumDescriptors=1; hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
  if (SUCCEEDED(hr)) hr=g_device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&g_dsv));
  if (SUCCEEDED(hr)) {
    D3D12_DEPTH_STENCIL_VIEW_DESC view{}; view.Format=DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    view.ViewDimension=D3D12_DSV_DIMENSION_TEXTURE2D;
    g_device->CreateDepthStencilView(g_depth.Get(),&view,g_dsv->GetCPUDescriptorHandleForHeapStart());
  }
  d.Format=DXGI_FORMAT_R32_UINT; d.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  if (SUCCEEDED(hr)) hr=create(d,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,g_labels);
  if (SUCCEEDED(hr)) hr=create(d,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,g_heads);
  d={}; d.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER; d.Width=poolBytes; d.Height=1;
  d.DepthOrArraySize=1; d.MipLevels=1; d.SampleDesc.Count=1; d.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  d.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  if (SUCCEEDED(hr)) hr=create(d,D3D12_RESOURCE_STATE_COMMON,nullptr,g_entries);
  d.Width=16;
  if (SUCCEEDED(hr)) hr=create(d,D3D12_RESOURCE_STATE_COMMON,nullptr,g_control);
  if (SUCCEEDED(hr) && (work&RG_CAPTURE_MATERIAL_RECOVERY)) {
    g_materialRecovery={sizeof(g_materialRecovery),RG_MASK_MATERIAL_RECOVERY_VERSION,RG_MATERIAL_RECOVERY_UNAVAILABLE,width,height};
    D3D12_FEATURE_DATA_D3D12_OPTIONS6 opts{};
    const auto proofDesc=g_labels->GetDesc();
    const auto alloc=g_device->GetResourceAllocationInfo(0,1,&proofDesc);
    const auto sceneDesc=g_depth->GetDesc();
    const auto sceneReserve=g_device->GetResourceAllocationInfo(0,1,&sceneDesc).SizeInBytes;
    constexpr uint64_t limit=512ull*1024*1024;
    if (count && g_list5 && SUCCEEDED(g_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6,&opts,sizeof(opts))) &&
        opts.VariableShadingRateTier==D3D12_VARIABLE_SHADING_RATE_TIER_2 && alloc.SizeInBytes<=limit &&
        sceneReserve<=limit-alloc.SizeInBytes && g_info.gpu_resource_bytes<=limit-alloc.SizeInBytes-sceneReserve &&
        SUCCEEDED(g_device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&proofDesc,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            nullptr,IID_PPV_ARGS(&g_materialEvidence)))) {
      g_info.gpu_resource_bytes+=alloc.SizeInBytes;
      g_materialRecovery.status=RG_MATERIAL_RECOVERY_RECORDED;
      g_materialRecovery.labels=g_materialEvidence.Get();
    }
  }
  if (SUCCEEDED(hr) && (work&RG_CAPTURE_DEPTH_OWNER_DIAGNOSTICS)) {
    g_depthOwnerReplay={sizeof(g_depthOwnerReplay),RG_MASK_DEPTH_OWNER_REPLAY_VERSION,RG_DEPTH_OWNER_REPLAY_UNAVAILABLE,width,height};
    const auto proofDesc=g_labels->GetDesc();
    auto depthEntries=g_entries->GetDesc();
    depthEntries.Width=uint64_t(g_info.sparse_entry_capacity)*sizeof(uint32_t);
    const auto proofBytes=g_device->GetResourceAllocationInfo(0,1,&proofDesc).SizeInBytes;
    const auto entryBytes=g_device->GetResourceAllocationInfo(0,1,&depthEntries).SizeInBytes;
    const auto sceneDesc=g_depth->GetDesc();
    const auto sceneReserve=g_device->GetResourceAllocationInfo(0,1,&sceneDesc).SizeInBytes;
    constexpr uint64_t limit=512ull*1024*1024;
    if (count && g_list5 && proofBytes<=limit && entryBytes<=limit-proofBytes &&
        sceneReserve<=limit-proofBytes-entryBytes && g_info.gpu_resource_bytes<=limit-proofBytes-entryBytes-sceneReserve &&
        SUCCEEDED(g_device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&depthEntries,D3D12_RESOURCE_STATE_COMMON,
            nullptr,IID_PPV_ARGS(&g_depthOwnerEntries))) &&
        SUCCEEDED(g_device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&proofDesc,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            nullptr,IID_PPV_ARGS(&g_depthOwnerEvidence)))) {
      g_info.gpu_resource_bytes+=proofBytes+entryBytes;
      g_depthOwnerReplay.status=RG_DEPTH_OWNER_REPLAY_RECORDED;
      g_depthOwnerReplay.labels=g_depthOwnerEvidence.Get();
    } else {g_depthOwnerEntries.Reset();g_depthOwnerEvidence.Reset();}
  }
  hd={}; hd.NumDescriptors=9; hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
  if (SUCCEEDED(hr)) hr=g_device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&g_views));
  hd.NumDescriptors=2; hd.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
  if (SUCCEEDED(hr)) hr=g_device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&g_clearViews));
  if (SUCCEEDED(hr) && (!g_resolvePso || !g_mergePso)) {
    D3D12_DESCRIPTOR_RANGE ranges[2]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,0,0,0},{D3D12_DESCRIPTOR_RANGE_TYPE_UAV,7,0,0,0}};
    D3D12_ROOT_PARAMETER params[3]{};
    for (unsigned i=0;i<2;++i) { params[i].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[i].DescriptorTable={1,&ranges[i]}; }
    params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[2].Constants={0,0,6};
    D3D12_ROOT_SIGNATURE_DESC root{}; root.NumParameters=3; root.pParameters=params;
    ComPtr<ID3DBlob> blob,error;
    hr=D3D12SerializeRootSignature(&root,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error);
    if (SUCCEEDED(hr)) hr=g_device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&g_resolveRoot));
    D3D12_COMPUTE_PIPELINE_STATE_DESC cs{}; cs.pRootSignature=g_resolveRoot.Get(); cs.CS={CVDCMaskResolve,sizeof(CVDCMaskResolve)};
    if (SUCCEEDED(hr)) hr=g_device->CreateComputePipelineState(&cs,IID_PPV_ARGS(&g_resolvePso));
    cs.CS={CVDCMaskMerge,sizeof(CVDCMaskMerge)};
    if (SUCCEEDED(hr)) hr=g_device->CreateComputePipelineState(&cs,IID_PPV_ARGS(&g_mergePso));
  }
  if (FAILED(hr)) { g_info.status=4; retireResources(); return RG_E_UNAVAILABLE; }
  const auto stride=g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  auto cpu=g_views->GetCPUDescriptorHandleForHeapStart();
  D3D12_SHADER_RESOURCE_VIEW_DESC srv{}; srv.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv.Format=DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS; srv.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D; srv.Texture2D.MipLevels=1;
  g_device->CreateShaderResourceView(g_depth.Get(),&srv,cpu); cpu.ptr+=stride;
  srv.Format=DXGI_FORMAT_R32_FLOAT; // Valid null scene descriptor until copy_scene records the real snapshot.
  g_device->CreateShaderResourceView(nullptr,&srv,cpu); cpu.ptr+=stride;
  D3D12_UNORDERED_ACCESS_VIEW_DESC uav{}; uav.Format=DXGI_FORMAT_R32_UINT; uav.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
  auto clearCpu=g_clearViews->GetCPUDescriptorHandleForHeapStart();
  g_device->CreateUnorderedAccessView(g_heads.Get(),nullptr,&uav,clearCpu); clearCpu.ptr+=stride;
  g_device->CreateUnorderedAccessView(g_heads.Get(),nullptr,&uav,cpu); cpu.ptr+=stride;
  uav={}; uav.ViewDimension=D3D12_UAV_DIMENSION_BUFFER; uav.Buffer.NumElements=g_info.sparse_entry_capacity; uav.Buffer.StructureByteStride=SparseEntryBytes;
  g_device->CreateUnorderedAccessView(g_entries.Get(),nullptr,&uav,cpu); cpu.ptr+=stride;
  uav={}; uav.Format=DXGI_FORMAT_R32_UINT; uav.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
  g_device->CreateUnorderedAccessView(g_labels.Get(),nullptr,&uav,cpu); cpu.ptr+=stride;
  uav={}; uav.Format=DXGI_FORMAT_R32_TYPELESS; uav.ViewDimension=D3D12_UAV_DIMENSION_BUFFER; uav.Buffer.NumElements=4; uav.Buffer.Flags=D3D12_BUFFER_UAV_FLAG_RAW;
  g_device->CreateUnorderedAccessView(g_control.Get(),nullptr,&uav,cpu);cpu.ptr+=stride;
  g_device->CreateUnorderedAccessView(g_control.Get(),nullptr,&uav,clearCpu);
  uav={};uav.Format=DXGI_FORMAT_R32_UINT;uav.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
  g_device->CreateUnorderedAccessView(g_materialEvidence.Get(),nullptr,&uav,cpu);
  cpu.ptr+=stride;
  uav={};uav.ViewDimension=D3D12_UAV_DIMENSION_BUFFER;uav.Buffer.NumElements=g_info.sparse_entry_capacity;
  uav.Buffer.StructureByteStride=sizeof(uint32_t);
  g_device->CreateUnorderedAccessView(g_depthOwnerEntries.Get(),nullptr,&uav,cpu);cpu.ptr+=stride;
  uav={};uav.Format=DXGI_FORMAT_R32_UINT;uav.ViewDimension=D3D12_UAV_DIMENSION_TEXTURE2D;
  g_device->CreateUnorderedAccessView(g_depthOwnerEvidence.Get(),nullptr,&uav,cpu);
  return activate();
}
bool wants_graph() {
  std::lock_guard lock(g_mutex);
  return g_info.status == 1 && gpu_assets::current_frame() == g_first;
}
void graph_hook_ready(bool ready) {
  g_graphHook = ready;
}
void set_graph(uint64_t frame, uint64_t signature, std::span<const void* const> nodes) {
  std::lock_guard lock(g_mutex);
  if (g_info.status != 1 || frame != g_first)
    return;
  g_info.graph_signature = signature;
  g_info.graph_validated = signature != 0 && !nodes.empty();
  g_allowedNodes.clear();
  try {
    g_allowedNodes.insert(nodes.begin(), nodes.end());
    g_info.allowed_nodes = static_cast<uint32_t>(g_allowedNodes.size());
  } catch (...) {
    g_allowedNodes.clear();
    g_info.allowed_nodes = 0;
    g_info.graph_validated = 0;
  }
  if (!g_info.graph_validated)
    g_info.status = 4;
}
bool wants_transparent_mask(uint64_t frame) noexcept {return frame && g_transparentMaskFrame.load(std::memory_order_relaxed)==frame;}
void mask_group_graph(uint64_t frame,std::span<const DepthTraceGraphNode> nodes,std::span<const DepthTraceGraphNode> writerNodes) {
  std::lock_guard lock(g_mutex);
  if (g_info.frame != frame || g_info.status != 1) return;
  std::lock_guard writers(g_transparentWriterMutex);
  g_opaqueReplayNodes.clear(); g_hairReplayNodes.clear(); g_depthReplayNodes.clear();
  g_transparentNodes.clear();g_transparentSetters.clear();g_coverageNodes.clear();g_transparentWriterRanks.clear();
  g_transparentRank=g_transparentCopyRank=UINT32_MAX;g_transparentCopyNode=nullptr;
  g_transparentCopyList=nullptr;g_transparentCopyGeneration=0;
  if (!g_info.graph_validated || nodes.empty()) {
    if(g_coverageInfo.frame==frame)g_coverageInfo.graph_status=g_info.graph_validated?RG_ID_TRANSPARENT_GRAPH_UNAVAILABLE:RG_ID_TRANSPARENT_GRAPH_FAILED;
    native_id_capture::set_transparent_graph(frame,g_info.graph_validated?RG_ID_TRANSPARENT_GRAPH_UNAVAILABLE:RG_ID_TRANSPARENT_GRAPH_FAILED,0,0);
    return;
  }
  try {
    uint32_t preRank = UINT32_MAX, preCount = 0;
    for (const auto& node : nodes) if (!std::strcmp(node.data.name,"CRenderNode_SetStreamlineConstants")) {
      ++preCount;
      if (node.data.unique) {preRank = node.data.submission_rank;g_transparentCopyNode=node.object;}
    }
    if (preCount != 1) {preRank = UINT32_MAX;g_transparentCopyNode=nullptr;}
    uint32_t transparentCount=0,distortionCount=0;
    for (const auto& node : nodes) {
      if (!node.data.unique || !g_allowedNodes.contains(node.object)) continue;
      if (preRank != UINT32_MAX && node.data.submission_rank < preRank) {
        if (node.rendererId == native_id_shader::Pass::GBuffer) g_opaqueReplayNodes.insert(node.object);
        if (node.rendererId == native_id_shader::Pass::OpaqueHair && node.coveragePass == CoverageHairOpaque)
          g_hairReplayNodes.insert(node.object);
        if (node.coveragePass == CoverageDepthPrepass) g_depthReplayNodes.insert(node.object);
      }
      if (g_coverageInfo.frame==frame && node.coveragePass!=CoverageNone)
        g_coverageNodes.emplace(node.object,CoverageGraphNode{node.coveragePass,node.data.submission_rank,node.data.member_order,
            preRank!=UINT32_MAX && node.data.submission_rank<preRank});
      if (node.transparentPass) {
        g_transparentNodes.emplace(node.object,TransparentGraphNode{node.transparentPass,node.data.submission_rank,
            preRank == UINT32_MAX ? 0u : node.data.submission_rank < preRank ? 1u : 2u,node.transparentSetter});
        if (node.transparentPass==RG_ID_GLASS_TRANSPARENT) {
          ++transparentCount;
          if (preRank!=UINT32_MAX && node.data.submission_rank<preRank) {
            g_transparentRank=(std::min)(g_transparentRank,node.data.submission_rank);
            if (node.transparentSetter) g_transparentSetters.insert(node.transparentSetter);
          }
        }
        else if (node.transparentPass==RG_ID_GLASS_DISTORTION) ++distortionCount;
      }
    }
    if (g_transparentMaskFrame==frame && g_transparentRank!=UINT32_MAX && preRank!=UINT32_MAX && !writerNodes.empty()) {
      g_transparentCopyRank=preRank;
      bool uniqueWriters=true;
      for (const auto& node:writerNodes) {
        if (node.uniqueObject) g_transparentWriterRanks.emplace(node.object,node.data.submission_rank);
        else if (node.leaf && node.data.submission_rank>=g_transparentRank && node.data.submission_rank<=preRank) uniqueWriters=false;
      }
      if (uniqueWriters && !g_transparentWriterRanks.empty()) g_transparentMaskReason=RG_TRANSPARENT_MASK_REASON_NONE;
    }
    if(g_coverageInfo.frame==frame)g_coverageInfo.graph_status=RG_ID_TRANSPARENT_GRAPH_OBSERVED;
    native_id_capture::set_transparent_graph(frame,RG_ID_TRANSPARENT_GRAPH_OBSERVED,transparentCount,distortionCount);
  } catch (...) {
    g_opaqueReplayNodes.clear(); g_hairReplayNodes.clear(); g_depthReplayNodes.clear();g_transparentNodes.clear();g_transparentSetters.clear();g_coverageNodes.clear();
    g_transparentWriterRanks.clear();g_transparentMaskReason=RG_TRANSPARENT_MASK_REASON_GRAPH;
    if(g_coverageInfo.frame==frame)g_coverageInfo.graph_status=RG_ID_TRANSPARENT_GRAPH_FAILED;
    native_id_capture::set_transparent_graph(frame,RG_ID_TRANSPARENT_GRAPH_FAILED,0,0);
  }
}
int32_t begin(uint64_t frame, uint32_t width, uint32_t height, void* list) {
  std::lock_guard lock(g_mutex);
  if (g_info.status == 0 || frame != g_info.frame)
    return 0;
  auto* l = static_cast<ID3D12GraphicsCommandList*>(list);
  const bool valid = g_info.graph_validated && l && l->GetType() == D3D12_COMMAND_LIST_TYPE_DIRECT &&
                     width == g_info.width && height == g_info.height;
  if (g_captureWork.load() & RG_CAPTURE_RENDERER_ID) {
    if (valid && !g_nativeIdNodes.empty()) native_id_capture::begin(frame, l);
    else native_id_capture::unavailable(frame, RG_RENDERER_ID_GRAPH);
  }
  if (!(g_captureWork.load() & RG_CAPTURE_MASK)) return 0;
  if (g_info.status == 4 || !g_info.graph_validated || g_info.clear_recorded || !l ||
      l->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT || width != g_info.width || height != g_info.height) {
    g_info.status = 4;
    return RG_E_UNAVAILABLE;
  }
  ID3D12DescriptorHeap* heap=g_views.Get();
  l->SetDescriptorHeaps(1,&heap);
  D3D12_RESOURCE_BARRIER buffers[3]{};
  for (auto& barrier:buffers) barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  buffers[0].Transition={g_entries.Get(),0,D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
  buffers[1].Transition={g_control.Get(),0,D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
  if (g_depthOwnerEntries) buffers[2].Transition={g_depthOwnerEntries.Get(),0,D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
  l->ResourceBarrier(g_depthOwnerEntries?3:2,buffers);
  const auto stride=g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  const UINT zero[4]={};
  auto cpu=g_clearViews->GetCPUDescriptorHandleForHeapStart(); auto gpu=g_views->GetGPUDescriptorHandleForHeapStart();
  gpu.ptr+=2*stride;
  l->ClearUnorderedAccessViewUint(gpu,cpu,g_heads.Get(),zero,0,nullptr);
  cpu.ptr+=stride; gpu.ptr+=3*stride;
  l->ClearUnorderedAccessViewUint(gpu,cpu,g_control.Get(),zero,0,nullptr);
  uavBarrier(l);
  g_info.clear_recorded = 1;
  if (!g_info.copy_recorded)
    g_info.status = 2;
  return 0;
}
bool wants_renderer_id(uint64_t frame) noexcept {
  return frame && native_id_capture::frame() == frame;
}

void observe_renderer_id_prewarm(uint8_t* ctx, const rg_draw_info& draw) {
  if (!native_id_capture::prewarm_enabled() || native_id_capture::frame() || !ctx ||
      draw.kind != RG_DRAW_INDEXED || draw.flags || !draw.count || !draw.instances ||
      ctx[e231::kCtxGraphicsDirty] || !g_hooksReady.load(std::memory_order_acquire))
    return;
  const auto frame = gpu_assets::current_frame();
  auto* list = *reinterpret_cast<ID3D12GraphicsCommandList**>(ctx + e231::kCtxCmdList);
  auto* source = *reinterpret_cast<ID3D12PipelineState**>(ctx + e231::kCtxPso);
  const auto* node = render_flow::current_node();
  if (!frame || !list || !source || !node) return;
  struct Observation {
    uint64_t frame;
    const void* context;
    const void* node;
    const void* list;
    const void* pipeline;
    bool operator==(const Observation&) const = default;
  };
  thread_local Observation last{};
  const Observation current{frame, ctx, node, list, source};
  if (current == last) return;

  uint32_t view = UINT32_MAX;
  uint64_t name = 0;
  // This is an observation of usage, not the submission proof required to write ID.
  if (!render_flow::owner_context(&view, &name) || view != 0 || name != 15253558024475347786ull) {
    last = current;
    return;
  }
  std::unique_lock lock(g_mutex, std::try_to_lock);
  if (!lock || native_id_capture::frame() || frame != gpu_assets::current_frame()) return;
  if ((g_captureWork.load() & RG_CAPTURE_MASK) && g_info.frame==frame && g_info.status>=1 && g_info.status<=3) return;
  reapSourcePsos();
  native_id_capture::service_creation_prewarm(frame);
  // Avoid COM identity calls on every ordinary draw for recently observed
  // ready PSOs; validate the real generation before updating/queueing it.
  const auto pso = g_psos.find(source);
  if (pso == g_psos.end() || !pso->second.nativeIdStamp || pso->second.nativeIdObservedFrame == frame ||
      !pso->second.nativeId) {
    last = current;
    return;
  }
  // Cold eviction has a much longer horizon. Avoid repeating ready-PSO
  // binding and COM identity checks on every normal gameplay frame.
  if (!native_id_capture::needs_prewarm(pso->second.nativeId) && pso->second.nativeIdObservedFrame &&
      frame >= pso->second.nativeIdObservedFrame && frame-pso->second.nativeIdObservedFrame < 16) {
    last = current;
    return;
  }
  if (livePso(source)==g_psos.end()) { last=current;return; }
  {
    std::unique_lock bindings(g_bindingsMutex, std::try_to_lock);
    if (!bindings) return;
    const auto entry = std::find_if(g_bindings.begin(), g_bindings.end(),
                                    [list](const TrackedList& tracked) { return tracked.pin.Get() == list; });
    if (entry == g_bindings.end()) return;
    const auto& b = entry->binding;
    if (!b.generation || !b.recordingStartKnown || !b.pipelineKnown || b.pipeline != source ||
        !b.known || !b.hasDs || b.count != pso->second.targetCount ||
        !b.rootKnown || b.graphicsRoot != pso->second.nativeIdRoot ||
        !b.topologyKnown || b.topology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
      return;
  }
  last = current;
  pso->second.nativeIdObservedFrame = frame;
  native_id_capture::observe_usage(pso->second.nativeId,frame);
  native_id_capture::prewarm(pso->second.nativeId, frame);
}

void renderer_id_graph(uint64_t frame, std::span<const DepthTraceGraphNode> nodes) {
  std::lock_guard lock(g_mutex);
  if (!wants_renderer_id(frame) || g_info.frame != frame) return;
  const DepthTraceGraphNode* pre = nullptr;
  const DepthTraceGraphNode* post = nullptr;
  bool verified = g_info.graph_validated;
  for (const auto& node : nodes) {
    if (!std::strcmp(node.data.name,"CRenderNode_SetStreamlineConstants")) {
      if (pre || !node.data.unique) verified = false;
      pre = &node;
    }
    if (!std::strcmp(node.data.name,"CVDC_PostUpscalingCapture")) {
      if (post || !node.data.unique) verified = false;
      post = &node;
    }
  }
  verified = verified && pre && post && pre->data.submission_rank <= post->data.submission_rank &&
      (!g_nativeIdDepthNode || g_nativeIdDepthNode == pre->object) &&
      (!g_nativeIdGraphSignature || g_nativeIdGraphSignature == g_info.graph_signature);
  decltype(g_nativeIdNodes) candidates;
  decltype(g_nativeIdDepthOwnerNodes) depthCandidates;
  bool depthGraphValid=verified && native_id_capture::depth_owner_enabled();
  try {
    if (verified) for (const auto& node : nodes) {
      if (node.rendererId != native_id_shader::Pass::None && g_allowedNodes.contains(node.object)) {
        // Type-1 submission ranks certify ordering across distinct groups.
        // Member order alone cannot certify ordering on different lists.
        if (node.data.submission_rank >= pre->data.submission_rank) { verified = false; break; }
        candidates.emplace(node.object, node.rendererId);
      }
      if (depthGraphValid && node.coveragePass==CoverageDepthPrepass) {
        if (!node.data.unique || !g_allowedNodes.contains(node.object) || node.data.submission_rank>=pre->data.submission_rank)
          depthGraphValid=false;
        else depthCandidates.emplace(node.object);
      }
    }
  } catch (...) {
    verified = false;
    depthGraphValid=false;
  }
  verified = verified && !candidates.empty() && (g_nativeIdNodes.empty() || g_nativeIdNodes == candidates);
  native_id_capture::depth_graph(frame,verified);
  depthGraphValid=verified && depthGraphValid && !depthCandidates.empty() &&
      (g_nativeIdDepthOwnerNodes.empty() || g_nativeIdDepthOwnerNodes==depthCandidates);
  native_id_capture::depth_owner_graph(frame,depthGraphValid);
  if (depthGraphValid) g_nativeIdDepthOwnerNodes=std::move(depthCandidates);
  else g_nativeIdDepthOwnerNodes.clear();
  if (verified) {
    g_nativeIdDepthNode = pre->object;
    g_nativeIdGraphSignature = g_info.graph_signature;
    g_nativeIdNodes = std::move(candidates);
  }
  else {
    g_nativeIdNodes.clear();
    g_nativeIdDepthNode = nullptr;
    native_id_capture::unavailable(frame, RG_RENDERER_ID_GRAPH);
  }
}

int32_t renderer_id_scene_depth(uint64_t frame, void* list, void* source) {
  std::lock_guard lock(g_mutex);
  uint32_t view = UINT32_MAX; uint64_t nodeHash = 0;
  auto* commands = static_cast<ID3D12GraphicsCommandList*>(list);
  auto* depth = static_cast<ID3D12Resource*>(source);
  void* named = nullptr;
  if (!wants_renderer_id(frame) || !g_nativeIdDepthNode || g_info.frame != frame ||
      gpu_assets::current_frame() != frame || !commands || !depth ||
      commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT ||
      render_flow::current_node() != g_nativeIdDepthNode ||
      !render_flow::owner_context(&view,&nodeHash) || view != 0 ||
      !render_flow::resolve_here(0x61f178d4,&named) || named != source) {
    native_id_capture::reject_scene_depth(frame,RG_RENDERER_ID_DEPTH_SOURCE_CONTEXT);
    return RG_E_UNAVAILABLE;
  }
  const auto desc = depth->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.Width != g_info.width ||
      desc.Height != g_info.height || !desc.DepthOrArraySize || !desc.MipLevels ||
      desc.SampleDesc.Count != 1 || desc.SampleDesc.Quality != 0 ||
      (desc.Format != DXGI_FORMAT_R32G8X24_TYPELESS && desc.Format != DXGI_FORMAT_D32_FLOAT_S8X24_UINT)) {
    native_id_capture::reject_scene_depth(frame,RG_RENDERER_ID_DEPTH_SOURCE_LAYOUT);
    return RG_E_UNAVAILABLE;
  }
  return native_id_capture::scene_depth(frame,depth);
}

int32_t renderer_id_depth_proof(uint64_t frame, rg_renderer_id_depth_proof* proof) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::depth_proof(frame,proof);
}
int32_t renderer_id_owner_raw_depth_proof(uint64_t frame, rg_renderer_id_depth_proof* proof) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::owner_raw_depth_proof(frame,proof);
}

int32_t renderer_id_seal(uint64_t frame, uint32_t width, uint32_t height, void* list) {
  std::lock_guard lock(g_mutex);
  if (!(g_captureWork.load() & RG_CAPTURE_RENDERER_ID)) return RG_E_UNAVAILABLE;
  if (g_info.frame != frame) {
    native_id_capture::missed(frame,width,height);
    native_id_capture::checkpoint_bindings(frame);
    return RG_E_UNAVAILABLE;
  }
  native_id_capture::checkpoint_bindings(frame);
  if (!g_info.graph_validated || g_nativeIdNodes.empty()) {
    native_id_capture::unavailable(frame, RG_RENDERER_ID_GRAPH);
    return RG_E_UNAVAILABLE;
  }
  return native_id_capture::seal(frame,width,height,static_cast<ID3D12GraphicsCommandList*>(list));
}

int32_t renderer_id_mask(uint64_t frame, rg_renderer_id_mask_info* info, void* pixels, uint64_t bytes) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::read(frame,info,pixels,bytes);
}
int32_t renderer_id_fragments(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::read_fragments(frame,info,pixels,bytes);
}
int32_t renderer_id_fragments_raw(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::read_fragments_raw(frame,info,pixels,bytes);
}
int32_t renderer_id_fragments_owner_raw(uint64_t frame, rg_renderer_id_mask_info* info, rg_renderer_id_fragment* pixels, uint64_t bytes) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::read_fragments_owner_raw(frame,info,pixels,bytes);
}

int32_t renderer_id_empty_observation(uint64_t frame, rg_renderer_id_empty_observation* info,
                                      rg_renderer_id_fragment* pixels, uint64_t bytes) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::empty_observation(frame,info,pixels,bytes);
}

int32_t renderer_id_depth_owner_observation(uint64_t frame, rg_renderer_id_depth_owner_observation* info,
    rg_renderer_id_fragment* pixels, uint64_t bytes) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::depth_owner_observation(frame,info,pixels,bytes);
}

int32_t renderer_id_diagnostics(uint64_t frame, rg_renderer_id_diagnostic_info* info,
                                rg_renderer_id_skip_variant* variants, uint32_t capacity) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::diagnostics(frame,info,variants,capacity);
}

int32_t renderer_id_diagnostics_v3(uint64_t frame, rg_renderer_id_diagnostic_info* info,
                                  rg_renderer_id_skip_variant_v3* variants, uint32_t capacity) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::diagnostics_v3(frame,info,variants,capacity);
}

int32_t renderer_id_binding_diagnostics(uint64_t frame, rg_renderer_id_binding_diagnostics* info) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::binding_diagnostics(frame,info);
}

int32_t renderer_id_preparation(uint64_t frame, rg_renderer_id_preparation_info* info,
                               rg_renderer_id_preparation_row* rows, uint32_t capacity) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::preparation_diagnostics(frame,info,rows,capacity);
}
int32_t renderer_id_transparent_diagnostics(uint64_t frame, rg_renderer_id_transparent_info* info,
                                           rg_renderer_id_transparent_row* rows, uint32_t capacity) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::transparent_diagnostics(frame,info,rows,capacity);
}

int32_t renderer_id_scheduler(uint64_t frame,rg_renderer_id_scheduler_info* info) {
  std::lock_guard lock(g_mutex);
  reapSourcePsos();
  const auto status=native_id_capture::scheduler_diagnostics(frame,info);
  if (!status) {
    info->registered_psos=g_psos.size();
    info->retired_source_psos=g_retiredSourcePsos;
    info->registry_limit_hits=g_psoRegistryLimitHits;
    info->lifetime_tracking_failures=g_psoLifeFailures;
    info->outside_candidate_npc_ranges=g_outsideNpcRanges;
    info->outside_candidate_unknown_ranges=g_outsideUnknownRanges;
    info->replay_material_write_rejected_ranges=g_materialWriteRejectedRanges;
    info->replay_split_rejected_ranges=g_splitRejectedRanges;
  }
  return status;
}
int32_t renderer_id_diagnostics_v4(uint64_t frame,rg_renderer_id_diagnostic_info* info,rg_renderer_id_skip_variant_v4* rows,uint32_t capacity) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::diagnostics_v4(frame,info,rows,capacity);
}
int32_t renderer_id_preparation_v2(uint64_t frame,rg_renderer_id_preparation_info* info,rg_renderer_id_preparation_row_v2* rows,uint32_t capacity) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::preparation_diagnostics_v2(frame,info,rows,capacity);
}
int32_t renderer_id_transparent_v2(uint64_t frame,rg_renderer_id_transparent_info_v2* info,rg_renderer_id_transparent_row_v2* rows,uint32_t capacity) {
  std::lock_guard lock(g_mutex);
  return native_id_capture::transparent_diagnostics_v2(frame,info,rows,capacity);
}
int32_t set_entity_kind(rg_entity_kind_fn callback) {
  if (!instance_owners::client_callback_allowed(_ReturnAddress(),callback)) return RG_E_FOREIGN;
  std::lock_guard lock(g_mutex);
  g_entityKind=callback;
  if (callback) g_entityKindEverRegistered=true;
  return 0;
}
int32_t set_background_tag(rg_background_owner_tag_fn callback) {
  if (!instance_owners::background_callback_allowed(_ReturnAddress(),callback)) return RG_E_FOREIGN;
  std::lock_guard lock(g_mutex);
  g_backgroundTag=callback;
  return 0;
}
uint32_t classify_entity_kind(const void* entity) noexcept {
  if (!entity) return RG_ENTITY_KIND_UNKNOWN;
  if (!g_entityKind) return g_entityKindEverRegistered?RG_ENTITY_KIND_UNKNOWN:RG_ENTITY_KIND_NON_NPC;
  try {
    const auto kind=g_entityKind(entity);
    return kind<=RG_ENTITY_KIND_NPC?kind:RG_ENTITY_KIND_UNKNOWN;
  } catch (...) { return RG_ENTITY_KIND_UNKNOWN; }
}
uint32_t background_owner_tag(const rg_instance_owner& owner) noexcept {
  if (!owner.entity || !owner.component || !g_backgroundTag) return UINT32_MAX;
  try {
    const auto tag=g_backgroundTag(&owner);
    if (tag==0 || tag==UINT32_MAX || ((tag&RG_RENDERER_ID_BACKGROUND_TAG_BIT) && (tag&RG_RENDERER_ID_OWNER_TAG_ID_MASK))) return tag;
  } catch (...) {}
  return UINT32_MAX;
}

// Called under g_mutex, before any mask replay changes graphics state. One
// audited main-view draw supplies the certificate; not a claim about all draws.
void copyCamera(uint8_t* ctx,const rg_owned_draw& d,ID3D12GraphicsCommandList* list,
                ID3D12PipelineState* bound,const Pso& p) {
  if(g_camera.status || !p.cameraAudited || !list || (d.flags&~RG_IM_UNKNOWN_OWNER) || d.draw.flags ||
     d.draw.kind!=RG_DRAW_INDEXED || !d.draw.count || !d.draw.instances ||
     !g_info.graph_validated || !g_allowedNodes.contains(render_flow::current_node()))return;
  g_camera.failure_reason=1;
  const Binding saved=binding(list);
  if(!saved.rootKnown || !saved.heapsKnown || !saved.viewportKnown || !saved.graphicsRoot || !saved.pipelineKnown ||
     saved.pipeline!=bound || saved.graphicsRoot!=p.nativeIdRoot || !nativeComputeTables(saved))return;
  const auto& v=saved.viewport;
  if(v.TopLeftX!=0 || v.TopLeftY!=0 || v.Width!=float(g_info.width) || v.Height!=float(g_info.height) || v.MinDepth!=0 || v.MaxDepth!=1)return;
  auto* fr=*reinterpret_cast<const uint8_t* const*>(ctx+e231::kCtxFrameRes);
  auto* def=fr?*reinterpret_cast<const uint8_t* const*>(fr+e231::kFrDef):nullptr;
  if(!def)return;
  const uint8_t bucket=def[e231::kDefCbvMap+1*2]; // actual VS b1, not the shared cb12 writer
  if(bucket>=64 || !(saved.tableMask&(uint64_t(1)<<bucket)))return;
  uint16_t base=0;std::memcpy(&base,def+0x38+size_t(bucket)*16+8,2);
  if(base>1)return;
  ComPtr<ID3D12Device> device;if(FAILED(list->GetDevice(IID_PPV_ARGS(&device))))return;
  const auto stride=device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  auto table=saved.tables[bucket];table.ptr+=uint64_t(1-base)*stride;
  bool valid=false;
  for(UINT i=0;i<saved.heapCount;++i)if(saved.heaps[i] && saved.heaps[i]->GetDesc().Type==D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
    const auto start=saved.heaps[i]->GetGPUDescriptorHandleForHeapStart().ptr;
    valid|=table.ptr>=start && table.ptr-start<uint64_t(saved.heaps[i]->GetDesc().NumDescriptors)*stride && (table.ptr-start)%stride==0;
  }
  if(!valid)return;
  rg_camera_evidence candidate{sizeof(candidate)};
  candidate.cpu_write=engine_blocks::camera_source(candidate.cb12,&candidate.cpu_buffer_ref);
  if(!candidate.cpu_write)return;
  g_camera.failure_reason=2;
  if(!g_cameraPso) {
    D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_CBV,1,0,0,0};
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;params[0].DescriptorTable={1,&range};
    params[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;params[2].Constants={1,0,4};
    D3D12_ROOT_SIGNATURE_DESC desc{3,params,0,nullptr,D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob,error;
    if(FAILED(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
       FAILED(device->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&g_cameraRoot))))return;
    D3D12_COMPUTE_PIPELINE_STATE_DESC cs{};cs.pRootSignature=g_cameraRoot.Get();cs.CS={CVDCCameraCopy,sizeof(CVDCCameraCopy)};
    if(FAILED(device->CreateComputePipelineState(&cs,IID_PPV_ARGS(&g_cameraPso))))return;
  }
  D3D12_RESOURCE_DESC desc{};desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;desc.Width=656;desc.Height=1;
  desc.DepthOrArraySize=1;desc.MipLevels=1;desc.SampleDesc.Count=1;desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
  ComPtr<ID3D12Resource> gpu,rb;
  if(FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,IID_PPV_ARGS(&gpu))))return;
  heap.Type=D3D12_HEAP_TYPE_READBACK;desc.Flags=D3D12_RESOURCE_FLAG_NONE;
  if(FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&rb))))return;
  void* data=nullptr;D3D12_RANGE noRead{0,0},written{0,656};
  if(FAILED(rb->Map(0,&noRead,&data)))return;
  std::memset(data,0,656);rb->Unmap(0,&written);
  candidate.status=1;candidate.frame=d.host_frame;candidate.draw_id=d.draw_id;candidate.view=d.view;candidate.bytes=640;
  std::memcpy(candidate.viewport,&v,sizeof(v));std::copy(p.vsHash.begin(),p.vsHash.end(),candidate.vs_hash);
  // All allocations finished before the first state-changing call.
  g_camera=candidate;g_cameraGpu=std::move(gpu);g_cameraReadback=std::move(rb);
  const uint32_t proof[4]={uint32_t(d.host_frame),uint32_t(d.host_frame>>32),uint32_t(d.draw_id),uint32_t(d.draw_id>>32)};
  list->SetComputeRootSignature(g_cameraRoot.Get());list->SetPipelineState(g_cameraPso.Get());
  list->SetComputeRootDescriptorTable(0,table);
  list->SetComputeRootUnorderedAccessView(1,g_cameraGpu->GetGPUVirtualAddress());
  list->SetComputeRoot32BitConstants(2,4,proof,0);list->Dispatch(1,1,1);
  D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition={g_cameraGpu.Get(),0,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};
  g_barrier(list,1,&barrier);list->CopyBufferRegion(g_cameraReadback.Get(),0,g_cameraGpu.Get(),0,656);
  list->SetGraphicsRootSignature(saved.graphicsRoot);g_heaps(list,saved.heapCount,saved.heaps.data());
  restoreComputeTables(list,saved);
  for(UINT i=0;i<64;++i)if(saved.tableMask&(uint64_t(1)<<i))g_graphicsTable(list,i,saved.tables[i]);
  list->SetPipelineState(bound);
}

// Dedicated fullscreen producer observation: it does not depend on NPC owner
// scopes, GBuffer mask state rules, or the RG_DRAW_SYSTEM flag being absent.
void observe_depth_draw(uint8_t* ctx,const rg_draw_info& draw) {
  PrivateDepthWork privateWork;
  try {
  if(!(g_captureWork.load()&(RG_CAPTURE_DEPTH_AUDIT|RG_CAPTURE_DEPTH_JOURNAL)) || !needed() || !ctx)return;
  uint32_t view=UINT32_MAX;uint64_t name=0;
  if(!render_flow::owner_context(&view,&name) || name!=e250::ModifyDepthNodeHash || view!=0)return;
  std::lock_guard lock(g_mutex);
  const auto frame=gpu_assets::current_frame();
  if(frame!=g_info.frame || g_info.status<1 || g_info.status>3 || !g_info.graph_validated)return;
  auto& proof=g_depthProducer;
  if(++g_depthDrawSequence!=1){proof.status=3;proof.reason=RG_DEPTH_AUDIT_AMBIGUOUS_PRODUCER;return;}
  proof.frame=frame;proof.draw=g_depthDrawSequence;proof.node=render_flow::current_node();proof.reason=RG_DEPTH_AUDIT_UNVERIFIED_NODE;
  if(!g_allowedNodes.contains(proof.node))return;
  proof.reason=RG_DEPTH_AUDIT_UNSUPPORTED_DRAW;
  if(ctx[e231::kCtxGraphicsDirty] || draw.kind!=RG_DRAW_INSTANCED || draw.count!=3 || draw.instances!=1 ||
     draw.start!=0 || draw.start_instance!=0 || (draw.flags&~RG_DRAW_SYSTEM))return;
  auto* list=*reinterpret_cast<ID3D12GraphicsCommandList**>(ctx+e231::kCtxCmdList);
  auto* bound=*reinterpret_cast<ID3D12PipelineState**>(ctx+e231::kCtxPso);
  proof.reason=RG_DEPTH_AUDIT_UNVERIFIED_PSO;const auto pi=livePso(bound);
  if(!list || pi==g_psos.end() || !pi->second.depthAudited)return;
  if(!g_vt || *reinterpret_cast<void***>(list)!=g_vt || list->GetType()!=D3D12_COMMAND_LIST_TYPE_DIRECT){proof.reason=RG_DEPTH_AUDIT_UNVERIFIED_LIST_CONTEXT;return;}
  ++g_weaponDepthDraws;
  if(!render_flow::flush_pending_for_list(list)){proof.reason=RG_DEPTH_AUDIT_UNVERIFIED_LIST_CONTEXT;return;}
  const Binding saved=binding(list);proof.list=list;proof.generation=saved.generation;
  // Bindings are independently observable even if an earlier replay prerequisite
  // prevents resolving the source descriptor. Do not report them as unattempted.
  proof.bindingReason=depthReadConditions(saved,{},false,D3D12_RESOURCE_STATE_COMMON,proof.readConditions,false);
  const auto require=[&](bool ok,rg_depth_audit_reason reason){if(!ok)proof.reason=reason;return ok;};
  if(!require(saved.generation,RG_DEPTH_AUDIT_NO_RECORDING_GENERATION))return;
  // Original fullscreen VS/PS replay retains its graphics qualifications.
  if(!require(saved.topologyKnown && saved.topology==D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST,RG_DEPTH_AUDIT_REPLAY_TOPOLOGY_UNVERIFIED))return;
  if(!require(saved.pipelineKnown && saved.pipeline==bound,RG_DEPTH_AUDIT_REPLAY_PIPELINE_MISMATCH))return;
  if(!require(saved.known,RG_DEPTH_AUDIT_OM_UNKNOWN))return;
  if(!require(!saved.count,RG_DEPTH_AUDIT_COLOR_TARGETS_BOUND))return;
  if(!require(saved.hasDs,RG_DEPTH_AUDIT_NO_DEPTH_TARGET))return;
  if(!require(saved.rootKnown && saved.graphicsRoot,RG_DEPTH_AUDIT_ROOT_UNKNOWN))return;
  if(!require(saved.graphicsRoot==pi->second.auditRoot.Get(),RG_DEPTH_AUDIT_ROOT_PSO_MISMATCH))return;
  if(!require(saved.heapsKnown,RG_DEPTH_AUDIT_HEAPS_UNKNOWN))return;
  if(!require(saved.viewportKnown,RG_DEPTH_AUDIT_VIEWPORT_UNKNOWN))return;
  if(!require(saved.scissorKnown,RG_DEPTH_AUDIT_SCISSOR_UNKNOWN))return;
  if(!require(saved.predicationKnown,RG_DEPTH_AUDIT_PREDICATION_UNKNOWN))return;
  if(!require(!saved.predicated,RG_DEPTH_AUDIT_PREDICATION_ACTIVE))return;
  if(!require(saved.queriesKnown,RG_DEPTH_AUDIT_QUERY_SCOPE_UNKNOWN))return;
  if(!require(!saved.queries,RG_DEPTH_AUDIT_QUERY_SCOPE_ACTIVE))return;
  auto* fr=*reinterpret_cast<const uint8_t* const*>(ctx+e231::kCtxFrameRes);
  const auto* def=fr?*reinterpret_cast<const uint8_t* const*>(fr+e231::kFrDef):nullptr;
  proof.reason=RG_DEPTH_AUDIT_NO_ROOT_DEFINITION;if(!def)return;
  auto* nativeDevice=*reinterpret_cast<const uint8_t* const*>(g_base+e231::kDeviceData);
  auto* nativeRoot=nativeDevice?*reinterpret_cast<ID3D12RootSignature* const*>(nativeDevice+e250::DeviceGraphicsRoot):nullptr;
  if(!require(nativeRoot!=nullptr,RG_DEPTH_AUDIT_NATIVE_ROOT_UNKNOWN) ||
     !require(nativeRoot==saved.graphicsRoot,RG_DEPTH_AUDIT_NATIVE_ROOT_MISMATCH) ||
     !require(*reinterpret_cast<ID3D12RootSignature* const*>(ctx+e250::DepthGraphicsRootCache)==saved.graphicsRoot,RG_DEPTH_AUDIT_NATIVE_ROOT_CACHE_MISMATCH))return;
  const auto dev=renderer_id_probe::command_device(list);if(!dev)return;
  D3D12_GPU_DESCRIPTOR_HANDLE inputTable{},cbvs[4]{};D3D12_CPU_DESCRIPTOR_HANDLE inputCpu{};
  ID3D12DescriptorHeap* inputHeap=nullptr;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  proof.reason=RG_DEPTH_AUDIT_UNKNOWN_DESCRIPTOR_TABLE;
  if(!require(auditTable(def,saved,dev.Get(),false,0,inputTable,&inputCpu,&inputHeap),RG_DEPTH_AUDIT_T0_TABLE_UNKNOWN))return;

  const auto& depth=saved.probeTargets.boundDepth;
  if(!require(depth.live(),RG_DEPTH_AUDIT_DSV_DESCRIPTOR_UNKNOWN))return;
  const auto& target=depth.view;
  const auto input=renderer_id_probe::depth_srv_view(dev.Get(),inputCpu,inputHeap);
  if(!require(input.live(),RG_DEPTH_AUDIT_T0_DESCRIPTOR_UNKNOWN))return;
  proof.srvEpoch=renderer_id_probe::srv_provenance_epoch();
  proof.reason=RG_DEPTH_AUDIT_UNSUPPORTED_VIEW;
  if(!target.resource || !input.resource || target.resource==input.resource || target.desc.ViewDimension!=D3D12_DSV_DIMENSION_TEXTURE2D ||
     target.desc.Texture2D.MipSlice || (target.desc.Flags&~D3D12_DSV_FLAG_READ_ONLY_STENCIL) || target.desc.Format!=pi->second.auditDsvFormat ||
     input.desc.Texture2D.MostDetailedMip || (input.desc.Texture2D.MipLevels!=1 && input.desc.Texture2D.MipLevels!=UINT_MAX) || input.desc.Texture2D.PlaneSlice ||
     input.desc.Texture2D.ResourceMinLODClamp!=0 || !scalarDepthMapping(input.desc.Shader4ComponentMapping))return;
  // Active bindings guarantee these references are live NOW. Retain before COM.
  proof.input=input.resource;proof.target=target.resource;
  if(!(g_captureWork.load()&RG_CAPTURE_DEPTH_AUDIT))return; // Journal identifies the resource without replay.
  if(!require(outputMergerRestorable(list,saved),RG_DEPTH_AUDIT_DSV_DESCRIPTOR_UNKNOWN))return;
  for(unsigned i=0;i<4;++i)if(!require(auditTable(def,saved,dev.Get(),true,e250::DepthConstantRegisters[i],cbvs[i]),
      static_cast<rg_depth_audit_reason>(RG_DEPTH_AUDIT_B0_TABLE_UNKNOWN+i)))return;
  proof.pso=bound;proof.graphicsRoot=saved.graphicsRoot;
  for(UINT i=0;i<saved.heapCount;++i)proof.heaps[i]=saved.heaps[i];
  const auto in=proof.input->GetDesc(),out=proof.target->GetDesc();
  auto texture=[](const D3D12_RESOURCE_DESC& d){return d.Dimension==D3D12_RESOURCE_DIMENSION_TEXTURE2D && d.Width && d.Width<=16384 &&
    d.Height && d.Height<=16384 && d.DepthOrArraySize==1 && d.MipLevels==1 && d.SampleDesc.Count==1 &&
    (d.Format==DXGI_FORMAT_R32_FLOAT || d.Format==DXGI_FORMAT_R32_TYPELESS || d.Format==DXGI_FORMAT_D32_FLOAT ||
     d.Format==DXGI_FORMAT_R32G8X24_TYPELESS || d.Format==DXGI_FORMAT_D32_FLOAT_S8X24_UINT);};
  proof.reason=RG_DEPTH_AUDIT_UNSUPPORTED_EXTENT;
  if(!texture(in) || !texture(out) || in.Width!=out.Width || in.Height!=out.Height)return;
  proof.width=UINT(out.Width);proof.height=out.Height;
  const auto& v=saved.viewport;const auto& sc=saved.scissor;
  if(v.TopLeftX || v.TopLeftY || v.Width!=float(out.Width) || v.Height!=float(out.Height) || v.MinDepth!=0 || v.MaxDepth!=1 ||
     sc.left>0 || sc.top>0 || sc.right<LONG(out.Width) || sc.bottom<LONG(out.Height))return;
  D3D12_RESOURCE_STATES inputState{},targetState{};proof.reason=RG_DEPTH_AUDIT_UNVERIFIED_RESOURCE_STATE;
  const bool inputKnown=captureTextureState(saved,frame,0x61f178d4,proof.input.Get(),inputState,proof.states[0]);
  const bool targetKnown=captureTextureState(saved,frame,e250::ModifiedSceneDepthHash,proof.target.Get(),targetState,proof.states[1]);
  proof.bindingReason=depthReadConditions(saved,in,inputKnown,inputState,proof.readConditions);
  if(!require(inputKnown,RG_DEPTH_AUDIT_INPUT_STATE_UNKNOWN) ||
     !require(depthComputeReadable(inputState),RG_DEPTH_AUDIT_INPUT_NOT_PIXEL_READABLE) ||
     !require(targetKnown,RG_DEPTH_AUDIT_OUTPUT_STATE_UNKNOWN) ||
     !require(targetState==D3D12_RESOURCE_STATE_DEPTH_WRITE,RG_DEPTH_AUDIT_OUTPUT_NOT_DEPTH_WRITABLE) ||
     !require(!proof.bindingReason,RG_DEPTH_AUDIT_READ_SHADER_STATE_UNAVAILABLE))return;
  if(proof.states[1].state_source==2 && proof.states[1].first_state!=D3D12_RESOURCE_STATE_DEPTH_WRITE){proof.reason=RG_DEPTH_AUDIT_OUTPUT_STATE_UNKNOWN;return;}
  proof.reason=RG_DEPTH_AUDIT_SETUP_FAILED;
  proof.setupStep=1;
  if(!prepareDepthRead(dev.Get(),proof.input.Get(),proof.inputRead))return;
  auto privateDesc=out;privateDesc.Flags=D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
  privateDesc.Format=out.Format;D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;
  const auto alloc=dev->GetResourceAllocationInfo(0,1,&privateDesc);
  if(alloc.SizeInBytes==UINT64_MAX || !auditBudget(alloc.SizeInBytes+4*65536))return;
  proof.setupStep=7;if(!auditConstantsSetup(dev.Get()))return;
  D3D12_CLEAR_VALUE clear{};clear.Format=target.desc.Format;clear.DepthStencil={0,0};
  proof.setupStep=2;
  if(FAILED(dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&privateDesc,D3D12_RESOURCE_STATE_DEPTH_WRITE,&clear,IID_PPV_ARGS(&proof.replay))))return;
  D3D12_DESCRIPTOR_HEAP_DESC dh{};dh.Type=D3D12_DESCRIPTOR_HEAP_TYPE_DSV;dh.NumDescriptors=1;
  proof.setupStep=3;
  if(FAILED(dev->CreateDescriptorHeap(&dh,IID_PPV_ARGS(&proof.dsv))))return;
  const auto privateView=proof.dsv->GetCPUDescriptorHandleForHeapStart();auto privateDsv=target.desc;privateDsv.Flags=D3D12_DSV_FLAG_NONE;
  dev->CreateDepthStencilView(proof.replay.Get(),&privateDsv,privateView);
  proof.setupStep=4;if(!auditImage(dev.Get(),proof.inputRead.texture->GetDesc(),proof.inputCopy))return;
  proof.setupStep=5;if(!auditImage(dev.Get(),out,proof.targetCopy))return;
  proof.setupStep=6;if(!auditImage(dev.Get(),privateDesc,proof.replayCopy))return;
  D3D12_RESOURCE_DESC buffer{};buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;buffer.Width=4032;buffer.Height=1;
  buffer.DepthOrArraySize=1;buffer.MipLevels=1;buffer.SampleDesc.Count=1;buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;buffer.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  proof.setupStep=8;
  if(FAILED(dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,nullptr,IID_PPV_ARGS(&proof.constantsGpu))))return;
  heap.Type=D3D12_HEAP_TYPE_READBACK;buffer.Flags=D3D12_RESOURCE_FLAG_NONE;
  proof.setupStep=9;
  if(FAILED(dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&proof.constantsRb))))return;
  heap.Type=D3D12_HEAP_TYPE_UPLOAD;buffer.Width=96;
  proof.setupStep=10;
  if(FAILED(dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&proof.marker))))return;
  void* mapped=nullptr;D3D12_RANGE none{0,0},written{0,96};
  proof.setupStep=11;
  if(FAILED(proof.marker->Map(0,&none,&mapped)))return;
  for(uint64_t i=0;i<3;++i){const uint64_t m[4]={frame,proof.draw,i+1,0x4356444344505448ull};std::memcpy(static_cast<uint8_t*>(mapped)+i*32,m,32);}proof.marker->Unmap(0,&written);
  proof.setupStep=12;
  if(FAILED(proof.constantsRb->Map(0,&none,&mapped)))return;
  std::memset(mapped,0,4032);D3D12_RANGE constantsWritten{0,4032};proof.constantsRb->Unmap(0,&constantsWritten);
  // Nothing fallible after the first GPU command. All copies and the replay
  // execute directly after the original draw with its actual live inputs.
  proof.status=1;proof.reason=0;proof.sourceReadRecorded=true;proof.setupStep=13;
  recordDepthRead(list,saved,proof.inputRead,proof.width,proof.height);
  auditCopy(list,proof.inputRead.texture.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,proof.inputCopy,1);
  auditCopy(list,proof.target.Get(),targetState,proof.targetCopy,2);
  list->ClearDepthStencilView(privateView,D3D12_CLEAR_FLAG_DEPTH,0,0,0,nullptr);
  --g_privateDepthWork;traceDepthCommand(list,proof.input.Get(),100);++g_privateDepthWork;
  g_om(list,0,nullptr,FALSE,&privateView);list->DrawInstanced(3,1,0,0);
  restoreOutputMerger(list,saved);
  auditCopy(list,proof.replay.Get(),D3D12_RESOURCE_STATE_DEPTH_WRITE,proof.replayCopy,3);
  const uint32_t marker[4]={uint32_t(frame),uint32_t(frame>>32),uint32_t(proof.draw),uint32_t(proof.draw>>32)};
  list->SetComputeRootSignature(g_depthConstantsRoot.Get());list->SetPipelineState(g_depthConstantsPso.Get());
  for(UINT i=0;i<4;++i)list->SetComputeRootDescriptorTable(i,cbvs[i]);
  list->SetComputeRootUnorderedAccessView(4,proof.constantsGpu->GetGPUVirtualAddress());
  list->SetComputeRoot32BitConstants(5,4,marker,0);list->Dispatch(3,1,1);
  D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition={proof.constantsGpu.Get(),0,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};g_barrier(list,1,&barrier);
  list->CopyBufferRegion(proof.constantsRb.Get(),0,proof.constantsGpu.Get(),0,4032);
  list->SetGraphicsRootSignature(saved.graphicsRoot);g_heaps(list,saved.heapCount,saved.heaps.data());
  restoreComputeTables(list,saved);
  for(UINT i=0;i<64;++i)if(saved.tableMask&(uint64_t(1)<<i))g_graphicsTable(list,i,saved.tables[i]);
  list->SetPipelineState(bound);
  }catch(...) {
    std::lock_guard lock(g_mutex);
    if(g_info.status>=1 && g_info.status<=3){g_depthProducer.reason=RG_DEPTH_AUDIT_CPU_FAILURE;g_info.status=4;}
  }
}

void observeHairSource(uint8_t* ctx, const rg_owned_draw& draw, ID3D12GraphicsCommandList* list,
                       ID3D12PipelineState* bound, const Pso& p) {
  auto& capture = g_hairSource;
  auto& info = capture.info;
  if (!p.hairSourceAudited || !info.frame || info.frame != draw.host_frame) return;
  if (++info.attempts != 1) {
    info.reason = RG_HAIR_AMBIGUOUS_DRAW;
    return;
  }
  info.draw_id = draw.draw_id;
  info.reason = RG_HAIR_NODE_UNVERIFIED;
  if (!g_info.graph_validated || !renderer_id_probe::unique_node(draw.host_frame, render_flow::current_node(),
        "CRenderNode_HairFullscreenPass")) return;
  info.reason = RG_HAIR_LIST_UNVERIFIED;
  if (draw.draw.kind != RG_DRAW_INSTANCED || draw.draw.count != 3 || draw.draw.instances != 1 ||
      draw.draw.start || draw.draw.start_instance || draw.draw.flags || !list || !g_vt ||
      *reinterpret_cast<void***>(list) != g_vt || list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT ||
      !render_flow::flush_pending_for_list(list)) return;
  try {
    info.reason = RG_HAIR_BINDINGS_UNVERIFIED;
    const Binding saved = binding(list);
    if (!saved.generation || saved.stateHistoryInvalidated || !saved.recordingStartKnown ||
        !saved.known || saved.count != 1 || saved.hasDs ||
        saved.probeBindingFrame != draw.host_frame || saved.probeTargets.kind != 1 ||
        !saved.topologyKnown || saved.topology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST ||
        !saved.pipelineKnown || saved.pipeline != bound || !saved.rootKnown || !saved.graphicsRoot ||
        saved.graphicsRoot != p.auditRoot.Get() || !saved.heapsKnown) return;
    const auto* fr = *reinterpret_cast<const uint8_t* const*>(ctx + e231::kCtxFrameRes);
    const auto* def = fr ? *reinterpret_cast<const uint8_t* const*>(fr + e231::kFrDef) : nullptr;
    const auto* deviceData = *reinterpret_cast<const uint8_t* const*>(g_base + e231::kDeviceData);
    if (!def || !deviceData ||
        *reinterpret_cast<ID3D12RootSignature* const*>(deviceData + e250::DeviceGraphicsRoot) != saved.graphicsRoot ||
        *reinterpret_cast<ID3D12RootSignature* const*>(ctx + e250::DepthGraphicsRootCache) != saved.graphicsRoot) return;
    const auto device=renderer_id_probe::command_device(list);
    if (!device) return;
    D3D12_GPU_DESCRIPTOR_HANDLE table{};
    D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    ID3D12DescriptorHeap* inputHeap=nullptr;
    std::lock_guard descriptors(g_nativeDescriptorMutex);
    info.reason = RG_HAIR_T0_TABLE_UNKNOWN;
    if (!auditTable(def, saved, device.Get(), false, 0, table, &cpu,&inputHeap)) return;
    info.reason = RG_HAIR_T0_VIEW_UNKNOWN;
    const auto input=renderer_id_probe::depth_srv_view(device.Get(),cpu,inputHeap);
    if (!input.live()) return;
    capture.source=input.resource;
    capture.srvEpoch=renderer_id_probe::srv_provenance_epoch();
    const auto& view=input.desc;
    const auto desc = capture.source->GetDesc();
    info.srv_format = view.Format;
    info.source_format = desc.Format;
    info.reason = RG_HAIR_T0_UNSUPPORTED;
    const auto expectedFormat = desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS
        ? DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS : DXGI_FORMAT_R32_FLOAT;
    if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        (desc.Format != DXGI_FORMAT_R32G8X24_TYPELESS && desc.Format != DXGI_FORMAT_R32_FLOAT &&
         desc.Format != DXGI_FORMAT_R32_TYPELESS) ||
        desc.Width != g_info.width || desc.Height != g_info.height ||
        desc.MipLevels != 1 || desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1 ||
        desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE ||
        view.Format != expectedFormat || view.ViewDimension != D3D12_SRV_DIMENSION_TEXTURE2D ||
        view.Texture2D.MostDetailedMip || (view.Texture2D.MipLevels != 1 && view.Texture2D.MipLevels != UINT_MAX) ||
        view.Texture2D.PlaneSlice || view.Texture2D.ResourceMinLODClamp ||
        !scalarDepthMapping(view.Shader4ComponentMapping)) return;
    info.width = static_cast<uint32_t>(desc.Width);
    info.height = desc.Height;
    info.reason = RG_HAIR_T0_STATE_UNKNOWN;
    D3D12_RESOURCE_STATES state{};
    const bool known = captureTextureState(saved, draw.host_frame, e250::NativeSceneDepthHash,
        capture.source.Get(), state, capture.state);
    info.recording_state_source = capture.state.state_source;
    info.state_proof_reason = capture.state.reason;
    if (!known) return;
    info.source_state = state;
    info.reason = RG_HAIR_T0_NOT_COMPUTE_READABLE;
    if (!depthComputeReadable(state)) return;
    info.reason = RG_HAIR_STATE_RESTORE_UNVERIFIED;
    rg_depth_read_conditions conditions{};
    if (depthReadConditions(saved, desc, true, state, conditions)) return;

    info.reason = RG_HAIR_ALLOCATION_FAILED;
    auto privateDesc = desc;
    privateDesc.Format = DXGI_FORMAT_R32_UINT;
    privateDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    const auto allocation = device->GetResourceAllocationInfo(0, 1, &privateDesc);
    UINT64 footprintBytes = 0;
    device->GetCopyableFootprints(&privateDesc, 0, 1, 0, nullptr, nullptr, nullptr, &footprintBytes);
    constexpr uint64_t align = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    if (allocation.SizeInBytes > HairSourceBudget || footprintBytes > HairSourceBudget ||
        allocation.SizeInBytes + ((footprintBytes + 39 + align - 1) & ~(align - 1)) + 2 * align > HairSourceBudget ||
        !prepareDepthRead(device.Get(), capture.source.Get(), capture.privateRead, false) ||
        !auditImage(device.Get(), privateDesc, capture.image, false)) return;
    D3D12_RESOURCE_DESC marker{};
    marker.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    marker.Width = 32; marker.Height = 1; marker.DepthOrArraySize = 1; marker.MipLevels = 1;
    marker.SampleDesc.Count = 1; marker.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &marker,
          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&capture.marker)))) return;
    const uint64_t evidence[]{draw.host_frame, draw.draw_id, HairSourceMarker, 0};
    void* memory = nullptr;
    D3D12_RANGE noRead{0, 0}, written{0, sizeof(evidence)};
    if (FAILED(capture.marker->Map(0, &noRead, &memory))) return;
    std::memcpy(memory, evidence, sizeof(evidence));
    capture.marker->Unmap(0, &written);

    recordDepthRead(list, saved, capture.privateRead, info.width, info.height);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {capture.privateRead.texture.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                          D3D12_RESOURCE_STATE_COPY_SOURCE};
    g_barrier(list, 1, &barrier);
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
    src.pResource = capture.privateRead.texture.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource = capture.image.rb.Get();
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = capture.image.footprint;
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    list->CopyBufferRegion(capture.image.rb.Get(), capture.image.markerOffset, capture.marker.Get(), 0, 32);
    capture.recorded = true;
    info.reason = RG_HAIR_OK;
  } catch (...) { /* Optional evidence cannot unwind through, or reject, the original capture. */ }
}

// Every potentially loaded slice must be shader-readable. The optional
// fallback is the game's exact full-array deferred first-use state proof.
// Neither path inserts a barrier on the original texture.
uint32_t ditherNoiseReadable(const Binding& saved,const renderer_id_probe::NoiseView& noise,ID3D12Device* device,
                            rg_dither_state_row& evidence) {
  evidence.required_slices=64;
  if (!noise.live() || !device) return RG_DITHER_STATE_RANGE_INVALID;
  const auto resource=noise.resource->GetDesc();
  evidence.resource_flags=resource.Flags;evidence.mip_levels=resource.MipLevels;evidence.array_size=resource.DepthOrArraySize;
  const auto& view=noise.desc.Texture2DArray;
  if(noise.desc.ViewDimension!=D3D12_SRV_DIMENSION_TEXTURE2DARRAY || view.PlaneSlice!=0 ||
     view.MostDetailedMip!=0 || view.ArraySize<64 || resource.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
     resource.Width!=64 || resource.Height!=64 || !resource.MipLevels || resource.SampleDesc.Count!=1 ||
     view.FirstArraySlice>resource.DepthOrArraySize || resource.DepthOrArraySize-view.FirstArraySlice<64)
    return RG_DITHER_STATE_RANGE_INVALID;
  D3D12_FEATURE_DATA_FORMAT_SUPPORT support{noise.desc.Format};
  if(FAILED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT,&support,sizeof(support))) ||
     !(support.Support1&D3D12_FORMAT_SUPPORT1_SHADER_LOAD))return RG_DITHER_STATE_FORMAT_LOAD_UNSUPPORTED;
  if(saved.stateHistoryInvalidated || g_untrackedList7 || saved.vrsEnhancedBarrier){evidence.first_unknown_slice=0;return RG_DITHER_STATE_HISTORY_INVALID;}
  if(saved.wildcardAliasHistory){evidence.first_unknown_slice=0;return RG_DITHER_STATE_WILDCARD_ALIAS;}
  const auto state=saved.states.find(noise.resource);
  if(state==saved.states.end()){evidence.first_unknown_slice=0;return RG_DITHER_STATE_RESOURCE_UNTRACKED;}
  if(state->second.aliasUnknown){evidence.first_unknown_slice=0;return RG_DITHER_STATE_RESOURCE_ALIAS;}
  if(state->second.plane0Blocked){evidence.first_unknown_slice=0;return RG_DITHER_STATE_SPLIT_UNKNOWN;}
  constexpr uint32_t required=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE|D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
  constexpr uint32_t allowed=required|D3D12_RESOURCE_STATE_DEPTH_READ|D3D12_RESOURCE_STATE_COPY_SOURCE;
  uint32_t incompatibleReason=RG_DITHER_STATE_NOT_ATTEMPTED;
  for (uint32_t slice=0;slice<64;++slice) {
    const uint32_t sub=(view.FirstArraySlice+slice)*resource.MipLevels;
    const auto plane=state->second.subresources.find(sub);
    if (plane==state->second.subresources.end() && !state->second.allKnown) {
      if(evidence.first_unknown_slice==UINT32_MAX)evidence.first_unknown_slice=slice;
      continue;
    }
    const uint32_t flags=plane!=state->second.subresources.end()?plane->second:state->second.all;
    evidence.observed_flags_and=evidence.known_slices?(evidence.observed_flags_and&flags):flags;
    evidence.observed_flags_or|=flags;++evidence.known_slices;
    if((flags&required)==required && !(flags&~allowed)){++evidence.compatible_slices;continue;}
    if(evidence.first_incompatible_slice==UINT32_MAX) {
      evidence.first_incompatible_slice=slice;
      incompatibleReason=(flags&~allowed)?RG_DITHER_STATE_FLAGS_INCOMPATIBLE:RG_DITHER_STATE_READ_FLAGS_MISSING;
    }
  }
  if(incompatibleReason!=RG_DITHER_STATE_NOT_ATTEMPTED)return incompatibleReason;
  if(evidence.known_slices!=64)return RG_DITHER_STATE_SLICE_UNKNOWN;
  return RG_DITHER_STATE_EXPLICIT;
}
bool ditherFloatFormat(DXGI_FORMAT format) {
  switch(format) {
    case DXGI_FORMAT_R8_UNORM:case DXGI_FORMAT_R8_SNORM:case DXGI_FORMAT_R8G8_UNORM:case DXGI_FORMAT_R8G8_SNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_R16_UNORM:case DXGI_FORMAT_R16_SNORM:case DXGI_FORMAT_R16_FLOAT:case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R16G16_FLOAT:case DXGI_FORMAT_R16G16B16A16_UNORM:case DXGI_FORMAT_R16G16B16A16_FLOAT:case DXGI_FORMAT_R32G32B32A32_FLOAT:
      return true;
    default:return false;
  }
}
uint32_t ditherViewStatus(renderer_id_probe::NoiseLookupStatus status) {
  using Status=renderer_id_probe::NoiseLookupStatus;
  switch (status) {
    case Status::DeviceUnknown:return RG_DITHER_NOISE_DEVICE_UNKNOWN;
    case Status::HeapUnknown:return RG_DITHER_NOISE_HEAP_UNKNOWN;
    case Status::SlotUnobserved:return RG_DITHER_NOISE_SLOT_UNOBSERVED;
    case Status::ViewRejected:return RG_DITHER_NOISE_VIEW_REJECTED;
    case Status::CopySourceUnknown:return RG_DITHER_NOISE_COPY_SOURCE_UNKNOWN;
    case Status::ResourceDead:return RG_DITHER_NOISE_RESOURCE_DEAD;
    case Status::RegistryLimit:return RG_DITHER_NOISE_REGISTRY_LIMIT;
    case Status::IdentityFailed:return RG_DITHER_NOISE_IDENTITY_FAILED;
    default:return RG_DITHER_NOISE_NO_VIEW;
  }
}
uint32_t recordDither(uint8_t* ctx,const rg_owned_draw& d,ID3D12GraphicsCommandList* list,
                      ID3D12PipelineState* bound,const Pso& p,const Binding* saved,uint32_t pass) {
  if (!p.ditherAudited || !(g_captureWork.load()&RG_CAPTURE_MASK_DETAILS)) return UINT32_MAX;
  // Graphics workers can record the GBuffer before the DepthPrepass. Keep
  // eight of the existing 32 attempts available to each category regardless
  // of CPU recording order. A single non-depth PS can consume at most half
  // of its 24 available attempts, so other shader families can be observed.
  // These are sampling quotas only: omitted draws never inherit evidence.
  static_assert(RG_DITHER_EVIDENCE_CAPACITY==32);
  constexpr uint32_t categoryLimit=24,materialShaderLimit=12;
  const bool depth=pass==CoverageDepthPrepass;
  uint32_t categoryCount=0,shaderCount=0;
  for (uint32_t i=0;i<g_coverageInfo.dither_count;++i) {
    const auto& previous=g_ditherSlots[i];
    if ((previous.pass==CoverageDepthPrepass)!=depth) continue;
    ++categoryCount;
    if (previous.psHash==p.hash) ++shaderCount;
  }
  if (g_coverageInfo.dither_count==RG_DITHER_EVIDENCE_CAPACITY || categoryCount>=categoryLimit ||
      (!depth && shaderCount>=materialShaderLimit)) {
    ++g_coverageInfo.dither_overflow;if(pass<=CoverageDistortion)++g_legacyDitherOverflow;return UINT32_MAX;
  }
  const uint32_t index=g_coverageInfo.dither_count++;
  auto& slot=g_ditherSlots[index];auto& row=slot.evidence;
  auto& state=slot.state;
  auto& upload=slot.upload;
  slot.pass=pass;slot.psHash=p.hash;
  row.frame=d.host_frame;row.draw_id=d.draw_id;row.status=RG_DITHER_PREFLIGHT_FAILED;
  state.frame=row.frame;state.draw_id=row.draw_id;state.first_unknown_slice=state.first_incompatible_slice=UINT32_MAX;
  upload.frame=row.frame;upload.draw_id=row.draw_id;
  if (!slot.gpu || !slot.readback || !g_ditherConstantsPso) {row.status=RG_DITHER_BUDGET;return index;}
  if (!list || !saved || !saved->generation || !saved->recordingStartKnown || !saved->rootKnown || !saved->heapsKnown ||
      !saved->pipelineKnown || saved->pipeline!=bound || saved->graphicsRoot!=p.nativeIdRoot || !saved->graphicsRoot ||
      !saved->queriesKnown || saved->queries || !saved->predicationKnown || saved->predicated || saved->insideRenderPass ||
      !nativeComputeTables(*saved) || !g_vt || *reinterpret_cast<void***>(list)!=g_vt ||
      list->GetType()!=D3D12_COMMAND_LIST_TYPE_DIRECT || g_bindingFailure.load() || (d.flags&~RG_IM_UNKNOWN_OWNER) ||
      d.draw.flags || d.draw.kind!=RG_DRAW_INDEXED || !d.draw.count || !d.draw.instances || ctx[e231::kCtxGraphicsDirty] ||
      !saved->viewportKnown || saved->viewport.TopLeftX!=0 || saved->viewport.TopLeftY!=0 ||
      saved->viewport.Width!=float(g_info.width) || saved->viewport.Height!=float(g_info.height) ||
      saved->viewport.MinDepth!=0 || saved->viewport.MaxDepth!=1) return index;
  const auto* nativeDevice=*reinterpret_cast<const uint8_t* const*>(g_base+e231::kDeviceData);
  if (!nativeDevice || *reinterpret_cast<ID3D12RootSignature* const*>(nativeDevice+e250::DeviceGraphicsRoot)!=saved->graphicsRoot ||
      *reinterpret_cast<ID3D12RootSignature* const*>(ctx+e250::DepthGraphicsRootCache)!=saved->graphicsRoot) return index;
  row.recording_generation=saved->generation;
  state.recording_generation=row.recording_generation;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  auto* fr=*reinterpret_cast<const uint8_t* const*>(ctx+e231::kCtxFrameRes);
  const auto* def=fr?*reinterpret_cast<const uint8_t* const*>(fr+e231::kFrDef):nullptr;
  const auto device=renderer_id_probe::command_device(list);
  D3D12_GPU_DESCRIPTOR_HANDLE cb0{},cb7{},srv{};
  D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
  ID3D12DescriptorHeap* noiseHeap=nullptr;
  if (!def || !device ||
      !auditTable(def,*saved,device.Get(),true,0,cb0) || !auditTable(def,*saved,device.Get(),true,7,cb7)) return index;
  row.noise_status=RG_DITHER_NOISE_NO_TABLE;
  bool sampleNoise=false;
  if (auditTable(def,*saved,device.Get(),false,67,srv,&cpu,&noiseHeap)) {
    renderer_id_probe::NoiseLookupStatus status{};
    const auto view=renderer_id_probe::noise_view(device.Get(),cpu,&status,noiseHeap);
    row.noise_status=ditherViewStatus(status);
    if (view.live()) {
      slot.noiseRevision=view.revision;slot.noiseSourceRevision=view.sourceRevision;
      slot.noiseComponentMapping=view.desc.Shader4ComponentMapping;slot.noiseCopyObserved=view.copyObserved;
    }
    if (view.live() && (!view.copyObserved || !view.shaderVisible)) row.noise_status=RG_DITHER_NOISE_COPY_SOURCE_UNKNOWN;
    if (view.live() && view.copyObserved && view.shaderVisible) {
      row.noise_resource_id=view.resourceId;row.noise_format=view.desc.Format;
      state.resource_id=row.noise_resource_id;
      row.noise_first_slice=view.desc.Texture2DArray.FirstArraySlice;row.noise_slices=view.desc.Texture2DArray.ArraySize;
      row.noise_mip=view.desc.Texture2DArray.MostDetailedMip;
      row.noise_status=RG_DITHER_NOISE_UNSUPPORTED;
      if (g_ditherNoisePso && g_ditherViews && ditherFloatFormat(view.desc.Format)) {
        row.noise_status=RG_DITHER_NOISE_STATE_UNKNOWN;
        state.status=state.direct_reason=ditherNoiseReadable(*saved,view,device.Get(),state);
        sampleNoise=state.status==RG_DITHER_STATE_EXPLICIT;
        if(!sampleNoise && state.status==RG_DITHER_STATE_RESOURCE_UNTRACKED &&
           view.desc.Format==DXGI_FORMAT_R16G16B16A16_UNORM && row.noise_first_slice==0 && row.noise_slices==64 &&
           state.mip_levels==1 && state.array_size==64) {
          sampleNoise=render_flow::native_noise_state(row.frame,ctx,list,view.resource,row.recording_generation,&state.native_proof,&slot.nativeNoiseHolder);
          state.status=sampleNoise?RG_DITHER_STATE_DEFERRED_PENDING:RG_DITHER_STATE_DEFERRED_REJECTED;
          if(!sampleNoise && state.native_proof.reason==55 && slot.nativeNoiseHolder) {
            upload.resource_id=view.resourceId;
            noise_upload::snapshot(view.resource,view.desc,upload);
            state.status=upload.status==RG_DITHER_UPLOAD_VERIFIED?RG_DITHER_STATE_UPLOAD_VERIFIED:RG_DITHER_STATE_UPLOAD_REJECTED;
          }
        }
        if (sampleNoise || upload.status==RG_DITHER_UPLOAD_VERIFIED) {
          slot.noiseSource=view.resource;slot.noiseDevice=device;slot.noiseHeap=noiseHeap;
          slot.originalNoise=cpu;slot.noiseRevision=view.revision;
          if(sampleNoise) {
            auto privateCpu=g_ditherViews->GetCPUDescriptorHandleForHeapStart();
            privateCpu.ptr+=SIZE_T(index)*device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            device->CreateShaderResourceView(slot.noiseSource.Get(),&view.desc,privateCpu);
          }
        }
      }
    }
  }
  const uint32_t marker[4]={uint32_t(d.host_frame),uint32_t(d.host_frame>>32),uint32_t(d.draw_id),uint32_t(d.draw_id>>32)};
  // The actual CBV slots are consumed on the selected graphics recording.
  // Texture reads use a private recreated view of the state-proven resource.
  list->SetComputeRootSignature(g_ditherRoot.Get());
  list->SetPipelineState(g_ditherConstantsPso.Get());
  list->SetComputeRootDescriptorTable(0,cb0);list->SetComputeRootDescriptorTable(1,cb7);
  list->SetComputeRootUnorderedAccessView(3,slot.gpu->GetGPUVirtualAddress());
  list->SetComputeRoot32BitConstants(4,4,marker,0);list->Dispatch(1,1,1);
  if (sampleNoise) {
    D3D12_RESOURCE_BARRIER order{};order.Type=D3D12_RESOURCE_BARRIER_TYPE_UAV;order.UAV.pResource=slot.gpu.Get();
    g_barrier(list,1,&order);
    ID3D12DescriptorHeap* heap=g_ditherViews.Get();
    list->SetComputeRootSignature(g_ditherNoiseRoot.Get());g_heaps(list,1,&heap);
    list->SetPipelineState(g_ditherNoisePso.Get());
    auto table=g_ditherViews->GetGPUDescriptorHandleForHeapStart();
    table.ptr+=uint64_t(index)*device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    list->SetComputeRootDescriptorTable(0,table);
    list->SetComputeRootUnorderedAccessView(1,slot.gpu->GetGPUVirtualAddress());
    list->Dispatch(8,8,1);
    g_heaps(list,saved->heapCount,saved->heaps.data());
    for (UINT i=0;i<64;++i) if(saved->tableMask&(uint64_t(1)<<i)) g_graphicsTable(list,i,saved->tables[i]);
  }
  D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition={slot.gpu.Get(),0,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};
  g_barrier(list,1,&barrier);
  list->CopyBufferRegion(slot.readback.Get(),0,slot.gpu.Get(),0,sampleNoise?DitherPayload:32);
  restoreComputeTables(list,*saved);list->SetPipelineState(bound);
  row.status=RG_DITHER_RECORDED;
  if (sampleNoise || upload.status==RG_DITHER_UPLOAD_VERIFIED) row.noise_status=RG_DITHER_NOISE_RECORDED;
  return index;
}
void observeMaterialBindings(uint8_t* ctx,ID3D12GraphicsCommandList* list,const Pso& p,const Binding& saved,
                             rg_coverage_draw_row_v2& full) {
  const auto pass=full.legacy.pass;
  const bool hair=pass==CoverageHairOpaque;
  if (!hair && pass!=CoverageDeferredDecals && pass!=CoveragePostGBuffer) return;
  // These are observations of bound slots, not a certificate that the shader
  // sampled each one. The asynchronous shader inspection supplies that separately.
  const uint32_t registers[]={hair?8u:33u,hair?10u:74u};
  const uint32_t tags[]={hair?e250::HairAccumulationFlowHash:0u,hair?e250::HairColorFlowHash:e250::DeferredNormalFeedbackHash};
  const uint32_t count=hair && p.targetCount==1?1u:2u;
  if (hair && p.targetCount!=1 && p.targetCount!=3 && p.targetCount!=4) return;
  full.material_binding_count=count;
  for (uint32_t i=0;i<count;++i) {
    auto& out=full.material_bindings[i];out.shader_register=registers[i];out.flow_tag=tags[i];
    out.status=RG_COVERAGE_SRV_TABLE_UNKNOWN;
    if (out.flow_tag) out.flow_relation=RG_COVERAGE_SRV_FLOW_UNAVAILABLE;
  }
  if (!list || !saved.generation || !saved.recordingStartKnown || !saved.rootKnown || !saved.heapsKnown ||
      !saved.pipelineKnown || saved.graphicsRoot!=p.nativeIdRoot || !saved.graphicsRoot ||
      ctx[e231::kCtxGraphicsDirty] || saved.insideRenderPass) return;
  const auto* nativeDevice=*reinterpret_cast<const uint8_t* const*>(g_base+e231::kDeviceData);
  if (!nativeDevice || *reinterpret_cast<ID3D12RootSignature* const*>(nativeDevice+e250::DeviceGraphicsRoot)!=saved.graphicsRoot ||
      *reinterpret_cast<ID3D12RootSignature* const*>(ctx+e250::DepthGraphicsRootCache)!=saved.graphicsRoot) return;
  const auto* frameResources=*reinterpret_cast<const uint8_t* const*>(ctx+e231::kCtxFrameRes);
  const auto* definition=frameResources?*reinterpret_cast<const uint8_t* const*>(frameResources+e231::kFrDef):nullptr;
  const auto device=renderer_id_probe::command_device(list);
  if (!definition || !device) return;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  for (uint32_t i=0;i<count;++i) {
    auto& out=full.material_bindings[i];
    D3D12_GPU_DESCRIPTOR_HANDLE gpu{};D3D12_CPU_DESCRIPTOR_HANDLE cpu{};
    ID3D12DescriptorHeap* heap=nullptr;
    if (!auditTable(definition,saved,device.Get(),false,out.shader_register,gpu,&cpu,&heap)) continue;
    renderer_id_probe::NoiseLookupStatus status{};
    const auto view=renderer_id_probe::material_view(device.Get(),cpu,&status,heap);
    out.descriptor_status=uint32_t(status);
    out.status=RG_COVERAGE_SRV_VIEW_UNKNOWN;
    if (!view.live()) continue;
    out.resource_id=view.resourceId;out.revision=view.revision;out.source_revision=view.sourceRevision;
    out.format=view.desc.Format;out.dimension=view.desc.ViewDimension;out.copy_observed=view.copyObserved;
    out.component_mapping=view.desc.Shader4ComponentMapping;
    if (view.desc.ViewDimension==D3D12_SRV_DIMENSION_TEXTURE2D) {
      out.mip=view.desc.Texture2D.MostDetailedMip;out.mip_count=view.desc.Texture2D.MipLevels;
      out.first_slice=0;out.slices=1;out.plane=view.desc.Texture2D.PlaneSlice;
    } else if (view.desc.ViewDimension==D3D12_SRV_DIMENSION_TEXTURE2DARRAY) {
      out.mip=view.desc.Texture2DArray.MostDetailedMip;out.first_slice=view.desc.Texture2DArray.FirstArraySlice;
      out.mip_count=view.desc.Texture2DArray.MipLevels;out.slices=view.desc.Texture2DArray.ArraySize;
      out.plane=view.desc.Texture2DArray.PlaneSlice;
    } else continue;
    out.status=view.shaderVisible && view.copyObserved && view.sourceRevision?RG_COVERAGE_SRV_OBSERVED:RG_COVERAGE_SRV_COPY_UNVERIFIED;
    if (out.status!=RG_COVERAGE_SRV_OBSERVED) continue;
    if (out.flow_tag) out.flow_relation=render_flow::known_material_flow_source(out.flow_tag,view.resource);
    const auto state=saved.states.find(view.resource);
    if (saved.stateHistoryInvalidated || saved.wildcardAliasHistory || state==saved.states.end() || state->second.aliasUnknown || state->second.plane0Blocked) continue;
    if (state->second.allKnown && state->second.subresources.empty()) {
      out.state_known=1;out.state=state->second.all;
    } else if (!out.mip && !out.first_slice && !out.plane && out.slices==1 && view.desc.ViewDimension==D3D12_SRV_DIMENSION_TEXTURE2D &&
               view.desc.Texture2D.MipLevels==1) {
      const auto sub=state->second.subresources.find(0);
      if (sub!=state->second.subresources.end() || state->second.allKnown) {
        out.state_known=1;out.state=sub!=state->second.subresources.end()?sub->second:state->second.all;
      }
    }
  }
}
void observeCoverage(uint8_t* ctx,const rg_owned_draw& d,ID3D12GraphicsCommandList* list,
                     ID3D12PipelineState* bound,const Pso& p,bool psoFound) {
  if (!g_coverageInfo.frame || g_coverageInfo.frame!=d.host_frame || !d.range_count) return;
  const auto node=g_coverageNodes.find(render_flow::current_node());
  if (node==g_coverageNodes.end()) return;
  uint32_t selected=0;
  for (uint32_t i=0;i<d.range_count;++i) {
    const auto& range=d.ranges[i];
    if (range.status==1 && range.instance_count && g_targetLabels.contains(range.entity)) ++selected;
  }
  if (!selected) return;
  const bool legacyPass=node->second.pass<=CoverageDistortion;
  if (g_coverageRows.size()==RG_COVERAGE_DIAGNOSTIC_CAPACITY) {
    g_coverageInfo.unlisted_ranges+=selected;if(legacyPass)g_legacyCoverageUnlisted+=selected;return;
  }
  rg_coverage_draw_row_v2 full{};auto& row=full.legacy;
  rg_coverage_vrs_row vrs{};
  vrs.status=g_list5?RG_VRS_BINDING_UNKNOWN:RG_VRS_HOOK_UNAVAILABLE;
  row.draw_id=d.draw_id;row.pass=node->second.pass;row.submission_rank=node->second.rank;
  full.member_order=node->second.member;full.draw_instances=d.draw.instances;full.draw_start_instance=d.draw.start_instance;
  full.mapped_instances=d.mapped_instances;full.source_range_count=d.range_count;
  if (!d.flags && d.range_count==1 && d.mapped_instances==d.draw.instances && d.ranges[0].status==1 &&
      d.ranges[0].first_instance==d.draw.start_instance && d.ranges[0].instance_count==d.draw.instances &&
      mesh_proxy::instance_owner_alive(d.ranges[0])) full.full_draw_single_owner=1;
  row.draw_kind=d.draw.kind;row.draw_flags=d.draw.flags;row.owner_flags=d.flags;row.dither_evidence_index=UINT32_MAX;
  row.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_NO_PSO;
  row.depth_mip=row.depth_first_slice=row.depth_slices=UINT32_MAX;
  ComPtr<ID3D12Resource> flowResource;bool requireReseed=false;
  // Copy the recording-local binding while it is still known. Do not register
  // new command lists just for optional diagnostics.
  Binding saved;bool bindingKnown=false;
  if (list && psoFound) {
    std::lock_guard tracked(g_bindingsMutex);
    for (const auto& entry:g_bindings) {
      if (entry.pin.Get()!=list) continue;
      const auto& b=entry.binding;
      if (!b.generation || !b.pipelineKnown || b.pipeline!=bound) break;
      row.recording_generation=b.generation;row.pso_known=1;row.state=p.state;row.depth_write_mask=p.depthWriteMask;
      if (g_list5 && *reinterpret_cast<void***>(list)==g_vt) {
        vrs=b.vrs;
        constexpr uint32_t complete=RG_VRS_RATE_KNOWN|RG_VRS_COMBINERS_KNOWN|RG_VRS_IMAGE_KNOWN;
        vrs.status=!vrs.flags?RG_VRS_BINDING_UNKNOWN:(vrs.flags&complete)!=complete?RG_VRS_STATE_PARTIAL:
            !(vrs.flags&RG_VRS_IMAGE_PRESENT)?RG_VRS_NO_IMAGE:vrs.image_resource_id?RG_VRS_IMAGE_UNREAD:RG_VRS_IMAGE_ID_UNKNOWN;
      }
      row.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_NO_BINDING;
      row.stencil_read_mask=p.stencilReadMask;row.stencil_write_mask=p.stencilWriteMask;
      row.stencil_front=p.stencilFront;row.stencil_back=p.stencilBack;
      row.blend_factor_known=b.blendFactorKnown;row.stencil_ref_known=b.stencilRefKnown && !g_untrackedList8;
      row.stencil_front_ref=b.stencilFrontRef;row.stencil_back_ref=b.stencilBackRef;
      std::copy(b.blendFactorBits.begin(),b.blendFactorBits.end(),row.blend_factor_bits);
      row.target_count=p.targetCount;row.independent_blend=p.independentBlend;row.alpha_to_coverage=p.alphaToCoverage;
      row.shader_mask=p.shaderMask;row.blended_material_candidate=p.blendedMaterialCandidate;row.dither_audited=p.ditherAudited;
      std::copy(p.vsHash.begin(),p.vsHash.end(),row.vs_hash);std::copy(p.hash.begin(),p.hash.end(),row.ps_hash);
      std::copy(p.blend.begin(),p.blend.end(),row.blend);
      if (b.probeBindingFrame!=d.host_frame) break;
      const auto& targets=b.probeTargets;
      row.bound_target_count=targets.count;row.known_target_mask=targets.knownMask;row.binding_kind=targets.kind;
      for (UINT i=0;i<targets.count;++i) {
        row.color_resource_ids[i]=targets.color[i].resource_id;row.color_formats[i]=targets.color[i].format;
      }
      row.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_NO_LIVE_VIEW;
      if (targets.boundDepth.live()) {
        row.depth_resource_id=targets.depth.resource_id;row.depth_format=targets.depth.format;
        row.depth_width=targets.depth.width<=UINT32_MAX?uint32_t(targets.depth.width):0;row.depth_height=targets.depth.height;
        row.depth_dimension=targets.depth.dimension;row.depth_mip=targets.depth.mip;row.depth_first_slice=targets.depth.first_slice;
        row.depth_slices=targets.depth.slices;row.depth_samples=targets.depth.samples;
        row.depth_view_flags=targets.boundDepth.view.desc.Flags;
        const auto state=b.states.find(targets.boundDepth.view.resource);
        requireReseed=b.stateHistoryInvalidated || b.wildcardAliasHistory;
        if (state!=b.states.end()) requireReseed|=state->second.aliasUnknown || state->second.plane0Blocked;
        const bool subresource=targets.depth.mip==0 && targets.depth.first_slice==0 && targets.depth.slices==1 && targets.depth.samples==1;
        row.depth_state_reason=subresource?RG_ID_TRANSPARENT_DEPTH_STATE_UNVERIFIED:RG_ID_TRANSPARENT_DEPTH_SUBRESOURCE;
        if (subresource && state!=b.states.end() && !requireReseed) {
          const auto plane=state->second.subresources.find(0);
          if (plane!=state->second.subresources.end() || state->second.allKnown) {
            row.depth_state_known=1;row.depth_state=plane!=state->second.subresources.end()?plane->second:state->second.all;
            row.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_OBSERVED;
          }
        }
        if (row.pass==CoverageTransparent && row.depth_format==DXGI_FORMAT_D32_FLOAT && subresource &&
            (row.depth_view_flags&D3D12_DSV_FLAG_READ_ONLY_DEPTH) && p.state.depth_enabled && !p.depthWriteMask &&
            p.state.depth_func==D3D12_COMPARISON_FUNC_GREATER_EQUAL) flowResource=targets.boundDepth.view.resource;
      }
      const bool materialPass=row.pass==CoveragePostGBuffer || row.pass==CoverageDeferredDecals || row.pass==CoverageHairOpaque;
      if ((p.ditherAudited && (g_captureWork.load()&RG_CAPTURE_MASK_DETAILS)) || materialPass || flowResource) {saved=b;bindingKnown=true;}
      break;
    }
  }
  const bool materialPass=row.pass==CoveragePostGBuffer || row.pass==CoverageDeferredDecals || row.pass==CoverageHairOpaque;
  if (row.pso_known && materialPass && p.blendedMaterialCandidate) {
    native_id_shader::MaterialClass materialClass=native_id_shader::MaterialClass::None;
    const auto result=p.nativeId?native_id_capture::inspect_blended_material(p.nativeId,d.host_frame,&row.blended_material_features,&materialClass,&full.material_register_mask):
        native_id_capture::ReplayResult::SourceLimit;
    row.blended_material_analysis=1+uint32_t(result);
    full.material_class=uint32_t(materialClass);
  }
  if (row.pso_known && materialPass && bindingKnown) observeMaterialBindings(ctx,list,p,saved,full);
  if (row.pass==CoverageTransparent) {
    render_flow::TransparentDepthIdentity identity{};
    if (flowResource && bindingKnown) {
      ComPtr<ID3D12Resource> color;
      uint64_t depthRevision=0,colorRevision=0;
      {
        std::lock_guard descriptors(g_nativeDescriptorMutex);
        const auto current=renderer_id_probe::targets(list,saved.count,saved.count?saved.rt.data():nullptr,saved.range,saved.hasDs?&saved.ds:nullptr);
        if (current.boundDepth.live() && current.boundDepth.view.resource==flowResource.Get()) depthRevision=current.depthRevision;
        if (current.boundColor0.live() && saved.probeTargets.boundColor0.live() &&
            current.boundColor0.resource==saved.probeTargets.boundColor0.resource) {
          color=current.boundColor0.resource;colorRevision=current.colorRevision[0];
        }
      }
      row.depth_flow_status=render_flow::transparent_depth_source(d.host_frame,list,flowResource.Get(),
          row.recording_generation,saved.transparentDepth,depthRevision,color.Get(),colorRevision,&identity,
          !row.depth_state_known,requireReseed,&row.depth_flow_tag,&row.depth_flow_proof);
    }
    full.depth_flow_reason=identity.reason;full.depth_flow_use_count=identity.use_count;full.depth_flow_native_id=identity.native_id;
    full.depth_flow_color_reason=identity.color_reason;full.depth_flow_color_native_id=identity.color_native_id;
    full.depth_flow_color_use_count=identity.color_use_count;
  }
  if (row.pass==CoverageDepthPrepass || row.pass==CoverageGBuffer || materialPass)
    row.dither_evidence_index=recordDither(ctx,d,list,bound,p,bindingKnown?&saved:nullptr,row.pass);
  if (row.dither_evidence_index!=UINT32_MAX) {
    const auto& slot=g_ditherSlots[row.dither_evidence_index];
    full.dither_noise_revision=slot.noiseRevision;full.dither_noise_source_revision=slot.noiseSourceRevision;
    full.dither_noise_component_mapping=slot.noiseComponentMapping;full.dither_noise_copy_observed=slot.noiseCopyObserved;
  }
  const auto& observed=t_materialDraw;
  const bool wrapperMatches=observed.depth==1 && observed.list==list && sameMaterialDraw(observed.draw,d.draw);
  const bool probeMatches=wrapperMatches && !observed.invalid && observed.drawCalls==1 && observed.request.frame==d.host_frame &&
      observed.pass==row.pass && observed.member==full.member_order;
  const bool probeJoinVerified=probeMatches && observed.status==material_probe::Status::BothRecorded &&
      row.pso_known && bindingKnown && observed.pipeline==bound && materialProbeJoinBinding(list,saved,observed);
  if (probeMatches) full.material_probe_status=uint32_t(observed.status);
  else if (wrapperMatches && (observed.invalid || observed.drawCalls!=1) &&
           ((materialPass && p.blendedMaterialCandidate) || row.pass==CoverageTransparent))
    full.material_probe_status=RG_COVERAGE_PROBE_INVALID_REQUEST;
  else if ((g_captureWork.load()&RG_CAPTURE_MASK_DETAILS) && !g_materialProbeFrame.load(std::memory_order_relaxed) &&
           ((materialPass && p.blendedMaterialCandidate) || row.pass==CoverageTransparent))
    full.material_probe_status=RG_COVERAGE_PROBE_BUDGET;
  vrs.draw_id=row.draw_id;vrs.recording_generation=row.recording_generation;
  rg_coverage_vrs_map_link vrsMap{row.draw_id,row.recording_generation,vrs.image_resource_id,
                                RG_VRS_MAP_NOT_ATTEMPTED,UINT32_MAX};
  rg_coverage_vrs_map_evidence* vrsMapToJoin=nullptr;
  if (!g_list5 || !(vrs.flags&RG_VRS_IMAGE_KNOWN)) vrsMap.status=RG_VRS_MAP_BINDING_UNKNOWN;
  else if (!(vrs.flags&RG_VRS_IMAGE_PRESENT)) vrsMap.status=RG_VRS_MAP_NO_IMAGE;
  else if (wrapperMatches && !observed.invalid && observed.drawCalls==1 && observed.vrsFrame==d.host_frame &&
           observed.vrsGeneration==row.recording_generation && observed.vrsImageId==vrs.image_resource_id) {
    vrsMap.status=observed.vrsMapStatus;
    if (observed.vrsMapStatus==RG_VRS_MAP_RECORDING) {
      vrsMap.status=RG_VRS_MAP_DRAW_UNMATCHED;
      if (observed.vrsMapIndex<g_vrsMapCount) {
        auto& map=g_vrsMapSlots[observed.vrsMapIndex].evidence;
        if (!map.draw_id && map.frame==d.host_frame && map.recording_generation==row.recording_generation &&
            map.image_resource_id==vrs.image_resource_id && map.pass==row.pass &&
            map.submission_rank==row.submission_rank && map.member_order==full.member_order && map.view==d.view) {
          vrsMapToJoin=&map;
          vrsMap.evidence_index=observed.vrsMapIndex;
          vrsMap.status=RG_VRS_MAP_RECORDING;
        }
      }
    }
  } else vrsMap.status=RG_VRS_MAP_DRAW_UNMATCHED;
  for (uint32_t i=0;i<d.range_count;++i) {
    const auto& range=d.ranges[i];const auto target=g_targetLabels.find(range.entity);
    if (range.status!=1 || !range.instance_count || target==g_targetLabels.end()) continue;
    if (g_coverageRows.size()==RG_COVERAGE_DIAGNOSTIC_CAPACITY) {
      ++g_coverageInfo.unlisted_ranges;if(legacyPass)++g_legacyCoverageUnlisted;continue;
    }
    row.mesh_hash=range.mesh_hash;row.npc_label=target->second;row.first_instance=range.first_instance;row.instances=range.instance_count;
    if (probeMatches && observed.status==material_probe::Status::BothRecorded) {
      if (probeJoinVerified && full.full_draw_single_owner && observed.label==target->second && observed.request.recording_generation==row.recording_generation &&
          (row.pass!=CoverageTransparent || (row.depth_flow_status==1 && !full.depth_flow_color_reason &&
              row.depth_state_known && observed.depthAfterKnown && row.depth_state==uint32_t(observed.depthAfterState))))
        full.material_probe_token=observed.request.draw_id;
      else full.material_probe_status=RG_COVERAGE_PROBE_INVALID_REQUEST;
    }
    g_coverageRows.push_back(full);
    g_coverageVrsRows.push_back(vrs);
    g_vrsMapLinks.push_back(vrsMap);
    if (vrsMapToJoin) {
      vrsMapToJoin->draw_id=d.draw_id;vrsMapToJoin->status=RG_VRS_MAP_RECORDING;
      vrsMapToJoin=nullptr;
    }
  }
}

void on_draw(uint8_t* ctx, const rg_owned_draw& d) {
  PrivateDepthWork privateWork;
  if (!needed() || !ctx)
    return;
  std::lock_guard lock(g_mutex);
  if ((g_info.status != 1 && g_info.status != 2 && g_info.status != 3) || d.host_frame != g_info.frame || d.view != 0)return;
  const bool probe = renderer_id_probe::active(d.host_frame);
  const bool transparentActive=g_transparentMaskFrame==d.host_frame;
  if (!probe && !transparentActive && d.node_hash != 15253558024475347786ull) return;
  auto* l = *reinterpret_cast<ID3D12GraphicsCommandList**>(ctx + e231::kCtxCmdList);
  auto* bound = *reinterpret_cast<ID3D12PipelineState**>(ctx + e231::kCtxPso);
  const auto& transparentObserved=t_materialDraw;
  if (transparentActive && transparentObserved.transparentFrame==d.host_frame && transparentObserved.transparentLabel && transparentObserved.depth==1 && !transparentObserved.invalid &&
      transparentObserved.drawCalls==1 && transparentObserved.list==l && sameMaterialDraw(transparentObserved.draw,d.draw) &&
      !d.flags && !d.draw.flags && d.range_count==1 && d.mapped_instances==d.draw.instances && d.ranges[0].status==1 &&
      d.ranges[0].first_instance==d.draw.start_instance && d.ranges[0].instance_count==d.draw.instances &&
      d.batch_generation==transparentObserved.transparentBatchGeneration && d.ranges[0].entity==transparentObserved.transparentOwner.entity &&
      d.ranges[0].component==transparentObserved.transparentOwner.component && d.ranges[0].proxy==transparentObserved.transparentOwner.proxy &&
      d.ranges[0].proxy_address==transparentObserved.transparentOwner.proxy_address && d.ranges[0].mesh_hash==transparentObserved.transparentOwner.mesh_hash &&
      d.ranges[0].owner_generation==transparentObserved.transparentOwner.owner_generation &&
      mesh_proxy::instance_owner_alive(d.ranges[0])) {
    const auto target=g_targetLabels.find(d.ranges[0].entity);
    if (target!=g_targetLabels.end() && target->second==transparentObserved.transparentLabel) {
      if (auto* row=transparentAttempt()) row->draw_id=d.draw_id;
      std::lock_guard writers(g_transparentWriterMutex);
      if (transparentObserved.transparentRecorded && transparentObserved.transparentPipeline==bound &&
          transparentObserved.transparentWriter<g_transparentWriters.size()) {
        auto& event=g_transparentWriters[transparentObserved.transparentWriter];
        if (!event.joined && event.list==l && event.node==render_flow::current_node() && event.generation==transparentObserved.transparentGeneration &&
            event.resource==transparentObserved.transparentColorId) {
          event.slot=transparentObserved.transparentSlot;event.drawId=d.draw_id;event.joined=true;++g_transparentRecorded;
          transparentAttemptReason(RG_TRANSPARENT_ATTEMPT_JOINED);
        }
      }
    }
  }
  if (!probe && d.node_hash != 15253558024475347786ull) return;
  const auto it = livePso(bound);
  Pso missing;
  Pso& p = it == g_psos.end() ? missing : it->second;
  if (probe) {
    rg_renderer_probe_draw row{};
    row.draw_id = d.draw_id;
    row.node_hash = d.node_hash;
    row.batch_generation = d.batch_generation;
    row.kind = d.draw.kind;
    row.flags = d.draw.flags;
    row.owner_flags = d.flags;
    row.instances = d.draw.instances;
    row.mapped_instances = d.mapped_instances;
    row.range_count = d.range_count;
    if (l && g_vt && *reinterpret_cast<void***>(l) == g_vt) {
      // The census must not register extra command lists or claim the context
      // PSO was bound if the observed list disagrees.
      std::lock_guard tracked(g_bindingsMutex);
      for (const auto& entry : g_bindings) {
        if (entry.pin.Get() != l) continue;
        const auto& b = entry.binding;
        if (b.generation && b.pipelineKnown && b.pipeline == bound && it != g_psos.end()) {
          row.pso_known = 1;
          row.pso_target_count = p.targetCount;
          std::copy(p.targetFormats.begin(), p.targetFormats.end(), row.pso_formats);
          row.pso_depth_format = p.depthFormat;
          std::copy(p.vsHash.begin(), p.vsHash.end(), row.vs_hash);
          std::copy(p.hash.begin(), p.hash.end(), row.ps_hash);
          row.pso_state = p.state;
        }
        if (b.probeBindingFrame == d.host_frame) {
          const auto& target = b.probeTargets;
          row.binding_kind = target.kind;
          row.bound_target_count = target.count;
          row.known_target_mask = target.knownMask;
          row.has_bound_depth = target.hasDepth;
          std::copy(target.color.begin(), target.color.end(), row.targets);
          row.depth = target.depth;
        }
        break;
      }
    }
    renderer_id_probe::draw(d.host_frame, render_flow::current_node(), row);
    observeHairSource(ctx, d, l, bound, p);
  }
  if (d.node_hash != 15253558024475347786ull) return;
  const auto work=g_captureWork.load();
  if (work&RG_CAPTURE_COVERAGE_DIAGNOSTICS) {
    try {observeCoverage(ctx,d,l,bound,p,it!=g_psos.end());} catch (...) {
      const auto coverageNode=g_coverageNodes.find(render_flow::current_node());
      const bool legacyPass=coverageNode!=g_coverageNodes.end() && coverageNode->second.pass<=CoverageDistortion;
      for (uint32_t i=0;i<d.range_count;++i) if(d.ranges[i].status==1 && d.ranges[i].instance_count && g_targetLabels.contains(d.ranges[i].entity)) {
        ++g_coverageInfo.unlisted_ranges;
        if(legacyPass)++g_legacyCoverageUnlisted;
      }
    }
  }
  if ((work & RG_CAPTURE_RENDERER_ID) && native_id_capture::frame() == d.host_frame && d.range_count) {
    const auto node = g_transparentNodes.find(render_flow::current_node());
    if (node != g_transparentNodes.end()) {
      rg_renderer_id_transparent_row_v2 full{};
      auto& row=full.legacy;
      row.draw_id = d.draw_id;
      row.pass = node->second.pass;
      row.submission_rank = node->second.rank;
      row.before_native_copy = node->second.beforeNativeCopy;
      full.draw_kind=d.draw.kind;
      full.draw_flags=d.draw.flags;
      full.owner_flags=d.flags;
      full.depth_mip=full.depth_first_slice=full.depth_slices=UINT32_MAX;
      full.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_NO_PSO;
      if (l && it != g_psos.end()) {
        std::lock_guard tracked(g_bindingsMutex);
        for (const auto& entry : g_bindings) {
          if (entry.pin.Get() != l) continue;
          const auto& b = entry.binding;
          if (!b.generation || !b.pipelineKnown || b.pipeline != bound) break;
          row.recording_generation = b.generation;
          row.pso_known = 1;
          full.depth_enabled=p.state.depth_enabled!=0;
          full.write_masks_known=(1u<<p.targetCount)-1u;
          std::copy_n(p.writeMasks.begin(),p.targetCount,full.write_masks);
          row.depth_write_mask = p.depthWriteMask;
          row.depth_func = p.state.depth_func;
          row.blend_enabled = p.state.blend_enabled != 0;
          row.shader_mask = p.shaderMask;
          std::copy(p.vsHash.begin(),p.vsHash.end(),row.vs_hash);
          std::copy(p.hash.begin(),p.hash.end(),row.ps_hash);
          full.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_NO_BINDING;
          if (b.probeBindingFrame != d.host_frame) break;
          const auto& targets = b.probeTargets;
          row.binding_kind = targets.kind;
          row.rtv_count = targets.count;
          row.known_rtv_mask = targets.knownMask;
          full.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_NO_LIVE_VIEW;
          if (!targets.boundDepth.live() || !targets.depth.resource_id) break;
          row.depth_resource_id = targets.depth.resource_id;
          row.depth_width = targets.depth.width <= UINT32_MAX ? uint32_t(targets.depth.width) : 0;
          row.depth_height = targets.depth.height;
          row.depth_format = targets.depth.format;
          row.depth_view_flags = targets.boundDepth.view.desc.Flags;
          full.depth_dimension=targets.depth.dimension;
          full.depth_mip=targets.depth.mip;
          full.depth_first_slice=targets.depth.first_slice;
          full.depth_slices=targets.depth.slices;
          full.depth_samples=targets.depth.samples;
          full.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_SUBRESOURCE;
          if (targets.depth.mip!=0 || targets.depth.first_slice!=0 || targets.depth.slices!=1 || targets.depth.samples!=1) break;
          const auto state = b.states.find(targets.boundDepth.view.resource);
          full.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_STATE_UNVERIFIED;
          if (!b.stateHistoryInvalidated && !b.wildcardAliasHistory && state != b.states.end() &&
              !state->second.aliasUnknown && !state->second.plane0Blocked) {
            const auto plane = state->second.subresources.find(0);
            if (plane != state->second.subresources.end() || state->second.allKnown) {
              row.depth_state_known = 1;
              row.depth_state = plane != state->second.subresources.end() ? plane->second : state->second.all;
              full.depth_state_reason=RG_ID_TRANSPARENT_DEPTH_OBSERVED;
            }
          }
          break;
        }
      }
      for (uint32_t i = 0; i < d.range_count; ++i) {
        const auto& range = d.ranges[i];
        const auto target = g_targetLabels.find(range.entity);
        if (range.status != 1 || target == g_targetLabels.end() || !range.instance_count) continue;
        row.npc_label = target->second;
        row.mesh_hash = range.mesh_hash;
        row.instances = range.instance_count;
        full.first_instance=range.first_instance;
        native_id_capture::record_transparent(full);
      }
    }
  }
  if(work&RG_CAPTURE_CAMERA)copyCamera(ctx,d,l,bound,p);
  if(!(work&RG_CAPTURE_MASK))return;
  for (uint32_t i = 0; i < d.range_count; ++i) {
    const auto& r = d.ranges[i];
    const auto target = g_targetLabels.find(r.entity);
    if (r.status != 1) continue;
    if (target == g_targetLabels.end()) {
      const auto kind=classify_entity_kind(r.entity);
      if (kind==RG_ENTITY_KIND_NPC) ++g_outsideNpcRanges;
      else if (kind==RG_ENTITY_KIND_UNKNOWN) ++g_outsideUnknownRanges;
      continue;
    }
    uint32_t why = p.reason;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC dynamicDesc{};
    bool dynamicReady = false;
    uint32_t dynamicFeatures=0;
    if (!g_info.graph_validated || !g_allowedNodes.contains(render_flow::current_node())) {
      skip(d, r, p, RG_MASK_PASS_OUTSIDE_SNAPSHOT);
      continue;
    }
    if ((d.flags & ~RG_IM_UNKNOWN_OWNER) || d.draw.flags || d.draw.kind != RG_DRAW_INDEXED || !d.draw.count ||
        !r.instance_count || r.first_instance<d.draw.start_instance ||
        uint64_t(r.first_instance)+r.instance_count>uint64_t(d.draw.start_instance)+d.draw.instances ||
        !mesh_proxy::instance_owner_alive(r))
      why = RG_MASK_OWNER_FLAGS;
    const bool split=r.first_instance!=d.draw.start_instance || r.instance_count!=d.draw.instances;
    if (p.depthVsOnly && !(work&RG_CAPTURE_COVERAGE_DIAGNOSTICS)) continue;
    if (p.materialWriteRejected) ++g_materialWriteRejectedRanges;
    if (split && !p.splitReplaySafe && !why) { why=RG_MASK_GEOMETRY;++g_splitRejectedRanges; }
    if (!l || l->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT || !g_vt ||
        *reinterpret_cast<void***>(l) != g_vt || !binding(l).known || !binding(l).heapsKnown ||
        !binding(l).rootKnown || !binding(l).graphicsRoot || !binding(l).generation || !binding(l).recordingStartKnown ||
        !binding(l).pipelineKnown || binding(l).pipeline!=bound || binding(l).graphicsRoot!=p.nativeIdRoot)
      why = RG_MASK_BINDINGS;
    else if (!binding(l).queriesKnown || binding(l).queries)
      why = RG_MASK_QUERY;
    else {
      const auto& b = binding(l);
      const auto& v = b.viewport;
      if (!b.viewportKnown || v.TopLeftX != 0 || v.TopLeftY != 0 || v.Width != float(g_info.width) ||
          v.Height != float(g_info.height) || v.MinDepth != 0 || v.MaxDepth != 1)
        why = RG_MASK_BINDINGS;
      if (!why) {
        if (!b.predicationKnown || b.predicated)
          why = RG_MASK_PREDICATION;
        else if (!b.topologyKnown || (b.topology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST &&
            (p.qualification==RG_MASK_SHADER_CACHE_PAIR || b.topology!=D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP)))
          why = RG_MASK_GEOMETRY;
      }
      const bool gbufferClass = p.qualification == RG_MASK_SHADER_OPAQUE_WAVE_CLASS ||
          p.qualification == RG_MASK_SHADER_OPAQUE_SOLID_CLASS;
      const bool dynamicClass = gbufferClass || p.qualification == RG_MASK_SHADER_DEPTH_CLASS ||
          p.qualification == RG_MASK_SHADER_DEPTH_VS_ONLY || p.qualification == RG_MASK_SHADER_HAIR_SOLID_CLASS;
      if ((p.opaqueReplayCandidate || p.depthReplayCandidate) && (why == RG_MASK_UNKNOWN_SHADER || (!why && dynamicClass))) {
        const auto node=render_flow::current_node();
        const bool gbufferNode=g_opaqueReplayNodes.contains(node);
        const bool hairNode=(p.targetCount==3 || p.targetCount==4) && g_hairReplayNodes.contains(node);
        const bool allowedNode=p.depthReplayCandidate ? g_depthReplayNodes.contains(node) :
            p.qualification==RG_MASK_SHADER_HAIR_SOLID_CLASS ? hairNode :
            gbufferClass ? gbufferNode : gbufferNode || hairNode;
        if (!allowedNode)
          why = RG_MASK_PASS_OUTSIDE_SNAPSHOT;
        else if (!b.generation || !b.recordingStartKnown || !b.pipelineKnown || b.pipeline != bound ||
                 !b.scissorKnown || b.graphicsRoot != p.nativeIdRoot || b.count != p.targetCount ||
                 !b.hasDs || !b.viewportKnown || v.TopLeftX != 0 || v.TopLeftY != 0 ||
                 v.Width != float(g_info.width) || v.Height != float(g_info.height) || v.MinDepth != 0 || v.MaxDepth != 1)
          why = RG_MASK_BINDINGS;
        else if (!b.predicationKnown || b.predicated)
          why = RG_MASK_PREDICATION;
        else if (!b.topologyKnown || b.topology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST)
          why = RG_MASK_GEOMETRY;
        else {
          const auto& targets = b.probeTargets;
          const uint32_t mask=(1u<<p.targetCount)-1u;
          bool valid = b.probeBindingFrame == d.host_frame && targets.kind == 1 && targets.count == p.targetCount &&
              (p.depthReplayCandidate ? p.targetCount==0 : (p.targetCount==3 || p.targetCount==4)) && (targets.knownMask & mask) == mask && targets.depth.resource_id && targets.boundDepth.live() &&
              !nativeIdViewChecks(targets.depth,p.depthFormat,true) &&
              (!g_sceneSourceId || targets.depth.resource_id == g_sceneSourceId) &&
              (!g_opaqueReplayDsvId || targets.depth.resource_id == g_opaqueReplayDsvId);
          if (valid && p.depthReplayCandidate) {
            const auto observed=b.states.find(targets.boundDepth.view.resource);
            valid=targets.depthRevision && !(targets.boundDepth.view.desc.Flags&D3D12_DSV_FLAG_READ_ONLY_DEPTH) &&
                !b.stateHistoryInvalidated && !b.wildcardAliasHistory && observed!=b.states.end() &&
                !observed->second.aliasUnknown && !observed->second.plane0Blocked;
            if (valid) {
              const auto plane=observed->second.subresources.find(0);
              valid=(plane!=observed->second.subresources.end() || observed->second.allKnown) &&
                  (plane!=observed->second.subresources.end()?plane->second:observed->second.all)==D3D12_RESOURCE_STATE_DEPTH_WRITE;
            }
          }
          for (UINT c=0;c<p.targetCount;++c)
            valid = valid && targets.color[c].resource_id && !nativeIdViewChecks(targets.color[c],p.targetFormats[c],false);
          if (!valid) why = RG_MASK_BINDINGS;
          else if (p.clone) {why=0;if(p.depthVsOnly)coverageGeometry(d,r,1);}
          else {
            auto result=native_id_capture::ReplayResult::Failed;
            if (p.nativeId) result=native_id_capture::opaque_replay_desc(p.nativeId,d.host_frame,dynamicDesc,&dynamicFeatures);
            else if (p.nativeIdLimits & (1u<<RG_RENDERER_ID_LIMIT_PIPELINE_BYTES)) result=native_id_capture::ReplayResult::SourceLimit;
            if (p.depthVsOnly) coverageGeometry(d,r,1+uint32_t(result));
            if (result==native_id_capture::ReplayResult::Ready) {
              const bool hairClass=(dynamicFeatures & RG_ID_SHADER_HAIR_SOLID)!=0;
              if (!p.depthReplayCandidate && !(hairClass ? hairNode : gbufferNode))
                why=RG_MASK_PASS_OUTSIDE_SNAPSHOT;
              else { dynamicReady=true;why=0; }
            }
            else if (!p.depthVsOnly) native_id_capture::record_replay_wait(result);
          }
        }
      }
    }
    // VS-only is geometric evidence. Do not insert it into the material
    // ownership pool, or allocate a diagnostic clone when details are off.
    if (!why && p.depthVsOnly && !(work&RG_CAPTURE_MASK_DETAILS) && (p.clone || dynamicReady)) {
      coverageGeometry(d,r,1,true,false);
      continue;
    }
    if (!why && dynamicReady && !p.clone) {
      ComPtr<ID3D12Device> dev;
      if (g_clones >= MaxPsos) why = RG_MASK_BUDGET;
      else {
        if (FAILED(l->GetDevice(IID_PPV_ARGS(&dev))) ||
            FAILED(dev->CreateGraphicsPipelineState(&dynamicDesc,IID_PPV_ARGS(&p.clone)))) p.reason = RG_MASK_PSO_FAILURE;
        else {
          ++g_clones; p.reason = 0;
          const bool hairClass=(dynamicFeatures & RG_ID_SHADER_HAIR_SOLID)!=0;
          p.qualification = p.depthVsOnly ? RG_MASK_SHADER_DEPTH_VS_ONLY :
              p.depthReplayCandidate ? RG_MASK_SHADER_DEPTH_CLASS :
              hairClass ? RG_MASK_SHADER_HAIR_SOLID_CLASS :
              (dynamicFeatures & RG_ID_SHADER_WAVE) ? RG_MASK_SHADER_OPAQUE_WAVE_CLASS : RG_MASK_SHADER_OPAQUE_SOLID_CLASS;
          p.features=((dynamicFeatures & RG_ID_SHADER_DISCARD)?ShaderDiscard:0u) | (hairClass?ShaderDepth:0u);
          p.copyStencil=hairClass && dynamicDesc.DepthStencilState.StencilEnable;
        }
        why = p.reason;
      }
    }
    if (!why && !p.clone && p.geometry) {
      ComPtr<ID3D12Device> dev;
      if (g_clones >= MaxPsos) why = RG_MASK_BUDGET;
      else {
        if (FAILED(l->GetDevice(IID_PPV_ARGS(&dev))) ||
            FAILED(dev->CreateGraphicsPipelineState(&p.geometry->desc, IID_PPV_ARGS(&p.clone))))
          p.reason = RG_MASK_PSO_FAILURE;
        else ++g_clones;
        g_descBytes -= p.geometry->bytes;
        p.geometry.reset();
        why = p.reason;
      }
    }
    if (why || !p.clone) {
      skip(d, r, p, why ? why : RG_MASK_UNKNOWN_PSO);
      continue;
    }
    if (!p.pixelShaderPresent && !p.depthVsOnly) {skip(d,r,p,RG_MASK_STATE);continue;}
    const Binding saved=binding(l);
    if(!nativeComputeTables(saved)){skip(d,r,p,RG_MASK_BINDINGS);continue;}
    std::lock_guard descriptors(g_nativeDescriptorMutex);
    if(!outputMergerRestorable(l,saved)){skip(d,r,p,RG_MASK_BINDINGS);continue;}
    const auto ds=g_dsv->GetCPUDescriptorHandleForHeapStart();
    l->ClearDepthStencilView(ds,D3D12_CLEAR_FLAG_DEPTH,0,0,0,nullptr);
    if (p.copyStencil) {
      const auto reason=copyStencil(l,saved);
      if (reason) { skip(d,r,p,reason); continue; }
    }
    g_om(l,0,nullptr,FALSE,&ds);
    l->SetPipelineState(p.clone.Get());
    l->DrawIndexedInstanced(d.draw.count,r.instance_count,d.draw.start,d.draw.base_vertex,r.first_instance);
    if (p.depthVsOnly) {
      // The private DSV draw is recorded, but lacks evidence of a visible
      // material. An opaque/material replay independently owns its pixels.
      l->SetPipelineState(bound);
      restoreOutputMerger(l,saved);
      coverageGeometry(d,r,1,true,true);
      continue;
    }
    if (p.qualification == RG_MASK_SHADER_OPAQUE_WAVE_CLASS || p.qualification == RG_MASK_SHADER_OPAQUE_SOLID_CLASS ||
        p.qualification == RG_MASK_SHADER_DEPTH_CLASS ||
        p.qualification == RG_MASK_SHADER_HAIR_SOLID_CLASS) g_opaqueReplayDsvId = saved.probeTargets.depth.resource_id;
    bool materialProof=false;
    if (g_materialEvidence && p.materialReplayCandidate && p.depthWriteMask==D3D12_DEPTH_WRITE_MASK_ALL && !p.copyStencil &&
        p.qualification!=RG_MASK_SHADER_HAIR_SOLID_CLASS &&
        (p.qualification==RG_MASK_SHADER_OPAQUE_WAVE_CLASS || p.qualification==RG_MASK_SHADER_OPAQUE_SOLID_CLASS ||
         native_id_capture::material_replay_verified(p.nativeId)) &&
        g_opaqueReplayNodes.contains(render_flow::current_node())) {
      constexpr uint32_t rateFlags=RG_VRS_RATE_KNOWN|RG_VRS_COMBINERS_KNOWN;
      const auto& vrs=saved.vrs;
      // The private draw above retained the original rate and image. A
      // forced 1x1 draw can fill pixels the actual coarse material discarded.
      // An unknown image is immaterial only while its combiner passes through.
      const bool imageKnown=vrs.combiners[1]==D3D12_SHADING_RATE_COMBINER_PASSTHROUGH ||
          ((vrs.flags&RG_VRS_IMAGE_KNOWN) &&
           (!(vrs.flags&RG_VRS_IMAGE_PRESENT) || vrs.image_resource_id));
      if ((vrs.flags&rateFlags)!=rateFlags || !imageKnown || !g_shadingRate || !sameList5(l) ||
          g_untrackedList6 || g_untrackedList7 || g_untrackedList8 || g_untrackedList9 || g_untrackedList10 ||
          saved.vrsEnhancedBarrier) {
        ++g_materialRecovery.unknown_rate_ranges;
      } else {
        const auto& targets=saved.probeTargets;
        const uint32_t targetMask=(1u<<p.targetCount)-1u;
        bool valid=saved.probeBindingFrame==d.host_frame && saved.scissorKnown && saved.count==p.targetCount &&
            targets.kind==1 && targets.count==p.targetCount && (targets.knownMask&targetMask)==targetMask &&
            targets.boundDepth.live() && targets.depth.resource_id && !nativeIdViewChecks(targets.depth,p.depthFormat,true) &&
            !(targets.boundDepth.view.desc.Flags&D3D12_DSV_FLAG_READ_ONLY_DEPTH) &&
            (!g_sceneSourceId || targets.depth.resource_id==g_sceneSourceId) &&
            (!g_materialRecovery.draw_dsv_id || targets.depth.resource_id==g_materialRecovery.draw_dsv_id);
        for (UINT c=0;c<p.targetCount;++c)
          valid=valid && targets.color[c].resource_id && !nativeIdViewChecks(targets.color[c],p.targetFormats[c],false);
        if (!valid) ++g_materialRecovery.unsafe_binding_ranges;
        else {
          materialProof=true;
          g_materialRecovery.draw_dsv_id=targets.depth.resource_id;
          ++g_materialRecovery.recorded_ranges;
        }
      }
    }
    bool depthOwnerProof=false;
    if (g_depthOwnerEvidence && g_nativeIdDepthOwnerNodes.contains(render_flow::current_node()) &&
        p.pixelShaderPresent && !p.copyStencil && p.targetCount==0 && p.splitReplaySafe &&
        p.depthWriteMask==D3D12_DEPTH_WRITE_MASK_ALL && native_id_capture::depth_owner_verified(p.nativeId)) {
      constexpr uint32_t rateFlags=RG_VRS_RATE_KNOWN|RG_VRS_COMBINERS_KNOWN;
      const auto& rate=saved.vrs;
      const bool imageKnown=rate.combiners[1]==D3D12_SHADING_RATE_COMBINER_PASSTHROUGH ||
          ((rate.flags&RG_VRS_IMAGE_KNOWN) && (!(rate.flags&RG_VRS_IMAGE_PRESENT) || rate.image_resource_id));
      if ((rate.flags&rateFlags)!=rateFlags || !imageKnown || !g_list5 || !sameList5(l) ||
          g_untrackedList6 || g_untrackedList7 || g_untrackedList8 || g_untrackedList9 || g_untrackedList10 ||
          saved.vrsEnhancedBarrier) {
        ++g_depthOwnerReplay.unknown_rate_ranges;
      } else {
        const auto& targets=saved.probeTargets;
        bool valid=saved.probeBindingFrame==d.host_frame && saved.scissorKnown && saved.count==0 &&
            targets.kind==1 && targets.count==0 && targets.boundDepth.live() && targets.depthRevision &&
            targets.depth.resource_id && !nativeIdViewChecks(targets.depth,p.depthFormat,true) &&
            !(targets.boundDepth.view.desc.Flags&D3D12_DSV_FLAG_READ_ONLY_DEPTH) &&
            (!g_sceneSourceId || targets.depth.resource_id==g_sceneSourceId) &&
            (!g_depthOwnerReplay.draw_dsv_id || targets.depth.resource_id==g_depthOwnerReplay.draw_dsv_id) &&
            !saved.stateHistoryInvalidated && !saved.wildcardAliasHistory;
        if (valid) {
          const auto observed=saved.states.find(targets.boundDepth.view.resource);
          valid=observed!=saved.states.end() && !observed->second.aliasUnknown && !observed->second.plane0Blocked;
          if (valid) {
            const auto plane=observed->second.subresources.find(0);
            valid=(plane!=observed->second.subresources.end() || observed->second.allKnown) &&
                (plane!=observed->second.subresources.end()?plane->second:observed->second.all)==D3D12_RESOURCE_STATE_DEPTH_WRITE;
          }
        }
        if (!valid) ++g_depthOwnerReplay.unsafe_binding_ranges;
        else {
          depthOwnerProof=true;
          g_depthOwnerReplay.draw_dsv_id=targets.depth.resource_id;
          ++g_depthOwnerReplay.recorded_ranges;
        }
      }
    }
    // Both classic depth and, when qualified, original-rate material
    // evidence are merged from the same private DSV with one dispatch.
    g_om(l,0,nullptr,FALSE,nullptr);
    D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition={g_depth.Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,D3D12_RESOURCE_STATE_DEPTH_WRITE,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    g_barrier(l,1,&barrier);
    dispatch(l,g_mergePso.Get(),target->second,true,materialProof,depthOwnerProof);
    ++g_info.merge_dispatches;
    std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);g_barrier(l,1,&barrier);
    // Restore real heaps, both roots' tracked tables, graphics PSO and OM.
    g_heaps(l,saved.heapCount,saved.heapCount?saved.heaps.data():nullptr);
    restoreComputeTables(l,saved);
    for (UINT index=0;index<64;++index) if (saved.tableMask&(uint64_t(1)<<index)) g_graphicsTable(l,index,saved.tables[index]);
    l->SetPipelineState(bound);
    restoreOutputMerger(l,saved);
    ++g_info.replayed_ranges;
    coverageReplay(d,r,1,0,p.qualification);
    if (work & RG_CAPTURE_MASK_DETAILS) {
      if (g_replays.size() < RG_MASK_DRAW_DIAGNOSTIC_CAPACITY)
        g_replays.push_back({maskDraw(d, r, p, 0), r.first_instance, p.qualification, p.features, p.copyStencil ? 1u : 0u});
      else
        g_maskDiagnostics.replays_truncated = 1;
    }
    if (p.hash == std::array<uint8_t, 16>{})
      ++g_info.no_ps_ranges;
    else
      ++g_info.original_ps_ranges;
    if (p.features & ShaderDiscard)
      ++g_info.discard_ranges;
    if (p.features & ShaderDepth)
      ++g_info.shader_depth_ranges;
  }
}
// Exact native scene snapshot, recorded beside the pre RGB/depth copies.
int32_t copy_scene(uint64_t frame, void* list, void* source) {
  std::lock_guard lock(g_mutex);
  if (g_info.frame != frame || g_info.status == 0 || g_info.status == 4 || g_info.scene_copy_recorded ||
      !list || !source)
    return RG_E_UNAVAILABLE;
  auto* src = static_cast<ID3D12Resource*>(source);
  auto* commands = static_cast<ID3D12GraphicsCommandList*>(list);
  auto desc = src->GetDesc();
  if (commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT || desc.Width != g_info.width ||
      desc.Height != g_info.height || desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
      desc.DepthOrArraySize != 1 || desc.SampleDesc.Count != 1 || desc.MipLevels != 1)
    return RG_E_ARG;
  if (desc.Format != DXGI_FORMAT_R32G8X24_TYPELESS && desc.Format != DXGI_FORMAT_D32_FLOAT_S8X24_UINT &&
      desc.Format != DXGI_FORMAT_R32_TYPELESS && desc.Format != DXGI_FORMAT_D32_FLOAT &&
      desc.Format != DXGI_FORMAT_R32_FLOAT)
    return RG_E_UNAVAILABLE;
  if (desc.Format == DXGI_FORMAT_D32_FLOAT)
    desc.Format = DXGI_FORMAT_R32_TYPELESS;
  if (desc.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT)
    desc.Format = DXGI_FORMAT_R32G8X24_TYPELESS;
  desc.Flags = static_cast<D3D12_RESOURCE_FLAGS>(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
  D3D12_HEAP_PROPERTIES heap{};
  heap.Type = D3D12_HEAP_TYPE_DEFAULT;
  const auto allocation=g_device->GetResourceAllocationInfo(0,1,&desc);
  if(allocation.SizeInBytes==UINT64_MAX || !auditBudget(allocation.SizeInBytes))return RG_E_FULL;
  if (FAILED(g_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&g_scene))))
    return RG_E_UNAVAILABLE;
  traceDepthCommand(commands,src,101);
  commands->CopyResource(g_scene.Get(), src);
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.pResource = g_scene.Get();
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  commands->ResourceBarrier(1, &barrier);
  g_info.scene_copy_recorded = 1;
  g_sceneSourceId = renderer_id_probe::resource_identity(src);
  if (g_hairSource.info.frame == frame) g_hairSource.nativeScene = src;
  return 0;
}
int32_t seal(uint64_t frame, uint32_t width, uint32_t height, void* list, rg_mask_info* out) {
  std::lock_guard lock(g_mutex);
  if (!out || out->struct_size != sizeof(rg_mask_info))
    return RG_E_ARG;
  auto* commands = static_cast<ID3D12GraphicsCommandList*>(list);
  auto* scene = g_scene.Get();
  if ((g_info.status != 1 && g_info.status != 2) || !g_info.graph_validated || !g_info.scene_copy_recorded ||
      g_info.copy_recorded || g_info.frame != frame || g_info.width != width || g_info.height != height ||
      !commands || !scene || commands->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT) {
    g_info.status = 4;
    return RG_E_UNAVAILABLE;
  }
  const auto source = scene->GetDesc();
  if (source.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || source.Width != width ||
      source.Height != height || source.DepthOrArraySize != 1 || source.SampleDesc.Count != 1 ||
      (source.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) {
    g_info.status = 4;
    return RG_E_UNAVAILABLE;
  }
  DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
  if (source.Format == DXGI_FORMAT_R32G8X24_TYPELESS || source.Format == DXGI_FORMAT_D32_FLOAT_S8X24_UINT)
    format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
  else if (source.Format == DXGI_FORMAT_R32_TYPELESS || source.Format == DXGI_FORMAT_D32_FLOAT ||
           source.Format == DXGI_FORMAT_R32_FLOAT)
    format = DXGI_FORMAT_R32_FLOAT;
  if (format == DXGI_FORMAT_UNKNOWN) {
    g_info.status = 4;
    return RG_E_UNAVAILABLE;
  }
  const auto step=g_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
  auto cpu=g_views->GetCPUDescriptorHandleForHeapStart(); cpu.ptr+=step;
  D3D12_SHADER_RESOURCE_VIEW_DESC srv{}; srv.Shader4ComponentMapping=D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
  srv.Format=format; srv.ViewDimension=D3D12_SRV_DIMENSION_TEXTURE2D; srv.Texture2D.MipLevels=1;
  g_device->CreateShaderResourceView(scene,&srv,cpu);
  dispatch(commands,g_resolvePso.Get(),0);
  D3D12_RESOURCE_BARRIER barriers[4]{};
  for (auto& barrier:barriers) barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barriers[0].Transition={g_labels.Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};
  barriers[1].Transition={g_control.Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};
  UINT barrierCount=2;
  if (g_materialEvidence) barriers[barrierCount++].Transition={g_materialEvidence.Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
      D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};
  if (g_depthOwnerEvidence) barriers[barrierCount++].Transition={g_depthOwnerEvidence.Get(),D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
      D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};
  commands->ResourceBarrier(barrierCount,barriers);
  g_info.status = 3;
  g_info.copy_recorded = 1;
  g_info.labels = g_labels.Get();
  g_info.sparse_status = g_control.Get();
  g_info.skips_count = static_cast<uint32_t>(g_skips.size());
  *out = g_info;
  return 0;
}
int32_t mask_material_recovery(uint64_t frame, rg_mask_material_recovery_info* info) {
  std::lock_guard lock(g_mutex);
  if (!info || info->struct_size!=sizeof(*info)) return RG_E_ARG;
  if (!frame || frame!=g_info.frame || frame!=g_materialRecovery.frame || g_info.status!=3 || !g_info.graph_validated || !g_info.copy_recorded)
    return RG_E_UNAVAILABLE;
  *info=g_materialRecovery;
  info->scene_dsv_id=g_sceneSourceId;
  if (g_materialEvidence) {
    if (!info->recorded_ranges) info->status=RG_MATERIAL_RECOVERY_NO_DRAWS;
    else if (!info->draw_dsv_id || info->draw_dsv_id!=info->scene_dsv_id) info->status=RG_MATERIAL_RECOVERY_DSV_MISMATCH;
  }
  return 0;
}
int32_t mask_depth_owner_replay(uint64_t frame, rg_mask_depth_owner_replay_info* info) {
  std::lock_guard lock(g_mutex);
  if (!info || info->struct_size!=sizeof(*info)) return RG_E_ARG;
  if (!frame || frame!=g_info.frame || frame!=g_depthOwnerReplay.frame || g_info.status!=3 || !g_info.graph_validated || !g_info.copy_recorded)
    return RG_E_UNAVAILABLE;
  *info=g_depthOwnerReplay;
  info->scene_dsv_id=g_sceneSourceId;
  if (g_depthOwnerEvidence) {
    if (g_nativeIdDepthOwnerNodes.empty()) info->status=RG_DEPTH_OWNER_REPLAY_UNAVAILABLE;
    else if (!info->recorded_ranges) info->status=RG_DEPTH_OWNER_REPLAY_NO_DRAWS;
    else if (!info->draw_dsv_id || info->draw_dsv_id!=info->scene_dsv_id) info->status=RG_DEPTH_OWNER_REPLAY_DSV_MISMATCH;
  }
  return 0;
}
int32_t transparent_mask_native_color(uint64_t frame,void* cmdlist,void* color) {
  std::lock_guard lock(g_mutex);
  if (!frame || frame!=g_transparentMaskFrame || !g_info.graph_validated || g_transparentMaskReason!=RG_TRANSPARENT_MASK_REASON_NONE ||
      !cmdlist || !color || render_flow::current_node()!=g_transparentCopyNode) return RG_E_UNAVAILABLE;
  auto* resource=static_cast<ID3D12Resource*>(color);
  auto* list=static_cast<ID3D12GraphicsCommandList*>(cmdlist);
  const auto generation=recording_generation(list,false);
  const auto desc=resource->GetDesc();
  if (!generation || list->GetType()!=D3D12_COMMAND_LIST_TYPE_DIRECT || desc.Dimension!=D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
      desc.Width!=g_info.width || desc.Height!=g_info.height || desc.MipLevels!=1 || desc.DepthOrArraySize!=1 || desc.SampleDesc.Count!=1 ||
      (desc.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT && desc.Format!=DXGI_FORMAT_R16G16B16A16_TYPELESS)) {
    g_transparentMaskReason=RG_TRANSPARENT_MASK_REASON_COLOR;return RG_E_UNAVAILABLE;
  }
  const auto id=renderer_id_probe::resource_identity(resource);
  if (!id || (g_transparentNativeColorId && (g_transparentNativeColorId!=id || g_transparentNativeColor.Get()!=resource))) {
    g_transparentMaskReason=RG_TRANSPARENT_MASK_REASON_COLOR;return RG_E_UNAVAILABLE;
  }
  g_transparentNativeColor=resource;g_transparentNativeColorId=id;
  {std::lock_guard writers(g_transparentWriterMutex);g_transparentCopyList=list;g_transparentCopyGeneration=generation;}
  return 0;
}

rg_depth_state_proof transparentFinalState(const rg_depth_state_proof& state) {
  auto result=state;
  if (state.proof_id) render_flow::native_state_snapshot(state.proof_id,&result);
  return result;
}
bool transparentFinalStateVerified(const rg_depth_state_proof& original,uint64_t generation,bool color) {
  const auto state=transparentFinalState(original);
  return transparent_mask::state_proof_verified(original,state,generation,color);
}
using TransparentWriterIterator=std::vector<TransparentWriter>::const_iterator;
uint32_t transparentSlotProof(uint64_t frame,uint64_t completed,uint32_t slot,transparent_mask::SlotInfo& item,
                              TransparentWriterIterator& event) {
  event=g_transparentWriters.cend();
  if (slot>=g_transparentSlotStates.size() || completed==UINT64_MAX || completed<=frame ||
      !transparent_mask::read(frame,completed,slot,item,nullptr,0)) return RG_TRANSPARENT_SLOT_PROOF_MARKER;
  event=std::find_if(g_transparentWriters.cbegin(),g_transparentWriters.cend(),[&](const auto& e) {
    return e.joined && e.slot==slot && e.resource==g_transparentNativeColorId;
  });
  if (item.status!=uint32_t(transparent_mask::Status::Completed)) return RG_TRANSPARENT_SLOT_PROOF_MARKER;
  if (event==g_transparentWriters.cend() || event->generation!=item.generation ||
      uint64_t(event-g_transparentWriters.cbegin())+1!=item.drawId) return RG_TRANSPARENT_SLOT_PROOF_OWNER;
  if (!transparentFinalStateVerified(g_transparentSlotStates[slot].color,item.generation,true)) return RG_TRANSPARENT_SLOT_PROOF_COLOR_STATE;
  if (!transparentFinalStateVerified(g_transparentSlotStates[slot].depth,item.generation,false)) return RG_TRANSPARENT_SLOT_PROOF_DEPTH_STATE;
  return RG_TRANSPARENT_SLOT_PROOF_VERIFIED;
}
struct TransparentSlotResult {
  transparent_mask::SlotInfo item{};
  uint64_t drawId=0;
  uint32_t reason=RG_TRANSPARENT_SLOT_PROOF_NONE,writerRank=UINT32_MAX,writerKind=RG_TRANSPARENT_WRITER_NONE;
  bool ownerVerified=false,allowed=false;
  D3D12_RECT blocked{};
};
TransparentSlotResult transparentSlotResult(uint64_t frame,uint64_t completed,uint32_t slot) {
  TransparentSlotResult result{};
  TransparentWriterIterator event;
  result.reason=transparentSlotProof(frame,completed,slot,result.item,event);
  result.drawId=event==g_transparentWriters.cend()?result.item.drawId:event->drawId;
  result.ownerVerified=result.reason==RG_TRANSPARENT_SLOT_PROOF_VERIFIED;
  result.allowed=result.ownerVerified;
  if (!result.allowed || !g_transparentNativeColor) return result;
  if (g_transparentWriterOverflow || g_transparentMaskReason) {
    result.allowed=false;result.reason=RG_TRANSPARENT_SLOT_PROOF_LATER_WRITER;return result;
  }
  for (auto it=g_transparentWriters.cbegin();it!=g_transparentWriters.cend();++it) {
    if (it==event || (it->resource && it->resource!=g_transparentNativeColorId)) continue;
    const bool sameRecording=it->list==event->list && it->generation==event->generation && it->node==event->node;
    const bool possiblyLater=it->rank>event->rank || (it->rank==event->rank && (!sameRecording || it>event));
    if (!possiblyLater) continue;
    if (it->uavOnly) {
      if (!(g_transparentNativeColor->GetDesc().Flags&D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) continue;
      if (it->drawWriter<g_transparentWriters.size() && g_transparentWriters[it->drawWriter].joined) continue;
    }
    // Unknown or unsupported writes can erase a contribution even if they
    // reproduce the same numeric RGB. Only a verified later NPC draw with
    // its own pixel evidence can participate in the final conflict test.
    transparent_mask::SlotInfo other{};
    TransparentWriterIterator laterEvent;
    const bool laterSlot=it->joined && it->slot!=slot && it->resource==g_transparentNativeColorId;
    if (laterSlot && transparentSlotProof(frame,completed,it->slot,other,laterEvent)==RG_TRANSPARENT_SLOT_PROOF_VERIFIED && laterEvent==it) continue;
    if (it->boundedRtv && it->resource==g_transparentNativeColorId) {
      // Scissor is an upper bound on a graphics writer's possible coverage,
      // never positive mask evidence. UAV writes have a separate ledger row.
      const auto left=std::clamp(it->scissor.left,0L,LONG(result.item.width));
      const auto top=std::clamp(it->scissor.top,0L,LONG(result.item.height));
      const auto right=std::clamp(it->scissor.right,0L,LONG(result.item.width));
      const auto bottom=std::clamp(it->scissor.bottom,0L,LONG(result.item.height));
      if (left>=right || top>=bottom) continue;
      auto& blocked=result.blocked;
      if (blocked.left==blocked.right || blocked.top==blocked.bottom) blocked={left,top,right,bottom};
      else blocked={(std::min)(blocked.left,left),(std::min)(blocked.top,top),(std::max)(blocked.right,right),(std::max)(blocked.bottom,bottom)};
      if (result.writerKind==RG_TRANSPARENT_WRITER_NONE) {
        result.writerRank=it->rank;result.writerKind=laterSlot?RG_TRANSPARENT_WRITER_UNVERIFIED_SLOT:RG_TRANSPARENT_WRITER_RTV_SCISSOR;
      }
      continue;
    }
    result.allowed=false;result.reason=RG_TRANSPARENT_SLOT_PROOF_LATER_WRITER;result.writerRank=it->rank;
    result.writerKind=it->uavOnly?RG_TRANSPARENT_WRITER_POSSIBLE_UAV:!it->resource?RG_TRANSPARENT_WRITER_UNKNOWN_RESOURCE:RG_TRANSPARENT_WRITER_UNBOUNDED;
    break;
  }
  const auto& blocked=result.blocked;
  if (result.allowed && blocked.left==0 && blocked.top==0 && blocked.right==LONG(result.item.width) && blocked.bottom==LONG(result.item.height)) {
    result.allowed=false;result.reason=RG_TRANSPARENT_SLOT_PROOF_FULL_SCISSOR;
  }
  return result;
}

int32_t transparent_mask_read(uint64_t frame,rg_transparent_mask_info* info,uint32_t slot,
                              rg_transparent_mask_slot* row,rg_transparent_mask_pixel* pixels,uint64_t bytes) {
  static_assert(sizeof(rg_transparent_mask_pixel)==sizeof(transparent_mask::Pixel));
  std::lock_guard lock(g_mutex);
  if (!info || info->struct_size!=sizeof(*info) || (slot==UINT32_MAX && (row || pixels || bytes)) ||
      (slot!=UINT32_MAX && (!row || (!pixels && bytes)))) return RG_E_ARG;
  if (!frame || frame!=g_info.frame || g_info.status!=3 || !g_info.graph_validated || !g_info.copy_recorded) return RG_E_UNAVAILABLE;
  const auto stats=transparent_mask::stats();
  std::lock_guard writers(g_transparentWriterMutex);
  uint32_t reason=g_transparentMaskReason;
  if (!(g_captureWork.load()&RG_CAPTURE_TRANSPARENT_MASK)) reason=RG_TRANSPARENT_MASK_REASON_NO_DRAW;
  else if (g_transparentWriterOverflow) reason=RG_TRANSPARENT_MASK_REASON_WRITER_LIMIT;
  else if (!reason && !g_transparentNativeColorId) reason=RG_TRANSPARENT_MASK_REASON_COLOR;
  else if (!reason && !g_transparentRecorded) reason=RG_TRANSPARENT_MASK_REASON_NO_DRAW;
  const auto budget=g_transparentBudgetRejected+stats.budget_rejections;
  const auto invalid=g_transparentAttempts>=g_transparentRecorded+budget?g_transparentAttempts-g_transparentRecorded-budget:0;
  *info={sizeof(*info),RG_TRANSPARENT_MASK_VERSION,uint32_t(reason?RG_TRANSPARENT_MASK_UNAVAILABLE:RG_TRANSPARENT_MASK_AVAILABLE),
      reason,g_info.width,g_info.height,stats.slots,stats.capacity,frame,g_transparentNativeColorId,stats.bytes,
      g_transparentAttempts,g_transparentRecorded,budget,invalid};
  if (slot==UINT32_MAX) return 0;
  if (reason || slot>=stats.slots) return RG_E_UNAVAILABLE;
  const auto completed=gpu_assets::completed_frame();
  // Fence N precedes the commands of graph N.
  if (completed==UINT64_MAX || completed<=frame) return RG_E_UNAVAILABLE;
  const auto result=transparentSlotResult(frame,completed,slot);
  auto item=result.item;const auto& blocked=result.blocked;
  if (!item.frame) return RG_E_UNAVAILABLE;
  *row={item.frame,result.drawId,item.generation,item.width,item.height,
      item.label,item.materialClass,item.status,result.ownerVerified?1u:0u,result.allowed?1u:0u,
      uint32_t(blocked.left),uint32_t(blocked.top),uint32_t(blocked.right),uint32_t(blocked.bottom)};
  if (pixels && (!result.ownerVerified || !transparent_mask::read(frame,completed,slot,item,pixels,bytes))) return RG_E_UNAVAILABLE;
  return 0;
}

int32_t transparent_mask_diagnostics(uint64_t frame,rg_transparent_mask_diagnostics* info,
                                    rg_transparent_mask_attempt* rows,uint32_t capacity) {
  std::lock_guard lock(g_mutex);
  if (!info || info->struct_size!=sizeof(*info) || (!rows && capacity)) return RG_E_ARG;
  if (!frame || frame!=g_info.frame || g_info.status!=3 || !g_info.graph_validated || !g_info.copy_recorded ||
      !(g_captureWork.load()&RG_CAPTURE_TRANSPARENT_MASK)) return RG_E_UNAVAILABLE;
  *info={};info->struct_size=sizeof(*info);info->version=RG_TRANSPARENT_MASK_DIAGNOSTIC_VERSION;info->frame=frame;
  info->row_count=uint32_t(g_transparentAttemptRows.size());info->unlisted_attempts=g_transparentAttempts-info->row_count;
  const auto completed=gpu_assets::completed_frame();
  std::lock_guard writers(g_transparentWriterMutex);
  for (uint32_t i=0;i<info->row_count;++i) {
    auto row=g_transparentAttemptRows[i];
    if (row.reason<RG_TRANSPARENT_ATTEMPT_REASON_COUNT) ++info->counts[row.reason];
    if (!rows || i>=capacity) continue;
    row.color_state=transparentFinalState(row.color_state);row.depth_state=transparentFinalState(row.depth_state);
    if (row.slot!=UINT32_MAX) {
      const auto result=transparentSlotResult(frame,completed,row.slot);
      row.slot_proof=result.reason;row.later_writer_rank=result.writerRank;row.later_writer_kind=result.writerKind;
    }
    rows[i]=row;
  }
  return 0;
}
int32_t snapshot(rg_mask_info* out, rg_mask_skip* skips, uint32_t capacity) {
  std::lock_guard lock(g_mutex);
  if (!out || out->struct_size != sizeof(rg_mask_info) || (!skips && capacity))
    return RG_E_ARG;
  if (g_info.status == 3 && g_opaqueReplayDsvId && g_opaqueReplayDsvId != g_sceneSourceId) {
    if (g_sdk && g_sdk->logger) g_sdk->logger->WarnF(g_handle,"Structural replay rejected: frame=%llu draw_dsv=%llu scene_dsv=%llu",
        g_info.frame,g_opaqueReplayDsvId,g_sceneSourceId);
    g_info.status = 4;
    return RG_E_UNAVAILABLE;
  }
  g_info.skips_count = static_cast<uint32_t>(g_skips.size());
  *out = g_info;
  if (skips)
    std::copy_n(g_skips.begin(), std::min<size_t>(capacity, g_skips.size()), skips);
  return 0;
}

int32_t draw_diagnostics(uint64_t frame, rg_mask_info* mask, rg_mask_draw_diagnostics* info,
    rg_mask_skip* skips, uint32_t skipCapacity, rg_mask_replay* replays, uint32_t replayCapacity) {
  std::lock_guard lock(g_mutex);
  if (!mask || mask->struct_size != sizeof(*mask) || !info || info->struct_size != sizeof(*info) ||
      (!skips && skipCapacity) || (!replays && replayCapacity))
    return RG_E_ARG;
  if (g_info.frame != frame || g_info.status != 3 || !(g_captureWork.load() & RG_CAPTURE_MASK_DETAILS))
    return RG_E_UNAVAILABLE;
  if (g_opaqueReplayDsvId && g_opaqueReplayDsvId != g_sceneSourceId) {
    if (g_sdk && g_sdk->logger) g_sdk->logger->WarnF(g_handle,"Structural replay rejected: frame=%llu draw_dsv=%llu scene_dsv=%llu",
        g_info.frame,g_opaqueReplayDsvId,g_sceneSourceId);
    g_info.status = 4;
    return RG_E_UNAVAILABLE;
  }
  *mask = g_info;
  *info = g_maskDiagnostics;
  mask->skips_count = static_cast<uint32_t>(g_skips.size());
  info->replays_count = static_cast<uint32_t>(g_replays.size());
  if (skips && skipCapacity < mask->skips_count)
    mask->skips_truncated = 1;
  if (replays && replayCapacity < info->replays_count)
    info->replays_truncated = 1;
  if (skips)
    std::copy_n(g_skips.begin(), std::min<size_t>(skipCapacity, g_skips.size()), skips);
  if (replays)
    std::copy_n(g_replays.begin(), std::min<size_t>(replayCapacity, g_replays.size()), replays);
  return 0;
}


// Snapshot the real public-API depth BEFORE Evaluate using a private render
// target. Original source state is untouched; all graphics/compute bindings return.
void copy_streamline_depth(uint64_t frame,void* command,void* resource,uint32_t lifecycle) {
  if(!(g_captureWork.load()&(RG_CAPTURE_DLSS_INPUT|RG_CAPTURE_DEPTH_AUDIT)))return;
  try {
    std::lock_guard lock(g_mutex);
    if(frame!=g_info.frame || g_info.status<1 || g_info.status>3 || !g_info.graph_validated)return;
    if(!(g_captureWork.load()&(RG_CAPTURE_DLSS_INPUT|RG_CAPTURE_DEPTH_AUDIT)))return;
    if(g_dlssDepth.frame==frame){
      g_dlssDepth.status=3;g_dlssDepth.reason=8;
      if(g_dlssDepth.tag_copy_status!=RG_TAG_DEPTH_COPY_NOT_ATTEMPTED)g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_AMBIGUOUS;
      g_tagCopyToken=0;g_tagCopyPending={};
      return;
    }
    g_dlssDepth.reason=1;g_dlssDepth.frame=frame;
    g_dlssDepth.lifecycle=lifecycle;g_dlssDepth.snapshot_timing=lifecycle==0?1:2;
    if(lifecycle>2){g_dlssDepth.reason=10;return;}
    auto* list=static_cast<ID3D12GraphicsCommandList*>(command);auto* source=static_cast<ID3D12Resource*>(resource);
    if(!list || !source){g_dlssDepth.reason=11;return;}
    if(!g_vt || *reinterpret_cast<void***>(list)!=g_vt || list->GetType()!=D3D12_COMMAND_LIST_TYPE_DIRECT){g_dlssDepth.reason=15;return;}
    if(!render_flow::flush_pending_for_list(command)){g_dlssDepth.reason=9;return;}
    const Binding saved=binding(list);
    if(!g_stencilEpoch.load() || !saved.generation){g_dlssDepth.reason=12;return;}
    D3D12_RESOURCE_STATES state{};
    const bool stateKnown=captureTextureState(saved,frame,e250::ModifiedSceneDepthHash,source,state,g_dlssDepth.state_proofs[2]);
    ComPtr<ID3D12Resource> retained=source;const auto desc=source->GetDesc();
    g_dlssDepth.dlss_binding_reason=depthReadConditions(saved,desc,stateKnown,state,g_dlssDepth.read_conditions[1]);
    if(!stateKnown){g_dlssDepth.reason=13;return;}
    if(!depthComputeReadable(state)){g_dlssDepth.reason=19;return;}
    if(g_dlssDepth.dlss_binding_reason){g_dlssDepth.reason=17;return;}
    g_dlssDepth.reason=2;
    if(desc.Width!=g_info.width || desc.Height!=g_info.height)return;
    ComPtr<ID3D12Device> device;if(FAILED(source->GetDevice(IID_PPV_ARGS(&device))))return;
    DepthReadTarget read;
    g_dlssDepth.dlss_setup_step=1;
    if(!prepareDepthRead(device.Get(),source,read))return;
    const auto transport=read.texture->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};UINT rows=0;UINT64 rowBytes=0,bytes=0;
    g_dlssDepth.dlss_setup_step=2;device->GetCopyableFootprints(&transport,0,1,0,&footprint,&rows,&rowBytes,&bytes);
    if(rows!=desc.Height || rowBytes!=desc.Width*4 || footprint.Footprint.Depth!=1)return;
    const uint64_t markerOffset=(bytes+7)&~uint64_t(7),allocation=(markerOffset+16+65535)&~uint64_t(65535);
    g_dlssDepth.dlss_setup_step=3;
    if(!auditBudget(allocation+65536)){g_dlssDepth.reason=3;return;}
    g_dlssDepth.reason=4;
    D3D12_RESOURCE_DESC buffer{};buffer.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;buffer.Width=markerOffset+16;buffer.Height=1;
    buffer.DepthOrArraySize=1;buffer.MipLevels=1;buffer.SampleDesc.Count=1;buffer.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_READBACK;ComPtr<ID3D12Resource> rb,marker;
    g_dlssDepth.dlss_setup_step=4;
    if(FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_COPY_DEST,nullptr,IID_PPV_ARGS(&rb))))return;
    buffer.Width=16;heap.Type=D3D12_HEAP_TYPE_UPLOAD;
    g_dlssDepth.dlss_setup_step=5;
    if(FAILED(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&buffer,D3D12_RESOURCE_STATE_GENERIC_READ,nullptr,IID_PPV_ARGS(&marker))))return;
    void* data=nullptr;D3D12_RANGE noRead{0,0},written{0,16};
    g_dlssDepth.dlss_setup_step=6;
    if(FAILED(marker->Map(0,&noRead,&data)))return;
    const uint64_t proof[2]={frame,0x43564443444c5353ull};std::memcpy(data,proof,16);marker->Unmap(0,&written);
    g_dlssDepth.dlss_setup_step=7;
    if(FAILED(rb->Map(0,&noRead,&data)))return;
    std::memset(static_cast<uint8_t*>(data)+markerOffset,0,16);D3D12_RANGE tail{SIZE_T(markerOffset),SIZE_T(markerOffset+16)};rb->Unmap(0,&tail);
    g_dlssDepthSource=std::move(retained);g_dlssDepthCommand=command;g_dlssDepthReadback=std::move(rb);g_dlssDepthMarker=std::move(marker);g_dlssDepthRead=std::move(read);
    g_dlssDepthFootprint=footprint;g_dlssDepthMarkerOffset=markerOffset;
    g_dlssDepth.status=1;g_dlssDepth.reason=0;g_dlssDepth.width=UINT(desc.Width);g_dlssDepth.height=desc.Height;
    g_dlssDepth.format=desc.Format;g_dlssDepth.readback_bytes=markerOffset+16;g_dlssDepth.source_read_shader=1;
    g_dlssDepth.dlss_setup_step=8;
    recordDepthRead(list,saved,g_dlssDepthRead,UINT(desc.Width),desc.Height);
    // Only our private integer target transitions. No guessed StateBefore on
    // the original depth, even if its prefix later combines multiple read flags.
    D3D12_RESOURCE_BARRIER barrier{};barrier.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition={g_dlssDepthRead.texture.Get(),0,D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE};g_barrier(list,1,&barrier);
    D3D12_TEXTURE_COPY_LOCATION src{},dst{};src.pResource=g_dlssDepthRead.texture.Get();src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.pResource=g_dlssDepthReadback.Get();dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;dst.PlacedFootprint=footprint;
    list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);list->CopyBufferRegion(g_dlssDepthReadback.Get(),markerOffset,g_dlssDepthMarker.Get(),0,16);
    std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);g_barrier(list,1,&barrier);
  }catch(...){ /* Never unwind through the engine; post-recording markers remain mandatory. */ }
}
uint64_t begin_streamline_depth_tag_copy(uint64_t frame,void* command,const void* source,const void* caller,const uint32_t* extent) {
  if (!(g_captureWork.load()&(RG_CAPTURE_DLSS_INPUT|RG_CAPTURE_DEPTH_AUDIT))) return 0;
  std::lock_guard lock(g_mutex);
  if (g_dlssDepth.frame!=frame || g_info.frame!=frame || g_dlssDepth.lifecycle!=0 ||
      g_dlssDepth.status!=0 || (g_dlssDepth.reason!=13 && g_dlssDepth.reason!=19)) return 0;
  g_dlssDepth.tag_copy_initial_reason=g_dlssDepth.reason;
  g_dlssDepth.tag_copy_initial_state_reason=g_dlssDepth.state_proofs[2].reason;
  if (t_streamlineTagCopy.token && g_tagCopyToken==t_streamlineTagCopy.token) {
    g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_AMBIGUOUS;return 0;
  }
  t_streamlineTagCopy={};
  const auto* node=render_flow::current_node();
  auto* list=static_cast<ID3D12GraphicsCommandList*>(command);
  const auto generation=recording_generation(list,false);
  if (!frame || gpu_assets::current_frame()!=frame || !node || !list || !generation || !source ||
      !extent || extent[0] || extent[1] || extent[2]!=g_info.width || extent[3]!=g_info.height ||
      !g_info.graph_validated || g_info.status<1 || g_info.status>3) {
    g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_SCOPE;return 0;
  }
  if (reinterpret_cast<uintptr_t>(caller)!=g_base+e250::StreamlineTagReturn ||
      !exactTagCopyCode(g_base+e250::StreamlineTagReturn-6,e250::StreamlineTagCall)) {
    g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_CALLSITE;return 0;
  }
  void* resolved=nullptr;
  if (!render_flow::resolve_here(e250::ModifiedSceneDepthHash,&resolved) || resolved!=source) {
    g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_RESOURCE;return 0;
  }
  if (++g_tagCopySerial==0) ++g_tagCopySerial;
  const StreamlineTagCopyScope scope{g_tagCopySerial,frame,generation,node,list,source};
  if (!prepareStreamlineTagCopy(scope)) return 0;
  g_tagCopyToken=scope.token;
  t_streamlineTagCopy=scope;
  g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_ARMED;
  return g_tagCopyToken;
}
void end_streamline_depth_tag_copy(uint64_t token) {
  if (!token || t_streamlineTagCopy.token!=token) return;
  const auto scope=std::exchange(t_streamlineTagCopy,{});
  std::lock_guard lock(g_mutex);
  if (g_tagCopyToken!=token || g_dlssDepth.frame!=scope.frame) return;
  g_tagCopyToken=0;g_tagCopyPending={};
  if (g_dlssDepth.tag_copy_status==RG_TAG_DEPTH_COPY_ARMED) g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_NOT_OBSERVED;
}
void invalidate_nested_streamline_tag_copy() {
  if (!t_streamlineTagCopy.token) return;
  std::lock_guard lock(g_mutex);
  if (g_tagCopyToken!=t_streamlineTagCopy.token || g_dlssDepth.frame!=t_streamlineTagCopy.frame) return;
  g_dlssDepth.tag_copy_status=RG_TAG_DEPTH_COPY_AMBIGUOUS;
  if(g_dlssDepth.status==1)g_dlssDepth.status=3;
  g_tagCopyToken=0;g_tagCopyPending={};
}
void accept_streamline_depth_tag(uint64_t frame,void* list,const void* source,bool accepted) {
  std::lock_guard lock(g_mutex);
  if(g_dlssDepth.frame!=frame)return;
  g_dlssDepth.tag_accepted=accepted && g_dlssDepth.status==1 && list==g_dlssDepthCommand && source==g_dlssDepthSource.Get() &&
    (g_dlssDepth.snapshot_timing!=3 || g_dlssDepth.tag_copy_status==RG_TAG_DEPTH_COPY_RECORDED) &&
    g_dlssDepth.state_proofs[2].recording_generation && g_dlssDepth.state_proofs[2].recording_generation==recording_generation(list,false);
}
uint64_t begin_streamline_depth_evaluation(uint64_t frame) {
  if(!(g_captureWork.load()&(RG_CAPTURE_DLSS_INPUT|RG_CAPTURE_DEPTH_AUDIT)))return 0;
  std::lock_guard lock(g_mutex);
  if(frame!=g_info.frame || g_info.status<1 || g_info.status>3)return 0;
  if(++g_depthEvaluationSerial==0)++g_depthEvaluationSerial;
  g_depthEvaluationToken=g_depthEvaluationSerial;
  if(g_depthEvaluationAttempts<2)++g_depthEvaluationAttempts;
  g_dlssDepth.evaluation_linked=0;
  return g_depthEvaluationToken;
}
void finish_streamline_depth_evaluation(uint64_t frame,uint64_t token,void* list,const void* source,bool verified) {
  std::lock_guard lock(g_mutex);
  // Another Evaluate, cancellation or rearm invalidates this completion even
  // when its original call eventually succeeds. Never choose one of duplicates.
  if(!token || token!=g_depthEvaluationToken || frame!=g_info.frame || g_dlssDepth.frame!=frame)return;
  g_dlssDepth.evaluation_linked=verified && g_depthEvaluationAttempts==1 &&
    g_dlssDepth.tag_accepted && list==g_dlssDepthCommand && source==g_dlssDepthSource.Get() &&
    g_dlssDepth.state_proofs[2].recording_generation && g_dlssDepth.state_proofs[2].recording_generation==recording_generation(list,false);
}
static bool taggedDepthMarkerValid(uint64_t frame,const void* data) {
  uint64_t proof[4]{};const bool cloneCopy=g_dlssDepth.snapshot_timing==3;
  std::memcpy(proof,static_cast<const uint8_t*>(data)+g_dlssDepthMarkerOffset,cloneCopy?sizeof(proof):16);
  return proof[0]==frame && proof[1]==tagged_depth_copy::Marker &&
    (!cloneCopy || (proof[2]==g_dlssDepth.state_proofs[2].recording_generation && proof[3]==tagged_depth_copy::CloneMarker));
}
int32_t camera_depth_snapshot(uint64_t frame,const void* expected,const void* native,uint64_t nativeBytes,uint32_t width,uint32_t height,rg_camera_depth* out) {
  if(!out || out->struct_size<offsetof(rg_camera_depth,lifecycle) || !native || !width || !height || width>16384 || height>16384 || nativeBytes!=uint64_t(width)*height*4)return RG_E_ARG;
  const uint32_t capacity=out->struct_size;
  std::lock_guard lock(g_mutex);rg_camera_depth value=g_dlssDepth;value.struct_size=(std::min)(capacity,uint32_t(sizeof(value)));
  const auto finish=[&](int32_t result) {std::memcpy(out,&value,(std::min)(size_t(capacity),sizeof(value)));return result;};
  auto* proofOut=&value;
  proofOut->snapshot_row_pitch=g_dlssDepthFootprint.Footprint.RowPitch;
  proofOut->snapshot_footprint_format=g_dlssDepthFootprint.Footprint.Format;
  proofOut->weapon_shader_observed=g_weaponDepthDraws>0;
  if(frame!=g_dlssDepth.frame || !g_dlssDepthReadback)return finish(RG_E_UNAVAILABLE);
  proofOut->source_matches=expected && expected==g_dlssDepthSource.Get();
  proofOut->producer_target_matches=g_depthProducer.frame==frame && g_depthProducer.target &&
    g_depthProducer.target.Get()==g_dlssDepthSource.Get();
  proofOut->producer_draw_id=g_depthProducer.frame==frame?g_depthProducer.draw:0;
  // The legacy snapshot alone never certifies processing. API 4 validates
  // the full producer/replay/input chain before setting correction_verified.
  proofOut->correction_verified=0;
  if((proofOut->status!=1 && proofOut->status!=3) || width!=proofOut->width || height!=proofOut->height)return finish(0);
  rg_vram_stats stats{sizeof(stats)};
  if(gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&camera_depth_snapshot)) || stats.fence_completed==UINT64_MAX || stats.fence_completed<frame+1)return finish(0);
  void* data=nullptr;D3D12_RANGE read{0,SIZE_T(g_dlssDepth.readback_bytes)},noWrite{0,0};
  if(FAILED(g_dlssDepthReadback->Map(0,&read,&data))) {proofOut->status=1;proofOut->reason=5;return finish(RG_E_UNAVAILABLE);}
  if(taggedDepthMarkerValid(frame,data)) {
    if(proofOut->status==1)proofOut->status=2;
    for(uint32_t y=0;y<height;++y)for(uint32_t x=0;x<width;++x) {
      float a=0,b=0;uint32_t aw=0,bw=0;
      std::memcpy(&aw,static_cast<const uint8_t*>(native)+(uint64_t(y)*width+x)*4,4);
      std::memcpy(&bw,static_cast<const uint8_t*>(data)+g_dlssDepthFootprint.Offset+uint64_t(y)*g_dlssDepthFootprint.Footprint.RowPitch+x*4,4);
      std::memcpy(&a,&aw,4);std::memcpy(&b,&bw,4);++proofOut->compared_pixels;
      if(!std::isfinite(a)||!std::isfinite(b)||a<0||a>1||b<0||b>1)++proofOut->invalid_pixels;
      if(aw!=bw) {++proofOut->different_pixels;if(a<0.9f)++proofOut->nonweapon_different_pixels;}
    }
  } else {proofOut->status=1;proofOut->reason=6;}
  g_dlssDepthReadback->Unmap(0,&noWrite);return finish(0);
}

// The producer certificate never asserts that a later snapshot is immutable.
// Keep the legacy certificate strict; the new one names its earlier domain.
void verifyDepthDomains(rg_camera_depth& out) {
  out.geometry_snapshot_relation=out.producer_input_snapshot_verified?
    (!out.producer_input_resource_matches?3:out.producer_input_differences?2:1):0;
  out.producer_chain_verified=out.producer_status==2 && out.producer_draw_count==1 && out.producer_width && out.producer_height &&
    out.producer_compared_pixels==uint64_t(out.producer_width)*out.producer_height &&
    out.producer_input_resource_matches && out.producer_input_snapshot_verified && out.producer_tag_comparison_performed &&
    out.producer_replay_verified && out.state_proofs_verified && out.producer_output_matches_tag && out.tag_accepted && out.evaluation_linked &&
    out.constants_verified && out.producer_camera_constants_match && out.producer_pixel_mapping_verified && !out.producer_invalid_pixels && !out.audit_readback_failed;
  out.producer_chain_reason=out.producer_chain_verified?0:
    !out.producer_input_snapshot_verified?(out.producer_reason?out.producer_reason:RG_DEPTH_AUDIT_NO_PRODUCER):
    !out.producer_input_resource_matches?RG_DEPTH_AUDIT_INPUT_RESOURCE_MISMATCH:
    !out.state_proofs_verified?RG_DEPTH_AUDIT_NATIVE_STATE_UNVERIFIED:
    !out.producer_replay_verified?RG_DEPTH_AUDIT_REPLAY_OUTPUT_MISMATCH:
    !out.producer_tag_comparison_performed?RG_DEPTH_AUDIT_TAG_SNAPSHOT_UNAVAILABLE:
    !out.producer_output_matches_tag?RG_DEPTH_AUDIT_PRODUCER_TAG_MISMATCH:
    out.producer_invalid_pixels?RG_DEPTH_AUDIT_PRODUCER_INVALID_DEPTH:
    !out.producer_camera_constants_match?RG_DEPTH_AUDIT_CAMERA_CONSTANTS_MISMATCH:
    !out.producer_pixel_mapping_verified?RG_DEPTH_AUDIT_PIXEL_MAPPING_UNVERIFIED:RG_DEPTH_AUDIT_TAG_EVALUATION_UNVERIFIED;
  out.correction_verified=out.producer_chain_verified && out.producer_input_matches_geometry && !out.invalid_pixels;
}

// Marker checks remain mandatory even when another audit leg is unavailable.
// Mapping a recorded copy unsuccessfully is a technical capture failure.
static int32_t camera_depth_audit_impl(uint64_t frame,const void* geometrySource,const void* modifiedSource,const void* native,uint64_t bytes,uint32_t width,uint32_t height,rg_camera_depth* out) {
  if(!out || out->struct_size<sizeof(*out) || !native || !width || !height || width>16384 || height>16384 || bytes!=uint64_t(width)*height*4)return RG_E_ARG;
  const auto read=camera_depth_snapshot(frame,modifiedSource,native,bytes,width,height,out);
  if(!native || bytes!=uint64_t(width)*height*4)return RG_E_ARG;
  std::lock_guard lock(g_mutex);const auto& p=g_depthProducer;
  out->producer_status=p.status;out->producer_reason=p.reason;out->producer_chain_reason=p.reason?p.reason:RG_DEPTH_AUDIT_NO_PRODUCER;
  out->read_conditions[0]=p.readConditions;out->producer_binding_reason=p.bindingReason;out->producer_setup_step=p.setupStep;
  out->producer_draw_count=uint32_t(g_depthDrawSequence);out->producer_draw_id=p.draw;
  out->producer_recording_generation=p.generation;out->producer_width=p.width;out->producer_height=p.height;
  out->correction_verified=0;
  out->state_proofs[0]=p.states[0];out->state_proofs[1]=p.states[1];
  out->state_proofs[2]=g_dlssDepth.state_proofs[2];
  out->state_proofs_verified=1;
  for(auto& state:out->state_proofs){
    if(state.proof_id)render_flow::native_state_snapshot(state.proof_id,&state);
    if(state.status!=2 || !state.submission_verified)out->state_proofs_verified=0;
  }
  out->state_proof_overflow=render_flow::native_state_overflow();out->source_read_shader=p.sourceReadRecorded || g_dlssDepth.source_read_shader;
  if(out->state_proof_overflow){out->audit_readback_failed=1;out->producer_reason=RG_DEPTH_AUDIT_NATIVE_PROOF_OVERFLOW;return RG_E_UNAVAILABLE;}
  if(const auto failure=g_bindingFailure.load()){out->audit_readback_failed=1;out->producer_reason=failure;return RG_E_UNAVAILABLE;}
  if(p.frame!=frame){out->producer_status=0;out->producer_reason=RG_DEPTH_AUDIT_NO_PRODUCER;return read;}
  if(!p.sourceReadRecorded || !p.inputCopy.rb || !p.targetCopy.rb || !p.replayCopy.rb || !p.constantsRb)return read;
  rg_vram_stats stats{sizeof(stats)};
  if(gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&camera_depth_audit_snapshot)) || stats.fence_completed==UINT64_MAX || stats.fence_completed<frame+1)return read;
  std::array<void*,4> mapped{};const AuditImage* images[3]={&p.inputCopy,&p.targetCopy,&p.replayCopy};
  bool valid=true;unsigned mappedImages=0;D3D12_RANGE none{0,0};
  for(unsigned i=0;i<3;++i){D3D12_RANGE range{0,SIZE_T(images[i]->bytes)};
    if(FAILED(images[i]->rb->Map(0,&range,&mapped[i]))){valid=false;out->producer_reason=RG_DEPTH_AUDIT_INPUT_MAP_FAILED+i;break;}
    ++mappedImages;uint64_t marker[4]{};std::memcpy(marker,static_cast<uint8_t*>(mapped[i])+images[i]->markerOffset,32);
    if(marker[0]!=frame || marker[1]!=p.draw || marker[2]!=i+1 || marker[3]!=0x4356444344505448ull){valid=false;out->producer_reason=RG_DEPTH_AUDIT_INPUT_MARKER_FAILED+i;}
  }
  D3D12_RANGE constantsRange{0,4032};
  if(FAILED(p.constantsRb->Map(0,&constantsRange,&mapped[3]))){valid=false;out->producer_reason=RG_DEPTH_AUDIT_CONSTANTS_MAP_FAILED;}
  else {
    uint64_t marker[2]{};std::memcpy(marker,mapped[3],16);
    if(marker[0]!=frame || marker[1]!=p.draw){valid=false;out->producer_reason=RG_DEPTH_AUDIT_CONSTANTS_MARKER_FAILED;}
    else {out->constants_verified=1;uint64_t hash=14695981039346656037ull;
      for(unsigned i=16;i<4032;++i){hash^=static_cast<const uint8_t*>(mapped[3])[i];hash*=1099511628211ull;}out->constants_hash=hash;
      // Frozen GPU b12 must be the shared camera block exported for this frame.
      // b6 must address each native pixel itself; a replay alone would also
      // reproduce an unintended crop/scale or a different view's camera.
      for(unsigned word=0;word<628;++word) {
        uint32_t actual=0,expected=0;std::memcpy(&actual,static_cast<const uint8_t*>(mapped[3])+16+94*16+word*4,4);
        std::memcpy(&expected,g_camera.cb12+word,4);
        if(actual!=expected) {
          ++out->shared_camera_different_words;
          // Exact components consumed by the audited PS, not exposure or
          // padding elsewhere in the shared block: rows 21..24.xyz, 27.zw.
          if((word>=84 && word<100 && word%4<3) || word==110 || word==111)++out->shared_camera_used_word_mismatches;
        }
      }
      out->producer_camera_constants_match=g_camera.frame==frame && g_camera.status && !out->shared_camera_used_word_mismatches;
      float pixel[8]{};std::memcpy(pixel,static_cast<const uint8_t*>(mapped[3])+16+87*16,sizeof(pixel));
      out->producer_pixel_mapping_verified=std::all_of(std::begin(pixel),std::end(pixel),[](float x){return std::isfinite(x);}) &&
        pixel[0]==1 && pixel[1]==1 && pixel[2]==0 && pixel[3]==0 && pixel[4]<=0.5f && pixel[5]<=0.5f &&
        pixel[6]>=float(width-1) && pixel[7]>=float(height-1) && pixel[4]<=pixel[6] && pixel[5]<=pixel[7];
    }
  }
  if(!valid){out->audit_readback_failed=1;}
  else if(p.width!=width || p.height!=height){out->producer_reason=RG_DEPTH_AUDIT_SAVED_EXTENT_MISMATCH;out->producer_status=2;}
  else {
    void* tagged=nullptr;D3D12_RANGE taggedRange{0,SIZE_T(g_dlssDepth.readback_bytes)};
    if(out->status==2 && g_dlssDepthReadback && FAILED(g_dlssDepthReadback->Map(0,&taggedRange,&tagged))) {
      out->audit_readback_failed=1;out->producer_reason=RG_DEPTH_AUDIT_TAG_MAP_FAILED;
    }
    if(!out->audit_readback_failed) {
      out->producer_status=p.status==3?3:2;
      for(uint32_t y=0;y<height;++y)for(uint32_t x=0;x<width;++x) {
        uint32_t input=0,actual=0,replayed=0,saved=0,tag=0;
        const auto word=[&](unsigned index){uint32_t value=0;std::memcpy(&value,static_cast<const uint8_t*>(mapped[index])+images[index]->footprint.Offset+uint64_t(y)*images[index]->footprint.Footprint.RowPitch+x*4,4);return value;};
        input=word(0);actual=word(1);replayed=word(2);std::memcpy(&saved,static_cast<const uint8_t*>(native)+(uint64_t(y)*width+x)*4,4);
        if(input!=saved)++out->producer_input_differences;
        if(actual!=replayed)++out->replay_differences;
        if(tagged){std::memcpy(&tag,static_cast<const uint8_t*>(tagged)+g_dlssDepthFootprint.Offset+uint64_t(y)*g_dlssDepthFootprint.Footprint.RowPitch+x*4,4);if(actual!=tag)++out->producer_tag_differences;}
        bool invalid=false;for(auto value:{input,actual,replayed}){float z=0;std::memcpy(&z,&value,4);invalid|=!std::isfinite(z) || z<0 || z>1;}
        if(tagged){float z=0;std::memcpy(&z,&tag,4);invalid|=!std::isfinite(z) || z<0 || z>1;}
        if(invalid)++out->producer_invalid_pixels;
        float z=0;std::memcpy(&z,&input,4);if(std::isfinite(z) && z>=0.9f && z<=1)++out->weapon_input_pixels;
        ++out->producer_compared_pixels;
      }
      // The completed private copies remain useful diagnostics. A heap first
      // discovered after the draw can invalidate the historical t0 attribution.
      std::lock_guard descriptors(g_nativeDescriptorMutex);
      const bool inputProvenanceStable=p.srvEpoch==renderer_id_probe::srv_provenance_epoch();
      if(!inputProvenanceStable && !out->producer_reason)out->producer_reason=RG_DEPTH_AUDIT_T0_DESCRIPTOR_UNKNOWN;
      out->producer_input_resource_matches=inputProvenanceStable && geometrySource && geometrySource==p.input.Get();
      out->producer_input_snapshot_verified=inputProvenanceStable && p.status==1 && !out->audit_readback_failed && out->producer_compared_pixels==uint64_t(width)*height;
      out->producer_input_matches_geometry=out->producer_input_resource_matches && !out->producer_input_differences;
      out->producer_replay_verified=!out->replay_differences && p.status==1;
      out->producer_tag_comparison_performed=tagged!=nullptr;
      out->producer_output_matches_tag=tagged && out->source_matches && p.target.Get()==g_dlssDepthSource.Get() && !out->producer_tag_differences;
      verifyDepthDomains(*out);
      if(!out->correction_verified && !out->producer_reason)out->producer_reason=
        !out->state_proofs_verified?RG_DEPTH_AUDIT_NATIVE_STATE_UNVERIFIED:
        !out->producer_input_matches_geometry?RG_DEPTH_AUDIT_GEOMETRY_INPUT_MISMATCH:!out->producer_replay_verified?RG_DEPTH_AUDIT_REPLAY_OUTPUT_MISMATCH:
        !out->producer_tag_comparison_performed?RG_DEPTH_AUDIT_TAG_SNAPSHOT_UNAVAILABLE:
        !out->producer_output_matches_tag?RG_DEPTH_AUDIT_PRODUCER_TAG_MISMATCH:
        !out->producer_camera_constants_match?RG_DEPTH_AUDIT_CAMERA_CONSTANTS_MISMATCH:
        !out->producer_pixel_mapping_verified?RG_DEPTH_AUDIT_PIXEL_MAPPING_UNVERIFIED:RG_DEPTH_AUDIT_TAG_EVALUATION_UNVERIFIED;
    }
    if(tagged)g_dlssDepthReadback->Unmap(0,&none);
  }
  for(unsigned i=0;i<mappedImages;++i)images[i]->rb->Unmap(0,&none);
  if(mapped[3])p.constantsRb->Unmap(0,&none);
  return out->audit_readback_failed?RG_E_UNAVAILABLE:0;
}
int32_t camera_depth_audit_snapshot(uint64_t frame,const void* geometry,const void* modified,const void* native,uint64_t bytes,uint32_t width,uint32_t height,rg_camera_depth* out) {
  if(!out || out->struct_size<offsetof(rg_camera_depth,state_proofs))return RG_E_ARG;
  const auto capacity=out->struct_size;rg_camera_depth value{sizeof(value)};
  const auto result=camera_depth_audit_impl(frame,geometry,modified,native,bytes,width,height,&value);
  // All early exits (overflow, Map/marker/extent failures) share this suffix
  // finalization; the new certificate must retain the actual terminal reason.
  if(!value.producer_chain_verified && (!value.producer_input_snapshot_verified || value.audit_readback_failed))
    value.producer_chain_reason=value.producer_reason?value.producer_reason:RG_DEPTH_AUDIT_NO_PRODUCER;
  value.struct_size=(std::min)(capacity,uint32_t(sizeof(value)));
  std::memcpy(out,&value,(std::min)(size_t(capacity),sizeof(value)));return result;
}
bool wants_depth_journal(uint64_t frame) { return frame && g_traceFrame.load()==frame; }
void depth_trace_native_point(uint64_t frame,void* list,void* source) {
  if(wants_depth_journal(frame) && list && source)
    traceDepthCommand(static_cast<ID3D12GraphicsCommandList*>(list),static_cast<ID3D12Resource*>(source),101);
}
int32_t hair_source(uint64_t frame, rg_renderer_hair_source* info, void* pixels, uint64_t bytes) {
  if (!frame || !info || info->struct_size < sizeof(*info) || (!pixels && bytes)) return RG_E_ARG;
  std::lock_guard lock(g_mutex);
  const auto& capture = g_hairSource;
  if (capture.info.frame != frame) return RG_E_UNAVAILABLE;
  *info = capture.info;
  if (capture.source && capture.nativeScene)
    info->native_scene_resource_match = capture.source.Get() == capture.nativeScene.Get() ? 1u : 2u;
  if (!capture.recorded || info->reason != RG_HAIR_OK) return 0;
  if (pixels && bytes != uint64_t(info->width) * info->height * 4) return RG_E_ARG;
  rg_vram_stats stats{sizeof(stats)};
  if (gpu_assets::vram_stats(&stats, reinterpret_cast<const void*>(&hair_source)) ||
      stats.fence_completed == UINT64_MAX || stats.fence_completed <= frame) {
    info->reason = RG_HAIR_FENCE_UNVERIFIED;
    return 0;
  }
  auto state = capture.state;
  if (state.proof_id) render_flow::native_state_snapshot(state.proof_id, &state);
  info->state_proof_reason = state.reason;
  if (state.status != 2 || !state.submission_verified) {
    info->reason = RG_HAIR_SUBMISSION_UNVERIFIED;
    return 0;
  }
  const auto& image = capture.image;
  D3D12_RANGE read{pixels ? 0 : SIZE_T(image.markerOffset), SIZE_T(image.bytes)}, noWrite{0, 0};
  void* data = nullptr;
  if (FAILED(image.rb->Map(0, &read, &data))) {
    info->reason = RG_HAIR_CPU_READ_FAILED;
    return 0;
  }
  uint64_t evidence[4]{};
  const auto* base = static_cast<const uint8_t*>(data);
  std::memcpy(evidence, base + image.markerOffset, sizeof(evidence));
  info->verified = evidence[0] == frame && evidence[1] == info->draw_id && evidence[2] == HairSourceMarker;
  if (!info->verified) info->reason = RG_HAIR_MARKER_UNVERIFIED;
  else {
    std::lock_guard descriptors(g_nativeDescriptorMutex);
    if (capture.srvEpoch!=renderer_id_probe::srv_provenance_epoch()) {
      info->verified=0;info->native_scene_resource_match=0;info->reason=RG_HAIR_T0_VIEW_UNKNOWN;
    }
  }
  if (info->verified && pixels) {
    const auto rowBytes = size_t(info->width) * 4;
    for (uint32_t y = 0; y < info->height; ++y)
      std::memcpy(static_cast<uint8_t*>(pixels) + y * rowBytes,
                  base + image.footprint.Offset + uint64_t(y) * image.footprint.Footprint.RowPitch, rowBytes);
  }
  image.rb->Unmap(0, &noWrite);
  return 0;
}

int32_t camera_depth_input_info(uint64_t frame,rg_depth_trace_info* info) {
  if(!info || info->struct_size!=sizeof(*info))return RG_E_ARG;
  std::lock_guard lock(g_mutex);
  *info={sizeof(*info)};
  if(g_depthProducer.frame!=frame || !g_depthProducer.sourceReadRecorded)return RG_E_UNAVAILABLE;
  info->frame=frame;info->available=1;info->constants_words=1004;
  info->input_format=g_depthProducer.input->GetDesc().Format;
  info->input_footprint_format=g_depthProducer.inputCopy.footprint.Footprint.Format;
  info->input_row_pitch=g_depthProducer.inputCopy.footprint.Footprint.RowPitch;
  return 0;
}
int32_t camera_depth_tag_info(uint64_t frame,rg_camera_depth* info) {
  if(!info || info->struct_size<offsetof(rg_camera_depth,tag_copy_status))return RG_E_ARG;
  const auto capacity=info->struct_size;
  std::lock_guard lock(g_mutex);
  rg_camera_depth value{sizeof(value)};
  const auto finish=[&](int32_t result) {value.struct_size=(std::min)(capacity,uint32_t(sizeof(value)));
    std::memcpy(info,&value,(std::min)(size_t(capacity),sizeof(value)));return result;};
  if(g_dlssDepth.frame!=frame)return finish(RG_E_UNAVAILABLE);
  value=g_dlssDepth;
  value.snapshot_row_pitch=g_dlssDepthFootprint.Footprint.RowPitch;
  value.snapshot_footprint_format=g_dlssDepthFootprint.Footprint.Format;
  auto& proof=value.state_proofs[2];
  if(proof.proof_id)render_flow::native_state_snapshot(proof.proof_id,&proof);
  if(value.status==1 && value.tag_accepted && value.evaluation_linked &&
     proof.status==2 && proof.submission_verified)value.status=2; // Caller still verifies the copy's marker.
  else if(value.status==1)value.status=3;
  return finish(0);
}
void depth_trace_graph(uint64_t frame,uint64_t signature,std::span<const DepthTraceGraphNode> nodes) {
  std::lock_guard lock(g_traceMutex);if(g_traceFrame!=frame || !g_traceNodes)return;
  if(nodes.size()>DepthGraphCapacity){g_traceOverflow=true;return;}
  g_traceNodeCount=nodes.size();g_traceSignature=signature;
  std::copy(nodes.begin(),nodes.end(),g_traceNodes.get());
}
int32_t camera_depth_input_pixels(uint64_t frame,void* output,uint64_t bytes,uint32_t* constants,uint32_t words) {
  if(!output || !constants || words!=1004)return RG_E_ARG;
  std::lock_guard lock(g_mutex);const auto& p=g_depthProducer;
  if(p.frame!=frame || !p.sourceReadRecorded || !p.inputCopy.rb || !p.constantsRb || bytes!=uint64_t(p.width)*p.height*4)return RG_E_UNAVAILABLE;
  rg_vram_stats stats{sizeof(stats)};if(gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&camera_depth_input_pixels)) || stats.fence_completed==UINT64_MAX || stats.fence_completed<frame+1)return RG_E_UNAVAILABLE;
  void* data=nullptr;D3D12_RANGE range{0,SIZE_T(p.inputCopy.bytes)},none{0,0};
  if(FAILED(p.inputCopy.rb->Map(0,&range,&data)))return RG_E_UNAVAILABLE;
  uint64_t marker[4]{};std::memcpy(marker,static_cast<uint8_t*>(data)+p.inputCopy.markerOffset,32);
  bool valid=marker[0]==frame && marker[1]==p.draw && marker[2]==1 && marker[3]==0x4356444344505448ull;
  if(valid)for(uint32_t y=0;y<p.height;++y)std::memcpy(static_cast<uint8_t*>(output)+uint64_t(y)*p.width*4,static_cast<uint8_t*>(data)+p.inputCopy.footprint.Offset+uint64_t(y)*p.inputCopy.footprint.Footprint.RowPitch,p.width*4);
  p.inputCopy.rb->Unmap(0,&none);if(!valid)return RG_E_UNAVAILABLE;
  range={0,4032};if(FAILED(p.constantsRb->Map(0,&range,&data)))return RG_E_UNAVAILABLE;
  std::memcpy(marker,data,16);valid=marker[0]==frame && marker[1]==p.draw;
  if(valid)std::memcpy(constants,static_cast<uint8_t*>(data)+16,4016);
  p.constantsRb->Unmap(0,&none);return valid?0:RG_E_UNAVAILABLE;
}
int32_t camera_depth_trace(uint64_t frame,rg_depth_trace_info* info,rg_depth_write_event* events,uint32_t capacity,rg_depth_trace_node* nodes,uint32_t nodeCapacity) {
  if(!info || info->struct_size!=sizeof(*info))return RG_E_ARG;
  rg_vram_stats stats{sizeof(stats)};
  if(gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&camera_depth_trace)) || stats.fence_completed==UINT64_MAX || stats.fence_completed<frame+1)return RG_E_UNAVAILABLE;
  std::lock_guard mask(g_mutex);std::lock_guard lock(g_traceMutex);
  if(g_traceFrame!=frame)return RG_E_UNAVAILABLE;
  if(g_traceOverflow)return RG_E_FULL;
  *info={sizeof(*info)};info->frame=frame;info->graph_signature=g_traceSignature;info->node_count=uint32_t(g_traceNodeCount);info->coverage_unknown=!g_extendedList || !g_traceSignature;
  auto* source=g_depthProducer.frame==frame?g_depthProducer.input.Get():nullptr;
  const bool sourceProvenanceStable=source && g_depthProducer.srvEpoch==renderer_id_probe::srv_provenance_epoch();
  info->available=sourceProvenanceStable;info->coverage_unknown|=source && !sourceProvenanceStable;
  info->constants_words=g_depthProducer.sourceReadRecorded?1004:0;
  info->source_allows_uav=sourceProvenanceStable && (source->GetDesc().Flags&D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  if(sourceProvenanceStable)info->input_format=uint32_t(source->GetDesc().Format);
  if(g_depthProducer.sourceReadRecorded){info->input_footprint_format=uint32_t(g_depthProducer.inputCopy.footprint.Footprint.Format);info->input_row_pitch=g_depthProducer.inputCopy.footprint.Footprint.RowPitch;}
  uint32_t required=0;for(size_t i=0;i<g_traceCount;++i)if(!g_traceEntries[i].resource || g_traceEntries[i].resource==source)++required;
  info->event_count=required;
  // A sizing query does not consume or mutate the journal.
  if(!events && !nodes && !capacity && !nodeCapacity)return 0;
  if(capacity<required || nodeCapacity<g_traceNodeCount || (required && !events) || (g_traceNodeCount && !nodes))return RG_E_ARG;
  for(size_t i=0;i<g_traceNodeCount;++i)nodes[i]=g_traceNodes[i].data;
  uint32_t out=0;
  for(size_t i=0;i<g_traceCount;++i) {
    const auto& e=g_traceEntries[i];if(e.resource && e.resource!=source)continue;
    auto d=e.data;d.target_matches=sourceProvenanceStable && e.resource && e.resource==source;
    for(size_t j=0;j<g_traceNodeCount;++j)if(g_traceNodes[j].object==e.node && g_traceNodes[j].data.unique){const auto& n=g_traceNodes[j].data;d.graph_node=n.graph_node;d.submission_rank=n.submission_rank;d.member_order=n.member_order;break;}
    if(!e.resource || d.submission_rank==UINT32_MAX || ((d.kind==1 || d.kind==2) && !d.depth_write) || d.kind==8 || d.kind==9 || d.kind==10 || d.kind==12 || d.kind==13)info->coverage_unknown=1;
    if(d.kind==100)info->producer_record=d.record_id;
    if(d.kind==101)info->snapshot_record=d.record_id;
    events[out++]=d;
  }
  // Compare graph rank/member order; use command recording order only on the
  // very same list generation and graph node. Otherwise leave relation unknown.
  const rg_depth_write_event *start=nullptr,*end=nullptr;
  for(uint32_t i=0;i<out;++i){if(events[i].kind==100)start=events+i;if(events[i].kind==101)end=events+i;}
  auto before=[](const rg_depth_write_event& a,const rg_depth_write_event& b){
    if(a.submission_rank==UINT32_MAX || b.submission_rank==UINT32_MAX)return -1;
    if(a.submission_rank!=b.submission_rank)return int(a.submission_rank<b.submission_rank);
    // Member execution order alone does not prove ordering of worker lists.
    if(!a.list_id || a.list_id!=b.list_id)return -1;return int(a.record_id<b.record_id);
  };
  for(uint32_t i=0;i<out;++i){int a=start?before(*start,events[i]):-1,b=end?before(events[i],*end):-1;events[i].between_snapshots=a<0 || b<0?0:(a && b?2:1);}
  if(!start || !end || info->source_allows_uav)info->coverage_unknown=1;
  return 0;
}

int32_t camera_depth_pixels(uint64_t frame,void* output,uint64_t bytes) {
  if(!output)return RG_E_ARG;
  std::lock_guard lock(g_mutex);
  if(frame!=g_dlssDepth.frame || !g_dlssDepthReadback || bytes!=uint64_t(g_dlssDepth.width)*g_dlssDepth.height*4)return RG_E_UNAVAILABLE;
  rg_vram_stats stats{sizeof(stats)};
  if(gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&camera_depth_pixels)) || stats.fence_completed==UINT64_MAX || stats.fence_completed<frame+1)return RG_E_UNAVAILABLE;
  void* data=nullptr;D3D12_RANGE range{0,SIZE_T(g_dlssDepth.readback_bytes)},none{0,0};
  if(FAILED(g_dlssDepthReadback->Map(0,&range,&data)))return RG_E_UNAVAILABLE;
  const bool valid=taggedDepthMarkerValid(frame,data);
  if(valid)for(uint32_t y=0;y<g_dlssDepth.height;++y)std::memcpy(static_cast<uint8_t*>(output)+uint64_t(y)*g_dlssDepth.width*4,
    static_cast<uint8_t*>(data)+g_dlssDepthFootprint.Offset+uint64_t(y)*g_dlssDepthFootprint.Footprint.RowPitch,g_dlssDepth.width*4);
  g_dlssDepthReadback->Unmap(0,&none);return valid?0:RG_E_UNAVAILABLE;
}

static void publishMaterialProbe(const material_probe::Summary& evidence,const rg_coverage_draw_row_v2& row,rg_coverage_material_probe_summary& out) {
  out={};out.frame=evidence.frame;out.draw_id=row.legacy.draw_id;out.probe_token=evidence.draw_id;out.recording_generation=evidence.recording_generation;
  out.npc_label=row.legacy.npc_label;out.pass=row.legacy.pass;out.member_order=row.member_order;out.status=uint32_t(evidence.status);
  out.left=evidence.left;out.top=evidence.top;out.width=evidence.width;out.height=evidence.height;
  out.target_mask=evidence.target_mask;out.changed_union_pixels=evidence.changed_union_pixels;
  out.depth_before=uint32_t(evidence.depth_before);out.depth_after=uint32_t(evidence.depth_after);
  out.depth_before_state=evidence.depth_before_state;out.depth_after_state=evidence.depth_after_state;
  for (uint32_t i=0;i<8;++i) {
    const auto& t=evidence.targets[i];out.targets[i]={t.resource_id,t.revision,t.format,t.bytes_per_pixel,t.compared_pixels,
        t.bitwise_changed_pixels,t.finite_half_rgb_pixels,t.finite_half_rgb_changed_pixels,t.nonfinite_half_rgb_pixels};
  }
  std::copy(evidence.changed_union_rows.begin(),evidence.changed_union_rows.end(),out.changed_union_rows);
  std::copy(evidence.target0_finite_rgb_delta_rows.begin(),evidence.target0_finite_rgb_delta_rows.end(),out.target0_finite_rgb_delta_rows);
  out.depth_roi_status=uint32_t(evidence.depth_roi_status);out.depth_roi_resource_id=evidence.depth_roi_resource_id;
  out.depth_roi_revision=evidence.depth_roi_revision;out.depth_roi_compared_pixels=evidence.depth_roi_compared_pixels;
  out.depth_roi_changed_pixels=evidence.depth_roi_changed_pixels;
  std::copy(evidence.depth_pre_bits.begin(),evidence.depth_pre_bits.end(),out.depth_pre_bits);
  std::copy(evidence.depth_post_bits.begin(),evidence.depth_post_bits.end(),out.depth_post_bits);
  std::copy(evidence.depth_roi_changed_rows.begin(),evidence.depth_roi_changed_rows.end(),out.depth_roi_changed_rows);
}
static_assert(material_probe::Capacity==RG_COVERAGE_MATERIAL_PROBE_CAPACITY && material_probe::Extent==RG_COVERAGE_MATERIAL_PROBE_EXTENT);
static_assert(uint32_t(material_probe::Status::FencePending)==RG_COVERAGE_PROBE_FENCE_PENDING);
static_assert(uint32_t(material_probe::DepthRoiStatus::FencePending)==RG_COVERAGE_DEPTH_ROI_FENCE_PENDING);
rg_dither_upload_row ditherUploadSnapshot(const DitherSlot& slot,bool provenanceValid) {
  auto upload=slot.upload;
  if(upload.status!=RG_DITHER_UPLOAD_VERIFIED)return upload;
  const auto revoke=[&] {
    upload.status=RG_DITHER_UPLOAD_REVOKED;upload.reason=RG_DITHER_UPLOAD_SOURCE_CHANGED;upload.payload_bytes=0;
  };
  if(!provenanceValid || !slot.noiseSource || !slot.noiseDevice || !slot.noiseHeap ||
      !render_flow::native_noise_bypass_current(slot.noiseSource.Get(),slot.nativeNoiseHolder)){revoke();return upload;}
  const auto view=renderer_id_probe::noise_view(slot.noiseDevice.Get(),slot.originalNoise,nullptr,slot.noiseHeap.Get());
  if(!view.live() || !view.copyObserved || !view.shaderVisible || view.resource!=slot.noiseSource.Get() ||
     view.resourceId!=upload.resource_id || view.revision!=slot.noiseRevision || view.sourceRevision!=slot.noiseSourceRevision ||
     view.desc.Shader4ComponentMapping!=upload.component_mapping){revoke();return upload;}
  noise_upload::current(slot.noiseSource.Get(),upload);
  return upload;
}
rg_dither_state_row ditherStateSnapshot(const DitherSlot& slot,bool fenceCompleted,bool provenanceValid) {
  auto state=slot.state;
  if(state.status==RG_DITHER_STATE_DEFERRED_PENDING) {
    render_flow::native_state_snapshot(state.native_proof.proof_id,&state.native_proof);
    const bool verified=state.native_proof.status==2 && state.native_proof.submission_verified;
    if(verified && fenceCompleted)state.status=RG_DITHER_STATE_DEFERRED_VERIFIED;
    else if(state.native_proof.status==3 || fenceCompleted) {
      state.status=RG_DITHER_STATE_DEFERRED_REJECTED;
      if(state.native_proof.status==1) {
        // The capture fence completed without a complete native submission
        // path. Preserve the observed first/local/edge values for diagnosis.
        state.native_proof.status=3;state.native_proof.reason=50;state.native_proof.submission_verified=0;
      }
    }
  }
  if(state.status==RG_DITHER_STATE_UPLOAD_VERIFIED && ditherUploadSnapshot(slot,provenanceValid).status!=RG_DITHER_UPLOAD_VERIFIED)
    state.status=RG_DITHER_STATE_UPLOAD_REJECTED;
  if(state.resource_id && !provenanceValid)state.status=RG_DITHER_STATE_PROVENANCE_REVOKED;
  return state;
}
static int32_t coverageDiagnostics(uint64_t frame,rg_coverage_diagnostic_info* info,rg_coverage_draw_row* legacyRows,
                             rg_coverage_draw_row_v2* rows,bool extended,uint32_t rowCapacity,rg_dither_evidence* dither,uint32_t ditherCapacity,
                             rg_coverage_material_probe_summary* materialProbes,uint32_t materialProbeCapacity) {
  if (!info || info->struct_size!=sizeof(*info) || (!(rows||legacyRows)&&rowCapacity) || (!dither&&ditherCapacity) ||
      (!materialProbes&&materialProbeCapacity)) return RG_E_ARG;
  std::lock_guard lock(g_mutex);
  if (g_coverageInfo.frame!=frame || !g_info.graph_validated) return RG_E_UNAVAILABLE;
  *info=g_coverageInfo;
  info->version=extended?RG_COVERAGE_DIAGNOSTIC_V2_VERSION:RG_COVERAGE_DIAGNOSTIC_VERSION;
  std::array<uint32_t,RG_DITHER_EVIDENCE_CAPACITY> ditherIndices{};
  ditherIndices.fill(UINT32_MAX);
  if (!extended) {
    info->reserved=0;info->unlisted_ranges=g_legacyCoverageUnlisted;info->dither_overflow=g_legacyDitherOverflow;
    for (const auto& source:g_coverageRows) if(source.legacy.pass<=RG_COVERAGE_DISTORTION && source.legacy.dither_evidence_index<g_coverageInfo.dither_count)
      ditherIndices[source.legacy.dither_evidence_index]=0;
    info->dither_count=0;
    for(uint32_t i=0;i<g_coverageInfo.dither_count;++i) if(ditherIndices[i]!=UINT32_MAX)ditherIndices[i]=info->dither_count++;
  } else for(uint32_t i=0;i<g_coverageInfo.dither_count;++i)ditherIndices[i]=i;
  info->row_count=extended?uint32_t(g_coverageRows.size()):uint32_t(std::count_if(g_coverageRows.begin(),g_coverageRows.end(),[](const auto& row){return row.legacy.pass<=RG_COVERAGE_DISTORTION;}));
  if (((rows||legacyRows)&&rowCapacity<info->row_count) || (dither&&ditherCapacity<info->dither_count) ||
      (materialProbes&&materialProbeCapacity<RG_COVERAGE_MATERIAL_PROBE_CAPACITY)) return RG_E_FULL;
  rg_vram_stats stats{sizeof(stats)};
  const bool completed=gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&coverageDiagnostics))==0 &&
      stats.fence_completed!=UINT64_MAX && stats.fence_completed>=frame+1;
  std::array<material_probe::Summary,RG_COVERAGE_MATERIAL_PROBE_CAPACITY> materialEvidence{};
  uint32_t materialCount=0;
  if (extended && (rows||materialProbes)) materialCount=material_probe::snapshot(frame,completed?stats.fence_completed:0,materialEvidence);
  if (materialProbes) std::fill_n(materialProbes,RG_COVERAGE_MATERIAL_PROBE_CAPACITY,rg_coverage_material_probe_summary{});
  uint32_t rowIndex=0;
  if (rows || legacyRows || materialProbes) for (const auto& source:g_coverageRows) {
    if (!extended && source.legacy.pass>RG_COVERAGE_DISTORTION) continue;
    rg_coverage_draw_row* out=nullptr;
    if (rows) {rows[rowIndex]=source;out=&rows[rowIndex].legacy;}
    else if (legacyRows) {legacyRows[rowIndex]=source.legacy;out=&legacyRows[rowIndex];}
    if (source.material_probe_token && extended) {
      bool joined=false;
      for (uint32_t i=0;i<materialCount;++i) {
        const auto& evidence=materialEvidence[i];
        if (evidence.draw_id!=source.material_probe_token || evidence.frame!=frame || evidence.recording_generation!=source.legacy.recording_generation) continue;
        if (rows) rows[rowIndex].material_probe_status=uint32_t(evidence.status);
        if (materialProbes) publishMaterialProbe(evidence,source,materialProbes[i]);
        joined=true;break;
      }
      if (rows && !joined) {
        rows[rowIndex].material_probe_status=RG_COVERAGE_PROBE_INVALID_REQUEST;rows[rowIndex].material_probe_token=0;
      }
    }
    if (rows && source.legacy.replay_status==RG_COVERAGE_REPLAY_GEOMETRY_ONLY) {
      rows[rowIndex].geometry_scene_status=!g_sceneSourceId || !source.legacy.depth_resource_id?RG_COVERAGE_GEOMETRY_SCENE_UNAVAILABLE:
          source.legacy.depth_resource_id==g_sceneSourceId?RG_COVERAGE_GEOMETRY_SCENE_MATCHED:RG_COVERAGE_GEOMETRY_SCENE_DIFFERENT;
    }
    ++rowIndex;
    if (!out) continue;
    if (!extended && out->replay_status==RG_COVERAGE_REPLAY_GEOMETRY_ONLY) {
      out->replay_status=RG_COVERAGE_REPLAY_NONE;out->replay_qualification=0;
    }
    if (!extended && out->dither_evidence_index<g_coverageInfo.dither_count) out->dither_evidence_index=ditherIndices[out->dither_evidence_index];
    if (out->depth_flow_proof.proof_id) render_flow::native_state_snapshot(out->depth_flow_proof.proof_id,&out->depth_flow_proof);
  }
  // Hold descriptor provenance stable across the entire diagnostic snapshot.
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  const bool ditherProvenanceValid=g_coverageSrvEpoch==renderer_id_probe::srv_provenance_epoch();
  if (dither) for (uint32_t i=0;i<g_coverageInfo.dither_count;++i) {
    if(ditherIndices[i]==UINT32_MAX)continue;
    const auto& slot=g_ditherSlots[i];auto& out=dither[ditherIndices[i]];out=slot.evidence;
    if (!extended && out.noise_status>RG_DITHER_NOISE_MARKER_FAILED) out.noise_status=RG_DITHER_NOISE_NO_VIEW;
    if (!completed || out.status!=RG_DITHER_RECORDED || !slot.readback) continue;
    if(!extended && slot.upload.status==RG_DITHER_UPLOAD_VERIFIED)out.noise_status=RG_DITHER_NOISE_STATE_UNKNOWN;
    const bool uploadNoise=extended && slot.upload.status==RG_DITHER_UPLOAD_VERIFIED;
    const bool noise=out.noise_status==RG_DITHER_NOISE_RECORDED && !uploadNoise;
    const auto state=ditherStateSnapshot(slot,completed,ditherProvenanceValid);
    const bool noiseStateVerified=state.status==RG_DITHER_STATE_EXPLICIT || state.status==RG_DITHER_STATE_DEFERRED_VERIFIED;
    D3D12_RANGE read{0,noise?SIZE_T(DitherPayload):32},noWrite{0,0};void* data=nullptr;
    if (FAILED(slot.readback->Map(0,&read,&data))) {out.status=RG_DITHER_MARKER_FAILED;continue;}
    uint64_t marker[2]{};std::memcpy(marker,data,sizeof(marker));
    if (marker[0]==frame && marker[1]==out.draw_id) {
      uint32_t constants[4]{};std::memcpy(constants,static_cast<uint8_t*>(data)+16,16);
      out.cb0_row30_y_bits=constants[0];out.cb7_row0_z_bits=constants[1];out.cb7_row0_w_bits=constants[2];
      out.status=!noise && constants[3]!=0?RG_DITHER_MARKER_FAILED:RG_DITHER_COMPLETED;
      if (noise && constants[3]!=0xD17E0362u) out.noise_status=RG_DITHER_NOISE_MARKER_FAILED;
      else if(uploadNoise) {
        auto upload=ditherUploadSnapshot(slot,ditherProvenanceValid);
        if(constants[3]!=0)out.noise_status=RG_DITHER_NOISE_MARKER_FAILED;
        else if(state.status==RG_DITHER_STATE_UPLOAD_VERIFIED && upload.status==RG_DITHER_UPLOAD_VERIFIED &&
                noise_upload::read_slice(slot.noiseSource.Get(),upload,constants[0]&63,out.noise)) {
          out.noise_words=RG_DITHER_NOISE_WORDS;out.noise_status=RG_DITHER_NOISE_COMPLETED;
        } else out.noise_status=ditherProvenanceValid?RG_DITHER_NOISE_STATE_UNKNOWN:RG_DITHER_NOISE_DESCRIPTOR_CHANGED;
      }
      else if(noise && !noiseStateVerified) {
        out.noise_status=ditherProvenanceValid?RG_DITHER_NOISE_STATE_UNKNOWN:RG_DITHER_NOISE_DESCRIPTOR_CHANGED;
      }
      else if (noise) {
        if (slot.noiseSource && slot.noiseDevice && slot.noiseHeap) {
          const auto view=renderer_id_probe::noise_view(slot.noiseDevice.Get(),slot.originalNoise,nullptr,slot.noiseHeap.Get());
          if (view.live() && view.copyObserved && view.shaderVisible && view.revision==slot.noiseRevision &&
              view.sourceRevision==slot.noiseSourceRevision && view.resourceId==out.noise_resource_id) {
            std::memcpy(out.noise,static_cast<uint8_t*>(data)+32,sizeof(out.noise));
            out.noise_words=RG_DITHER_NOISE_WORDS;out.noise_status=RG_DITHER_NOISE_COMPLETED;
          } else out.noise_status=RG_DITHER_NOISE_DESCRIPTOR_CHANGED;
        } else out.noise_status=RG_DITHER_NOISE_DESCRIPTOR_CHANGED;
      }
    } else out.status=RG_DITHER_MARKER_FAILED;
    slot.readback->Unmap(0,&noWrite);
  }
  // A later enrollment can reveal that earlier raw CPU slot history was
  // ambiguous, including records that have already retired. Downgrade
  // documentary SRV claims in this capture; ordinary descriptor retargets
  // do not advance the historical-provenance epoch.
  if (g_coverageSrvEpoch!=renderer_id_probe::srv_provenance_epoch()) {
    if (rows) {
      for (uint32_t i=0;i<rowIndex;++i) for (uint32_t j=0;j<rows[i].material_binding_count;++j) {
        auto& binding=rows[i].material_bindings[j];
        if (binding.status!=RG_COVERAGE_SRV_OBSERVED && binding.status!=RG_COVERAGE_SRV_COPY_UNVERIFIED) continue;
        const auto reg=binding.shader_register,tag=binding.flow_tag;
        binding={};binding.shader_register=reg;binding.flow_tag=tag;
        binding.status=RG_COVERAGE_SRV_VIEW_UNKNOWN;
        binding.descriptor_status=static_cast<uint32_t>(renderer_id_probe::NoiseLookupStatus::IdentityFailed);
        if (tag) binding.flow_relation=RG_COVERAGE_SRV_FLOW_UNAVAILABLE;
      }
    }
    if (dither) for (uint32_t i=0;i<info->dither_count;++i) {
      auto& evidence=dither[i];
      if (evidence.noise_status!=RG_DITHER_NOISE_COMPLETED) continue;
      evidence.noise_status=RG_DITHER_NOISE_DESCRIPTOR_CHANGED;
      evidence.noise_words=0;
      std::fill(std::begin(evidence.noise),std::end(evidence.noise),0);
    }
  }
  return 0;
}
int32_t coverage_diagnostics(uint64_t frame,rg_coverage_diagnostic_info* info,rg_coverage_draw_row* rows,
                             uint32_t rowCapacity,rg_dither_evidence* dither,uint32_t ditherCapacity) {
  return coverageDiagnostics(frame,info,rows,nullptr,false,rowCapacity,dither,ditherCapacity,nullptr,0);
}
int32_t coverage_diagnostics_v2(uint64_t frame,rg_coverage_diagnostic_info* info,rg_coverage_draw_row_v2* rows,
                                uint32_t rowCapacity,rg_dither_evidence* dither,uint32_t ditherCapacity,
                                rg_coverage_material_probe_summary* materialProbes,uint32_t materialProbeCapacity) {
  return coverageDiagnostics(frame,info,nullptr,rows,true,rowCapacity,dither,ditherCapacity,materialProbes,materialProbeCapacity);
}
int32_t coverage_dither_states(uint64_t frame,rg_dither_state_info* info,rg_dither_state_row* rows,uint32_t capacity) {
  if(!info || info->struct_size!=sizeof(*info) || (!rows && capacity))return RG_E_ARG;
  std::lock_guard lock(g_mutex);
  if(g_coverageInfo.frame!=frame || !g_info.graph_validated)return RG_E_UNAVAILABLE;
  *info={sizeof(*info),RG_DITHER_STATE_VERSION,g_coverageInfo.dither_count,0,frame};
  if(rows && capacity<info->row_count)return RG_E_FULL;
  if(!rows)return 0;
  rg_vram_stats stats{sizeof(stats)};
  const bool completed=gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&coverage_dither_states))==0 &&
    stats.fence_completed!=UINT64_MAX && stats.fence_completed>=frame+1;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  const bool provenanceValid=g_coverageSrvEpoch==renderer_id_probe::srv_provenance_epoch();
  for(uint32_t i=0;i<info->row_count;++i)rows[i]=ditherStateSnapshot(g_ditherSlots[i],completed,provenanceValid);
  return 0;
}
int32_t coverage_dither_uploads(uint64_t frame,rg_dither_upload_info* info,rg_dither_upload_row* rows,uint32_t capacity) {
  if(!info || info->struct_size!=sizeof(*info) || (!rows && capacity))return RG_E_ARG;
  std::lock_guard lock(g_mutex);
  if(g_coverageInfo.frame!=frame || !g_info.graph_validated)return RG_E_UNAVAILABLE;
  *info={sizeof(*info),RG_DITHER_UPLOAD_VERSION,g_coverageInfo.dither_count,0,frame};
  if(rows && capacity<info->row_count)return RG_E_FULL;
  if(!rows)return 0;
  std::lock_guard descriptors(g_nativeDescriptorMutex);
  const bool provenanceValid=g_coverageSrvEpoch==renderer_id_probe::srv_provenance_epoch();
  for(uint32_t i=0;i<info->row_count;++i)rows[i]=ditherUploadSnapshot(g_ditherSlots[i],provenanceValid);
  return 0;
}
int32_t coverage_vrs_diagnostics(uint64_t frame,rg_coverage_vrs_info* info,rg_coverage_vrs_row* rows,uint32_t capacity) {
  if (!info || info->struct_size!=sizeof(*info) || (!rows&&capacity)) return RG_E_ARG;
  std::lock_guard lock(g_mutex);
  if (g_coverageInfo.frame!=frame || !g_info.graph_validated || g_coverageVrsRows.size()!=g_coverageRows.size()) return RG_E_UNAVAILABLE;
  *info={sizeof(*info),RG_COVERAGE_VRS_VERSION,uint32_t(g_coverageVrsRows.size()),0,frame};
  if (rows && capacity<info->row_count) return RG_E_FULL;
  if (rows) std::copy(g_coverageVrsRows.begin(),g_coverageVrsRows.end(),rows);
  return 0;
}
int32_t coverage_vrs_maps(uint64_t frame,rg_coverage_vrs_map_info* info,rg_coverage_vrs_map_link* links,
                          uint32_t linkCapacity,rg_coverage_vrs_map_evidence* evidence,uint32_t evidenceCapacity) {
  if (!info || info->struct_size!=sizeof(*info) || (!links&&linkCapacity) || (!evidence&&evidenceCapacity)) return RG_E_ARG;
  std::lock_guard lock(g_mutex);
  if (g_coverageInfo.frame!=frame || !g_info.graph_validated || g_vrsMapLinks.size()!=g_coverageRows.size() ||
      g_coverageVrsRows.size()!=g_coverageRows.size()) return RG_E_UNAVAILABLE;
  *info={sizeof(*info),RG_COVERAGE_VRS_MAP_VERSION,uint32_t(g_vrsMapLinks.size()),g_vrsMapCount,frame};
  if ((links && linkCapacity<info->row_count) || (evidence && evidenceCapacity<info->evidence_count)) return RG_E_FULL;
  if (!links && !evidence) return 0;
  rg_vram_stats stats{sizeof(stats)};
  const bool completed=gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&coverage_vrs_maps))==0 &&
      stats.fence_completed!=UINT64_MAX && stats.fence_completed>=frame+1;
  std::array<uint32_t,RG_COVERAGE_VRS_MAP_CAPACITY> statuses{};
  for (uint32_t i=0;i<g_vrsMapCount;++i) {
    const auto& slot=g_vrsMapSlots[i];
    rg_coverage_vrs_map_evidence scratch{};
    auto& out=evidence?evidence[i]:scratch;
    out=slot.evidence;
    if (out.state_source==2 && out.state_proof.proof_id)
      render_flow::native_state_snapshot(out.state_proof.proof_id,&out.state_proof);
    if (out.status==RG_VRS_MAP_RECORDING) {
      const auto& proof=out.state_proof;
      const bool stateVerified=out.state_source==1 ||
          (out.state_source==2 && proof.proof_id && proof.recording_generation==out.recording_generation &&
           proof.status==2 && proof.submission_verified && proof.state_source==2 && proof.resolution_edges &&
           proof.local_state==out.source_state && proof.first_state==out.source_state && proof.resolved_state==out.source_state);
      if (!completed) out.status=RG_VRS_MAP_FENCE_PENDING;
      else if (!stateVerified) out.status=RG_VRS_MAP_STATE_UNKNOWN;
      else out.status=vrs_map::read(g_vrsMapReadback.Get(),slot.footprint,slot.marker,out.rates,out.bytes);
    }
    statuses[i]=out.status;
  }
  if (links) {
    std::copy(g_vrsMapLinks.begin(),g_vrsMapLinks.end(),links);
    for (uint32_t i=0;i<info->row_count;++i) if (links[i].evidence_index<g_vrsMapCount)
      links[i].status=statuses[links[i].evidence_index];
  }
  return 0;
}
int32_t camera_snapshot(uint64_t frame,rg_camera_evidence* out) {
  if(!out || out->struct_size<sizeof(*out))return RG_E_ARG;
  std::lock_guard lock(g_mutex);*out=g_camera;
  if(g_camera.frame!=frame || !g_cameraReadback)return RG_E_UNAVAILABLE;
  rg_vram_stats stats{sizeof(stats)};
  if(gpu_assets::vram_stats(&stats,reinterpret_cast<const void*>(&camera_snapshot))!=0 ||
     stats.fence_completed==UINT64_MAX || stats.fence_completed<frame+1)return 0;
  void* data=nullptr;D3D12_RANGE read{0,656},noWrite{0,0};
  if(FAILED(g_cameraReadback->Map(0,&read,&data))) {out->failure_reason=3;return RG_E_UNAVAILABLE;}
  uint64_t proof[2]{};std::memcpy(proof,data,16);
  if(proof[0]==frame && proof[1]==g_camera.draw_id) {
    std::memcpy(out->camera_vs,static_cast<const uint8_t*>(data)+16,640);out->status=2;
  }
  g_cameraReadback->Unmap(0,&noWrite);return 0;
}
void cancel() {
  std::lock_guard lock(g_mutex);
  g_stencilEpoch.store(0, std::memory_order_release);
  retireResources();
  g_info = {sizeof(rg_mask_info)};
  g_targetLabels.clear();
  g_skips.clear();
  g_allowedNodes.clear();
}
void detach() {
  native_id_capture::stop_worker();
  g_enabled = false;
  g_hooksReady.store(false, std::memory_order_release);
  cancel();
  std::lock_guard hook(g_hookMutex);
  if (g_vt) {
    DWORD old;
    if (VirtualProtect(g_vt + 10, (g_list10?76:g_list8?72:g_list7?71:g_list6?70:g_list5?69:g_extendedList?67:50) * sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
      if(g_vt[20]==reinterpret_cast<void*>(&topology))g_vt[20]=reinterpret_cast<void*>(g_topology);
      if(g_vt[25]==reinterpret_cast<void*>(&pipeline))g_vt[25]=reinterpret_cast<void*>(g_pipeline);
      if(g_extendedList && g_vt[75]==reinterpret_cast<void*>(&pipeline1))g_vt[75]=reinterpret_cast<void*>(g_pipeline1);
      if (g_vt[10] == reinterpret_cast<void*>(&reset))
        g_vt[10] = reinterpret_cast<void*>(g_reset);
      if (g_vt[11] == reinterpret_cast<void*>(&clear))
        g_vt[11] = reinterpret_cast<void*>(g_clear);
      if (g_vt[21] == reinterpret_cast<void*>(&viewport))
        g_vt[21] = reinterpret_cast<void*>(g_viewport);
      if(g_vt[22]==reinterpret_cast<void*>(&scissors))g_vt[22]=reinterpret_cast<void*>(g_scissor);
      if(g_vt[23]==reinterpret_cast<void*>(&blendFactor))g_vt[23]=reinterpret_cast<void*>(g_blendFactor);
      if(g_vt[24]==reinterpret_cast<void*>(&stencilRef))g_vt[24]=reinterpret_cast<void*>(g_stencilRef);
      if(g_list5)uninstallVrsHooks(g_vt);
      if(g_list7)vrs_map::uninstallEnhancedBarrier(g_vt,&enhancedBarrier,g_enhancedBarrier);
      if(g_list8 && g_vt[81]==reinterpret_cast<void*>(&stencilRefs))g_vt[81]=reinterpret_cast<void*>(g_stencilRefs);
      if (g_vt[26] == reinterpret_cast<void*>(&barriers))
        g_vt[26] = reinterpret_cast<void*>(g_barrier);
      if (g_vt[28] == reinterpret_cast<void*>(&heaps)) g_vt[28] = reinterpret_cast<void*>(g_heaps);
      if (g_vt[27] == reinterpret_cast<void*>(&bundle)) g_vt[27] = reinterpret_cast<void*>(g_bundle);
      if(g_vt[29]==reinterpret_cast<void*>(&computeRoot))g_vt[29]=reinterpret_cast<void*>(g_computeRoot);
      if(g_vt[31]==reinterpret_cast<void*>(&computeTable))g_vt[31]=reinterpret_cast<void*>(g_computeTable);
      if (g_vt[30] == reinterpret_cast<void*>(&graphicsRoot)) g_vt[30] = reinterpret_cast<void*>(g_graphicsRoot);
      if (g_vt[32] == reinterpret_cast<void*>(&graphicsTable)) g_vt[32] = reinterpret_cast<void*>(g_graphicsTable);
      if(g_vt[12]==reinterpret_cast<void*>(&depthDraw))g_vt[12]=reinterpret_cast<void*>(g_traceDraw);
      if(g_vt[13]==reinterpret_cast<void*>(&depthIndexed))g_vt[13]=reinterpret_cast<void*>(g_traceIndexed);
      if(g_vt[14]==reinterpret_cast<void*>(&transparentDispatch))g_vt[14]=reinterpret_cast<void*>(g_transparentDispatch);
      if(g_vt[16]==reinterpret_cast<void*>(&depthTexture))g_vt[16]=reinterpret_cast<void*>(g_traceTexture);
      if(g_vt[17]==reinterpret_cast<void*>(&depthResource))g_vt[17]=reinterpret_cast<void*>(g_traceResource);
      if(g_vt[18]==reinterpret_cast<void*>(&depthTiles))g_vt[18]=reinterpret_cast<void*>(g_traceTiles);
      if(g_vt[19]==reinterpret_cast<void*>(&depthResolve))g_vt[19]=reinterpret_cast<void*>(g_traceResolve);
      if(g_vt[47]==reinterpret_cast<void*>(&depthClear))g_vt[47]=reinterpret_cast<void*>(g_traceClear);
      if(g_vt[48]==reinterpret_cast<void*>(&transparentClearRtv))g_vt[48]=reinterpret_cast<void*>(g_transparentClearRtv);
      if(g_vt[49]==reinterpret_cast<void*>(&transparentClearUavUint))g_vt[49]=reinterpret_cast<void*>(g_transparentClearUavUint);
      if(g_vt[50]==reinterpret_cast<void*>(&transparentClearUavFloat))g_vt[50]=reinterpret_cast<void*>(g_transparentClearUavFloat);
      if(g_vt[51]==reinterpret_cast<void*>(&depthDiscard))g_vt[51]=reinterpret_cast<void*>(g_traceDiscard);
      if(g_vt[59]==reinterpret_cast<void*>(&depthIndirect))g_vt[59]=reinterpret_cast<void*>(g_traceIndirect);
      if(g_extendedList){
        if(g_vt[64]==reinterpret_cast<void*>(&depthResolveRegion))g_vt[64]=reinterpret_cast<void*>(g_traceResolveRegion);
        if(g_vt[68]==reinterpret_cast<void*>(&depthPassBegin))g_vt[68]=reinterpret_cast<void*>(g_tracePassBegin);
        if(g_vt[69]==reinterpret_cast<void*>(&depthPassEnd))g_vt[69]=reinterpret_cast<void*>(g_tracePassEnd);
        if(g_vt[76]==reinterpret_cast<void*>(&transparentDispatchRays))g_vt[76]=reinterpret_cast<void*>(g_transparentDispatchRays);
      }
      if(g_list6 && g_vt[79]==reinterpret_cast<void*>(&transparentDispatchMesh))g_vt[79]=reinterpret_cast<void*>(g_transparentDispatchMesh);
      if(g_list10 && g_vt[85]==reinterpret_cast<void*>(&transparentDispatchGraph))g_vt[85]=reinterpret_cast<void*>(g_transparentDispatchGraph);
      if(g_vt[44]==reinterpret_cast<void*>(&vertexBuffers)) g_vt[44]=reinterpret_cast<void*>(g_vertexBuffers);
      if (g_vt[46] == reinterpret_cast<void*>(&om))
        g_vt[46] = reinterpret_cast<void*>(g_om);
      if (g_vt[52] == reinterpret_cast<void*>(&bq))
        g_vt[52] = reinterpret_cast<void*>(g_bq);
      if(g_vt[55]==reinterpret_cast<void*>(&predication))g_vt[55]=reinterpret_cast<void*>(g_predication);
      if (g_vt[53] == reinterpret_cast<void*>(&eq))
        g_vt[53] = reinterpret_cast<void*>(g_eq);
      VirtualProtect(g_vt + 10, (g_list10?76:g_list8?72:g_list7?71:g_list6?70:g_list5?69:g_extendedList?67:50) * sizeof(void*), old, &old);
    }
    g_vt = nullptr;
  }
  if (g_createDeviceDispatch) {
    DWORD old;
    if (VirtualProtect(g_createDeviceDispatch,sizeof(*g_createDeviceDispatch),PAGE_READWRITE,&old)) {
      InterlockedCompareExchangePointer(g_createDeviceDispatch,reinterpret_cast<void*>(g_createDevice),
                                        reinterpret_cast<void*>(&observeCreateDevice));
      VirtualProtect(g_createDeviceDispatch,sizeof(*g_createDeviceDispatch),old,&old);
    }
    g_createDeviceDispatch = nullptr;
  }
  detachDeviceHooks();
  {std::lock_guard descriptors(g_nativeDescriptorMutex);renderer_id_probe::clear_descriptors();}
  {std::lock_guard bindings(g_bindingsMutex);for(auto& e:g_bindings){forgetStates(e.binding);e.binding={};if(e.pin)gpu_assets::retire(e.pin.Detach());}g_registryFull=false;g_bindingFailure=0;}
  std::lock_guard lock(g_mutex);
  native_id_capture::cancel(true);
  for (auto& [_, p] : g_psos) {
    if(p.auditRoot)gpu_assets::retire(p.auditRoot.Detach());
    if(p.clone)gpu_assets::retire(p.clone.Detach());
  }
  g_psos.clear();
  if(g_depthReadPso)gpu_assets::retire(g_depthReadPso.Detach());
  if(g_depthReadRoot)gpu_assets::retire(g_depthReadRoot.Detach());
  if(g_ditherConstantsPso)gpu_assets::retire(g_ditherConstantsPso.Detach());
  if(g_ditherNoisePso)gpu_assets::retire(g_ditherNoisePso.Detach());
  if(g_ditherRoot)gpu_assets::retire(g_ditherRoot.Detach());
  if(g_ditherNoiseRoot)gpu_assets::retire(g_ditherNoiseRoot.Detach());
  if(g_depthConstantsPso)gpu_assets::retire(g_depthConstantsPso.Detach());
  if(g_depthConstantsRoot)gpu_assets::retire(g_depthConstantsRoot.Detach());
  if(g_cameraPso)gpu_assets::retire(g_cameraPso.Detach());
  if(g_cameraRoot)gpu_assets::retire(g_cameraRoot.Detach());
  if(g_palettePso)gpu_assets::retire(g_palettePso.Detach());
  if(g_paletteRoot)gpu_assets::retire(g_paletteRoot.Detach());
  if (g_resolvePso)
    gpu_assets::retire(g_resolvePso.Detach());
  if (g_mergePso) gpu_assets::retire(g_mergePso.Detach());
  if (g_resolveRoot)
    gpu_assets::retire(g_resolveRoot.Detach());
  g_device.Reset();
  g_shaders.clear();
  g_shaderBytes = 0;
  g_clones = 0;
  g_descBytes = 0;
}
}  // namespace core::instance_mask
