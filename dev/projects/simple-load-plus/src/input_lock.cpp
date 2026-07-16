// SPDX-License-Identifier: GPL-3.0-only

#include "pch.h"

#include "input_lock.h"
#include "load_completion_pause.h"

#include <algorithm>
#include <cctype>

namespace SimpleLoadPlus::InputLock
{
	namespace
	{
		// --- Runtime State ---
		// =====================

		struct RuntimeSettings
		{
			bool hookEnabled = false;
			bool inputLockEnabled = false;
			bool disableMouseMove = true;
			bool disableThumbsticks = true;
			bool filterByUserEvent = true;
			std::vector<std::string> filteredUserEvents{
				"rotate",
				"look"
			};
			bool debugLogging = false;
		};

		struct SessionStats
		{
			std::size_t mouseEventsSeen = 0;
			std::size_t thumbstickEventsSeen = 0;
			std::size_t mouseEventsFiltered = 0;
			std::size_t thumbstickEventsFiltered = 0;
			std::size_t ignoredByUserEvent = 0;
			std::size_t emptyUserEventFiltered = 0;
		};

		enum class UserEventDecision
		{
			kFilter,
			kFilterEmpty,
			kIgnore
		};

		RE::BSEventNotifyControl ProcessEventHook(
			RE::MenuControls* menuControls,
			RE::InputEvent* const* event,
			RE::BSTEventSource<RE::InputEvent*>* eventSource);

		RuntimeSettings                              g_settings;
		SessionStats                                 g_sessionStats;
		std::vector<std::string>                     g_seenMouseUserEvents;
		std::vector<std::string>                     g_seenThumbstickUserEvents;
		bool                                         g_installed = false;
		bool                                         g_wasFiltering = false;
		REL::Relocation<decltype(&ProcessEventHook)> g_originalProcessEvent;

		// --- Menu State ---
		// ==================

		bool IsLoadingMenuOpen()
		{
			auto* ui = RE::UI::GetSingleton();
			return ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME);
		}

		// --- User Event Filtering ---
		// ============================

		bool EqualsIgnoreCase(std::string_view lhs, std::string_view rhs)
		{
			return lhs.size() == rhs.size() && std::ranges::equal(lhs, rhs, [](unsigned char left, unsigned char right) {
				return std::tolower(left) == std::tolower(right);
			});
		}

		std::string GetUserEventName(const RE::BSFixedString& userEvent)
		{
			return userEvent.empty() ? "<empty>"s : std::string(userEvent.c_str());
		}

		void TrackSeenUserEvent(std::vector<std::string>& seenEvents, const RE::BSFixedString& userEvent)
		{
			if (!g_settings.debugLogging) {
				return;
			}

			const auto eventName = GetUserEventName(userEvent);
			if (std::ranges::find(seenEvents, eventName) == seenEvents.end()) {
				seenEvents.push_back(eventName);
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

		UserEventDecision GetUserEventDecision(const RE::BSFixedString& userEvent)
		{
			if (!g_settings.filterByUserEvent) {
				return UserEventDecision::kFilter;
			}

			if (userEvent.empty()) {
				return UserEventDecision::kFilterEmpty;
			}

			const std::string_view eventName{ userEvent.c_str() };
			const bool shouldFilter = std::ranges::any_of(g_settings.filteredUserEvents, [eventName](const std::string& filteredEvent) {
				return EqualsIgnoreCase(eventName, filteredEvent);
			});

			return shouldFilter ? UserEventDecision::kFilter : UserEventDecision::kIgnore;
		}

		// --- Session Logging ---
		// =======================

		void BeginFilteringSession()
		{
			g_sessionStats = {};
			g_seenMouseUserEvents.clear();
			g_seenThumbstickUserEvents.clear();

			if (g_settings.debugLogging) {
				logger::info("Simple Load+: Loading Menu active; locking loading screen input");
			}
		}

		void LogFilteringSession()
		{
			const auto totalFiltered = g_sessionStats.mouseEventsFiltered + g_sessionStats.thumbstickEventsFiltered;
			if (totalFiltered == 0 && !g_settings.debugLogging) {
				return;
			}

			logger::info(
				"Simple Load+: loading screen input lock summary mouseEventsSeen={} thumbstickEventsSeen={} mouseEventsFiltered={} thumbstickEventsFiltered={} ignoredByUserEvent={} emptyUserEventFiltered={}",
				g_sessionStats.mouseEventsSeen,
				g_sessionStats.thumbstickEventsSeen,
				g_sessionStats.mouseEventsFiltered,
				g_sessionStats.thumbstickEventsFiltered,
				g_sessionStats.ignoredByUserEvent,
				g_sessionStats.emptyUserEventFiltered);

			if (g_settings.debugLogging) {
				logger::info(
					"Simple Load+: input lock user events MouseMove='{}' Thumbstick='{}'",
					JoinStrings(g_seenMouseUserEvents),
					JoinStrings(g_seenThumbstickUserEvents));
			}
		}

		// --- Input Filtering ---
		// =======================

		void FilterInputEvents(RE::InputEvent* const* events)
		{
			for (auto* event = events ? *events : nullptr; event; event = event->next) {
				switch (event->GetEventType()) {
				case RE::INPUT_EVENT_TYPE::kMouseMove:
					++g_sessionStats.mouseEventsSeen;
					TrackSeenUserEvent(g_seenMouseUserEvents, event->QUserEvent());
					if (!g_settings.disableMouseMove) {
						break;
					}
					if (const auto decision = GetUserEventDecision(event->QUserEvent()); decision != UserEventDecision::kIgnore) {
						auto* mouseMove = static_cast<RE::MouseMoveEvent*>(event);
						mouseMove->mouseInputX = 0;
						mouseMove->mouseInputY = 0;
						++g_sessionStats.mouseEventsFiltered;
						if (decision == UserEventDecision::kFilterEmpty) {
							++g_sessionStats.emptyUserEventFiltered;
						}
					} else {
						++g_sessionStats.ignoredByUserEvent;
					}
					break;
				case RE::INPUT_EVENT_TYPE::kThumbstick:
					++g_sessionStats.thumbstickEventsSeen;
					TrackSeenUserEvent(g_seenThumbstickUserEvents, event->QUserEvent());
					if (!g_settings.disableThumbsticks) {
						break;
					}
					if (const auto decision = GetUserEventDecision(event->QUserEvent()); decision != UserEventDecision::kIgnore) {
						auto* thumbstick = static_cast<RE::ThumbstickEvent*>(event);
						thumbstick->xValue = 0.0F;
						thumbstick->yValue = 0.0F;
						++g_sessionStats.thumbstickEventsFiltered;
						if (decision == UserEventDecision::kFilterEmpty) {
							++g_sessionStats.emptyUserEventFiltered;
						}
					} else {
						++g_sessionStats.ignoredByUserEvent;
					}
					break;
				default:
					break;
				}
			}
		}

		// --- MenuControls Hook ---
		// =========================

		RE::BSEventNotifyControl ProcessEventHook(
			RE::MenuControls* menuControls,
			RE::InputEvent* const* event,
			RE::BSTEventSource<RE::InputEvent*>* eventSource)
		{
			const bool loadingMenuOpen = IsLoadingMenuOpen();
			if (g_settings.hookEnabled && loadingMenuOpen && event) {
				LoadCompletionPause::ProcessInputEvents(event);
			}

			const bool shouldFilter = g_settings.inputLockEnabled && loadingMenuOpen && event;
			if (shouldFilter) {
				if (!g_wasFiltering) {
					BeginFilteringSession();
				}

				g_wasFiltering = true;
				FilterInputEvents(event);
			} else {
				if (g_wasFiltering) {
					LogFilteringSession();
				}

				g_wasFiltering = false;
			}

			return g_originalProcessEvent(menuControls, event, eventSource);
		}
	}

	// --- Public API ---
	// ==================

	void Install(const Settings& settings)
	{
		g_settings.inputLockEnabled = settings.enabled && settings.lockLoadingScreenInput;
		g_settings.hookEnabled = settings.enabled && (settings.lockLoadingScreenInput || settings.pauseOnLoadComplete);
		g_settings.disableMouseMove = settings.disableMouseMove;
		g_settings.disableThumbsticks = settings.disableThumbsticks;
		g_settings.filterByUserEvent = settings.filterByUserEvent;
		g_settings.filteredUserEvents = settings.filteredUserEvents;
		g_settings.debugLogging = settings.inputLockDebugLogging;

		if (!g_settings.inputLockEnabled) {
			logger::info("Simple Load+: loading screen input lock disabled by INI");
		}

		if (!g_settings.hookEnabled) {
			return;
		}

		if (g_installed) {
			logger::info("Simple Load+: Loading Menu input hook settings refreshed");
			return;
		}

		REL::Relocation<std::uintptr_t> vtable(RE::VTABLE_MenuControls[0]);
		g_originalProcessEvent = vtable.write_vfunc(0x1, ProcessEventHook);
		g_installed = true;

		logger::info("Simple Load+: installed Loading Menu input hook");
	}
}
