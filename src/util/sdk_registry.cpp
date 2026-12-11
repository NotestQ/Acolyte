#include "sdk_registry.h"
#include <mutex>
#include <vector>

static std::vector<void(*)()>& SDKFunctions() {
	// SDK_REGISTER can run before a global vector has been constructed
	static std::vector<void(*)()> functions;
	return functions;
}

bool sdk_register(void(*fn)()) {
	static std::mutex g_sdk_mutex;
	std::lock_guard lock(g_sdk_mutex);
	SDKFunctions().push_back(fn);
	return true;
}

void InitAllSDKComponents() {
	for (auto func : SDKFunctions()) {
		func();
	}
}

