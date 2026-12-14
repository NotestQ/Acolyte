#pragma once
#include <Acolyte/patches.h>
#include <scoped_value.h>
#include <windows.h>

extern thread_local Entity* healingSource;

struct RegisteredPatch {
    sdk::detail::PatchFunction callback;
    sdk::Priority priority;
    HMODULE module;
};

using PatchList = std::vector<RegisteredPatch>;

void LoadGameplayPatches(HMODULE module, std::string name = "Acolyte");
std::shared_ptr<PatchList> GetGameplayPatches(sdk::detail::PatchPoint point);
bool HasGameplayPatches(sdk::detail::PatchPoint prefix, sdk::detail::PatchPoint postfix);

template<class Before, class After, sdk::detail::PatchPoint prefix, sdk::detail::PatchPoint postfix>
bool HasGameplayPatches(sdk::detail::Target<Before, After, prefix, postfix>) {
    return HasGameplayPatches(prefix, postfix);
}

using AddEntityFn = void(__thiscall*)(Level*, const std::shared_ptr<Entity>&);
extern AddEntityFn AddEntity;
bool DropMonsterItem(Level* level, const std::shared_ptr<Entity>& entity, uintptr_t caller, AddEntityFn add);

template<class Event>
void Dispatch(sdk::detail::PatchPoint point, Event& event) {
    auto list = GetGameplayPatches(point);
    if (!list) return;
    for (auto& patch : *list) {
        // Only reference parameters carry edits to the next mod
        auto args = event;
        reinterpret_cast<void(*)(Event&)>(patch.callback)(args);
    }
}

template<class Prefix, class Info>
bool Decide(sdk::detail::PatchPoint point, Info& info) {
    sdk::PatchDecision decision;
    Prefix prefix{info, decision};
    Dispatch(point, prefix);
    return decision.Allowed(true);
}
