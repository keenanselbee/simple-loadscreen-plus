// SPDX-License-Identifier: GPL-3.0-only

#include "pch.h"

#include "input_lock.h"
#include "load_completion_pause.h"
#include "settings.h"

#include <cmath>
#include <vector>

namespace
{
	constexpr auto kRuntimeStaticEditorID = "SLP_RuntimeLoadScreenStatic"sv;
	constexpr auto kLoadingMenuOpenReason = "Loading Menu open"sv;
	constexpr auto kLoadingMenuCloseReason = "Loading Menu close"sv;
	constexpr auto kBlackLoadScreenModelPath = "meshes\\loadscreen_black.nif"sv;

	SimpleLoadPlus::Settings g_settings;
	RE::TESObjectSTAT*             g_runtimeStatic = nullptr;
	bool                           g_menuSinkRegistered = false;
	bool                           g_loadingMenuOpen = false;
	std::uint32_t                  g_particleHideGeneration = 0;

	struct ScreenResolution
	{
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		std::string   source;
	};

	struct PatchStats
	{
		std::size_t modelOverridden = 0;
		std::size_t transformsNormalized = 0;
		std::size_t tipsCleared = 0;
		std::size_t skippedNull = 0;
		std::size_t skippedMissingNifData = 0;
	};

	struct HiddenParticleNode
	{
		RE::NiPointer<RE::NiAVObject> node;
		bool                          wasCulled = false;
	};

	struct ParticleHideStats
	{
		std::size_t rootsVisited = 0;
		std::size_t namesChecked = 0;
		std::size_t matched = 0;
		std::size_t newlyHidden = 0;
		std::size_t alreadyTracked = 0;
		std::size_t coveredByTrackedAncestor = 0;
	};

	std::vector<HiddenParticleNode> g_hiddenParticleNodes;

	constexpr std::string_view LoadScreenModeToString(SimpleLoadPlus::LoadScreenMode mode)
	{
		switch (mode) {
		case SimpleLoadPlus::LoadScreenMode::kAuto:
			return "Auto"sv;
		case SimpleLoadPlus::LoadScreenMode::k16x9:
			return "16x9"sv;
		case SimpleLoadPlus::LoadScreenMode::k21x9:
			return "21x9"sv;
		case SimpleLoadPlus::LoadScreenMode::kCustom:
			return "Custom"sv;
		case SimpleLoadPlus::LoadScreenMode::kBlack:
			return "Black"sv;
		default:
			return "Unknown"sv;
		}
	}

	std::string JoinStrings(const std::vector<std::string>& values)
	{
		std::string joined;
		for (const auto& value : values) {
			if (!joined.empty()) {
				joined += ',';
			}
			joined += value;
		}

		return joined;
	}

	void LogSettings(const SimpleLoadPlus::Settings& settings)
	{
		logger::info(
			"Simple Load+: INI path='{}'",
			settings.iniPath.empty() ? "<unknown>" : settings.iniPath.string());
		logger::info(
			"Simple Load+: settings Enabled={} OverrideLoadScreenModel={} LoadScreenMode={} ModelPath16x9='{}' ModelPath21x9='{}' CustomModelPath='{}' DisableTips={} NormalizeTransforms={} ReapplyOnLoadingMenuOpen={}",
			settings.enabled,
			settings.overrideLoadScreenModel,
			LoadScreenModeToString(settings.loadScreenMode),
			settings.modelPath16x9,
			settings.modelPath21x9,
			settings.customModelPath,
			settings.disableTips,
			settings.normalizeTransforms,
			settings.reapplyOnLoadingMenuOpen);
		logger::info(
			"Simple Load+: particle settings DisableLoadingMenuParticles={} ParticleHideRetries={} ParticleNodeNames='{}'",
			settings.disableLoadingMenuParticles,
			settings.particleHideRetries,
			JoinStrings(settings.particleNodeNames));
		logger::info(
			"Simple Load+: load-complete pause settings PauseOnLoadComplete={} SkipNewGame={}",
			settings.pauseOnLoadComplete,
			settings.skipNewGameLoadCompletePause);
		logger::info(
			"Simple Load+: input lock settings LockLoadingScreenInput={} DisableMouseMove={} DisableThumbsticks={} FilterByUserEvent={} FilteredUserEvents='{}' InputLockDebugLogging={}",
			settings.lockLoadingScreenInput,
			settings.disableMouseMove,
			settings.disableThumbsticks,
			settings.filterByUserEvent,
			JoinStrings(settings.filteredUserEvents),
			settings.inputLockDebugLogging);
	}

	bool IsValidResolution(std::uint32_t width, std::uint32_t height)
	{
		return width > 0 && height > 0;
	}

	ScreenResolution DetectScreenResolution()
	{
		const auto screenSize = RE::BSGraphics::Renderer::GetScreenSize();
		if (IsValidResolution(screenSize.width, screenSize.height)) {
			return ScreenResolution{
				screenSize.width,
				screenSize.height,
				"Renderer::GetScreenSize"
			};
		}

		if (const auto* renderWindow = RE::BSGraphics::Renderer::GetCurrentRenderWindow()) {
			if (renderWindow->windowWidth > 0 && renderWindow->windowHeight > 0) {
				return ScreenResolution{
					static_cast<std::uint32_t>(renderWindow->windowWidth),
					static_cast<std::uint32_t>(renderWindow->windowHeight),
					"Renderer::GetCurrentRenderWindow"
				};
			}
		}

		return {};
	}

	void SelectModelPath(SimpleLoadPlus::Settings& settings)
	{
		switch (settings.loadScreenMode) {
		case SimpleLoadPlus::LoadScreenMode::kBlack:
			settings.selectedModelPath = kBlackLoadScreenModelPath;
			logger::info(
				"Simple Load+: load screen mode Black selectedModelPath='{}'",
				settings.selectedModelPath);
			return;
		case SimpleLoadPlus::LoadScreenMode::kCustom:
			settings.selectedModelPath = settings.customModelPath;
			logger::info(
				"Simple Load+: load screen mode Custom selectedModelPath='{}'",
				settings.selectedModelPath);
			return;
		case SimpleLoadPlus::LoadScreenMode::k16x9:
			settings.selectedModelPath = settings.modelPath16x9;
			logger::info(
				"Simple Load+: load screen mode 16x9 selectedModelPath='{}'",
				settings.selectedModelPath);
			return;
		case SimpleLoadPlus::LoadScreenMode::k21x9:
			settings.selectedModelPath = settings.modelPath21x9;
			logger::info(
				"Simple Load+: load screen mode 21x9 selectedModelPath='{}'",
				settings.selectedModelPath);
			return;
		case SimpleLoadPlus::LoadScreenMode::kAuto:
		default:
			break;
		}

		constexpr float kAspect16x9 = 16.0F / 9.0F;
		constexpr float kAspect21x9 = 21.0F / 9.0F;

		const auto resolution = DetectScreenResolution();
		if (!IsValidResolution(resolution.width, resolution.height)) {
			settings.selectedModelPath = settings.modelPath16x9;
			logger::warn(
				"Simple Load+: aspect detection failed; selectedAspect=16x9 selectedModelPath='{}'",
				settings.selectedModelPath);
			return;
		}

		const auto ratio = static_cast<float>(resolution.width) / static_cast<float>(resolution.height);
		const auto distance16x9 = std::fabs(ratio - kAspect16x9);
		const auto distance21x9 = std::fabs(ratio - kAspect21x9);
		const bool use21x9 = distance21x9 < distance16x9;

		const auto selectedAspect = use21x9 ? "21x9"sv : "16x9"sv;
		settings.selectedModelPath = use21x9 ? settings.modelPath21x9 : settings.modelPath16x9;

		logger::info(
			"Simple Load+: aspect detection source={} width={} height={} ratio={:.4f} selectedAspect={} selectedModelPath='{}'",
			resolution.source,
			resolution.width,
			resolution.height,
			ratio,
			selectedAspect,
			settings.selectedModelPath);
	}

	void NormalizeLoadNifData(RE::TESLoadScreen::LoadNIFData& loadNifData)
	{
		loadNifData.initialScale = 1.0F;

		for (auto& value : loadNifData.rotationConstraints) {
			value = 0;
		}

		for (auto& value : loadNifData.rotationOffsetConstraints) {
			value = 0;
		}

		for (auto& value : loadNifData.initialTranslationOffset) {
			value = 0.0F;
		}
	}

	void PatchLoadScreen(RE::TESLoadScreen* loadScreen, PatchStats& stats)
	{
		if (!loadScreen) {
			++stats.skippedNull;
			return;
		}

		if (g_settings.overrideLoadScreenModel) {
			auto* loadNifData = loadScreen->loadNIFData;
			if (!loadNifData) {
				++stats.skippedMissingNifData;
			} else if (g_runtimeStatic) {
				loadNifData->loadNIF = g_runtimeStatic;
				++stats.modelOverridden;

				if (g_settings.normalizeTransforms) {
					NormalizeLoadNifData(*loadNifData);
					++stats.transformsNormalized;
				}
			}
		}

		if (g_settings.disableTips) {
			if (loadScreen->loadingText != "") {
				++stats.tipsCleared;
			}
			loadScreen->loadingText = "";
		}
	}

	void LogPatchStats(std::string_view reason, const PatchStats& stats)
	{
		logger::info(
			"Simple Load+: {} modelOverridden={} transformsNormalized={} tipsCleared={} skippedNull={} skippedMissingNifData={}",
			reason,
			stats.modelOverridden,
			stats.transformsNormalized,
			stats.tipsCleared,
			stats.skippedNull,
			stats.skippedMissingNifData);
	}

	bool CreateRuntimeStatic(RE::TESDataHandler* dataHandler)
	{
		if (g_runtimeStatic) {
			g_runtimeStatic->SetModel(g_settings.selectedModelPath.c_str());
			return true;
		}

		if (!dataHandler) {
			logger::critical("Simple Load+: TESDataHandler is unavailable; cannot create runtime static");
			return false;
		}

		auto* runtimeStatic = RE::IFormFactory::Create<RE::TESObjectSTAT>();
		if (!runtimeStatic) {
			logger::critical("Simple Load+: failed to create runtime TESObjectSTAT");
			return false;
		}

		runtimeStatic->SetFormEditorID(kRuntimeStaticEditorID.data());
		runtimeStatic->SetModel(g_settings.selectedModelPath.c_str());

		const auto generatedFormID = dataHandler->GetNextID();
		runtimeStatic->SetFormID(generatedFormID, false);

		const bool registered = dataHandler->AddFormToDataHandler(runtimeStatic);
		if (!registered) {
			logger::warn(
				"Simple Load+: failed to register runtime static with TESDataHandler; using held pointer only, formID={:08X}",
				runtimeStatic->GetFormID());
		} else {
			logger::info(
				"Simple Load+: registered runtime static editorID='{}' formID={:08X} model='{}'",
				kRuntimeStaticEditorID,
				runtimeStatic->GetFormID(),
				g_settings.selectedModelPath);
		}

		g_runtimeStatic = runtimeStatic;
		return true;
	}

	void PatchAllLoadScreens(std::string_view reason)
	{
		if (!g_settings.enabled || (!g_settings.disableTips && (!g_settings.overrideLoadScreenModel || !g_runtimeStatic))) {
			return;
		}

		auto* dataHandler = RE::TESDataHandler::GetSingleton();
		if (!dataHandler) {
			logger::warn("Simple Load+: TESDataHandler is unavailable during {}", reason);
			return;
		}

		PatchStats stats;
		auto&      loadScreens = dataHandler->GetFormArray<RE::TESLoadScreen>();

		for (auto* loadScreen : loadScreens) {
			PatchLoadScreen(loadScreen, stats);
		}

		LogPatchStats(reason, stats);
	}

	void PatchLoadingMenuScreens(std::string_view reason)
	{
		if (!g_settings.enabled || (!g_settings.disableTips && (!g_settings.overrideLoadScreenModel || !g_runtimeStatic))) {
			return;
		}

		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			logger::debug("Simple Load+: UI singleton unavailable during {}", reason);
			return;
		}

		auto loadingMenu = ui->GetMenu<RE::LoadingMenu>();
		if (!loadingMenu) {
			logger::debug("Simple Load+: Loading Menu unavailable during {}", reason);
			return;
		}

		PatchStats stats;
		auto&      runtimeData = loadingMenu->GetRuntimeData();
		for (auto* loadScreen : runtimeData.loadScreens) {
			PatchLoadScreen(loadScreen, stats);
		}

		LogPatchStats(reason, stats);
	}

	HiddenParticleNode* FindTrackedParticleNode(RE::NiAVObject* node)
	{
		if (!node) {
			return nullptr;
		}

		for (auto& tracked : g_hiddenParticleNodes) {
			if (tracked.node.get() == node) {
				return std::addressof(tracked);
			}
		}

		return nullptr;
	}

	bool HasTrackedParticleAncestor(RE::NiAVObject* node)
	{
		for (auto* parent = node ? node->parent : nullptr; parent; parent = parent->parent) {
			if (FindTrackedParticleNode(parent)) {
				return true;
			}
		}

		return false;
	}

	void HideParticleNode(RE::NiAVObject* node, ParticleHideStats& stats)
	{
		if (!node) {
			return;
		}

		++stats.matched;

		if (HasTrackedParticleAncestor(node)) {
			++stats.coveredByTrackedAncestor;
			return;
		}

		if (FindTrackedParticleNode(node)) {
			node->SetAppCulled(true);
			++stats.alreadyTracked;
			return;
		}

		g_hiddenParticleNodes.push_back(HiddenParticleNode{
			RE::NiPointer<RE::NiAVObject>(node),
			node->GetAppCulled()
		});
		node->SetAppCulled(true);
		++stats.newlyHidden;
	}

	void HideLoadingMenuParticles(std::string_view reason)
	{
		if (!g_settings.enabled || !g_settings.disableLoadingMenuParticles) {
			return;
		}

		auto* sceneManager = RE::UI3DSceneManager::GetSingleton();
		if (!sceneManager) {
			logger::debug("Simple Load+: UI3DSceneManager unavailable during {}", reason);
			return;
		}

		ParticleHideStats stats;
		for (auto& root : sceneManager->menuObjects) {
			auto* rootNode = root.get();
			if (!rootNode) {
				continue;
			}

			++stats.rootsVisited;
			for (const auto& nodeName : g_settings.particleNodeNames) {
				++stats.namesChecked;
				if (auto* node = rootNode->GetObjectByName(RE::BSFixedString(nodeName.c_str()))) {
					HideParticleNode(node, stats);
				}
			}
		}

		logger::info(
			"Simple Load+: {} particle hide rootsVisited={} namesChecked={} matched={} newlyHidden={} alreadyTracked={} coveredByTrackedAncestor={}",
			reason,
			stats.rootsVisited,
			stats.namesChecked,
			stats.matched,
			stats.newlyHidden,
			stats.alreadyTracked,
			stats.coveredByTrackedAncestor);
	}

	void ScheduleParticleHideRetry(std::uint32_t generation, std::uint32_t retry)
	{
		if (retry > g_settings.particleHideRetries) {
			return;
		}

		auto* tasks = SKSE::GetTaskInterface();
		if (!tasks) {
			logger::warn("Simple Load+: SKSE task interface unavailable; particle hide retries were not scheduled");
			return;
		}

		tasks->AddUITask([generation, retry]() {
			if (!g_loadingMenuOpen || generation != g_particleHideGeneration) {
				return;
			}

			const auto reason = "Loading Menu particle retry "s + std::to_string(retry);
			HideLoadingMenuParticles(reason);
			ScheduleParticleHideRetry(generation, retry + 1);
		});
	}

	void BeginLoadingMenuParticleHide()
	{
		if (!g_settings.enabled || !g_settings.disableLoadingMenuParticles) {
			return;
		}

		g_loadingMenuOpen = true;
		++g_particleHideGeneration;
		HideLoadingMenuParticles(kLoadingMenuOpenReason);
		ScheduleParticleHideRetry(g_particleHideGeneration, 1);
	}

	void RestoreLoadingMenuParticles(std::string_view reason)
	{
		if (!g_settings.enabled || !g_settings.disableLoadingMenuParticles) {
			return;
		}

		std::size_t restored = 0;
		for (auto& tracked : g_hiddenParticleNodes) {
			if (auto* node = tracked.node.get()) {
				node->SetAppCulled(tracked.wasCulled);
				++restored;
			}
		}

		logger::info(
			"Simple Load+: {} restored loading menu particle nodes restored={}",
			reason,
			restored);

		g_hiddenParticleNodes.clear();
	}

	void EndLoadingMenuParticleHide()
	{
		if (!g_settings.enabled || !g_settings.disableLoadingMenuParticles) {
			return;
		}

		g_loadingMenuOpen = false;
		++g_particleHideGeneration;
		RestoreLoadingMenuParticles(kLoadingMenuCloseReason);
	}

	class LoadingMenuOpenSink final : public RE::BSTEventSink<RE::MenuOpenCloseEvent>
	{
	public:
		static LoadingMenuOpenSink* GetSingleton()
		{
			static LoadingMenuOpenSink singleton;
			return std::addressof(singleton);
		}

		RE::BSEventNotifyControl ProcessEvent(
			const RE::MenuOpenCloseEvent* event,
			RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
			override
		{
			if (event) {
				SimpleLoadPlus::LoadCompletionPause::OnMenuOpenClose(*event);
			}

			if (!event || event->menuName != RE::LoadingMenu::MENU_NAME) {
				return RE::BSEventNotifyControl::kContinue;
			}

			if (event->opening) {
				if (g_settings.reapplyOnLoadingMenuOpen) {
					PatchAllLoadScreens(kLoadingMenuOpenReason);
					PatchLoadingMenuScreens(kLoadingMenuOpenReason);
				}
				SimpleLoadPlus::LoadCompletionPause::OnLoadingMenuOpen();
				BeginLoadingMenuParticleHide();
			} else {
				if (!SimpleLoadPlus::LoadCompletionPause::OnLoadingMenuClose()) {
					return RE::BSEventNotifyControl::kStop;
				}
				EndLoadingMenuParticleHide();
			}

			return RE::BSEventNotifyControl::kContinue;
		}

	private:
		LoadingMenuOpenSink() = default;
		~LoadingMenuOpenSink() override = default;
	};

	void RegisterLoadingMenuSink()
	{
		if (g_menuSinkRegistered ||
			(!g_settings.reapplyOnLoadingMenuOpen && !g_settings.disableLoadingMenuParticles && !g_settings.pauseOnLoadComplete)) {
			return;
		}

		auto* ui = RE::UI::GetSingleton();
		if (!ui) {
			logger::warn("Simple Load+: UI singleton unavailable; Loading Menu event sink was not registered");
			return;
		}

		ui->AddEventSink(LoadingMenuOpenSink::GetSingleton());
		g_menuSinkRegistered = true;
		logger::info("Simple Load+: registered Loading Menu event sink");
	}

	void OnDataLoaded()
	{
		g_settings = SimpleLoadPlus::LoadSettings();
		LogSettings(g_settings);

		if (!g_settings.enabled) {
			logger::info("Simple Load+: disabled by INI");
			return;
		}

		if (g_settings.overrideLoadScreenModel) {
			SelectModelPath(g_settings);

			auto* dataHandler = RE::TESDataHandler::GetSingleton();
			if (!CreateRuntimeStatic(dataHandler)) {
				logger::warn("Simple Load+: model override disabled for this session because runtime static creation failed");
				g_settings.overrideLoadScreenModel = false;
			}
		} else {
			logger::info("Simple Load+: load screen model override disabled by INI");
		}

		PatchAllLoadScreens("DataLoaded"sv);
		RegisterLoadingMenuSink();
		SimpleLoadPlus::LoadCompletionPause::Install(g_settings);
		SimpleLoadPlus::InputLock::Install(g_settings);
	}

	void SKSEMessageHandler(SKSE::MessagingInterface::Message* message)
	{
		if (!message) {
			return;
		}

		if (message->type == SKSE::MessagingInterface::kDataLoaded) {
			OnDataLoaded();
		} else if (message->type == SKSE::MessagingInterface::kNewGame) {
			SimpleLoadPlus::LoadCompletionPause::OnNewGame();
		}
	}
}

extern "C" DLLEXPORT bool SKSEAPI SKSEPlugin_Load(const SKSE::LoadInterface* skse)
{
	REL::Module::reset();

	SKSE::Init(skse);

	logger::info("{} v{}"sv, Plugin::NAME, Plugin::VERSION.string());

	auto* messaging = SKSE::GetMessagingInterface();
	if (!messaging) {
		logger::critical("Simple Load+: failed to load messaging interface");
		return false;
	}

	if (!messaging->RegisterListener("SKSE", SKSEMessageHandler)) {
		logger::critical("Simple Load+: failed to register SKSE message listener");
		return false;
	}

	return true;
}
