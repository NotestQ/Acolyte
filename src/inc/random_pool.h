#pragma once
#include <windows.h>
#include <cstdint>
#include <random>
#include <ranges>
#include <vector>

template<class T>
size_t PickWeighted(const std::vector<T>& candidates) {
    static auto random = reinterpret_cast<std::mt19937*>((uintptr_t)GetModuleHandleA(nullptr) + 0x780C00);
    auto weights = candidates | std::views::transform(&T::weight);
    return std::discrete_distribution<size_t>(weights.begin(), weights.end())(*random);
}
