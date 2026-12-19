// g++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic tools/test_field_optical_preview_job.cpp -o /tmp/optical-preview-job
#include "../source/rendering/field/fieldopticalpreviewjob.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>

namespace
{
    namespace J = UnifiedField::FieldOpticalPreviewJob;
    namespace O = UnifiedField::FieldOpticalTexture;
    using UnifiedField::Vec3;
    using S = J::Status;
    unsigned checks = 0;
    void Check(bool pass, int line, const char* expression)
    {
        if (!pass)
        {
            std::cerr << line << ": " << expression << '\n';
            std::exit(1);
        }
        ++checks;
    }
#define CHECK(x) Check(bool(x), __LINE__, #x)

    struct Fake
    {
        struct State
        {
            unsigned reads = 0, attempts = 0, records = 0, sparseRecords = 0;
            bool alive = true, failRecord = false;
            std::array<unsigned char, J::ReadbackBytes> pixels{};
            std::array<bool, 8> uploads{}, firstUploads{};
            J::Constants constants{};
            J::SparseConstants mask{};
        };
        using Storage = std::shared_ptr<State>;
        struct Config { S status; Storage* observe = nullptr; };
        using Commands = int*;
        static S Init(Storage& out, Config config)
        {
            if (config.status != S::Ready) return config.status;
            out = std::make_shared<State>();
            if (config.observe) *config.observe = out;
            return S::Ready;
        }
        static bool Healthy(const Storage& s) noexcept { return s->alive; }
        static S Record(const Storage& s, Commands commands, const O::PackedTexture&, const J::Constants& data,
                        bool upload, bool first) noexcept
        {
            ++s->attempts;
            if (!commands || s->failRecord) return S::RecordFailed;
            s->uploads[s->records] = upload;
            s->firstUploads[s->records] = first;
            ++s->records;
            s->constants = data;
            return S::Recorded;
        }
        static S RecordWithProof(const Storage& s, Commands commands, const O::PackedTexture& packed,
                                 const J::Constants& data, const J::SparseConstants& proof, bool upload, bool first)
        {
            const auto result=Record(s,commands,packed,data,upload,first);
            if (result==S::Recorded)
            {
                ++s->sparseRecords;
                s->mask=proof;
            }
            return result;
        }
        static J::ReadbackView View(const Storage& s) noexcept
        {
            ++s->reads;
            return {s->pixels.data(), s->pixels.size()};
        }
    };
    using Owner = J::Owner<Fake>;

    O::PackedTexture Payload(std::uint64_t rev, unsigned nodes = J::Nodes)
    {
        O::PackedTexture packed;
        CHECK(O::Build({{-8,-4,-2},{8,4,2},{nodes,nodes,nodes},rev}, [](Vec3) { return O::Channels{}; },
                       packed) == O::Status::Ok);
        return packed;
    }
    UnifiedField::FieldVolumePreview::Request Request(std::uint64_t ticket)
    {
        UnifiedField::FieldVolumePreview::Request r;
        r.width = 11; r.height = 7; r.samplesPerRay = 19; r.revision = ticket;
        return r;
    }
    void Pixel(Fake::State& state, unsigned x, unsigned y, std::array<std::uint16_t,4> data)
    {
        std::memcpy(state.pixels.data() + y * J::ReadbackPitch + x * J::BytesPerPixel, data.data(), sizeof(data));
    }

    void ConstantsAndDecode()
    {
        auto pack = Payload(100);
        auto request = Request(30);
        const auto d = pack.Layout();
        J::Constants c{};
        CHECK(J::BuildConstants(pack, request, c));
        CHECK(c.eyePerspective[0] == 0 && c.eyePerspective[1] == 0 && c.eyePerspective[2] == -24 &&
              c.eyePerspective[3] == 0);
        CHECK(c.forwardDepth[2] == 1 && c.forwardDepth[3] == 64);
        CHECK(c.lower[0] == d.minimumMetres[0] && c.upper[2] == d.maximumMetres[2]);
        CHECK((c.shapeEnabled == std::array<std::uint32_t,4>{32,32,32,1}));
        CHECK((c.extentSteps == std::array<std::uint32_t,4>{11,7,19,0}));
        CHECK(c.rightHalfWidth[3] > c.upHalfHeight[3]);
        request.projection = UnifiedField::FieldVolumePreview::Projection::Perspective;
        CHECK(J::BuildConstants(pack, request, c) && std::abs(c.eyePerspective[3] - 1.0/24) < 1e-8);
        const auto old = c.extentSteps;
        request.width = J::MaxWidth + 1;
        CHECK(!J::BuildConstants(pack, request, c) && c.extentSteps == old);
        CHECK(!J::BuildConstants(Payload(0), Request(30), c));
        CHECK(!J::BuildConstants(Payload(8, 31), Request(30), c));
        CHECK(!J::BuildConstants(pack, Request(0), c));
        request = Request(30);
        request.yawRadians = std::numeric_limits<double>::quiet_NaN();
        CHECK(!J::BuildConstants(pack, request, c));

        Fake::State pixels;
        pixels.pixels.fill(255); // All unstaged/padding bytes are invalid.
        for (unsigned y = 0; y < 2; ++y)
            for (unsigned x = 0; x < 3; ++x)
                Pixel(pixels, x, y, {static_cast<std::uint16_t>(0x3c00+(y<<10u)+x),0x4000,0x4200,0x3800});
        UnifiedField::FieldVolumePreview::Image image;
        CHECK(J::Decode({pixels.pixels.data(), J::ReadbackPitch + 23}, 3,2,90,image) == S::ReadbackFailed);
        CHECK(J::Decode({pixels.pixels.data(), J::ReadbackPitch + 24}, 3,2,90,image) == S::Published);
        CHECK(image.width == 3 && image.height == 2 && image.revision == 90 && image.pixels.size() == 6);
        CHECK(image.pixels[0].r == 1 && image.pixels[3].r == 2 && image.pixels[5].b == 3);
        CHECK(image.pixels[0].opacity == .5f && image.pixels[0].g == 2);
        Pixel(pixels, 2, 1, {0,0,0,0x4000}); // T=2 is invalid, including at the last pixel.
        CHECK(J::Decode({pixels.pixels.data(), pixels.pixels.size()},3,2,91,image) == S::ReadbackFailed);
        CHECK(image.revision == 90 && image.pixels[0].r == 1);
        Pixel(pixels, 2, 1, {0x7c00,0,0,0x3c00}); // +inf is invalid even if output is transparent.
        CHECK(J::Decode({pixels.pixels.data(), pixels.pixels.size()},3,2,91,image) == S::ReadbackFailed);
        Pixel(pixels, 2, 1, {1,0,0,0x3c00}); // Genuine emission without extinction.
        CHECK(J::Decode({pixels.pixels.data(), pixels.pixels.size()},3,2,91,image) == S::Published);
        CHECK(image.pixels[5].r == std::ldexp(1.0f,-24) && image.pixels[5].opacity == 0);
        CHECK(J::ReadbackPitch == 1024 && J::ReadbackBytes == 81920 && J::UploadBytes == 262144);
    }

    void TimelineAndFallback()
    {
        Owner owner;
        CHECK(owner.Initialize({S::MissingPipeline}) == S::MissingPipeline);
        CHECK(owner.Initialize({S::BudgetExceeded}) == S::BudgetExceeded);
        Fake::Storage s;
        CHECK(owner.Initialize({S::Ready, &s}) == S::Ready);
        Pixel(*s, 0,0,{0x3c00,0,0,0x3c00});
        int command = 0;
        auto pack = Payload(100);
        CHECK(owner.Record(&command, pack, Request(1), {1,45}) == S::Recorded);
        CHECK(s->uploads[0] && s->firstUploads[0]);
        CHECK(owner.Poll(100,1) == S::PendingSubmit && s->reads == 0);
        CHECK(!owner.MarkSubmitted(1,{2,45}) && !owner.MarkSubmitted(1,{1,46}));
        CHECK(!owner.Shutdown(100));
        CHECK(owner.MarkSubmitted(1,{1,45}));
        CHECK(!owner.AbandonNeverSubmitted(1,{1,45}));
        CHECK(owner.Poll(44,1) == S::PendingFence && s->reads == 0);
        CHECK(owner.Record(&command, pack, Request(2), {2,46}) == S::Busy && s->records == 1);
        CHECK(owner.Poll(46,1) == S::Published && s->reads == 1);
        CHECK(owner.Displayed().revision == 1 && owner.Displayed().pixels[0].r == 1);
        CHECK(owner.Record(&command, pack, Request(2), {2,46}) == S::Recorded);
        CHECK(!s->uploads[1] && !s->firstUploads[1]);
        CHECK(owner.MarkSubmitted(2,{2,46}));
        CHECK(owner.Poll(46,3) == S::Stale && s->reads == 1 && owner.Displayed().revision == 1);

        auto changed = Payload(101);
        CHECK(owner.Record(&command, changed, Request(3), {3,47}) == S::Recorded);
        CHECK(s->uploads[2] && !s->firstUploads[2]);
        CHECK(!owner.AbandonNeverSubmitted(3,{4,47}));
        CHECK(owner.AbandonNeverSubmitted(3,{3,47}) && owner.Poll(47,3) == S::Idle && s->reads == 1);
        CHECK(owner.Record(&command, changed, Request(4), {4,47}) == S::Recorded);
        CHECK(s->uploads[3] && !s->firstUploads[3]); // Abandoned upload did not update resident revision.
        CHECK(owner.MarkSubmitted(4,{4,47}));
        Pixel(*s, 0,0,{0x7c00,0,0,0x3c00});
        CHECK(owner.Poll(47,4) == S::ReadbackFailed && s->reads == 2 && owner.Displayed().revision == 1);

        s->failRecord = true;
        CHECK(owner.Record(&command, changed, Request(5), {5,48}) == S::RecordFailed);
        CHECK(s->records == 4 && !owner.Busy() && owner.Displayed().revision == 1);
        s->failRecord = false;
        CHECK(owner.Record(&command, changed, Request(5), {5,48}) == S::Recorded);
        CHECK(!s->uploads[4]); // Failed decode didn't invalidate a good physical upload.
        CHECK(owner.MarkSubmitted(5,{5,48}));
        CHECK(!owner.Shutdown(47));
        CHECK(owner.Poll((std::numeric_limits<std::uint64_t>::max)(),5) == S::PendingFence && s->reads == 2);
        s->alive = false;
        CHECK(owner.Poll(48,5) == S::DeviceLost && s->reads == 2 && owner.Displayed().revision == 1);
        CHECK(owner.Shutdown(0));
        CHECK(owner.Displayed().revision == 1);
    }

    void ExecutedWithoutSignal()
    {
        Owner owner;
        Fake::Storage s;
        CHECK(owner.Initialize({S::Ready, &s}) == S::Ready);
        int command = 0;
        auto pack = Payload(10);
        CHECK(owner.Record(&command, pack, Request(1), {1,1}) == S::Recorded);
        CHECK(owner.MarkSubmitted(1,{1,1}));
        CHECK(owner.Poll(1,1) == S::Published && s->reads == 1);
        CHECK(owner.Record(&command, pack, Request(2), {2,2}) == S::Recorded);
        // The list executed, but Present/SignalFrame failed. A later fence
        // value by itself neither identifies the list nor authorizes readback.
        CHECK(owner.Poll(400,2) == S::PendingSubmit && s->reads == 1);
        CHECK(!owner.Shutdown(400));
        CHECK(!owner.DiscardExecutedAfterDrain(2,{3,2}));
        CHECK(owner.DiscardExecutedAfterDrain(2,{2,2}));
        CHECK(!owner.Busy() && owner.Displayed().revision == 1 && s->reads == 1);
        CHECK(owner.Record(&command, pack, Request(3), {3,2}) == S::Unsupported);
        Fake::Storage replacement;
        CHECK(owner.Initialize({S::Ready, &replacement}) == S::Ready);
        CHECK(replacement != s);
        CHECK(owner.Record(&command, pack, Request(3), {3,2}) == S::Recorded);
        CHECK(replacement->uploads[0] && replacement->firstUploads[0]);
        CHECK(owner.MarkSubmitted(3,{3,2}));
        CHECK(!owner.DiscardExecutedAfterDrain(3,{3,2}));
        CHECK(owner.Poll(2,3) == S::Published);
        CHECK(owner.Record(&command, pack, Request(4), {4,3}) == S::Recorded);
        CHECK(!owner.ShutdownAfterGpuIdle(false) && owner.Busy());
        CHECK(owner.ShutdownAfterGpuIdle(true)); // Host proved no possible future command use.
        CHECK(!owner.Busy() && owner.Displayed().revision == 3 && replacement->reads == 1);
    }
    struct BindingCommands
    {
        std::array<unsigned,2> slots{},counts{};
        int* root=nullptr; int* pso=nullptr;
        J::Constants base{};
        J::SparseConstants mask{};
        unsigned constants=0,tables=0;
        void SetComputeRootSignature(int* value){root=value;}
        void SetPipelineState(int* value){pso=value;}
        void SetComputeRootDescriptorTable(unsigned slot,int handle)
        {
            CHECK((slot==1 && handle==11) || (slot==2 && handle==12));++tables;
        }
        void SetComputeRoot32BitConstants(unsigned slot,unsigned n,const void* source,unsigned offset)
        {
            CHECK(!offset && constants<slots.size());
            slots[constants]=slot; counts[constants++]=n;
            if (slot==0 && n==32) std::memcpy(&base,source,sizeof(base));
            else if (slot==3 && n==20) std::memcpy(&mask,source,sizeof(mask));
            else CHECK(false);
        }
    };

    void RecordingSlots()
    {
        int root=1,pso=2;
        J::Constants base;
        CHECK(J::BuildConstants(Payload(1),Request(1),base));
        J::SparseConstants mask;
        CHECK(!mask.Usable(base));
        mask.shapeTag={32,32,32,J::SparseTag}; mask.words[15]=1u;
        CHECK(mask.Usable(base));
        auto malformed=mask; malformed.shapeTag[0]=31;
        CHECK(!malformed.Usable(base));
        BindingCommands old,newer;
        J::BindPass(&old,&root,&pso,11,12,base,nullptr);
        CHECK(old.root==&root && old.pso==&pso && old.constants==1 && old.tables==2);
        CHECK(old.slots[0]==0 && old.counts[0]==32 && std::memcmp(&old.base,&base,sizeof(base))==0);
        J::BindPass(&newer,&root,&pso,11,12,base,&mask);
        CHECK(newer.constants==2 && newer.tables==2 && newer.slots[1]==3 && newer.counts[1]==20);
        CHECK(std::memcmp(&newer.mask,&mask,sizeof(mask))==0 && newer.base.extentSteps[3]==J::SparseTag);
        newer.base.extentSteps[3]=0;
        CHECK(std::memcmp(&newer.base,&base,sizeof(base))==0);
    }

    void SparseResidency()
    {
        namespace M = UnifiedField::FieldOpticalEmptyMask;
        Owner owner;
        Fake::Storage s;
        CHECK(owner.Initialize({S::Ready,&s})==S::Ready);
        int present=1;
        auto a=M::Seal(Payload(100));
        O::PackedTexture other;
        CHECK(O::BakeNebula({}, {32,32,32},100,other)==O::Status::Ok);
        auto b=M::Seal(std::move(other));
        CHECK(a && b && a->Texture().Version()==b->Texture().Version());
        CHECK(M::ForResident(a,a).words!=M::ForResident(b,b).words);
        std::weak_ptr<const M::Artifact> kept=a;
        CHECK(owner.Record(&present,a,Request(1),{1,41})==S::Recorded);
        CHECK(s->uploads[0] && s->firstUploads[0] && s->sparseRecords==1);
        CHECK(s->mask.words==M::ForResident(a,a).words && s->mask.Usable(s->constants));
        CHECK(s->mask.shapeTag[3]==J::SparseTag && s->constants.extentSteps[3]==0);
        a.reset();
        CHECK(!kept.expired() && owner.Poll(90,1)==S::PendingSubmit);
        CHECK(owner.MarkSubmitted(1,{1,41}) && owner.Poll(40,1)==S::PendingFence);
        CHECK(owner.Poll(41,2)==S::Stale && !kept.expired());
        CHECK(owner.Record(&present,b,Request(2),{2,42})==S::Recorded);
        CHECK(s->uploads[1] && !s->firstUploads[1] && s->mask.words==M::ForResident(b,b).words);
        CHECK(!kept.expired() && owner.AbandonNeverSubmitted(2,{2,42}));
        CHECK(!kept.expired());
        CHECK(owner.Record(&present,b,Request(3),{3,42})==S::Recorded && s->uploads[2]);
        CHECK(owner.MarkSubmitted(3,{3,42}) && owner.Poll(42,3)==S::Published && kept.expired());
        CHECK(owner.Record(&present,b,Request(4),{4,43})==S::Recorded && !s->uploads[3]);
        CHECK(owner.MarkSubmitted(4,{4,43}) && owner.Poll(43,4)==S::Published);
        const auto sparse=s->sparseRecords;
        auto unsealed=Payload(100);
        CHECK(owner.Record(&present,unsealed,Request(5),{5,44})==S::Recorded);
        CHECK(s->uploads[4] && s->sparseRecords==sparse);
        CHECK(owner.MarkSubmitted(5,{5,44}) && owner.Poll(44,5)==S::Published);
        CHECK(owner.Record(&present,b,Request(6),{6,45})==S::Recorded && s->uploads[5]);
        CHECK(owner.DiscardExecutedAfterDrain(6,{6,45}) && s->reads==3);
        CHECK(owner.Displayed().revision==5);
    }

}

int main()
{
    ConstantsAndDecode();
    TimelineAndFallback();
    ExecutedWithoutSignal();
    RecordingSlots();
    SparseResidency();
    std::cout << "Field Optical Preview Job: " << checks << " checks passed\n";
}
