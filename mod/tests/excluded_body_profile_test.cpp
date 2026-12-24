#include "../src/prepared_body_catalog.hpp"
#include "../src/rig_profile.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

int main()
{
    using namespace cvdc::prepared_body;
    // Observed male corpse geometry in the installed game assets.
    const Key body{0xba758c0936078001ull, 0x0a4e81fc377a881bull,
                   0x966e49238dd1032dull, 0x0f6239d00328b004ull,
                   0x1cad645fe1613000ull};
    constexpr uint64_t lootWithFlareType=8366671023344350177ull;
    constexpr uint64_t ordinaryLootType=6327231084733859251ull;
    if(!std::is_sorted(Catalog.begin(),Catalog.end()) ||
       std::adjacent_find(Catalog.begin(),Catalog.end())!=Catalog.end() ||
       !ContainsTemplate(body.templatePath) || !ContainsMesh(body.templatePath,body.mesh) ||
       !IsPreparedBodyKey(LootBodyType,body) || !IsPreparedBodyKey(GameObjectType,body) ||
       !IsPreparedBodyKey(EntityType,body) || IsPreparedBodyKey(lootWithFlareType,body) ||
       IsPreparedBodyKey(ordinaryLootType,body))return 1;

    // The exact same mesh or loot class alone must never suffice.
    for(auto field:{&Key::templatePath,&Key::mesh,&Key::componentName,&Key::componentId,&Key::sourceComponentId}) {
        auto wrong=body;
        wrong.*field^=1;
        if(IsPreparedBodyKey(LootBodyType,wrong))return 2;
    }
    if(ContainsMesh(body.templatePath,6250019037843449051ull))return 3; // blood decal

    // The mechanical-rig profile only classifies an exact resource and names.
    using namespace cvdc::rig_profile;
    struct Name {uint64_t hash;};
    std::array<Name,MinotaurNames.size()> names{};
    for(size_t i=0;i<names.size();++i)names[i].hash=MinotaurNames[i];
    if(!IsMinotaur(MinotaurPath,names) || IsMinotaur(MinotaurPath^1,names) ||
       IsMinotaur(MinotaurPath,std::array<Name,1>{{names[0]}}))return 4;
    std::swap(names[3],names[4]);
    if(IsMinotaur(MinotaurPath,names))return 5;
    std::swap(names[3],names[4]);
    names[3].hash^=1;
    if(IsMinotaur(MinotaurPath,names))return 6;
    std::puts("Excluded body and mechanical rig profile tests passed.");
    return 0;
}
