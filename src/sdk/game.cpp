#include <Acolyte/game.h>
#include <Acolyte/settings.h>
#include <Acolyte/utils.h>
#include <Vagante/client.h>
#include <Acolyte/logger.h>
#include <sdk_registry.h>
#include <safetyhook.hpp>

static Logger gameLogger("Acolyte");
static const uintptr_t moduleBaseAddress = (uintptr_t)GetModuleHandleA(NULL);

sdk::Game::HandleInputFn pOriginalHandleInput = nullptr;
using InputStepFn = void(__thiscall*)(Input* inputThis);
static InputStepFn StepInput = reinterpret_cast<InputStepFn>(moduleBaseAddress + 0x1FC4E0);
void __fastcall handleInputDetour(Client* clientThis, void*) {
	if (sdk::Settings::IsOpen()) {
		// Still update the input, the settings menu reads it after Client::step
		StepInput(clientThis->input);
		return;
	}
	//sdk::Game::HandleDebugInput(clientThis, NULL);
	pOriginalHandleInput(clientThis, NULL);
}

namespace sdk::Game {
	HandleInputFn HandleInput = nullptr;
	HandleDebugInputFn HandleDebugInput = nullptr;

	void InitGame() {
		HandleInput = reinterpret_cast<HandleInputFn>(moduleBaseAddress + 0x150EA0);
		HandleDebugInput = reinterpret_cast<HandleDebugInputFn>(moduleBaseAddress + 0x151A50);

		Utils::CreateHook(reinterpret_cast<void**>(HandleInput), &handleInputDetour, reinterpret_cast<void**>(&pOriginalHandleInput));
	}

	SDK_REGISTER(InitGame);
}
