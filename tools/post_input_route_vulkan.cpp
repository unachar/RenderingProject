// A/B the no-medium Composite write/read versus binding the original typed
// scene directly. Full production Resolve, HistogramBuild and DOF are unchanged.
#include "harness.inc"
#include "image.inc"
int main(){
    try {
        Harness h;h.Init();
        const auto legacy=h.descriptorSet;VkDescriptorSet direct{};
        auto da=Struct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        da.descriptorPool=h.descriptorPool;da.descriptorSetCount=1;da.pSetLayouts=&h.layout;
        CALL(vkAllocateDescriptorSets(h.device,&da,&direct));
        constexpr U w=257, ht=67,n=w*ht;
        Buffer cb,hist,exp;h.Alloc(cb,1312);h.Alloc(hist,64*4);h.Alloc(exp,(4+((w+31)/32)*((ht+31)/32))*4);
        uint64_t words=0,cases=0,nans=0,identityWords=0;
        for(bool hdr:{false,true}) {
            const auto fmt=hdr?VK_FORMAT_R16G16B16A16_SFLOAT:VK_FORMAT_R8G8B8A8_UNORM;
            Image scene,depth,vel,postA,postB;scene.Init(h,w,ht,fmt,false);postA.Init(h,w,ht,fmt,true);
            postB.Init(h,w,ht,fmt,true);depth.Init(h,w,ht,VK_FORMAT_R32_SFLOAT,false);
            vel.Init(h,w,ht,VK_FORMAT_R32G32B32A32_SFLOAT,false);
            Begin(h);
            for(const auto* tex:{&scene,&depth,&vel,&postA,&postB}) {
                auto b=Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
                b.oldLayout=VK_IMAGE_LAYOUT_PREINITIALIZED;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;b.srcAccessMask=VK_ACCESS_HOST_WRITE_BIT;
                b.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;
                b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;b.image=tex->image;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
                vkCmdPipelineBarrier(h.command,VK_PIPELINE_STAGE_HOST_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&b);
            }
            End(h);
            for(auto ds:{legacy,direct}){
                h.descriptorSet=ds;h.Bind(0,cb);h.Bind(8,hist);h.Bind(9,exp);
                const Image* textures[]={&scene,&depth,&vel,ds==legacy?&postA:&scene,&postB,&postA,&postB};
                for(U k=1;k<=7;++k){
                    VkDescriptorImageInfo di{VK_NULL_HANDLE,textures[k-1]->view,VK_IMAGE_LAYOUT_GENERAL};
                    auto wr=Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                    wr.dstSet=ds;wr.dstBinding=k;wr.descriptorType=Harness::Kind(k);wr.descriptorCount=1;wr.pImageInfo=&di;
                    vkUpdateDescriptorSets(h.device,1,&wr,0,nullptr);
                }
            }
            const std::string prefix=hdr?"rgba16f":"rgba8";
            auto compile=[&](const char* e){return h.Compile((prefix+e+".spv").c_str(),e);};
            const auto comp=compile("Composite"),resolve=compile("Resolve"),build=compile("HistogramBuild"),dof=compile("DepthOfField");
            for(U y=0;y<ht;++y)for(U x=0;x<w;++x){
                *reinterpret_cast<float*>(depth.At(x,y))=x%19>5?.08f:y%7?.33f:0.f;
                const Pixel v={0,0,float(int(x%31)-15)/w,float(int(y%15)-7)/ht};
                std::memcpy(vel.At(x,y),v.data(),16);
            }
            auto write=[&](VkPipeline pipe,U gx,U gy){
                vkCmdBindPipeline(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,pipe);
                vkCmdDispatch(h.command,gx,gy,1);
            };
            for(U mode=0;mode<16;++mode){
                // The first mode exhausts every 16-bit encoding, including signed zero,
                // subnormals, infinities and all NaN payloads. Other scenes are finite HDR.
                for(U j=0;j<n*4;++j){
                    const U i=j>>2,k=j&3;
                    if(hdr){
                        uint16_t val=uint16_t(j);if(mode)val=uint16_t(((j*317+19)%0x7800u) | ((j%11u)==5?0x8000u:0u));
                        std::memcpy(scene.At(i%w,i/w)+k*2,&val,2);
                    }else scene.At(i%w,i/w)[k]=char(j%256);
                }
                auto* u=cb.As<U>();auto* f=cb.As<float>();std::fill(f,f+1312/4,0.f);
                u[160/4]=w;u[164/4]=ht;u[168/4]=7;
                // world reconstruction and optical settings for a deterministic, nontrivial DOF pass
                for(U i=0;i<4;++i)f[i*5]=1;
                f[320/4]=1;f[324/4]=15;f[328/4]=8;
                f[336/4]=.8f;f[340/4]=.1f;f[344/4]=5;f[348/4]=1;
                u[356/4]=(mode&2u)!=0;u[360/4]=(mode&4u)!=0;
                // ExposureParams.xy log range, local metering input .z.
                f[288/4]=-12;f[292/4]=18;
                f[1280/4]=float((w+31)/32);f[1284/4]=float((ht+31)/32);f[1288/4]=(mode&2u)?.8f:0;
                std::vector<char> reference; std::vector<U> refHist,refExp;
                for(bool fast:{false,true}){
                    h.Fill(hist,0);h.Fill(exp,0);exp.As<float>()[0]=.87f;exp.As<float>()[3]=1.23f;
                    for(U y=0;y<ht;++y){
                        std::memset(postA.At(0,y),0xcd,w*4*postA.bytes);
                        std::memset(postB.At(0,y),0xcd,w*4*postB.bytes);
                    }
                    Begin(h);
                    Sync(h,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_WRITE_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
                    auto ds=fast?direct:legacy;
                    vkCmdBindDescriptorSets(h.command,VK_PIPELINE_BIND_POINT_COMPUTE,h.pipelineLayout,0,1,&ds,0,nullptr);
                    auto between=[&]{Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT,
                                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);};
                    if(!fast){write(comp,(w+7)/8,(ht+7)/8);between();}
                    if(mode&2u){write(build,(w+31)/32,(ht+31)/32);between();}
                    write(resolve,(w+7)/8,(ht+7)/8);
                    if(mode&8u){between();write(dof,(w+7)/8,(ht+7)/8);}
                    Sync(h,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_ACCESS_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);
                    End(h);
                    const auto out=(mode&8u?postA:postB).Read();
                    // At this point PostA is a typed UAV product, just as after fog
                    // Composite. Check bypassing identity Resolve on that product:
                    // compare the entire stored image, including alpha and NaN payloads.
                    if(!fast && !(mode & (2u|4u|8u))){
                        Require(postA.Read()==out,"identity Resolve changes post UAV storage");
                        identityWords+=n*4;
                    }
                    if(!fast){reference=out;refHist.assign(hist.As<U>(),hist.As<U>()+64);refExp.assign(exp.As<U>(),exp.As<U>()+exp.size/4);}
                    else{
                        if(out!=reference && !mode&&hdr){
                            // Float-to-half may quiet/canonicalize signalling NaNs. The
                            // comparison below rejects any finite/signed-zero/Inf mismatch.
                            for(U i=0;i<n*4;++i){
                                uint16_t a,b;std::memcpy(&a,out.data()+i*2,2);std::memcpy(&b,reference.data()+i*2,2);
                                if(a==b)continue;
                                Require((a&0x7fffu)>0x7c00u && (b&0x7fffu)>0x7c00u,"finite/Inf/zero differs");
                                ++nans;
                            }
                        }else Require(out==reference,"post color/alpha differs");
                        Require(std::equal(refHist.begin(),refHist.end(),hist.As<U>()) &&
                                std::equal(refExp.begin(),refExp.end(),exp.As<U>()),"histogram/guide differs");
                        words+=n*4;++cases;
                    }
                }
            }
        }
        std::printf("%llu typed HDR/SDR post chains, %llu channels; nonfinite payload-only differences %llu; retained UAV %llu exact channels.\n",
           (unsigned long long)cases,(unsigned long long)words,(unsigned long long)nans,(unsigned long long)identityWords);
    }catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
