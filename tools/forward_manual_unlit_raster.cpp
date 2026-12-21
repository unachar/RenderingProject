// Regression boundary for the opaque manual Unlit early-out; test_forward_manual_unlit.py.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
int main() {
    try {
        Graphics before,after;before.Init("before.spv");after.Init("after.spv");
        unsigned draws=0,elided=0,unchanged=0;size_t pixels=0;
        for(unsigned mode=0;mode<=1;++mode) for(unsigned mat=0;mat<19;++mat)
        for(unsigned trans=0;trans<2;++trans) for(unsigned s=0;s<8;++s) {
            Constants c{};const U4 flags{mode,mat,trans,s};std::memcpy(c.view.data(),flags.data(),16);
            before.Draw(c); after.Draw(c);++draws;
            for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {
                for(unsigned k:{0u,1u,2u,3u,5u,6u})
                    Require(!std::memcmp(before.Pixel(k,x,y),after.Pixel(k,x,y),Bpp[k]),"RGBA/OIT/depth/witness changed");
                const auto a=before.Depth(4,x,y),b=after.Depth(4,x,y);
                if(a!=b) {Require(mode==1 && mat==10 && !trans && (s&1) && a==1.f && b==0.f,"ineligible normal elision");++elided;}
                else if(a==1.f) ++unchanged;
                ++pixels;
            }
        }
        Require(elided && unchanged,"no protected and eliminated normal cases");
        std::printf("%u pairs, %zu raster pixels: color/OIT/revealage/displaced depth/witness identical. %u normal setups skipped; %u protected.\n",draws,pixels,elided,unchanged);
        if(std::getenv("FORWARD_UNLIT_BENCH")){
            for(unsigned kind=0;kind<3;++kind){
                Constants c{};const U4 flags{kind==2?0u:1u,kind==1?8u:10u,0u,5u};std::memcpy(c.view.data(),flags.data(),16);
                std::array<std::vector<double>,2> measurements;
                for(unsigned i=0;i<36;++i) for(unsigned j=0;j<2;++j){
                    unsigned index=j^(i&1u);auto st=std::chrono::steady_clock::now();
                    (index?after:before).Draw(c);auto en=std::chrono::steady_clock::now();
                    if(i>=5) measurements[index].push_back(std::chrono::duration<double,std::micro>(en-st).count());
                }
                for(auto& v:measurements) std::sort(v.begin(),v.end());
                std::printf("fenced software draw + readback (%s): %.1f -> %.1f us\n",kind==0?"Manual Unlit":kind==1?"Manual Lit":"Auto mixed",measurements[0][15],measurements[1][15]);
            }
        }
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
