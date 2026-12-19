#include "pch.h"
#include "fieldmeshbakeservice.h"

namespace UnifiedField::FieldMeshBake
{
    bool NativeBackend::VisitPacked(const Buffer& readback,std::size_t bytes,void* context,Visitor visitor)
    {
        if (!readback || !visitor || !bytes || readback->GetDesc().Width!=bytes)
            return false;
        const D3D12_RANGE readable{0,bytes};
        void* data=nullptr;
        if (FAILED(readback->Map(0,&readable,&data)))
            return false;
        struct Mapping
        {
            ID3D12Resource* resource;
            ~Mapping()
            {
                const D3D12_RANGE noWrites{0,0};
                resource->Unmap(0,&noWrites);
            }
        } mapped{readback.Get()};
        if (!data)
            return false;
        visitor(context,data);
        return true;
    }
}
