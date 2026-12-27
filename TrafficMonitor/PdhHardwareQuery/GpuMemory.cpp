#include "stdafx.h"
#include "GpuMemory.h"
#include <map>

#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;

std::vector<GpuSelection::Adapter> CGpuMemory::Enumerate()
{
    ComPtr<IDXGIFactory1> factory;
    return Enumerate(factory);
}

std::vector<GpuSelection::Adapter> CGpuMemory::Enumerate(ComPtr<IDXGIFactory1>& factory)
{
    std::vector<GpuSelection::Adapter> adapters;
    factory.Reset();
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))))
        return adapters;

    std::map<std::wstring, unsigned> occurrences;
    for (UINT index = 0; ; ++index)
    {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(index, adapter.GetAddressOf())))
            break;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            continue;

        // LUIDs can change after reboot. Persist PCI identity and duplicate ordinal.
        CString pci;
        pci.Format(L"%04X-%04X-%08X-%02X", desc.VendorId, desc.DeviceId, desc.SubSysId, desc.Revision);
        const auto ordinal = ++occurrences[pci.GetString()];
        GpuSelection::Adapter entry;
        entry.key = std::wstring(pci.GetString()) + L"-" + std::to_wstring(ordinal);
        entry.name = desc.Description;
        if (ordinal > 1)
            entry.name += L" #" + std::to_wstring(ordinal);
        entry.luid = (static_cast<std::uint64_t>(desc.AdapterLuid.HighPart) << 32) | desc.AdapterLuid.LowPart;
        entry.dedicated = desc.DedicatedVideoMemory;
        adapters.push_back(entry);
    }
    return adapters;
}

GpuSelection::Reading CGpuMemory::Sample(const std::wstring& preference)
{
    GpuSelection::Reading result;
    result.preference = preference;
    if (!m_factory || !m_factory->IsCurrent())
    {
        m_adapters = Enumerate(m_factory);
        // On 32-bit builds DXGI may truncate memory sizes. Prefer the matching PDH limit.
        for (auto& adapter : m_adapters)
        {
            std::uint64_t limit{};
            if (m_limit.Read(adapter.luid, limit) && limit)
                adapter.dedicated = limit;
#ifndef _WIN64
            else if (adapter.dedicated >= 0xff000000ULL)
                adapter.dedicated = 0;
#endif
        }
    }
    m_selected = GpuSelection::Choose(m_adapters, preference);
    if (m_selected)
    {
        result.name = m_selected->name;
        result.total = m_selected->dedicated;
        result.valid = result.total && m_usage.Read(m_selected->luid, result.used);
    }
    return result;
}
