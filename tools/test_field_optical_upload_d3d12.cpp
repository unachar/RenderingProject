// CPU-only SDK-shaped command recording test. Not a Windows or GPU test.
// g++ -std=c++17 -O2 -DNDEBUG -Wall -Wextra -Werror -pedantic -Itools/test_support/field_optical_d3d12 tools/test_field_optical_upload_d3d12.cpp -o /tmp/field-optical-upload
#include "../source/rendering/field/fieldopticaluploadd3d12.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

namespace
{
    namespace U = UnifiedField::FieldOpticalUploadD3D12;
    namespace O = UnifiedField::FieldOpticalTexture;
    using Status = U::Status;
    using UnifiedField::Sample;
    using UnifiedField::Vec3;

    unsigned checks = 0;
    void Check(bool result, const char* message, int line)
    {
        if (!result)
        {
            std::cerr << line << ": " << message << '\n';
            std::exit(1);
        }
        ++checks;
    }
#define CHECK(x) Check(bool(x), #x, __LINE__)

    enum class FootprintFault { None, BadTotal, ShortLastRow, PaddedTotal, LongTotal,
                                BadPitch, ShortPitch, HugePitch, FaultOffset, BadWidth, BadHeight,
                                BadDepth, BadFormat, BadRowSize, BadRows };

    struct Device final : ID3D12Device
    {
        HRESULT health = 0;
        unsigned releases = 0, measurements = 0;
        FootprintFault fault = FootprintFault::None;
        HRESULT GetDeviceRemovedReason() override { return health; }
        unsigned long Release() override { ++releases; return 1; }
        void GetCopyableFootprints(const D3D12_RESOURCE_DESC* d, UINT first, UINT count, UINT64 base,
                                   D3D12_PLACED_SUBRESOURCE_FOOTPRINT* layout, UINT* rows,
                                   UINT64* rowSize, UINT64* total) override
        {
            CHECK(first == 0 && count == 1 && base == 0);
            CHECK(d->Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
            ++measurements;
            *rows = d->Height;
            *rowSize = 8 * d->Width;
            const UINT pitch = (static_cast<UINT>(*rowSize) + 255u) & ~255u;
            *layout = {0, {d->Format, static_cast<UINT>(d->Width), d->Height, d->DepthOrArraySize, pitch}};
            *total = (UINT64(d->Height) * d->DepthOrArraySize - 1) * pitch + *rowSize;
            switch (fault)
            {
            case FootprintFault::None: break;
            case FootprintFault::BadTotal: *total = (std::numeric_limits<UINT64>::max)(); break;
            case FootprintFault::ShortLastRow: --*total; break;
            case FootprintFault::PaddedTotal: *total = UINT64(d->Height) * d->DepthOrArraySize * pitch; break;
            case FootprintFault::LongTotal: *total = 2 * U::MaxStagingBytes; break;
            case FootprintFault::BadPitch: --layout->Footprint.RowPitch; break;
            case FootprintFault::ShortPitch: layout->Footprint.RowPitch = 1; break;
            case FootprintFault::HugePitch: layout->Footprint.RowPitch = 0xfff00000u; break;
            case FootprintFault::FaultOffset: layout->Offset = 512; break;
            case FootprintFault::BadWidth: ++layout->Footprint.Width; break;
            case FootprintFault::BadHeight: ++layout->Footprint.Height; break;
            case FootprintFault::BadDepth: ++layout->Footprint.Depth; break;
            case FootprintFault::BadFormat: layout->Footprint.Format = DXGI_FORMAT_R16_FLOAT; break;
            case FootprintFault::BadRowSize: ++*rowSize; break;
            case FootprintFault::BadRows: ++*rows; break;
            }
        }
    };

    struct Command
    {
        bool barrier = false;
        D3D12_RESOURCE_TRANSITION_BARRIER transition{};
        D3D12_TEXTURE_COPY_LOCATION source{}, dest{};
    };

    struct Recorder final : ID3D12GraphicsCommandList
    {
        std::vector<Command> events;
        void ResourceBarrier(UINT count, const D3D12_RESOURCE_BARRIER* barrier) override
        {
            CHECK(count == 1 && barrier->Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION);
            CHECK(barrier->Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE);
            events.push_back({true, barrier->Transition, {}, {}});
        }
        void CopyTextureRegion(const D3D12_TEXTURE_COPY_LOCATION* dest, UINT x, UINT y, UINT z,
                               const D3D12_TEXTURE_COPY_LOCATION* source, const D3D12_BOX* region) override
        {
            CHECK(x == 0 && y == 0 && z == 0 && region == nullptr);
            events.push_back({false, {}, *source, *dest});
        }
    };

    O::PackedTexture Payload(const std::array<unsigned, 3>& dims)
    {
        O::PackedTexture out;
        const O::Request req{{0, 0, 0}, {double(dims[0] - 1), double(dims[1] - 1), double(dims[2] - 1)}, dims, 987};
        CHECK(O::Build(req, [&](Vec3 p) {
            O::Channels c;
            if (p.x != 0 && p.x < req.maximumMetres.x && p.y != 0 && p.y < req.maximumMetres.y &&
                p.z != 0 && p.z < req.maximumMetres.z)
            {
                const double x = p.x + 2, y = p.y + 3, z = p.z + 5;
                c = {Sample::ExtinctionPerMetre(x + y + z), {Sample::EmissionCoefficient(x * 2),
                    Sample::EmissionCoefficient(y * 3), Sample::EmissionCoefficient(z * 4)}};
            }
            return c;
        }, out) == O::Status::Ok);
        return out;
    }

    struct Fixture
    {
        static constexpr UINT64 Offset = 1024;
        static constexpr UINT64 TightOddBytes = 11u * 256u + 200u;
        static constexpr UINT64 PaddedOddBytes = 12u * 256u;
        static constexpr unsigned char Canary = 0xa7;
        Device device, wrongDevice;
        Device* active = &device;
        Recorder list;
        ID3D12Resource dest, source;
        ID3D12Resource* target = &dest;
        O::PackedTexture payload;
        U::UploadSlice slice;
        D3D12_RESOURCE_STATES before = U::ShaderRead;
        std::vector<unsigned char> mapped;

        explicit Fixture(std::array<unsigned, 3> dimensions = {25, 3, 4}, UINT64 capacity = TightOddBytes)
            : payload(Payload(dimensions)), mapped(Offset + capacity + 29, Canary)
        {
            CHECK(U::Describe(payload, dest.desc) == Status::Ok);
            source.desc = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, Offset + capacity, 1, 1, 1, DXGI_FORMAT_UNKNOWN, {1, 0},
                           D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
            source.heap = D3D12_HEAP_TYPE_UPLOAD;
            list.device = dest.device = source.device = &device;
            slice = {&source, mapped.data() + Offset, static_cast<std::size_t>(capacity), Offset};
        }
        Status Record()
        {
            return U::StageAndRecord(active, &list, payload, slice, target, before);
        }
        void VerifyCopy(D3D12_RESOURCE_STATES state, UINT x, UINT y, UINT z, unsigned pitch) const
        {
            const auto size = list.events.size();
            CHECK(size == (state == D3D12_RESOURCE_STATE_COPY_DEST ? 2 : 3));
            if (size == 3)
            {
                const auto& begin = list.events[0];
                CHECK(begin.barrier && begin.transition.pResource == &dest);
                CHECK(begin.transition.StateBefore == state &&
                      begin.transition.StateAfter == D3D12_RESOURCE_STATE_COPY_DEST);
                CHECK(begin.transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
            }
            const auto& copy = list.events[size - 2];
            CHECK(!copy.barrier && copy.dest.pResource == &dest && copy.source.pResource == &source);
            CHECK(copy.dest.Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX && copy.dest.SubresourceIndex == 0);
            CHECK(copy.source.Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT);
            CHECK(copy.source.PlacedFootprint.Offset == Offset);
            const auto& fp = copy.source.PlacedFootprint.Footprint;
            CHECK(fp.Format == DXGI_FORMAT_R16G16B16A16_FLOAT && fp.Width == x && fp.Height == y && fp.Depth == z);
            CHECK(fp.RowPitch == pitch);
            const auto& end = list.events.back();
            CHECK(end.barrier && end.transition.pResource == &dest);
            CHECK(end.transition.StateBefore == D3D12_RESOURCE_STATE_COPY_DEST &&
                  end.transition.StateAfter == U::ShaderRead);
            CHECK(end.transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
        }
    };

    template<class Alter>
    void Rejected(Status expected, Alter&& alter)
    {
        Fixture f;
        alter(f);
        CHECK(f.Record() == expected);
        CHECK(f.list.events.empty());
        CHECK(std::all_of(f.mapped.begin(), f.mapped.end(), [](unsigned char x) { return x == Fixture::Canary; }));
    }

    void OddVolume()
    {
        Fixture f;
        U::Footprint plan{};
        CHECK(U::Measure(&f.device, f.dest.desc, plan) == Status::Ok);
        CHECK(f.dest.desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D && f.dest.desc.Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN);
        CHECK(f.dest.desc.Flags == D3D12_RESOURCE_FLAG_NONE && f.dest.desc.MipLevels == 1);
        CHECK(f.dest.desc.SampleDesc.Count == 1 && f.dest.desc.SampleDesc.Quality == 0);
        CHECK(plan.placed.Offset == 0 && plan.placed.Footprint.RowPitch == 256 && plan.bytes == Fixture::TightOddBytes);
        CHECK(f.Record() == Status::Ok);
        f.VerifyCopy(U::ShaderRead, 25, 3, 4, 256);
        CHECK(f.device.releases == 3 && f.device.measurements == 2);

        unsigned words = 0;
        for (unsigned iz = 0; iz < 4; ++iz)
            for (unsigned iy = 0; iy < 3; ++iy)
                for (unsigned ix = 0; ix < 25; ++ix)
                {
                    const std::size_t offset = Fixture::Offset + iz * 768 + iy * 256 + ix * 8;
                    const auto& texel = f.payload.Texels()[(iz * 3 + iy) * 25 + ix].rgba;
                    for (unsigned c = 0; c < 4; ++c)
                    {
                        CHECK(f.mapped[offset + 2 * c] == (texel[c] & 255));
                        CHECK(f.mapped[offset + 2 * c + 1] == (texel[c] >> 8));
                        ++words;
                    }
                }
        CHECK(words == 1200);
        for (std::size_t i = 0; i < f.mapped.size(); ++i)
        {
            if (i < Fixture::Offset || i >= Fixture::Offset + Fixture::TightOddBytes ||
                (i - Fixture::Offset) % 256 >= 200)
                CHECK(f.mapped[i] == Fixture::Canary);
        }
        std::cout << "odd 25x3x4 staging=" << plan.bytes << " packed=" << f.payload.Bytes() << " bytes\n";
    }

    void TightVolumeAndNewTexture()
    {
        Fixture f({64, 64, 64}, 2097152);
        f.before = D3D12_RESOURCE_STATE_COPY_DEST;
        CHECK(f.Record() == Status::Ok);
        f.VerifyCopy(D3D12_RESOURCE_STATE_COPY_DEST, 64, 64, 64, 512);
        CHECK(f.payload.Bytes() == U::MaxStagingBytes && f.payload.Bytes() == 2097152);
        CHECK(std::equal(f.mapped.begin() + Fixture::Offset, f.mapped.begin() + Fixture::Offset + 2097152,
                         reinterpret_cast<const unsigned char*>(f.payload.Texels().data())));
        Fixture padding({25, 3, 4}, Fixture::PaddedOddBytes);
        padding.device.fault = FootprintFault::PaddedTotal;
        padding.before = D3D12_RESOURCE_STATE_COMMON;
        CHECK(padding.Record() == Status::Ok);
        padding.VerifyCopy(D3D12_RESOURCE_STATE_COMMON, 25, 3, 4, 256);
        for (std::size_t i = Fixture::Offset + Fixture::TightOddBytes; i < padding.mapped.size(); ++i)
            CHECK(padding.mapped[i] == Fixture::Canary);
    }

    void RejectBadInputsAtomically()
    {
        Fixture f;
        auto preserved = f.dest.desc;
        preserved.Width = 47;
        CHECK(U::Describe({}, preserved) == Status::InvalidPayload && preserved.Width == 47);
        U::Footprint plan{};
        plan.bytes = 54321;
        f.device.fault = FootprintFault::BadWidth;
        CHECK(U::Measure(&f.device, f.dest.desc, plan) == Status::InvalidFootprint && plan.bytes == 54321);
        CHECK(U::StageAndRecord(f.active, nullptr, f.payload, f.slice, f.target, f.before) == Status::InvalidArgument);
        Rejected(Status::InvalidArgument, [](Fixture& v) { v.active = nullptr; });
        Rejected(Status::InvalidArgument, [](Fixture& v) { v.target = nullptr; });
        Rejected(Status::InvalidArgument, [](Fixture& v) { v.slice.resource = nullptr; });
        Rejected(Status::InvalidArgument, [](Fixture& v) { v.slice.mapped = nullptr; });
        Rejected(Status::InvalidArgument, [](Fixture& v) { v.slice.resource = &v.dest; });
        Rejected(Status::InvalidArgument, [](Fixture& v) { v.before = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE; });
        Rejected(Status::InvalidArgument, [](Fixture& v) { v.list.type = D3D12_COMMAND_LIST_TYPE_COMPUTE; });
        Rejected(Status::DeviceRemoved, [](Fixture& v) { v.device.health = -1; });
        Rejected(Status::DeviceMismatch, [](Fixture& v) { v.list.device = &v.wrongDevice; });
        Rejected(Status::DeviceMismatch, [](Fixture& v) { v.dest.device = nullptr; });
        Rejected(Status::DeviceMismatch, [](Fixture& v) { v.source.device = &v.wrongDevice; });
        Rejected(Status::InvalidPayload, [](Fixture& v) { v.payload = {}; });

        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.desc.Width = 26; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.desc.Height = 25; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.desc.DepthOrArraySize = 1; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.desc.MipLevels = 2; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.desc.SampleDesc.Quality = 1; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.desc.SampleDesc.Count = 2; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.desc.Format = DXGI_FORMAT_R16_FLOAT; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.desc.Flags = D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.heap = D3D12_HEAP_TYPE_READBACK; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.dest.heapFailure = true; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.source.desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.source.desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.source.heap = D3D12_HEAP_TYPE_DEFAULT; });
        Rejected(Status::InvalidResource, [](Fixture& v) { v.source.heapFailure = true; });

        Rejected(Status::InvalidStaging, [](Fixture& v) { --v.slice.offset; });
        Rejected(Status::InvalidStaging, [](Fixture& v) { --v.slice.bytes; });
        Rejected(Status::InvalidStaging, [](Fixture& v) { --v.source.desc.Width; });
        Rejected(Status::InvalidStaging, [](Fixture& v) {
            v.slice.offset = (std::numeric_limits<UINT64>::max)() - 511;
            v.source.desc.Width = (std::numeric_limits<UINT64>::max)();
        });
        for (auto fault : {FootprintFault::BadTotal, FootprintFault::ShortLastRow, FootprintFault::LongTotal,
                           FootprintFault::BadPitch, FootprintFault::ShortPitch, FootprintFault::HugePitch,
                           FootprintFault::FaultOffset, FootprintFault::BadWidth, FootprintFault::BadHeight,
                           FootprintFault::BadDepth, FootprintFault::BadFormat,
                           FootprintFault::BadRows, FootprintFault::BadRowSize})
            Rejected(Status::InvalidFootprint, [fault](Fixture& v) { v.device.fault = fault; });
    }
}

int main()
{
    OddVolume();
    TightVolumeAndNewTexture();
    RejectBadInputsAtomically();
    std::cout << checks << " D3D12 optical upload CPU recording checks passed\n";
}
