#pragma once
#include <cstdint>
#include <string_view>

struct Fnv64 {
    uint64_t value = 14695981039346656037ull;

    void Add(uint64_t number) { value = (value ^ number) * 1099511628211ull; }
    void Add(std::string_view bytes) {
        for (unsigned char byte : bytes) Add(byte);
    }
};
