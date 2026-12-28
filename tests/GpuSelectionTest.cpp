#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "../TrafficMonitor/PdhHardwareQuery/GpuSelection.h"

namespace
{
    struct SampleItem
    {
        std::wstring name;
        double value{};
    };

    void TestMatches()
    {
        const std::uint64_t luid = 0x000000010002ABCDULL;

        assert(GpuSelection::Matches(L"pid_1234_luid_0x00000001_0x0002abcd_phys_0", luid));
        assert(GpuSelection::Matches(L"luid_0x1_0x2ABCD_phys_12", luid));

        // Reject wrong LUID, malformed prefix/suffix, and overflowed hex segments
        assert(!GpuSelection::Matches(L"pid_1234_luid_0x00000001_0x0002ABCE_phys_0", luid));
        assert(!GpuSelection::Matches(L"xluid_0x00000001_0x0002abcd_phys_0", luid));
        assert(!GpuSelection::Matches(L"luid_00000001_0x0002abcd_phys_0", luid));
        assert(!GpuSelection::Matches(L"luid_0x000000001_0x0002abcd_phys_0", luid));
        assert(!GpuSelection::Matches(L"luid_0x00000001_0x0002abcd_phys_", luid));
        assert(!GpuSelection::Matches(L"luid_0x00000001_0x0002abcd_phys_x", luid));
        assert(!GpuSelection::Matches(L"luid_0x00000001_0x0002abcd_eng_0", luid));
        assert(!GpuSelection::Matches(L"luid_0x00000001_0x0002abcd", luid));
        assert(!GpuSelection::Matches(L"", luid));
    }

    void TestSum()
    {
        const std::uint64_t target = 0x0000000000001234ULL;
        const std::uint64_t other = 0x0000000000009999ULL;

        std::uint64_t bytes = 999;
        const std::vector<SampleItem> items = {
            {L"pid_1_luid_0x0_0x1234_phys_0", 1024.0},
            {L"pid_2_luid_0x0_0x1234_phys_0", 2048.0},
            {L"pid_3_luid_0x0_0x9999_phys_0", 8192.0},   // different GPU
            {L"pid_4_luid_0x0_0x1234_phys_0", -50.0},    // invalid negative
            {L"pid_5_luid_0x0_0x1234_phys_0", 1.5e18},   // out-of-range sentinel
        };
        assert(GpuSelection::Sum(items, target, bytes));
        assert(bytes == 3072ULL);

        assert(GpuSelection::Sum(items, other, bytes));
        assert(bytes == 8192ULL);

        assert(!GpuSelection::Sum(items, 0x000000000000FFFFULL, bytes));
        assert(bytes == 0ULL);

        const std::vector<SampleItem> onlyInvalid = {
            {L"pid_1_luid_0x0_0x1234_phys_0", -1.0},
            {L"pid_2_luid_0x0_0x1234_phys_0", 1.0e18},
        };
        assert(!GpuSelection::Sum(onlyInvalid, target, bytes));
        assert(bytes == 0ULL);
    }

    void TestChoose()
    {
        const std::vector<GpuSelection::Adapter> empty;
        assert(GpuSelection::Choose(empty, L"") == nullptr);
        assert(GpuSelection::Choose(empty, L"igpu") == nullptr);

        const std::vector<GpuSelection::Adapter> adapters = {
            {L"igpu", L"Integrated GPU", 0x1ULL, 512ULL * 1024 * 1024},
            {L"dgpu", L"Discrete GPU", 0x2ULL, 16ULL * 1024 * 1024 * 1024},
        };

        // Empty preference chooses largest dedicated VRAM
        const auto* autoPick = GpuSelection::Choose(adapters, L"");
        assert(autoPick != nullptr && autoPick->key == L"dgpu");

        // Manual preference overrides VRAM size
        const auto* manualPick = GpuSelection::Choose(adapters, L"igpu");
        assert(manualPick != nullptr && manualPick->key == L"igpu");

        // Disconnected manual preference must NOT silently fall back to another GPU
        assert(GpuSelection::Choose(adapters, L"removed-gpu") == nullptr);
    }

    void TestReadingPercent()
    {
        GpuSelection::Reading r;
        assert(r.Percent() == -1);

        r.valid = true;
        r.used = 1;
        r.total = 0;
        assert(r.Percent() == -1);

        r.total = 1000;
        r.used = 0;
        assert(r.Percent() == 0);

        r.used = 494;
        assert(r.Percent() == 49);

        r.used = 495;
        assert(r.Percent() == 50);

        r.used = 1000;
        assert(r.Percent() == 100);
    }
}

int main()
{
    TestMatches();
    TestSum();
    TestChoose();
    TestReadingPercent();
    std::puts("GpuSelectionTest: all assertions passed");
    return 0;
}
