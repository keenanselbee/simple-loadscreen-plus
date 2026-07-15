// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include <filesystem>
#include <cstdint>
#include <string>
#include <vector>

namespace SimpleLoadscreenPlus
{
	enum class AspectMode
	{
		kAuto,
		k16x9,
		k21x9,
		kCustom
	};

	struct Settings
	{
		bool enabled = true;
		bool overrideLoadScreenModel = true;
		std::string modelPath16x9 = "meshes\\loadscreen_16x9.nif";
		std::string modelPath21x9 = "meshes\\loadscreen_21x9.nif";
		std::string customModelPath = "meshes\\loadscreen_16x9.nif";
		std::string selectedModelPath = modelPath16x9;
		AspectMode aspectMode = AspectMode::kAuto;
		bool disableTips = true;
		bool normalizeTransforms = false;
		bool reapplyOnLoadingMenuOpen = false;
		bool disableLoadingMenuParticles = true;
		std::uint32_t particleHideRetries = 3;
		std::vector<std::string> particleNodeNames{
			"MainMenuEffects",
			"INTMenuFogParticles",
			"GravityEmbers",
			"PCloud02Embers",
			"PCloud02Embers-Emitter",
			"FXAmbGentlyFallingSnow00"
		};
		bool lockLoadingScreenInput = true;
		bool disableMouseMove = true;
		bool disableThumbsticks = true;
		bool filterByUserEvent = true;
		std::vector<std::string> filteredUserEvents{
			"rotate",
			"look"
		};
		bool inputLockDebugLogging = false;
		std::filesystem::path iniPath;
	};

	Settings LoadSettings();
}
