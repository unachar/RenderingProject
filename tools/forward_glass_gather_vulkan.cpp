// Isolated glass-background filter; see test_forward_glass_gather.py.
#include "harness.inc"
#include <chrono>
#include <cstdlib>
using U=uint32_t;using U4=std::array<U,4>;using F4=std::array<float,4>;
#include "image.inc"
int main(){
try {
  Harness h;h.Init();
  Buffer cb,output;const U n=64*128;h.Alloc(cb,16);h.Bind(0,cb);h.Alloc(output,n*16);h.Bind(4,output);
  VkSampler s{};auto si=Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);si.magFilter=si.minFilter=VK_FILTER_LINEAR;
  si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_REPEAT;CALL(vkCreateSampler(h.device,&si,nullptr,&s));
  VkDescriptorImageInfo ii{s,VK_NULL_HANDLE,VK_IMAGE_LAYOUT_UNDEFINED};auto u=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
  u.dstSet=h.descriptorSet;u.dstBinding=3;u.descriptorCount=1;u.descriptorType=VK_DESCRIPTOR_TYPE_SAMPLER;u.pImageInfo=&ii;vkUpdateDescriptorSets(h.device,1,&u,0,nullptr);
  const VkPipeline ps[4]={h.Compile("oldc.spv","main"),h.Compile("newc.spv","main"),h.Compile("old.spv","main"),h.Compile("new.spv","main")};
  std::vector<U4> ref(n);uint64_t loads[2]{},gathers=0,pixels=0,nonzero=0;U cases=0;
  for(const U4 dims:{U4{1,1,1,1},U4{1,17,1,17},U4{2,2,2,2},U4{19,1,19,1},U4{7,9,4,3},U4{127,73,127,73},U4{127,73,63,37},U4{127,73,253,149},U4{127,73,63,149},U4{2048,2,2048,2},U4{8191,2,8191,2},U4{17,19,31,33}})for(U density=0;density<4;++density){
    Input im[2];
    im[0].Init(h,1,dims[0],dims[1],false,[](U x,U y){U v=(x+y*19)*2654435761u;return F4{float(int(v%23)-4)*1.5f,float(int(v%71)-16)*.33f,float(v%3)*5.4f,1};});
    im[1].Init(h,2,dims[2],dims[3],true,[=](U x,U y){U m=((x*13u)+(y*193u))%8u;float z=density==0?0.f:density==1?.5f:density==2?(m%3==0?0.f:float(m)/8.f):m==0?NAN:m==1?INFINITY:m==2?-INFINITY:m==3?-0.f:m==4?-1.f:.5f;return F4{z,0,0,0};});
    for(U mode=0;mode<6;++mode){
      *cb.As<U4>()={mode,n,16517,0};h.Dispatch({{ps[0],n/64}});std::copy_n(output.As<U4>(),n,ref.begin());h.Dispatch({{ps[1],n/64}});
      for(U x=0;x<n;++x){U4 a=ref[x],b=output.As<U4>()[x];if(std::memcmp(a.data(),b.data(),12)) {std::fprintf(stderr,"dims %u/%u %u/%u density %u mode %u x %u old %08x %08x %08x new %08x %08x %08x\n",dims[0],dims[1],dims[2],dims[3],density,mode,x,a[0],a[1],a[2],b[0],b[1],b[2]);throw std::runtime_error("HDR changed");}
        Require((b[3]&65535u)+4u*(b[3]>>16)==a[3],"depth footprint count");nonzero+=(a[0]|a[1]|a[2])!=0;loads[0]+=a[3];loads[1]+=b[3]&65535u;gathers+=b[3]>>16;
      } ++cases;pixels+=n;
      if(std::getenv("FORWARD_GLASS_BENCH") && dims[0]==127 && (mode==1||mode==4) && density!=3){
        std::array<std::vector<double>,2> times;
        for(U i=0;i<29;++i)for(U j=0;j<2;++j){U v=j^(i&1u);auto start=std::chrono::steady_clock::now();h.Dispatch({{ps[2+v],n/64}});auto end=std::chrono::steady_clock::now();if(i>=6)times[v].push_back(std::chrono::duration<double,std::micro>(end-start).count());}
        for(auto& t:times){std::sort(t.begin(),t.end());}std::printf("%s density %u mode %u: %.1f -> %.1f us\n",dims[0]==dims[2]?"matched":dims[2]>127?"depth-hi":dims[3]>73?"mixed-scale":"depth-lo",density,mode,times[0][11],times[1][11]);
      }
    }
  }
  vkDestroySampler(h.device,s,nullptr);std::printf("%u A/B cases %llu pixels, nonzero %llu; depth ops %llu loads -> %llu loads + %llu gathers\n",cases,(unsigned long long)pixels,(unsigned long long)nonzero,(unsigned long long)loads[0],(unsigned long long)loads[1],(unsigned long long)gathers);
}catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
