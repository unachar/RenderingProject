#include "rendering/field/fieldmeshdispatch.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace M = UnifiedField::FieldMeshDispatch;
namespace B = UnifiedField::FieldMeshBudget;

static int checks;
static void Expect(bool condition)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr, "mesh dispatch check %d failed\n",checks);
        std::exit(1);
    }
}

int main()
{
    const M::Ticket active{17,98};
    const B::Cells cells{17,2,19}; // 646 cells: 11 ordinary groups, 3 scan blocks.
    M::DispatchCounts dispatch;
    Expect(M::GetDispatchCounts(cells,dispatch) == M::Status::Ready);
    Expect(dispatch.classifierGroups == 11 && dispatch.scanGroups == 3 &&
           dispatch.scanSumsGroups == 1 && dispatch.emitGroups == 11 && dispatch.compactGroups == 11);
    Expect(M::GetDispatchCounts({64,64,64},dispatch) == M::Status::Ready);
    Expect(dispatch.classifierGroups == 4096 && dispatch.scanGroups == 1024);
    Expect(M::GetDispatchCounts({0,0,1},dispatch) == M::Status::InvalidInput);
    Expect(dispatch.classifierGroups == 4096 && dispatch.scanGroups == 1024);

    std::uint32_t total = 999;
    const auto candidates = [&](M::Ticket ticket, std::uint64_t revision, std::uint64_t fence,
                                B::ScanStatusRecord readback, std::uint32_t limit = 301) {
        return M::CheckCandidates(ticket, revision, fence,cells,readback,limit,total);
    };
    const B::ScanStatusRecord completed{0,3,300,1,3};
    Expect(candidates(active,17,97,completed) == M::Status::Pending);
    Expect(candidates(active,18,98,completed) == M::Status::Stale);
    Expect(candidates({0,0},17,99,completed) == M::Status::InvalidInput);
    Expect(total == 999);
    for (B::ScanStatusRecord failure : {B::ScanStatusRecord{0,3,300,1,2},{0,2,300,1,3},
                                        {0,3,300,0,3},{0,4,300,1,3},{0,3,300,2,3},
                                        {8,3,300,1,3},{0,3,7753,1,3}})
    {
        Expect(candidates(active,17,98,failure) == M::Status::InvalidScan);
        Expect(total == 999);
    }
    Expect(candidates(active,17,98,completed,299) == M::Status::BudgetExceeded && total == 999);
    Expect(candidates(active,17,98,completed,7753) == M::Status::InvalidInput && total == 999);
    Expect(candidates(active,17,98,completed,300) == M::Status::Ready && total == 300);
    Expect(candidates(active,17,98,{0,3,0,1,3},0) == M::Status::Empty && total == 0);

    total = 999;
    const auto emitted = [&](B::ValidationStatus validation,B::ScanStatusRecord readback,
                             std::uint32_t count = 300,std::uint64_t fence = 98) {
        return M::CheckEmitted(active,17,fence,cells,validation,readback,count,total);
    };
    const B::ValidationStatus valid{0,646};
    Expect(emitted(valid,completed,300,97) == M::Status::Pending && total == 999);
    Expect(emitted({0,645},completed) == M::Status::InvalidEmission && total == 999);
    Expect(emitted({0,647},completed) == M::Status::InvalidEmission && total == 999);
    Expect(emitted({1,646},completed) == M::Status::InvalidEmission && total == 999);
    Expect(emitted(valid,completed,299) == M::Status::InvalidScan && total == 999);
    Expect(emitted(valid,{0,3,250,1,2}) == M::Status::InvalidScan && total == 999);
    Expect(emitted(valid,completed,0) == M::Status::InvalidInput && total == 999);
    Expect(emitted(valid,{0,3,250,1,3}) == M::Status::Ready && total == 250);
    Expect(emitted(valid,{0,3,0,1,3}) == M::Status::Empty && total == 0);
    std::printf("Field mesh dispatch status: %d checks passed\n",checks);
}
