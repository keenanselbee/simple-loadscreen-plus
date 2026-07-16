// SPDX-License-Identifier: GPL-3.0-only

#include "pch.h"

#include "load_completion_pause.h"

#include <array>

namespace SimpleLoadPlus::LoadCompletionPause
{
	namespace
	{
		constexpr auto kFaderMenuName = "Fader Menu"sv;
		constexpr std::size_t kMaxDeferredCloseRequests = 2;
		constexpr std::uint32_t kReleaseBlackFrameCount = 2;

		struct RuntimeSettings
		{
			bool enabled = false;
			bool skipNewGame = true;
		};

		enum class DeferredMenu
		{
			kLoading,
			kFader
		};

		struct DeferredCloseRequest
		{
			DeferredMenu        menu = DeferredMenu::kLoading;
			RE::UI_MESSAGE_TYPE type = RE::UI_MESSAGE_TYPE::kHide;
		};

		struct HiddenMistNode
		{
			RE::NiPointer<RE::NiAVObject> node;
			bool                          wasCulled = false;
		};

		bool PushMessageHook(RE::BSTCommonStaticMessageQueue<RE::UIMessage*, RE::UIMessageQueue::kPoolSize>* messageQueue, RE::UIMessage** message);
		RE::UI_MESSAGE_RESULTS LoadingMenuProcessMessageHook(RE::LoadingMenu* loadingMenu, RE::UIMessage& message);
		void LoadingMenuAdvanceMovieHook(RE::LoadingMenu* loadingMenu, float interval, std::uint32_t currentTime);
		void MistMenuAdvanceMovieHook(RE::MistMenu* mistMenu, float interval, std::uint32_t currentTime);
		void MistMenuPostDisplayHook(RE::MistMenu* mistMenu);
		void FaderMenuAdvanceMovieHook(RE::FaderMenu* faderMenu, float interval, std::uint32_t currentTime);
		void FaderMenuPostDisplayHook(RE::FaderMenu* faderMenu);

		RuntimeSettings                                            g_settings;
		bool                                                       g_installed = false;
		bool                                                       g_loadingMenuOpen = false;
		bool                                                       g_waitingForInput = false;
		bool                                                       g_releaseQueued = false;
		bool                                                       g_loadingCloseObserved = false;
		bool                                                       g_releaseTransitionActive = false;
		bool                                                       g_releaseMistCloseObserved = false;
		bool                                                       g_releaseFaderCloseObserved = false;
		bool                                                       g_releaseFaderCloseQueued = false;
		std::uint32_t                                              g_releaseBlackFramesRemaining = 0;
		bool                                                       g_replayingDeferredCloseRequests = false;
		bool                                                       g_faderBackgroundForced = false;
		float                                                      g_previousFaderBackgroundAlpha = 0.0F;
		bool                                                       g_skipNextNewGamePause = false;
		bool                                                       g_skipCurrentLoadingMenuPause = false;
		bool                                                       g_mistAdvanceSuppressedLogged = false;
		bool                                                       g_mistPostDisplaySuppressedLogged = false;
		bool                                                       g_mistSceneHiddenLogged = false;
		bool                                                       g_faderAdvanceSuppressedLogged = false;
		bool                                                       g_loadingMenuRootHiddenLogged = false;
		std::array<HiddenMistNode, 2>                               g_hiddenMistNodes;
		std::size_t                                                g_hiddenMistNodeCount = 0;
		std::array<DeferredCloseRequest, kMaxDeferredCloseRequests> g_deferredCloseRequests;
		std::size_t                                                g_deferredCloseRequestCount = 0;
		REL::Relocation<decltype(&PushMessageHook)>                g_originalPushMessage;
		REL::Relocation<decltype(&LoadingMenuProcessMessageHook)>  g_originalLoadingMenuProcessMessage;
		REL::Relocation<decltype(&LoadingMenuAdvanceMovieHook)>    g_originalLoadingMenuAdvanceMovie;
		REL::Relocation<decltype(&MistMenuAdvanceMovieHook)>       g_originalMistMenuAdvanceMovie;
		REL::Relocation<decltype(&MistMenuPostDisplayHook)>        g_originalMistMenuPostDisplay;
		REL::Relocation<decltype(&FaderMenuAdvanceMovieHook)>      g_originalFaderMenuAdvanceMovie;
		REL::Relocation<decltype(&FaderMenuPostDisplayHook)>       g_originalFaderMenuPostDisplay;

		std::string_view GetMenuName(DeferredMenu menu)
		{
			switch (menu) {
			case DeferredMenu::kLoading:
				return RE::LoadingMenu::MENU_NAME;
			case DeferredMenu::kFader:
				return kFaderMenuName;
			default:
				return "<unknown>"sv;
			}
		}

		RE::BSFixedString GetMenuFixedString(DeferredMenu menu)
		{
			const auto name = GetMenuName(menu);
			return RE::BSFixedString(name.data());
		}

		std::string_view GetMessageTypeName(RE::UI_MESSAGE_TYPE messageType)
		{
			switch (messageType) {
			case RE::UI_MESSAGE_TYPE::kHide:
				return "kHide"sv;
			case RE::UI_MESSAGE_TYPE::kForceHide:
				return "kForceHide"sv;
			default:
				return "<other>"sv;
			}
		}

		bool IsCloseMessageType(RE::UI_MESSAGE_TYPE messageType)
		{
			return messageType == RE::UI_MESSAGE_TYPE::kHide || messageType == RE::UI_MESSAGE_TYPE::kForceHide;
		}

		bool TryGetDeferredCloseMenu(const RE::UIMessage* message, DeferredMenu& menu)
		{
			if (!message || !message->type) {
				return false;
			}

			if (!IsCloseMessageType(*message->type)) {
				return false;
			}

			if (message->menu == RE::LoadingMenu::MENU_NAME) {
				menu = DeferredMenu::kLoading;
				return true;
			}

			const auto* menuName = message->menu.c_str();
			if (menuName && std::string_view(menuName) == kFaderMenuName) {
				menu = DeferredMenu::kFader;
				return true;
			}

			return false;
		}

		RE::LoadingMenu* GetLoadingMenu()
		{
			auto* ui = RE::UI::GetSingleton();
			if (!ui) {
				return nullptr;
			}

			return ui->GetMenu<RE::LoadingMenu>().get();
		}

		RE::GFxMovieView* GetFaderMovie(RE::FaderMenu* faderMenu = nullptr)
		{
			if (faderMenu && faderMenu->uiMovie) {
				return faderMenu->uiMovie.get();
			}

			auto* ui = RE::UI::GetSingleton();
			if (!ui) {
				return nullptr;
			}

			return ui->GetMovieView(kFaderMenuName).get();
		}

		void ForceFaderBackgroundBlack(RE::FaderMenu* faderMenu = nullptr)
		{
			auto* movie = GetFaderMovie(faderMenu);
			if (!movie) {
				return;
			}

			if (!g_faderBackgroundForced) {
				g_previousFaderBackgroundAlpha = movie->GetBackgroundAlpha();
				g_faderBackgroundForced = true;
				logger::info("Simple Load+: forcing Fader Menu movie background black during load-complete release");
			}

			RE::GColor black{};
			black.colorData.channels.alpha = 0xFF;
			movie->SetBackgroundColor(black);
			movie->SetBackgroundAlpha(1.0F);
		}

		void RestoreFaderBackground()
		{
			if (!g_faderBackgroundForced) {
				return;
			}

			if (auto* movie = GetFaderMovie()) {
				movie->SetBackgroundAlpha(g_previousFaderBackgroundAlpha);
			}

			g_faderBackgroundForced = false;
			g_previousFaderBackgroundAlpha = 0.0F;
		}

		void SetLoadingMenuRootVisible(RE::LoadingMenu* loadingMenu, bool visible)
		{
			if (!loadingMenu) {
				return;
			}

			auto& root = loadingMenu->GetRuntimeData().root;
			if (root.IsUndefined() || root.IsNull()) {
				return;
			}

			RE::GFxValue::DisplayInfo displayInfo;
			displayInfo.SetVisible(visible);
			const bool displayInfoSet = root.SetDisplayInfo(displayInfo);
			const bool memberSet = root.SetMember("_visible", RE::GFxValue(visible));

			if (!displayInfoSet && !memberSet) {
				logger::debug("Simple Load+: failed to set Loading Menu SWF root visibility to {}", visible);
			}
		}

		void ClearDeferredCloseRequests()
		{
			g_deferredCloseRequestCount = 0;
		}

		void RestoreHiddenMistScene()
		{
			for (std::size_t index = 0; index < g_hiddenMistNodeCount; ++index) {
				auto& hiddenNode = g_hiddenMistNodes[index];
				if (auto* node = hiddenNode.node.get()) {
					node->SetAppCulled(hiddenNode.wasCulled);
				}
			}
			g_hiddenMistNodeCount = 0;
		}

		void ResetWaitingState()
		{
			RestoreFaderBackground();
			RestoreHiddenMistScene();
			g_waitingForInput = false;
			g_releaseQueued = false;
			g_loadingCloseObserved = false;
			g_releaseTransitionActive = false;
			g_releaseMistCloseObserved = false;
			g_releaseFaderCloseObserved = false;
			g_releaseFaderCloseQueued = false;
			g_releaseBlackFramesRemaining = 0;
			g_replayingDeferredCloseRequests = false;
			g_mistAdvanceSuppressedLogged = false;
			g_mistPostDisplaySuppressedLogged = false;
			g_mistSceneHiddenLogged = false;
			g_faderAdvanceSuppressedLogged = false;
			g_loadingMenuRootHiddenLogged = false;
			ClearDeferredCloseRequests();
		}

		bool IsBlackPauseActive()
		{
			return g_waitingForInput || g_releaseTransitionActive;
		}

		bool IsMenuOpen(std::string_view menuName)
		{
			auto* ui = RE::UI::GetSingleton();
			return ui && ui->IsMenuOpen(menuName);
		}

		bool IsFaderMenuName(const RE::BSFixedString& menuName)
		{
			const auto* menuNameText = menuName.c_str();
			return menuNameText && std::string_view(menuNameText) == kFaderMenuName;
		}

		void FinishReleaseAfterMenuClose(std::string_view menuName)
		{
			if (!g_settings.enabled || !g_releaseTransitionActive) {
				return;
			}

			logger::info("Simple Load+: finishing load-complete black pause after {} close", menuName);
			ResetWaitingState();
		}

		void HideMistNode(RE::NiAVObject* node)
		{
			if (!node) {
				return;
			}

			for (std::size_t index = 0; index < g_hiddenMistNodeCount; ++index) {
				if (g_hiddenMistNodes[index].node.get() == node) {
					node->SetAppCulled(true);
					return;
				}
			}

			if (g_hiddenMistNodeCount >= g_hiddenMistNodes.size()) {
				return;
			}

			g_hiddenMistNodes[g_hiddenMistNodeCount++] = HiddenMistNode{
				RE::NiPointer<RE::NiAVObject>(node),
				node->GetAppCulled()
			};
			node->SetAppCulled(true);
		}

		void HideMistScene(RE::MistMenu* mistMenu)
		{
			if (!mistMenu) {
				return;
			}

			auto& runtimeData = mistMenu->GetRuntimeData();
			HideMistNode(runtimeData.loadScreenModel.get());
			HideMistNode(runtimeData.mistModel.get());

			if (!g_mistSceneHiddenLogged) {
				logger::info("Simple Load+: hiding Mist Menu 3D scene during load-complete black pause");
				g_mistSceneHiddenLogged = true;
			}
		}

		void HideLoadingMenuRoot(RE::LoadingMenu* loadingMenu)
		{
			SetLoadingMenuRootVisible(loadingMenu, false);
			if (!g_loadingMenuRootHiddenLogged) {
				logger::info("Simple Load+: hiding Loading Menu SWF root during load-complete pause");
				g_loadingMenuRootHiddenLogged = true;
			}
		}

		bool HasDeferredClose(DeferredMenu menu)
		{
			for (std::size_t index = 0; index < g_deferredCloseRequestCount; ++index) {
				if (g_deferredCloseRequests[index].menu == menu) {
					return true;
				}
			}

			return false;
		}

		RE::UI_MESSAGE_TYPE GetDeferredCloseType(DeferredMenu menu)
		{
			for (std::size_t index = 0; index < g_deferredCloseRequestCount; ++index) {
				const auto& request = g_deferredCloseRequests[index];
				if (request.menu == menu) {
					return request.type;
				}
			}

			return RE::UI_MESSAGE_TYPE::kHide;
		}

		void RecordDeferredClose(DeferredMenu menu, RE::UI_MESSAGE_TYPE messageType)
		{
			for (std::size_t index = 0; index < g_deferredCloseRequestCount; ++index) {
				auto& request = g_deferredCloseRequests[index];
				if (request.menu != menu) {
					continue;
				}

				if (messageType == RE::UI_MESSAGE_TYPE::kForceHide && request.type != RE::UI_MESSAGE_TYPE::kForceHide) {
					request.type = messageType;
					logger::info(
						"Simple Load+: upgraded deferred {} close to {}",
						GetMenuName(menu),
						GetMessageTypeName(messageType));
				}
				return;
			}

			if (g_deferredCloseRequestCount >= g_deferredCloseRequests.size()) {
				logger::warn(
					"Simple Load+: deferred close request list full; dropping {} {}",
					GetMenuName(menu),
					GetMessageTypeName(messageType));
				return;
			}

			g_deferredCloseRequests[g_deferredCloseRequestCount++] = DeferredCloseRequest{
				menu,
				messageType
			};

			if (menu == DeferredMenu::kFader) {
				logger::info(
					"Simple Load+: deferred {} {} during load-complete black pause",
					GetMenuName(menu),
					GetMessageTypeName(messageType));
			} else {
				logger::info(
					"Simple Load+: deferred {} {} until load-complete input",
					GetMenuName(menu),
					GetMessageTypeName(messageType));
			}
		}

		void EnsureLoadingMenuCloseRequest()
		{
			if (!HasDeferredClose(DeferredMenu::kLoading)) {
				RecordDeferredClose(DeferredMenu::kLoading, RE::UI_MESSAGE_TYPE::kHide);
			}
		}

		bool QueueLoadingCloseRequest()
		{
			auto* queue = RE::UIMessageQueue::GetSingleton();
			if (!queue) {
				logger::warn("Simple Load+: UI message queue unavailable; cannot release paused Loading Menu");
				return false;
			}

			EnsureLoadingMenuCloseRequest();

			g_replayingDeferredCloseRequests = true;
			queue->AddMessage(GetMenuFixedString(DeferredMenu::kLoading), GetDeferredCloseType(DeferredMenu::kLoading), nullptr);
			g_replayingDeferredCloseRequests = false;
			return true;
		}

		bool QueueDeferredFaderCloseRequest()
		{
			if (!HasDeferredClose(DeferredMenu::kFader)) {
				return true;
			}

			auto* queue = RE::UIMessageQueue::GetSingleton();
			if (!queue) {
				logger::warn("Simple Load+: UI message queue unavailable; cannot release paused Fader Menu");
				return false;
			}

			g_replayingDeferredCloseRequests = true;
			if (HasDeferredClose(DeferredMenu::kFader)) {
				queue->AddMessage(GetMenuFixedString(DeferredMenu::kFader), GetDeferredCloseType(DeferredMenu::kFader), nullptr);
			}
			g_replayingDeferredCloseRequests = false;
			return true;
		}

		void QueueReleaseFaderCloseAfterBlackFrame()
		{
			if (!g_releaseTransitionActive || g_releaseFaderCloseQueued || !HasDeferredClose(DeferredMenu::kFader)) {
				return;
			}

			if (g_releaseBlackFramesRemaining > 0) {
				--g_releaseBlackFramesRemaining;
				return;
			}

			if (QueueDeferredFaderCloseRequest()) {
				g_releaseFaderCloseQueued = true;
				logger::info("Simple Load+: replayed deferred Fader Menu close after black handoff frame");
			}
		}

		void ConsumeButtonEvent(RE::ButtonEvent& buttonEvent)
		{
			auto& runtimeData = buttonEvent.GetRuntimeData();
			runtimeData.value = 0.0F;
			runtimeData.heldDownSecs = 0.0F;
		}

		bool TryReleaseFromInput(RE::InputEvent* const* events)
		{
			for (auto* event = events ? *events : nullptr; event; event = event->next) {
				if (event->GetEventType() != RE::INPUT_EVENT_TYPE::kButton) {
					continue;
				}

				auto* buttonEvent = static_cast<RE::ButtonEvent*>(event);
				if (!buttonEvent || !buttonEvent->IsDown()) {
					continue;
				}

				ConsumeButtonEvent(*buttonEvent);
				if (g_releaseQueued) {
					return true;
				}

				g_releaseQueued = true;
				if (auto* tasks = SKSE::GetTaskInterface()) {
					tasks->AddUITask([]() {
						if (!g_settings.enabled || !g_waitingForInput) {
							g_releaseQueued = false;
							return;
						}

						if (!QueueLoadingCloseRequest()) {
							g_releaseQueued = false;
						}
					});
				} else if (!QueueLoadingCloseRequest()) {
					g_releaseQueued = false;
					return false;
				}

				logger::info("Simple Load+: received input; queued release of paused Loading Menu");
				return true;
			}

			return false;
		}

		void SuppressCloseMessage(RE::UIMessage* message)
		{
			if (!message) {
				return;
			}

			message->type = RE::UI_MESSAGE_TYPE::kUpdate;
			message->data = nullptr;
		}

		void BeginWaitingForInput()
		{
			if (g_waitingForInput) {
				return;
			}

			g_waitingForInput = true;
			ForceFaderBackgroundBlack();
			HideLoadingMenuRoot(GetLoadingMenu());
			HideMistScene(RE::MistMenu::GetSingleton());
			logger::info("Simple Load+: load completed; held black screen until user input");
		}

		bool ShouldDeferClose(DeferredMenu menu, const RE::UIMessage& message)
		{
			if (!g_settings.enabled || !message.type || !IsCloseMessageType(*message.type)) {
				return false;
			}

			if (g_replayingDeferredCloseRequests) {
				return false;
			}

			if (menu == DeferredMenu::kFader) {
				return IsBlackPauseActive() && (!g_loadingCloseObserved || !g_releaseFaderCloseQueued);
			}

			if (g_skipCurrentLoadingMenuPause) {
				return false;
			}

			if (g_releaseQueued || !g_loadingMenuOpen) {
				return false;
			}

			if (message.data != nullptr && !g_waitingForInput) {
				return false;
			}

			return true;
		}

		void DeferClose(DeferredMenu menu, RE::UI_MESSAGE_TYPE messageType)
		{
			RecordDeferredClose(menu, messageType);

			if (menu == DeferredMenu::kFader && g_releaseTransitionActive && g_loadingCloseObserved) {
				HideMistScene(RE::MistMenu::GetSingleton());
				return;
			}

			BeginWaitingForInput();

			if (IsBlackPauseActive()) {
				HideMistScene(RE::MistMenu::GetSingleton());
			}
		}

		bool PushMessageHook(RE::BSTCommonStaticMessageQueue<RE::UIMessage*, RE::UIMessageQueue::kPoolSize>* messageQueue, RE::UIMessage** message)
		{
			auto* uiMessage = message ? *message : nullptr;
			DeferredMenu deferredMenu;
			if (!g_settings.enabled || !TryGetDeferredCloseMenu(uiMessage, deferredMenu)) {
				return g_originalPushMessage(messageQueue, message);
			}

			if (!ShouldDeferClose(deferredMenu, *uiMessage)) {
				return g_originalPushMessage(messageQueue, message);
			}

			DeferClose(deferredMenu, *uiMessage->type);
			SuppressCloseMessage(uiMessage);
			return g_originalPushMessage(messageQueue, message);
		}

		RE::UI_MESSAGE_RESULTS LoadingMenuProcessMessageHook(RE::LoadingMenu* loadingMenu, RE::UIMessage& message)
		{
			if (ShouldDeferClose(DeferredMenu::kLoading, message)) {
				DeferClose(DeferredMenu::kLoading, *message.type);
				HideLoadingMenuRoot(loadingMenu);
				logger::info("Simple Load+: suppressed Loading Menu {} in ProcessMessage", GetMessageTypeName(*message.type));
				return RE::UI_MESSAGE_RESULTS::kHandled;
			}

			return g_originalLoadingMenuProcessMessage(loadingMenu, message);
		}

		void LoadingMenuAdvanceMovieHook(RE::LoadingMenu* loadingMenu, float interval, std::uint32_t currentTime)
		{
			g_originalLoadingMenuAdvanceMovie(loadingMenu, interval, currentTime);

			if (!g_settings.enabled || !IsBlackPauseActive()) {
				return;
			}

			HideLoadingMenuRoot(loadingMenu);
			HideMistScene(RE::MistMenu::GetSingleton());
		}

		void MistMenuAdvanceMovieHook(RE::MistMenu* mistMenu, float interval, std::uint32_t currentTime)
		{
			if (g_settings.enabled && g_waitingForInput) {
				HideMistScene(mistMenu);
				if (!g_mistAdvanceSuppressedLogged) {
					logger::info("Simple Load+: holding Mist Menu transition during load-complete black pause");
					g_mistAdvanceSuppressedLogged = true;
				}
				return;
			}

			if (g_settings.enabled && g_releaseTransitionActive) {
				HideMistScene(mistMenu);
			}

			g_originalMistMenuAdvanceMovie(mistMenu, interval, currentTime);
		}

		void MistMenuPostDisplayHook(RE::MistMenu* mistMenu)
		{
			if (g_settings.enabled && g_waitingForInput) {
				HideMistScene(mistMenu);
				if (!g_mistPostDisplaySuppressedLogged) {
					logger::info("Simple Load+: suppressing Mist Menu display during load-complete black pause");
					g_mistPostDisplaySuppressedLogged = true;
				}
				return;
			}

			if (g_settings.enabled && g_releaseTransitionActive) {
				HideMistScene(mistMenu);
				g_originalMistMenuPostDisplay(mistMenu);
				HideMistScene(mistMenu);
				return;
			}

			g_originalMistMenuPostDisplay(mistMenu);
		}

		void FaderMenuAdvanceMovieHook(RE::FaderMenu* faderMenu, float interval, std::uint32_t currentTime)
		{
			if (g_settings.enabled && g_waitingForInput) {
				ForceFaderBackgroundBlack(faderMenu);
				HideMistScene(RE::MistMenu::GetSingleton());
				if (!g_faderAdvanceSuppressedLogged) {
					logger::info("Simple Load+: holding Fader Menu transition during load-complete black pause");
					g_faderAdvanceSuppressedLogged = true;
				}
				return;
			}

			if (g_settings.enabled && g_releaseTransitionActive) {
				ForceFaderBackgroundBlack(faderMenu);
				HideMistScene(RE::MistMenu::GetSingleton());
			}

			g_originalFaderMenuAdvanceMovie(faderMenu, interval, currentTime);
		}

		void FaderMenuPostDisplayHook(RE::FaderMenu* faderMenu)
		{
			if (g_settings.enabled && IsBlackPauseActive()) {
				ForceFaderBackgroundBlack(faderMenu);
				HideMistScene(RE::MistMenu::GetSingleton());
				g_originalFaderMenuPostDisplay(faderMenu);
				ForceFaderBackgroundBlack(faderMenu);
				HideMistScene(RE::MistMenu::GetSingleton());
				QueueReleaseFaderCloseAfterBlackFrame();
				return;
			}

			g_originalFaderMenuPostDisplay(faderMenu);
		}
	}

	void Install(const Settings& settings)
	{
		g_settings.enabled = settings.enabled && settings.pauseOnLoadComplete;
		g_settings.skipNewGame = settings.skipNewGameLoadCompletePause;

		if (!g_settings.enabled) {
			logger::info("Simple Load+: load-complete black pause disabled by INI");
			return;
		}

		if (g_installed) {
			logger::info("Simple Load+: load-complete black pause settings refreshed");
			return;
		}

		auto* queue = RE::UIMessageQueue::GetSingleton();
		if (!queue) {
			logger::warn("Simple Load+: UI message queue unavailable; load-complete black pause hook was not installed");
			return;
		}

		const auto vtableAddress = *reinterpret_cast<std::uintptr_t*>(std::addressof(queue->messages));
		REL::Relocation<std::uintptr_t> vtable(vtableAddress);
		g_originalPushMessage = vtable.write_vfunc(0x1, PushMessageHook);

		REL::Relocation<std::uintptr_t> loadingMenuVtable(RE::VTABLE_LoadingMenu[0]);
		g_originalLoadingMenuProcessMessage = loadingMenuVtable.write_vfunc(0x4, LoadingMenuProcessMessageHook);
		g_originalLoadingMenuAdvanceMovie = loadingMenuVtable.write_vfunc(0x5, LoadingMenuAdvanceMovieHook);

		REL::Relocation<std::uintptr_t> mistMenuVtable(RE::VTABLE_MistMenu[0]);
		g_originalMistMenuAdvanceMovie = mistMenuVtable.write_vfunc(0x5, MistMenuAdvanceMovieHook);
		g_originalMistMenuPostDisplay = mistMenuVtable.write_vfunc(0x6, MistMenuPostDisplayHook);

		REL::Relocation<std::uintptr_t> faderMenuVtable(RE::VTABLE_FaderMenu[0]);
		g_originalFaderMenuAdvanceMovie = faderMenuVtable.write_vfunc(0x5, FaderMenuAdvanceMovieHook);
		g_originalFaderMenuPostDisplay = faderMenuVtable.write_vfunc(0x6, FaderMenuPostDisplayHook);
		g_installed = true;

		logger::info("Simple Load+: installed load-complete black pause hooks");
	}

	void OnMenuOpenClose(const RE::MenuOpenCloseEvent& event)
	{
		if (!g_settings.enabled || event.opening) {
			return;
		}

		if (event.menuName == RE::MistMenu::MENU_NAME) {
			if (g_releaseTransitionActive) {
				if (g_releaseFaderCloseObserved) {
					FinishReleaseAfterMenuClose(RE::MistMenu::MENU_NAME);
					return;
				}

				g_releaseMistCloseObserved = true;
				logger::info("Simple Load+: Mist Menu closed during load-complete release; waiting for Fader Menu close");
			}
			return;
		}

		if (IsFaderMenuName(event.menuName) && g_releaseTransitionActive) {
			if (!RE::MistMenu::GetSingleton() || g_releaseMistCloseObserved) {
				FinishReleaseAfterMenuClose(kFaderMenuName);
				return;
			}

			g_releaseFaderCloseObserved = true;
			logger::info("Simple Load+: Fader Menu closed during load-complete release; waiting for Mist Menu close");
		}
	}

	void OnLoadingMenuOpen()
	{
		if (!g_settings.enabled) {
			return;
		}

		g_loadingMenuOpen = true;
		ResetWaitingState();
		if (g_skipNextNewGamePause) {
			g_skipCurrentLoadingMenuPause = true;
			g_skipNextNewGamePause = false;
			logger::info("Simple Load+: skipping load-complete pause for New Game loading session");
		}
		SetLoadingMenuRootVisible(GetLoadingMenu(), true);
	}

	bool OnLoadingMenuClose()
	{
		if (!g_settings.enabled) {
			return true;
		}

		if (g_waitingForInput && !g_releaseQueued) {
			logger::warn("Simple Load+: suppressed Loading Menu close event while waiting for load-complete input");
			return false;
		}

		g_loadingMenuOpen = false;
		const bool skippedCurrentLoadingMenuPause = g_skipCurrentLoadingMenuPause;
		g_skipCurrentLoadingMenuPause = false;

		if (g_waitingForInput && g_releaseQueued) {
			g_loadingCloseObserved = true;
			g_waitingForInput = false;
			g_releaseTransitionActive = true;
			ForceFaderBackgroundBlack();
			g_releaseBlackFramesRemaining = HasDeferredClose(DeferredMenu::kFader) ? kReleaseBlackFrameCount : 0;
			logger::info("Simple Load+: released Loading Menu; keeping black handoff until Fader Menu fade resumes");
		} else {
			if (skippedCurrentLoadingMenuPause) {
				logger::info("Simple Load+: skipped load-complete pause for New Game loading session");
			}
			ResetWaitingState();
		}
		return true;
	}

	void OnNewGame()
	{
		if (!g_settings.enabled || !g_settings.skipNewGame) {
			return;
		}

		if (g_loadingMenuOpen || IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
			g_skipCurrentLoadingMenuPause = true;
			logger::info("Simple Load+: New Game detected; current Loading Menu close will not pause");

			if (g_waitingForInput && !g_releaseQueued) {
				g_releaseQueued = true;
				if (!QueueLoadingCloseRequest()) {
					g_releaseQueued = false;
				}
			}
			return;
		}

		if (IsMenuOpen(RE::MainMenu::MENU_NAME)) {
			g_skipNextNewGamePause = true;
			logger::info("Simple Load+: New Game detected; next Loading Menu close will not pause");
			return;
		}

		logger::info("Simple Load+: New Game detected outside Loading/Main Menu; no load-complete pause skip queued");
	}

	void ProcessInputEvents(RE::InputEvent* const* events)
	{
		if (!g_settings.enabled || !g_waitingForInput) {
			return;
		}

		(void)TryReleaseFromInput(events);
	}
}
