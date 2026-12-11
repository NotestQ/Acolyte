#pragma once
#include <Acolyte/exports.h>
#include <Vagante/entities.h>

namespace sdk::Unit {
    ACOLYTE_API void Heal(::Unit& unit, int amount, ::Entity* source = nullptr);
}
