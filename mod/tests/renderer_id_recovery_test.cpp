#include "renderer_id_recovery.hpp"

#include <array>
#include <bit>
#include <cstdlib>
#include <iostream>

namespace
{
unsigned checks=0;
void Check(bool condition,const char* message)
{
    ++checks;
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}
}

int main()
{
    using cvdc::CanRecoverDepthOwner;
    const uint32_t z=std::bit_cast<uint32_t>(0.6f),other=std::bit_cast<uint32_t>(0.61f);
    const rg_renderer_id_fragment clear{0,RG_RENDERER_ID_CLEAR_DEPTH_BITS};
    const rg_renderer_id_fragment depth{2,z},coarse{2,other};
    constexpr uint32_t count=4;
    const auto recover=[&](rg_renderer_id_fragment material,uint32_t replay,rg_renderer_id_fragment owner,
        uint32_t proof,uint32_t scene) {return CanRecoverDepthOwner(material,replay,owner,proof,scene,count);};

    Check(recover(clear,2,depth,2,z),"exact original tag and private proof");
    Check(recover(clear,2,coarse,2,z),"coarse original depth with exact independent private proof");
    Check(!recover(clear,2,coarse,0,z),"original tag without independent proof");
    Check(!recover(clear,2,depth,3,z),"proof for different NPC");
    Check(!recover(clear,2,{3,z},2,z),"original tag for different NPC");
    Check(!recover(clear,3,depth,2,z),"classic replay for different NPC");
    Check(!recover(clear,UINT32_MAX,depth,2,z),"ambiguous classic replay");
    Check(!recover(clear,2,depth,UINT32_MAX,z),"ambiguous exact proof");
    Check(!recover(clear,2,{UINT32_MAX,z},2,z),"unknown original owner");
    Check(!recover(clear,0,{0,z},0,z),"zero is not a candidate");
    Check(!recover(clear,5,{5,z},5,z),"label beyond target table");
    Check(!recover({2,z},2,depth,2,z),"keep original positive label");
    Check(!recover({3,z},2,depth,2,z),"keep conflicting original positive label");
    Check(!recover({0,z},2,depth,2,z),"keep observed background");
    Check(!recover({RG_RENDERER_ID_BACKGROUND_TAG_BIT|3,z},2,depth,2,z),"keep original background owner tag");
    Check(!recover({UINT32_MAX,z},2,depth,2,z),"keep original unknown");
    Check(!recover({2,RG_RENDERER_ID_CLEAR_DEPTH_BITS},2,depth,2,z),"invalid clear with positive label");
    for (const uint32_t bits : {0u,0x80000000u,0xbf800000u,0x3f800001u,0x7f800000u,0x7fc00000u}) {
        Check(!recover(clear,2,depth,2,bits),"invalid scene depth");
        Check(!recover(clear,2,{2,bits},2,z),"invalid original prepass raster depth");
    }

    // One recovered native texel maps to four post pixels. The two depth
    // disagreements must remain unknown under the production depth test.
    constexpr std::array<uint32_t,4> nativeLabels{0,2,3,UINT32_MAX};
    constexpr std::array<float,4> nativeDepth{0.3f,0.6f,0.7f,0.8f};
    std::array<uint32_t,16> post{};
    unsigned accepted=0,rejected=0;
    for (uint32_t y=0;y<4;++y) for (uint32_t x=0;x<4;++x) {
        const auto sx=cvdc::NativeMaskSourceIndex(x,0.5f,2),sy=cvdc::NativeMaskSourceIndex(y,0.5f,2);
        const auto source=sy*2+sx;
        auto label=nativeLabels[source];
        const float scene=nativeDepth[source];
        const float postDepth=source==1 && y==1?0.62f:scene;
        if (label && label!=UINT32_MAX) {
            const bool agrees=cvdc::DepthAgrees(scene,postDepth);
            if (source==1) {
                if (agrees) ++accepted;else ++rejected;
            }
            if (!agrees) label=UINT32_MAX;
        }
        post[y*4+x]=label;
    }
    Check(accepted==2 && rejected==2,"post recovery depth gate");
    Check(post==std::array<uint32_t,16>{0,0,2,2,0,0,UINT32_MAX,UINT32_MAX,3,3,UINT32_MAX,UINT32_MAX,3,3,UINT32_MAX,UINT32_MAX},
        "point-load labels and explicit unknown on rejected post depth");
    Check(cvdc::NativeMaskSourceIndex(4,3.0f/5,3)==2,"noninteger upscale at edge");
    Check(cvdc::DepthAgrees(0.6f,std::nextafter(0.6f,1.0f)),"existing ULP tolerance preserved");
    Check(!cvdc::DepthAgrees(0.6f,0.62f),"post depth mismatch");
    Check(!cvdc::DepthAgrees(0,0) && !cvdc::DepthAgrees(0.6f,std::numeric_limits<float>::quiet_NaN()),"invalid post depth");
    std::cout << checks << " native/post ID recovery checks passed\n";
}
