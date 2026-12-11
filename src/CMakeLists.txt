# src/CMakeLists.txt

add_library(Acolyte SHARED
  "sdk/action_patches.cpp" "sdk/status_patches.cpp" "sdk/inventory_patches.cpp"
  "sdk/world_patches.cpp" "sdk/run_patches.cpp" "sdk/shop_patches.cpp" "sdk/monster_patches.cpp" "sdk/bonfire_patches.cpp"
  "sdk/multiplayer/mod_net.cpp" "sdk/extra_storage.cpp" "sdk/multiplayer/session_data.cpp"
  "sdk/patches.cpp" "sdk/damage_patches.cpp" "sdk/equip_patches.cpp"
  "sdk/loadout.cpp" "sdk/spell_patches.cpp" "sdk/absolute_curse.cpp"
  "util/loader_settings.cpp" "sdk/settings.cpp" "sdk/resourcepacks.cpp"
  "version.cpp" "core.cpp" "util/logger.cpp" "util/parser.cpp" "util/sdk_registry.cpp"
  "sdk/playerclass.cpp" "sdk/background.cpp" "sdk/affinity.cpp"
  "sdk/player.cpp" "sdk/extradata.cpp"
  "util/resources.cpp" "util/utils.cpp"
  "sdk/item.cpp" "sdk/game.cpp" "sdk/ui.cpp" "sdk/lobby.cpp"
  "sdk/multiplayer/multiplayer.cpp" "sdk/multiplayer/gameplay.cpp" "sdk/multiplayer/palettes.cpp"
  "sdk/multiplayer/saves.cpp" "sdk/multiplayer/save_selections.cpp" "sdk/multiplayer/storage.cpp" "sdk/multiplayer/protocol.cpp")

include("${CMAKE_SOURCE_DIR}/include/Acolyte/patching.cmake")
acolyte_enable_patches(Acolyte)

# Public headers for consumers
target_include_directories(Acolyte
  PUBLIC
    ${CMAKE_SOURCE_DIR}/include
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/inc
    "${CMAKE_SOURCE_DIR}/lib/minhook"
)

# Link Safetyhook
target_sources(Acolyte
  PRIVATE
    $<TARGET_OBJECTS:safetyhook>
)
target_include_directories(Acolyte PUBLIC ${CMAKE_SOURCE_DIR}/lib/safetyhook)

# Link MinHook
add_library(MinHook STATIC IMPORTED)
set_target_properties(MinHook PROPERTIES
  IMPORTED_LOCATION "${CMAKE_SOURCE_DIR}/lib/minhook/libMinHook.x86.lib"
)
target_link_libraries(Acolyte
  PRIVATE
    MinHook
)

# Exporting
target_compile_definitions(Acolyte PRIVATE ACOLYTE_EXPORTS)
set_target_properties(Acolyte PROPERTIES OUTPUT_NAME "version")
set_property(TARGET Acolyte APPEND PROPERTY LINK_DEPENDS
  "${CMAKE_SOURCE_DIR}/include/Acolyte/patching.cmake"
  "${CMAKE_SOURCE_DIR}/include/Acolyte/patching/generate.py"
  "${CMAKE_SOURCE_DIR}/include/Acolyte/patching/module.h"
  "${CMAKE_SOURCE_DIR}/include/Acolyte/patching/module.cpp")

install(DIRECTORY ${CMAKE_SOURCE_DIR}/include/Acolyte
  DESTINATION include
  FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp" PATTERN "patching.cmake"
  PATTERN "generate.py" PATTERN "module.cpp"
)

add_custom_command(
    TARGET Acolyte
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} --install ${CMAKE_BINARY_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/include"
        "${CMAKE_SOURCE_DIR}/out/release/include"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/lib/safetyhook/safetyhook.hpp"
        "${CMAKE_SOURCE_DIR}/out/release/include/safetyhook.hpp"
)
