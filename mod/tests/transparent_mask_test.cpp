#include "transparent_mask_validation.hpp"
#include <cstdlib>
#include <iostream>

using namespace cvdc;
namespace {
unsigned checks=0;
void Check(bool ok,const char* description) {
    ++checks;
    if (!ok) {std::cerr<<"FAIL: "<<description<<'\n';std::exit(1);}
}
}
int main() {
    const uint32_t frontDepth=std::bit_cast<uint32_t>(0.6f),scene=std::bit_cast<uint32_t>(0.4f);
    rg_transparent_mask_pixel p{frontDepth,scene,0x3c003800,0x00003400,0x3c003800,0x00003400};
    Check(TransparentCandidate(p,RG_TRANSPARENT_MASK_GLASS,scene),"glass with unchanged RGB");
    Check(!TransparentCandidate(p,RG_TRANSPARENT_MASK_PREMULTIPLIED,scene),"hologram with unchanged RGB");
    p.after_ba=0x3c003400;
    Check(!TransparentCandidate(p,RG_TRANSPARENT_MASK_SOURCE_ALPHA,scene),"alpha-only delta");
    p.after_rg=0x3c003000;p.after_ba=0x00003400;
    Check(TransparentCandidate(p,RG_TRANSPARENT_MASK_PREMULTIPLIED,scene),"zero-alpha finite RGB delta");
    Check(TransparentCandidate(p,RG_TRANSPARENT_MASK_SOURCE_ALPHA,scene),"source-alpha class RGB delta");
    Check(!TransparentCandidate(p,RG_TRANSPARENT_MASK_GLASS,scene+1),"different final depth bits");
    p.fragment_depth_bits=scene-1;
    Check(!TransparentCandidate(p,RG_TRANSPARENT_MASK_GLASS,scene),"fragment behind depth");
    p.fragment_depth_bits=0;
    Check(!TransparentCandidate(p,RG_TRANSPARENT_MASK_GLASS,scene),"clear depth");
    p.fragment_depth_bits=0x7f800000;
    Check(!TransparentCandidate(p,RG_TRANSPARENT_MASK_GLASS,scene),"nonfinite fragment");
    p.fragment_depth_bits=frontDepth;p.after_rg=0x3c007e00;
    Check(!TransparentCandidate(p,RG_TRANSPARENT_MASK_GLASS,scene),"nonfinite after colour");
    p.after_rg=0x3c003000;p.before_rg=0x3c007c00;
    Check(!TransparentCandidate(p,RG_TRANSPARENT_MASK_PREMULTIPLIED,scene),"nonfinite before colour");
    p.before_rg=0x3c000000;p.after_rg=0x3c008000;
    Check(!TransparentCandidate(p,RG_TRANSPARENT_MASK_PREMULTIPLIED,scene),"signed zero gives no RGB delta");
    Check(TransparentFinalColorMatches(p,p.after_rg,p.after_ba|0x3c000000),"ignore final alpha bits");
    Check(!TransparentFinalColorMatches(p,p.after_rg^1,p.after_ba),"final RGB mismatch");
    Check(!TransparentFinalColorMatches(p,p.after_rg,p.after_ba^1),"final blue mismatch");
    TransparentOverlayPixel owner;
    owner.Observe(9,false);
    Check(owner.accepted()==0,"unproved final colour");
    owner.Observe(9,true);
    Check(owner.accepted()==9,"same owner gains proof");
    owner.Observe(7,false);
    Check(owner.accepted()==0,"different owner conflicts even without final colour match");
    owner.replayBefore=2;owner.idBefore=3;
    Check(owner.resolved()==UINT32_MAX && owner.replayBefore==2 && owner.idBefore==3,
          "conflict marks existing nonzero labels uncertain while preserving independent bases");
    owner.Observe(9,true);
    Check(owner.accepted()==0,"conflict remains permanent");
    TransparentOverlayPixel other;
    other.Observe(7,true);other.Observe(9,true);
    Check(other.accepted()==0,"two matching transparent owners conflict");
    TransparentOverlayPixel blocked;
    blocked.Observe(7,false);
    Check(blocked.resolved()==0,"single later-writer blocked owner does not replace base");
    blocked.Observe(9,false);
    Check(blocked.resolved()==UINT32_MAX,"two blocked but verified owners still conflict");
    rg_transparent_mask_pixel noDelta{frontDepth,scene,0x3c003800,0x00003400,0x3c003800,0x00003400};
    Check(TransparentGeometry(noDelta,scene) && !TransparentCandidate(noDelta,RG_TRANSPARENT_MASK_PREMULTIPLIED,scene),
          "zero-delta transparent geometry remains valid conflict evidence");
    TransparentOverlayPixel overlap;
    overlap.Observe(7,true);
    if (TransparentGeometry(noDelta,scene)) overlap.Observe(9,false);
    Check(overlap.resolved()==UINT32_MAX,"zero-delta later owner makes prior confirmation uncertain");
    noDelta.after_rg=0x3c007e00;
    Check(TransparentGeometry(noDelta,scene) && !TransparentCandidate(noDelta,RG_TRANSPARENT_MASK_GLASS,scene),
          "nonfinite colour blocks promotion but geometry survives for conflict");
    rg_transparent_mask_slot rect{};rect.width=100;rect.height=80;
    Check(TransparentBlockedRectValid(rect) && !TransparentPixelBlocked(rect,0,0),"empty rectangle permits every pixel");
    rect.blocked_left=10;rect.blocked_top=20;rect.blocked_right=50;rect.blocked_bottom=60;
    Check(TransparentBlockedRectValid(rect) && TransparentPixelBlocked(rect,10,20) &&
          TransparentPixelBlocked(rect,49,59),"half-open rectangle includes its first and last covered pixels");
    Check(!TransparentPixelBlocked(rect,50,59) && !TransparentPixelBlocked(rect,49,60) &&
          !TransparentPixelBlocked(rect,9,20) && !TransparentPixelBlocked(rect,10,19),"half-open rectangle preserves surrounding pixels");
    rect.blocked_right=101;
    Check(!TransparentBlockedRectValid(rect),"out-of-bounds blocked rectangle fails validation");
    rect.blocked_right=10;
    Check(!TransparentBlockedRectValid(rect),"degenerate nonzero rectangle fails validation");
    rect.blocked_right=50;
    TransparentOverlayPixel scissor;
    scissor.Observe(7,!TransparentPixelBlocked(rect,15,25));
    Check(scissor.resolved()==0,"bounded later writer blocks promotion");
    scissor.Observe(9,false);
    Check(scissor.resolved()==UINT32_MAX,"blocked pixels still retain conflicting geometry evidence");
    std::cout<<"PASS checks="<<checks<<'\n';
}
