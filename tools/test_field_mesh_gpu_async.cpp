// c++ -std=c++17 -Isource -O2 -Wall -Wextra -Werror -pedantic tools/test_field_mesh_gpu_async.cpp -o /tmp/test_field_mesh_gpu_async
#include "rendering/field/fieldmeshgpuasync.h"
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace A=UnifiedField::FieldMeshGpuAsync;
using Act=A::Action;
using Stage=A::Stage;
using Cpu=A::CpuResult;
using Rec=A::RecordResult;
using Gpu=A::ProofResult;
using Req=A::RequestResult;
constexpr auto Max=(std::numeric_limits<std::uint64_t>::max)();
unsigned checks=0;
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while(false)

A::Token Next(A::Coordinator& c,Act action,std::uint64_t revision,Stage stage)
{
    const auto n=c.Next();
    CHECK(n.action==action && n.token.revision==revision && n.token.stage==stage && n.token.owner);
    return n.token;
}

A::Token CpuWork(A::Coordinator& c,Act action,std::uint64_t revision,Stage stage,Cpu result)
{
    const auto t=Next(c,action,revision,stage);
    CHECK(c.BeginCpu(t));
    CHECK(c.Next().action==Act::None);
    CHECK(c.EndCpu(t,result));
    CHECK(!c.EndCpu(t,result));
    return t;
}

A::Token GpuWork(A::Coordinator& c,Act action,std::uint64_t revision,Stage stage,A::Submission stamp,Act proofAction,
                 Gpu result,std::uint32_t count)
{
    const auto t=Next(c,action,revision,stage);
    CHECK(c.BeginRecord(t,stamp));
    CHECK(c.Next().action==Act::None && !c.MarkSubmitted(t,stamp));
    CHECK(c.EndRecord(t,Rec::Recorded));
    CHECK(!c.EndRecord(t,Rec::Recorded) && c.Next().action==Act::None);
    CHECK(!c.ObserveFence(t,stamp.fence,true));
    CHECK(!c.MarkSubmitted(t,{stamp.listSerial+1,stamp.fence}));
    CHECK(!c.MarkSubmitted(t,{stamp.listSerial,stamp.fence+1}));
    CHECK(c.MarkSubmitted(t,stamp) && !c.MarkSubmitted(t,stamp));
    CHECK(!c.ObserveFence(t,stamp.fence-1,true) && !c.ObserveFence(t,Max,true));
    CHECK(!c.EndProof(t,result,count));
    CHECK(c.ObserveFence(t,stamp.fence,true));
    CHECK(c.Next().action==proofAction && c.Next().submittedFence==stamp.fence);
    CHECK(c.EndProof(t,result,count) && !c.EndProof(t,result,count));
    return t;
}

void Normal()
{
    A::Coordinator c;
    CHECK(c.Request(1,200)==Req::Accepted);
    const auto sample=CpuWork(c,Act::StartSamples,1,Stage::Sample,Cpu::GpuReady);
    const auto classify=GpuWork(c,Act::RecordClassify,1,Stage::Classify,{1,20},Act::ReadCandidates,Gpu::Verified,120);
    CHECK(c.Next().reserved==120 && c.Next().packed==0);
    const auto emit=GpuWork(c,Act::RecordEmit,1,Stage::Emit,{2,22},Act::ReadEmitted,Gpu::Verified,63);
    CHECK(c.Next().reserved==120 && c.Next().packed==63);
    const auto compact=GpuWork(c,Act::RecordCompact,1,Stage::Compact,{5,71},Act::VerifyCompact,Gpu::Verified,63);
    auto decode=CpuWork(c,Act::Decode,1,Stage::Decode,Cpu::Mesh);
    CHECK(c.Next().action==Act::PublishMesh && c.Displayed().revision==0);
    CHECK(!c.CommitPublication(classify) && !c.CommitPublication(emit) && !c.CommitPublication(compact) &&
          !c.CommitPublication(sample));
    CHECK(c.CommitPublication(decode) && !c.CommitPublication(decode));
    CHECK(c.Displayed().revision==1 && !c.Displayed().empty);
    CHECK(c.Next().action==Act::Retire && c.Retired(decode));
    CHECK(c.Next().action==Act::None && c.Drained());
}

void SupersedeWhileSubmitted()
{
    A::Coordinator c;
    CHECK(c.Request(10,100)==Req::Accepted);
    CpuWork(c,Act::StartSamples,10,Stage::Sample,Cpu::GpuReady);
    auto a=Next(c,Act::RecordClassify,10,Stage::Classify);
    CHECK(c.BeginRecord(a,{31,100}));
    CHECK(c.EndRecord(a,Rec::Recorded) && c.MarkSubmitted(a,{31,100}));
    CHECK(c.Request(11,100)==Req::Accepted && c.Request(12,60)==Req::Accepted);
    CHECK(c.Next().action==Act::None && !c.Drained() && !c.Retired(a));
    CHECK(!c.ObserveFence(a,99,true) && !c.ObserveFence(a,Max,true) && !c.EndProof(a,Gpu::Verified,9));
    CHECK(!c.ObserveFence(a,100,false) && c.Next().wait==A::Wait::Fence);
    CHECK(c.ObserveFence(a,100,true) && c.Next().action==Act::Retire);
    CHECK(!c.EndProof(a,Gpu::Verified,9) && !c.CommitPublication(a));
    CHECK(c.Retired(a) && c.Next().token.revision==12 && c.Next().action==Act::StartSamples);
    CHECK(c.Request(11,100)==Req::Stale);
}

void RecordedCancellationAndShutdown()
{
    A::Coordinator c;
    CHECK(c.Request(20,100)==Req::Accepted);
    CpuWork(c,Act::StartSamples,20,Stage::Sample,Cpu::GpuReady);
    auto t=Next(c,Act::RecordClassify,20,Stage::Classify);
    CHECK(c.BeginRecord(t,{100,200}));
    CHECK(c.EndRecord(t,Rec::Recorded));
    CHECK(c.Cancel(20) && !c.Cancel(20));
    CHECK(c.Next().action==Act::None && !c.ObserveFence(t,240,true) && !c.Retired(t));
    CHECK(!c.AbandonNeverSubmitted(t,{100,201}) && !c.AbandonNeverSubmitted(t,{101,200}));
    CHECK(c.MarkSubmitted(t,{100,200}));
    CHECK(!c.AbandonNeverSubmitted(t,{100,200}));
    CHECK(c.ObserveFence(t,250,true) && c.Next().action==Act::Retire && c.Retired(t));
    CHECK(c.Request(21,100)==Req::Accepted);
    CpuWork(c,Act::StartSamples,21,Stage::Sample,Cpu::GpuReady);
    t=Next(c,Act::RecordClassify,21,Stage::Classify);
    CHECK(!c.BeginRecord(t,{100,201}) && !c.BeginRecord(t,{101,200}) && !c.BeginRecord(t,{101,Max}));
    CHECK(c.BeginRecord(t,{101,201}));
    c.Shutdown();
    CHECK(c.Next().action==Act::None && c.EndRecord(t,Rec::Recorded));
    CHECK(c.Request(22,100)==Req::ShutDown);
    CHECK(!c.ObserveFence(t,250,true));
    CHECK(c.AbandonNeverSubmitted(t,{101,201}));
    CHECK(c.Next().action==Act::Retire && c.Retired(t) && c.Drained());
}

void FallbackAndEmpty()
{
    A::Coordinator c;
    CHECK(c.Request(30,100)==Req::Accepted);
    CpuWork(c,Act::StartSamples,30,Stage::Sample,Cpu::CpuFallback);
    auto f=CpuWork(c,Act::CpuFallback,30,Stage::Fallback,Cpu::Mesh);
    CHECK(c.CommitPublication(f) && c.Retired(f));
    CHECK(c.Displayed().revision==30 && !c.Displayed().empty);
    CHECK(c.Request(31,100)==Req::Accepted);
    CpuWork(c,Act::StartSamples,31,Stage::Sample,Cpu::GpuReady);
    GpuWork(c,Act::RecordClassify,31,Stage::Classify,{10,20},Act::ReadCandidates,Gpu::Verified,35);
    GpuWork(c,Act::RecordEmit,31,Stage::Emit,{11,21},Act::ReadEmitted,Gpu::Rejected,0);
    auto err=CpuWork(c,Act::CpuFallback,31,Stage::Fallback,Cpu::Failed);
    CHECK(c.Next().action==Act::ReportFailure && !c.CommitPublication(err));
    CHECK(c.Displayed().revision==30 && c.AcknowledgeFailure(err) && c.Retired(err));
    CHECK(c.Request(32,100)==Req::Accepted);
    CpuWork(c,Act::StartSamples,32,Stage::Sample,Cpu::GpuReady);
    auto t=GpuWork(c,Act::RecordClassify,32,Stage::Classify,{12,22},Act::ReadCandidates,Gpu::Empty,0);
    CHECK(c.Next().action==Act::PublishEmpty && c.Displayed().revision==30);
    CHECK(c.CommitPublication(t) && c.Retired(t) && c.Displayed().revision==32 && c.Displayed().empty);
    CHECK(c.Request(33,100)==Req::Accepted);
    CpuWork(c,Act::StartSamples,33,Stage::Sample,Cpu::GpuReady);
    GpuWork(c,Act::RecordClassify,33,Stage::Classify,{13,23},Act::ReadCandidates,Gpu::Verified,20);
    t=GpuWork(c,Act::RecordEmit,33,Stage::Emit,{14,24},Act::ReadEmitted,Gpu::Empty,0);
    CHECK(c.Next().action==Act::PublishEmpty && c.RejectPublication(t) && c.Displayed().revision==32);
    CHECK(c.AcknowledgeFailure(t) && c.Retired(t));
}

void LateWorkersAndDeviceRecovery()
{
    A::Coordinator c, other;
    CHECK(c.Request(40,12)==Req::Accepted && other.Request(40,12)==Req::Accepted);
    auto active=Next(c,Act::StartSamples,40,Stage::Sample);
    auto wrong=Next(other,Act::StartSamples,40,Stage::Sample);
    CHECK(wrong.owner!=active.owner && !c.BeginCpu(wrong));
    CHECK(c.BeginCpu(active));
    CHECK(c.Request(41,13)==Req::Accepted && !c.Retired(active));
    CHECK(c.EndCpu(active,Cpu::CpuFallback));
    CHECK(c.Next().action==Act::Retire && c.Retired(active));
    CpuWork(c,Act::StartSamples,41,Stage::Sample,Cpu::GpuReady);
    auto t=Next(c,Act::RecordClassify,41,Stage::Classify);
    CHECK(c.BeginRecord(t,{10,52}) && c.EndRecord(t,Rec::Recorded) && c.MarkSubmitted(t,{10,52}));
    CHECK(c.ConfirmDeviceLost(t));
    auto fb=Next(c,Act::CpuFallback,41,Stage::Fallback);
    CHECK(!c.ObserveFence(t,52,true) && c.BeginCpu(fb) && c.EndCpu(fb,Cpu::Mesh));
    CHECK(c.Cancel(41) && !c.CommitPublication(fb) && c.Retired(fb));
    CHECK(c.ResetTimeline());
    CHECK(c.Request(42,13)==Req::Accepted);
    CpuWork(c,Act::StartSamples,42,Stage::Sample,Cpu::GpuReady);
    auto newt=Next(c,Act::RecordClassify,42,Stage::Classify);
    CHECK(c.BeginRecord(newt,{1,1}) && c.EndRecord(newt,Rec::Unavailable));
    CHECK(c.Next().action==Act::CpuFallback && !c.ConfirmDeviceLost(t));
}

void BoundsAndOverflow()
{
    A::Coordinator c;
    CHECK(c.NextRevision()==1 && c.Request(0,12)==Req::Stale);
    CHECK(c.Request(51,100)==Req::Accepted);
    CpuWork(c,Act::StartSamples,51,Stage::Sample,Cpu::GpuReady);
    GpuWork(c,Act::RecordClassify,51,Stage::Classify,{1,1},Act::ReadCandidates,Gpu::Verified,101);
    CHECK(c.Next().action==Act::CpuFallback);
    auto t=c.Next().token;
    CHECK(c.BeginCpu(t));
    CHECK(c.Request(Max,0xffffffffu)==Req::InvalidRequest && c.NextRevision()==0);
    CHECK(c.EndCpu(t,Cpu::Mesh) && !c.CommitPublication(t) && c.Retired(t));
    auto bad=Next(c,Act::ReportFailure,Max,Stage::Sample);
    CHECK(c.AcknowledgeFailure(bad) && c.Retired(bad));
    CHECK(c.Request(Max,12)==Req::Stale && c.Request(1,12)==Req::Stale && c.NextRevision()==0);
}
void CallbackAndProofBoundaries()
{
    A::Coordinator c;
    unsigned callbacks=0;
    auto publish=[&](bool empty){++callbacks; return !empty;};
    CHECK(c.Request(70,30)==Req::Accepted);
    CpuWork(c,Act::StartSamples,70,Stage::Sample,Cpu::GpuReady);
    auto first=GpuWork(c,Act::RecordClassify,70,Stage::Classify,{10,10},Act::ReadCandidates,Gpu::Empty,0);
    CHECK(c.Publish(first,publish)==A::PublishResult::Failed && callbacks==1 && c.Displayed().revision==0);
    CHECK(c.AcknowledgeFailure(first) && c.Retired(first));
    CHECK(c.Request(71,12)==Req::Accepted);
    CpuWork(c,Act::StartSamples,71,Stage::Sample,Cpu::GpuReady);
    GpuWork(c,Act::RecordClassify,71,Stage::Classify,{11,11},Act::ReadCandidates,Gpu::Verified,11);
    GpuWork(c,Act::RecordEmit,71,Stage::Emit,{12,12},Act::ReadEmitted,Gpu::Verified,5);
    GpuWork(c,Act::RecordCompact,71,Stage::Compact,{13,13},Act::VerifyCompact,Gpu::Verified,4);
    auto fb=CpuWork(c,Act::CpuFallback,71,Stage::Fallback,Cpu::Mesh);
    CHECK(c.Request(72,12)==Req::Accepted);
    CHECK(c.Publish(fb,publish)==A::PublishResult::Rejected && callbacks==1 && c.Retired(fb));
    CpuWork(c,Act::StartSamples,72,Stage::Sample,Cpu::CpuFallback);
    auto ready=CpuWork(c,Act::CpuFallback,72,Stage::Fallback,Cpu::Mesh);
    CHECK(c.Publish(ready,publish)==A::PublishResult::Published && callbacks==2 && c.Displayed().revision==72);
    CHECK(c.Retired(ready));
}

int main()
{
    Normal();
    SupersedeWhileSubmitted();
    RecordedCancellationAndShutdown();
    FallbackAndEmpty();
    LateWorkersAndDeviceRecovery();
    BoundsAndOverflow();
    CallbackAndProofBoundaries();
    std::cout << "Field mesh asynchronous orchestration: PASS (" << checks << " checks)\n";
}
