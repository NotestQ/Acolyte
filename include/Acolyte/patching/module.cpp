#include "module.h"
#include <algorithm>
#include <string_view>

struct PatchEntry {
    std::string_view file;
    int order;
    void(*load)();
};

static std::vector<PatchEntry>& Entries() {
    static std::vector<PatchEntry> entries;
    return entries;
}

sdk::detail::TaggedPatch::TaggedPatch(const char* file, int order, void(*load)()) {
    Entries().push_back({file, order, load});
}

extern "C" __declspec(dllexport) void __cdecl AcolyteRegisterPatchesV2() {
    auto& entries = Entries();
    std::stable_sort(entries.begin(), entries.end(), [](auto& first, auto& second) {
        if (first.file != second.file) return first.file < second.file;
        return first.order < second.order;
    });
    // Two source files can include the same tagged function from a header
    auto duplicates = std::ranges::unique(entries, [](auto& first, auto& second) {
        return first.file == second.file && first.order == second.order;
    });
    entries.erase(duplicates.begin(), duplicates.end());
    for (auto& entry : entries) entry.load();
}
