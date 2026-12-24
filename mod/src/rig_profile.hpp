#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace cvdc::rig_profile {
// Mechanical rigs audited in the 2.5 installed archives. Exact matches
// can identify a mechanical NPC for the visibility filter. Compare the
// actual resource hash and all ordered CName hashes.
inline constexpr uint64_t MinotaurPath=5549356298185498810ull;
inline constexpr std::array<uint64_t,68> MinotaurNames{{
    0xca7cfe2bef51b2a5ull, // Root
    0x890372f036e9bef8ull, // Trajectory
    0x9a7ce19baa54c278ull, // base
    0x7e1749a702a744dfull, // r_leg_IK_01
    0x9edeab0d0ee48629ull, // l_leg_IK_01
    0xfe8694a845466666ull, // upper_body_01
    0xa5fcbb291008220dull, // r_hip_target
    0xf48ef092454e3327ull, // l_hip_target
    0x7e174aa702a74692ull, // r_leg_IK_02
    0x28741124f6bebc50ull, // r_upper_leg_IK_01
    0xfa72b5b25db5e4f3ull, // r_hip
    0x9edea80d0ee48110ull, // l_leg_IK_02
    0xab3f1bc4d52ff082ull, // l_upper_leg_IK_01
    0x1c077e33cfb12badull, // l_hip
    0x859b894386ad3640ull, // l_arm_01
    0x9de50a4b9b9a7b42ull, // r_arm_01
    0x81edbba936c01fc9ull, // dyng_r_bag_01
    0xa2864dc69d43dcdfull, // dyng_l_bag_01
    0x7e174ba702a74845ull, // r_leg_IK_03
    0x02565ac08b0a0343ull, // r_upper_leg_IK_ikHandle_ZRO_GRP
    0x28741424f6bec169ull, // r_upper_leg_IK_02
    0x9edea90d0ee482c3ull, // l_leg_IK_03
    0x10f791ca89617341ull, // l_upper_leg_IK_ikHandle_ZRO_GRP
    0xab3f1ac4d52feecfull, // l_upper_leg_IK_02
    0x859b8c4386ad3b59ull, // l_arm_02
    0x9de5094b9b9a798full, // r_arm_02
    0x81edb8a936c01ab0ull, // dyng_r_bag_02
    0xe136fd62af1c673aull, // dyng_r_bag_strap_01
    0xa2864ec69d43de92ull, // dyng_l_bag_02
    0x5fb097db9f760a34ull, // dyng_l_bag_strap_01
    0x59f2a526f0f2b9deull, // r_foot
    0x28741324f6bebfb6ull, // r_upper_leg_IK_03
    0x6a982a76ff25f6c8ull, // r_middle_aim_02_base
    0x8aabc7395f3d5ae0ull, // l_foot
    0xab3f19c4d52fed1cull, // l_upper_leg_IK_03
    0xb3f67ed51e2a0a2eull, // l_middle_aim_02_base
    0x859b8b4386ad39a6ull, // l_arm_03
    0x9de5084b9b9a77dcull, // r_arm_03
    0xe136fc62af1c6587ull, // dyng_r_bag_strap_02
    0x5fb09adb9f760f4dull, // dyng_l_bag_strap_02
    0xda8fb85e806aa00eull, // r_foot_hinge
    0x76e5d44619cd8cd0ull, // r_foot_aim_right_02
    0xbbee3aaa77cc7fb7ull, // r_foot_aim_left_02
    0xdd28f181dfbbae52ull, // r_leg_middle_hinge
    0x2b2e80c6faa50996ull, // r_foot_hack
    0x1fb8ab92dd257908ull, // r_middle_aim_02
    0x999afef552599054ull, // l_foot_hinge
    0x8745a8ace25a2c36ull, // l_foot_aim_rigth_02
    0xe444fe3b05c110bdull, // l_foot_aim_left_02
    0xfd11eab241c0da8cull, // l_leg_middle_hinge
    0x1ece5d12f5e15dd0ull, // l_foot_hack
    0xf0576bdf2cd6b42eull, // l_middle_aim_02
    0x859b8e4386ad3ebfull, // l_arm_04
    0x9de5074b9b9a7629ull, // r_arm_04
    0xe136fb62af1c63d4ull, // dyng_r_bag_strap_03
    0x5fb099db9f760d9aull, // dyng_l_bag_strap_03
    0x76e5d74619cd91e9ull, // r_foot_aim_right_01
    0xbbee3baa77cc816aull, // r_foot_aim_left_01
    0x1fb8ae92dd257e21ull, // r_middle_aim_01
    0x7266fe838a5fdd08ull, // r_foot_hack_aim
    0x8745a7ace25a2a83ull, // l_foot_aim_rigth_01
    0xe444fb3b05c10ba4ull, // l_foot_aim_left_01
    0xf0576adf2cd6b27bull, // l_middle_aim_01
    0xa47d1fdb533d10feull, // l_foot_hack_aim
    0x83d4de2d7e2db3ffull, // l_weapon_jnt
    0xdc49f5f2922156d1ull, // r_weapon_jnt
    0xe136fa62af1c6221ull, // dyng_r_bag_strap_04
    0x5fb094db9f76051bull, // dyng_l_bag_strap_04
}};
inline constexpr uint64_t BombusPath=9584269124181287976ull;
inline constexpr std::array<uint64_t,37> BombusNames{{
    0xca7cfe2bef51b2a5ull, // Root
    0x9a7ce19baa54c278ull, // base
    0x890372f036e9bef8ull, // Trajectory
    0xfbf1ac4d96ebd022ull, // speaker
    0xfa77ecb496acd63dull, // back_wing_01_SDK_GRP
    0x81e19d5fd1004d9aull, // r_wing_01_SDK_GRP
    0x8afb9010d99e2314ull, // l_wing_01_SDK_GRP
    0x0a0ce10dfaae2d5aull, // back_wing_01
    0x54eec69c1f311b19ull, // r_wing_01
    0x6265d3f0b78c3343ull, // l_wing_01
    0x8feb31b6e2e4e2b8ull, // back_wing_02_SDK_GRP
    0x4e44f23b4c499792ull, // back_wing_01a_SDK_GRP
    0x23881e785c1e1383ull, // r_wing_02_SDK_GRP
    0xd1a971e1e3903199ull, // l_wing_02_SDK_GRP
    0x0a0ce00dfaae2ba7ull, // back_wing_02
    0xc20fa5c0f5f6db41ull, // back_wing_01a
    0x54eec39c1f311600ull, // r_wing_02
    0x4fa37ba6e4356b2dull, // r_wing_01_connector
    0x6265d4f0b78c34f6ull, // l_wing_02
    0xbbfa0c0dc86f5877ull, // l_wing_01_connector
    0x63e61d6495f72a7cull, // back_wing_propeller
    0x54eec49c1f3117b3ull, // r_wing_03
    0xe9344aa88666e904ull, // r_wing_02a_SDK_GRP
    0x5ad4d091a6b2eea7ull, // r_wing_01_skin
    0x6265d5f0b78c36a9ull, // l_wing_03
    0xb304cccb386e4da6ull, // l_wing_02a_SDK_GRP
    0x0dd07f9d6f702d35ull, // l_wing_01_skin
    0x143059f35f79ee05ull, // r_wing_04_SDK_GRP
    0x82ccc349006906d3ull, // r_wing_02a
    0x3f5b697c368463bfull, // l_wing_04_SDK_GRP
    0xbf3d6c07e33d5c95ull, // l_wing_02a
    0x54eec99c1f312032ull, // r_wing_04
    0x6265d6f0b78c385cull, // l_wing_04
    0x54eeca9c1f3121e5ull, // r_wing_05
    0x6265d7f0b78c3a0full, // l_wing_05
    0xdfd19829bd06fa71ull, // r_wing_propeller
    0x4657817a5f51bc03ull, // l_wing_propeller
}};
inline constexpr uint64_t WyvernPath=3582855570222387680ull;
inline constexpr std::array<uint64_t,52> WyvernNames{{
    0xca7cfe2bef51b2a5ull, // Root
    0x9a7ce19baa54c278ull, // base
    0x890372f036e9bef8ull, // Trajectory
    0xf6bb40d5972e52b7ull, // right_base_01
    0xf6bb42d5972e561dull, // right_base_03
    0xf6bb41d5972e546aull, // right_base_02
    0x571c5a87e7fbb8bfull, // left_base_02
    0x571c5987e7fbb70cull, // left_base_03
    0x571c5b87e7fbba72ull, // left_base_01
    0x0c53ece0c791fce6ull, // frontGun01_JNT
    0x295e5b893e8c2729ull, // right_wing_01
    0x295e59893e8c23c3ull, // right_wing_03
    0x295e58893e8c2210ull, // right_wing_02
    0x92bf2e677e45de95ull, // left_wing_02
    0x92bf2d677e45dce2ull, // left_wing_03
    0x92bf2b677e45d97cull, // left_wing_01
    0xa0996cee487c0d39ull, // right_wing_01_extra_blade
    0xb77d25b08d42047eull, // right_wing_01_vent_04
    0xb77d28b08d420997ull, // right_wing_01_vent_03
    0x65bdf99f1612402dull, // right_wing_01_propeller
    0xb77d27b08d4207e4ull, // right_wing_01_vent_02
    0xb77d2ab08d420cfdull, // right_wing_01_vent_01
    0xcce765527a4d84f3ull, // right_wing_03_extra_blade
    0xec6f206a8c3c43d8ull, // right_wing_03_vent_04
    0xec6f276a8c3c4fbdull, // right_wing_03_vent_03
    0x6149dafdfe854a67ull, // right_wing_03_propeller
    0xec6f266a8c3c4e0aull, // right_wing_03_vent_02
    0xec6f256a8c3c4c57ull, // right_wing_03_vent_01
    0xaae555ba7229e944ull, // right_wing_02_extra_blade
    0x384384ab043b647full, // right_wing_02_vent_04
    0xdc09121eb1e4aaf4ull, // right_wing_02_propeller
    0x384381ab043b5f66ull, // right_wing_02_vent_03
    0x384382ab043b6119ull, // right_wing_02_vent_02
    0x38437fab043b5c00ull, // right_wing_02_vent_01
    0x28d7d8530960a179ull, // left_wing_02_vent_01
    0x28d7d55309609c60ull, // left_wing_02_vent_02
    0x6f3f6607519310f9ull, // left_wing_02_propeller
    0x28d7d65309609e13ull, // left_wing_02_vent_03
    0x28d7db530960a692ull, // left_wing_02_vent_04
    0x4e3fc1ac3fa0754dull, // left_wing_02_extra_blade
    0xe7fc721f32eb81e6ull, // left_wing_03_extra_blade
    0x0d3a7b3235f9fd09ull, // left_wing_03_vent_04
    0x0d3a7c3235f9febcull, // left_wing_03_vent_03
    0x95ebe4dd538b0dceull, // left_wing_03_propeller
    0x0d3a7d3235fa006full, // left_wing_03_vent_02
    0x0d3a7e3235fa0222ull, // left_wing_03_vent_01
    0xf616c55cc5b925b8ull, // left_wing_01_extra_blade
    0x5e3cf47c1e163003ull, // left_wing_01_vent_04
    0x5e3cf97c1e163882ull, // left_wing_01_vent_03
    0xa7b6af2395873850ull, // left_wing_01_propeller
    0x5e3cfa7c1e163a35ull, // left_wing_01_vent_02
    0x5e3cf77c1e16351cull, // left_wing_01_vent_01
}};
enum class MechanicalRig : uint8_t { None, Minotaur, Bombus, Wyvern };
constexpr bool KnownMechanicalPath(uint64_t path) noexcept {
    return path==MinotaurPath || path==BombusPath || path==WyvernPath;
}
template<class Names, size_t Count>
constexpr bool Matches(uint64_t path, const Names& names, uint64_t expectedPath,
                       const std::array<uint64_t,Count>& expectedNames) noexcept {
    if(path!=expectedPath || names.size()!=expectedNames.size())return false;
    for(size_t i=0;i<names.size();++i)if(names[i].hash!=expectedNames[i])return false;
    return true;
}
template<class Names>
constexpr bool IsMinotaur(uint64_t path, const Names& names) noexcept {
    return Matches(path,names,MinotaurPath,MinotaurNames);
}
template<class Names>
constexpr MechanicalRig Classify(uint64_t path,const Names& names) noexcept {
    if(Matches(path,names,MinotaurPath,MinotaurNames))return MechanicalRig::Minotaur;
    if(Matches(path,names,BombusPath,BombusNames))return MechanicalRig::Bombus;
    if(Matches(path,names,WyvernPath,WyvernNames))return MechanicalRig::Wyvern;
    return MechanicalRig::None;
}
} // namespace cvdc::rig_profile
