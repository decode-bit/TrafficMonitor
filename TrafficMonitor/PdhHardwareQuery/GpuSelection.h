#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace GpuSelection
{
    struct Adapter
    {
        std::wstring key;
        std::wstring name;
        std::uint64_t luid{};
        std::uint64_t dedicated{};
    };

    struct Reading
    {
        std::wstring preference;
        std::wstring name;
        std::uint64_t used{};
        std::uint64_t total{};
        bool valid{};
        int Percent() const
        {
            return valid && total ? static_cast<int>(100.0 * used / total + 0.5) : -1;
        }
    };

    // Both "GPU Adapter Memory" and "GPU Engine" embed the same high/low LUID.
    inline bool Matches(const std::wstring& instance, std::uint64_t luid)
    {
        auto pos = instance.find(L"luid_");
        if (pos == std::wstring::npos || (pos && instance[pos - 1] != L'_'))
            return false;
        pos += 5;
        std::uint64_t id{};
        for (int part = 0; part < 2; ++part)
        {
            if (instance.compare(pos, 2, L"0x") != 0)
                return false;
            pos += 2;
            std::uint32_t value{};
            int digits{};
            while (pos < instance.size() && instance[pos] != L'_')
            {
                const auto c = instance[pos++];
                if (++digits > 8)
                    return false;
                if (c >= L'0' && c <= L'9')
                    value = value * 16 + c - L'0';
                else if (c >= L'a' && c <= L'f')
                    value = value * 16 + c - L'a' + 10;
                else if (c >= L'A' && c <= L'F')
                    value = value * 16 + c - L'A' + 10;
                else
                    return false;
            }
            if (!digits || pos == instance.size())
                return false;
            ++pos;
            id = (id << 32) | value;
        }
        return id == luid && instance.compare(pos, 5, L"phys_") == 0 &&
            pos + 5 < instance.size() && instance[pos + 5] >= L'0' && instance[pos + 5] <= L'9';
    }

    template<typename Items>
    bool Sum(const Items& items, std::uint64_t luid, std::uint64_t& bytes)
    {
        bytes = 0;
        bool matched = false;
        for (const auto& item : items)
        {
            if (Matches(item.name, luid) && item.value >= 0 && item.value < 1.0e18)
            {
                bytes += static_cast<std::uint64_t>(item.value);
                matched = true;
            }
        }
        return matched;
    }

    // The factory has already removed software adapters. Never substitute another
    // GPU when a manual selection is disconnected.
    inline const Adapter* Choose(const std::vector<Adapter>& adapters, const std::wstring& key)
    {
        const Adapter* best = nullptr;
        for (const auto& adapter : adapters)
        {
            if (!key.empty())
            {
                if (adapter.key == key)
                    return &adapter;
            }
            else if (!best || adapter.dedicated > best->dedicated)
                best = &adapter;
        }
        return best;
    }
}
