#pragma once
#include "PdhQuery.h"
#include "GpuSelection.h"
#include <dxgi.h>
#include <wrl/client.h>

class CGpuMemory
{
public:
    static std::vector<GpuSelection::Adapter> Enumerate();
    GpuSelection::Reading Sample(const std::wstring& preference);
    const GpuSelection::Adapter* Selected() const { return m_selected; }

private:
    class Counter : public CPdhQuery
    {
    public:
        using CPdhQuery::CPdhQuery;
        bool Read(std::uint64_t luid, std::uint64_t& bytes)
        {
            std::vector<CounterValueItem> values;
            return Initialize() && QueryValues(values) && GpuSelection::Sum(values, luid, bytes);
        }
    };

    static std::vector<GpuSelection::Adapter> Enumerate(Microsoft::WRL::ComPtr<IDXGIFactory1>& factory);
    Microsoft::WRL::ComPtr<IDXGIFactory1> m_factory;
    std::vector<GpuSelection::Adapter> m_adapters;
    const GpuSelection::Adapter* m_selected{};
    Counter m_usage{ L"\\GPU Adapter Memory(*)\\Dedicated Usage" };
    Counter m_limit{ L"\\GPU Adapter Memory(*)\\Dedicated Limit" };
};
