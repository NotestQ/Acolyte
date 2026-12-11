#include <gameplay_patches.h>
#include <mod_net.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>

using sdk::detail::PatchFunction;
using sdk::detail::PatchPoint;

static std::array<std::atomic<std::shared_ptr<PatchList>>, size_t(PatchPoint::Count)> patches;
static std::vector<HMODULE> modules;
static std::mutex registration;

static void SortPatches(PatchList& list) {
    std::stable_sort(list.begin(), list.end(), [](auto& first, auto& second) {
        if (first.priority != second.priority) return first.priority < second.priority;
        return std::find(modules.begin(), modules.end(), first.module) < std::find(modules.begin(), modules.end(), second.module);
    });
}

void sdk::detail::AddPatchV2(PatchPoint point, PatchFunction callback, Priority priority) {
    if (!callback || size_t(point) >= patches.size()) return;
    HMODULE module = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(callback), &module);
    std::lock_guard lock(registration);
    auto& entry = patches[size_t(point)];
    auto previous = entry.load();
    auto next = previous ? std::make_shared<PatchList>(*previous) : std::make_shared<PatchList>();
    next->push_back({callback, priority, module});
    SortPatches(*next);
    entry.store(next);
}

void LoadGameplayPatches(HMODULE module, std::string name) {
    {
        std::lock_guard lock(registration);
        if (std::find(modules.begin(), modules.end(), module) != modules.end()) return;
        modules.push_back(module);
        // A mod can register patches while LoadLibrary is still running
        for (auto& entry : patches) {
            if (auto previous = entry.load()) {
                auto next = std::make_shared<PatchList>(*previous);
                SortPatches(*next);
                entry.store(next);
            }
        }
    }
    auto load = reinterpret_cast<void(__cdecl*)()>(GetProcAddress(module, "AcolyteRegisterPatchesV2"));
    if (load) ModNet::RegisterModule(module, std::move(name), load);
}

bool HasGameplayPatches(PatchPoint prefix, PatchPoint postfix) {
    return GetGameplayPatches(prefix) || GetGameplayPatches(postfix);
}

std::shared_ptr<PatchList> GetGameplayPatches(PatchPoint point) {
    return patches[size_t(point)].load();
}
