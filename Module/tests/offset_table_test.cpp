#include "core/roblox/offsets/android_rvas.hpp"

#include <cstdio>
#include <cstring>
#include <string_view>
#include <unordered_set>

int main()
{
    constexpr size_t count = sizeof(kw::port::kAndroidRvas) / sizeof(kw::port::kAndroidRvas[0]);
    if (count < 100)
    {
        std::fprintf(stderr, "offset table looks too small: %zu entries\n", count);
        return 1;
    }

    std::unordered_set<std::string_view> names;
    size_t unset = 0;
    size_t failures = 0;
    for (size_t i = 0; i < count; ++i)
    {
        const auto& entry = kw::port::kAndroidRvas[i];
        if (!entry.name || !entry.name[0])
        {
            std::fprintf(stderr, "entry %zu has no name\n", i);
            ++failures;
            continue;
        }
        if (!names.insert(entry.name).second)
        {
            std::fprintf(stderr, "duplicate offset name: %s\n", entry.name);
            ++failures;
        }
        if (entry.rva == kw::port::kUnset)
        {
            ++unset;
            continue;
        }
        if (entry.rva == 0 || entry.rva >= 0x10000000u)
        {
            std::fprintf(stderr, "suspicious rva for %s: 0x%lx\n", entry.name, static_cast<unsigned long>(entry.rva));
            ++failures;
        }
    }

    if (unset > count / 4)
    {
        std::fprintf(stderr, "too many unset offsets: %zu\n", unset);
        ++failures;
    }
    if (failures)
        return 1;

    std::printf("offset table ok: %zu entries, %zu unset\n", count, unset);
    return 0;
}
