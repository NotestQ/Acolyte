#pragma once
#include "windows.h"
#include "parser.h"
#include <map>
extern std::vector<ModManifest> loadedMods;
extern std::map<std::string, std::string> failedMods;
extern std::string modLoadError;
DWORD WINAPI init();
