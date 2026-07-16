// SPDX-License-Identifier: GPL-3.0-only

#include "pch.h"

#include "settings.h"

#include "REX/W32/KERNEL32.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <fstream>
#include <optional>

namespace SimpleLoadPlus
{
	namespace
	{
		constexpr auto kDefaultModelPath16x9 = "meshes\\loadscreen_16x9.nif"sv;
		constexpr auto kDefaultModelPath21x9 = "meshes\\loadscreen_21x9.nif"sv;
		constexpr auto kDefaultCustomModelPath = "meshes\\loadscreen_16x9.nif"sv;
		constexpr auto kGeneralSection = "general"sv;
		constexpr auto kLoadScreenModelSection = "loadscreenmodel"sv;
		constexpr auto kTipsSection = "tips"sv;
		constexpr auto kParticlesSection = "particles"sv;
		constexpr auto kLoadCompletionPauseSection = "loadcompletionpause"sv;
		constexpr auto kInputLockSection = "inputlock"sv;
		constexpr std::uint32_t kMaxParticleHideRetries = 10;
		constexpr std::array kDefaultParticleNodeNames{
			"MainMenuEffects"sv,
			"INTMenuFogParticles"sv,
			"GravityEmbers"sv,
			"PCloud02Embers"sv,
			"PCloud02Embers-Emitter"sv,
			"FXAmbGentlyFallingSnow00"sv
		};
		constexpr std::array kDefaultFilteredUserEvents{
			"rotate"sv,
			"look"sv
		};

		template <std::size_t Size>
		std::vector<std::string> ToStringVector(const std::array<std::string_view, Size>& values)
		{
			std::vector<std::string> result;
			result.reserve(values.size());
			for (const auto value : values) {
				result.emplace_back(value);
			}
			return result;
		}

		std::string Trim(std::string value)
		{
			const auto first = std::ranges::find_if_not(value, [](unsigned char ch) {
				return std::isspace(ch) != 0;
			});

			const auto last = std::ranges::find_if_not(value.rbegin(), value.rend(), [](unsigned char ch) {
				return std::isspace(ch) != 0;
			}).base();

			if (first >= last) {
				return {};
			}

			return std::string(first, last);
		}

		std::string ToLower(std::string value)
		{
			std::ranges::transform(value, value.begin(), [](unsigned char ch) {
				return static_cast<char>(std::tolower(ch));
			});
			return value;
		}

		void StripUtf8Bom(std::string& line)
		{
			constexpr std::array<char, 3> bom{ static_cast<char>(0xEF), static_cast<char>(0xBB), static_cast<char>(0xBF) };
			if (line.size() >= bom.size() && std::equal(bom.begin(), bom.end(), line.begin())) {
				line.erase(0, bom.size());
			}
		}

		std::optional<bool> ParseBool(std::string value)
		{
			value = ToLower(Trim(std::move(value)));

			if (value == "1" || value == "true" || value == "yes" || value == "on") {
				return true;
			}

			if (value == "0" || value == "false" || value == "no" || value == "off") {
				return false;
			}

			return std::nullopt;
		}

		std::optional<LoadScreenMode> ParseLoadScreenMode(std::string value)
		{
			value = ToLower(Trim(std::move(value)));

			if (value == "auto") {
				return LoadScreenMode::kAuto;
			}

			if (value == "16x9" || value == "16:9") {
				return LoadScreenMode::k16x9;
			}

			if (value == "21x9" || value == "21:9") {
				return LoadScreenMode::k21x9;
			}

			if (value == "custom") {
				return LoadScreenMode::kCustom;
			}

			if (value == "black") {
				return LoadScreenMode::kBlack;
			}

			return std::nullopt;
		}

		std::optional<std::uint32_t> ParseUInt(std::string value)
		{
			value = Trim(std::move(value));
			if (value.empty()) {
				return std::nullopt;
			}

			std::uint32_t parsed = 0;
			const auto* begin = value.data();
			const auto* end = begin + value.size();
			const auto [ptr, error] = std::from_chars(begin, end, parsed);
			if (error != std::errc{} || ptr != end) {
				return std::nullopt;
			}

			return parsed;
		}

		std::vector<std::string> ParseStringList(std::string value)
		{
			std::vector<std::string> result;
			std::size_t cursor = 0;

			while (cursor <= value.size()) {
				const auto separator = value.find(',', cursor);
				auto item = Trim(value.substr(cursor, separator == std::string::npos ? std::string::npos : separator - cursor));
				if (!item.empty() && std::ranges::find(result, item) == result.end()) {
					result.push_back(std::move(item));
				}

				if (separator == std::string::npos) {
					break;
				}
				cursor = separator + 1;
			}

			return result;
		}

		void ApplyBool(std::string_view key, std::string_view rawValue, bool& target)
		{
			if (const auto parsed = ParseBool(std::string(rawValue))) {
				target = *parsed;
			} else {
				logger::warn(
					"Simple Load+: invalid boolean value for {}='{}' in simpleloadplus.ini; using default {}",
					key,
					rawValue,
					target);
			}
		}

		void ApplyLoadScreenMode(std::string_view key, std::string_view rawValue, LoadScreenMode& target)
		{
			if (const auto parsed = ParseLoadScreenMode(std::string(rawValue))) {
				target = *parsed;
			} else {
				logger::warn(
					"Simple Load+: invalid {}='{}' in simpleloadplus.ini; using Auto",
					key,
					rawValue);
				target = LoadScreenMode::kAuto;
			}
		}

		void ApplyUInt(std::string_view key, std::string_view rawValue, std::uint32_t& target)
		{
			if (const auto parsed = ParseUInt(std::string(rawValue))) {
				target = *parsed;
			} else {
				logger::warn(
					"Simple Load+: invalid integer value for {}='{}' in simpleloadplus.ini; using default {}",
					key,
					rawValue,
					target);
			}
		}

		std::filesystem::path GetDllPath()
		{
			std::wstring buffer(260, L'\0');

			while (buffer.size() <= 32768) {
				const auto length = REX::W32::GetModuleFileNameW(
					REX::W32::GetCurrentModule(),
					buffer.data(),
					static_cast<std::uint32_t>(buffer.size()));

				if (length == 0) {
					break;
				}

				if (length < buffer.size()) {
					return std::filesystem::path(std::wstring(buffer.data(), length));
				}

				buffer.resize(buffer.size() * 2, L'\0');
			}

			logger::warn("Simple Load+: failed to resolve plugin DLL path; falling back to Data-relative INI path");
			return {};
		}

		std::filesystem::path GetIniPath()
		{
			const auto dllPath = GetDllPath();
			if (!dllPath.empty()) {
				return dllPath.parent_path() / L"simpleloadplus.ini";
			}

			return std::filesystem::path(L"Data") / L"SKSE" / L"Plugins" / L"simpleloadplus.ini";
		}

		void ApplySetting(Settings& settings, std::string_view section, std::string key, std::string value)
		{
			key = ToLower(Trim(std::move(key)));
			value = Trim(std::move(value));

			if (section == kGeneralSection && key == "enabled") {
				ApplyBool("Enabled"sv, value, settings.enabled);
			} else if (section == kLoadScreenModelSection && key == "overrideloadscreenmodel") {
				ApplyBool("OverrideLoadScreenModel"sv, value, settings.overrideLoadScreenModel);
			} else if (section == kLoadScreenModelSection && key == "loadscreenmode") {
				ApplyLoadScreenMode("LoadScreenMode"sv, value, settings.loadScreenMode);
			} else if (section == kLoadScreenModelSection && key == "modelpath16x9") {
				settings.modelPath16x9 = value;
			} else if (section == kLoadScreenModelSection && key == "modelpath21x9") {
				settings.modelPath21x9 = value;
			} else if (section == kLoadScreenModelSection && key == "custommodelpath") {
				settings.customModelPath = value;
			} else if (section == kLoadScreenModelSection && key == "normalizetransforms") {
				ApplyBool("NormalizeTransforms"sv, value, settings.normalizeTransforms);
			} else if (section == kLoadScreenModelSection && key == "reapplyonloadingmenuopen") {
				ApplyBool("ReapplyOnLoadingMenuOpen"sv, value, settings.reapplyOnLoadingMenuOpen);
			} else if (section == kTipsSection && key == "disabletips") {
				ApplyBool("DisableTips"sv, value, settings.disableTips);
			} else if (section == kParticlesSection && key == "disableloadingmenuparticles") {
				ApplyBool("DisableLoadingMenuParticles"sv, value, settings.disableLoadingMenuParticles);
			} else if (section == kParticlesSection && key == "particlehideretries") {
				ApplyUInt("ParticleHideRetries"sv, value, settings.particleHideRetries);
			} else if (section == kParticlesSection && key == "particlenodenames") {
				settings.particleNodeNames = ParseStringList(std::move(value));
			} else if (section == kLoadCompletionPauseSection && key == "pauseonloadcomplete") {
				ApplyBool("PauseOnLoadComplete"sv, value, settings.pauseOnLoadComplete);
			} else if (section == kLoadCompletionPauseSection && key == "skipnewgame") {
				ApplyBool("SkipNewGame"sv, value, settings.skipNewGameLoadCompletePause);
			} else if (section == kInputLockSection && key == "lockloadingscreeninput") {
				ApplyBool("LockLoadingScreenInput"sv, value, settings.lockLoadingScreenInput);
			} else if (section == kInputLockSection && key == "disablemousemove") {
				ApplyBool("DisableMouseMove"sv, value, settings.disableMouseMove);
			} else if (section == kInputLockSection && key == "disablethumbsticks") {
				ApplyBool("DisableThumbsticks"sv, value, settings.disableThumbsticks);
			} else if (section == kInputLockSection && key == "filterbyuserevent") {
				ApplyBool("FilterByUserEvent"sv, value, settings.filterByUserEvent);
			} else if (section == kInputLockSection && key == "filtereduserevents") {
				settings.filteredUserEvents = ParseStringList(std::move(value));
			} else if (section == kInputLockSection && key == "inputlockdebuglogging") {
				ApplyBool("InputLockDebugLogging"sv, value, settings.inputLockDebugLogging);
			}
		}

		void Validate(Settings& settings)
		{
			settings.modelPath16x9 = Trim(std::move(settings.modelPath16x9));
			settings.modelPath21x9 = Trim(std::move(settings.modelPath21x9));
			settings.customModelPath = Trim(std::move(settings.customModelPath));
			std::ranges::replace(settings.modelPath16x9, '/', '\\');
			std::ranges::replace(settings.modelPath21x9, '/', '\\');
			std::ranges::replace(settings.customModelPath, '/', '\\');

			if (settings.modelPath16x9.empty()) {
				logger::warn(
					"Simple Load+: ModelPath16x9 is empty in simpleloadplus.ini; using default '{}'",
					kDefaultModelPath16x9);
				settings.modelPath16x9 = std::string(kDefaultModelPath16x9);
			}

			if (settings.modelPath21x9.empty()) {
				logger::warn(
					"Simple Load+: ModelPath21x9 is empty in simpleloadplus.ini; using default '{}'",
					kDefaultModelPath21x9);
				settings.modelPath21x9 = std::string(kDefaultModelPath21x9);
			}

			if (settings.customModelPath.empty()) {
				logger::warn(
					"Simple Load+: CustomModelPath is empty in simpleloadplus.ini; using default '{}'",
					kDefaultCustomModelPath);
				settings.customModelPath = std::string(kDefaultCustomModelPath);
			}

			settings.selectedModelPath = settings.modelPath16x9;

			if (settings.particleHideRetries > kMaxParticleHideRetries) {
				logger::warn(
					"Simple Load+: ParticleHideRetries={} exceeds maximum {}; clamping",
					settings.particleHideRetries,
					kMaxParticleHideRetries);
				settings.particleHideRetries = kMaxParticleHideRetries;
			}

			if (settings.particleNodeNames.empty()) {
				logger::warn("Simple Load+: ParticleNodeNames is empty in simpleloadplus.ini; using defaults");
				settings.particleNodeNames = ToStringVector(kDefaultParticleNodeNames);
			}

			if (settings.filteredUserEvents.empty()) {
				logger::warn("Simple Load+: FilteredUserEvents is empty in simpleloadplus.ini; using defaults");
				settings.filteredUserEvents = ToStringVector(kDefaultFilteredUserEvents);
			}
		}
	}

	Settings LoadSettings()
	{
		Settings settings;
		settings.iniPath = GetIniPath();

		std::ifstream input(settings.iniPath);
		if (!input.is_open()) {
			logger::warn(
				"Simple Load+: simpleloadplus.ini not found at '{}' (using defaults)",
				settings.iniPath.string());
			Validate(settings);
			return settings;
		}

		std::string section;
		std::string line;
		bool        firstLine = true;

		while (std::getline(input, line)) {
			if (firstLine) {
				StripUtf8Bom(line);
				firstLine = false;
			}

			line = Trim(std::move(line));
			if (line.empty() || line.starts_with(';') || line.starts_with('#')) {
				continue;
			}

			if (line.starts_with('[') && line.ends_with(']')) {
				section = ToLower(Trim(line.substr(1, line.size() - 2)));
				continue;
			}

			const auto separator = line.find('=');
			if (separator == std::string::npos) {
				continue;
			}

			ApplySetting(settings, section, line.substr(0, separator), line.substr(separator + 1));
		}

		Validate(settings);
		return settings;
	}
}
