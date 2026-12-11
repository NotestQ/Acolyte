#pragma once
#include <Acolyte/patches.h>

namespace sdk::detail {
    struct TaggedPatch {
        TaggedPatch(const char* file, int order, void(*load)());
    };
}
