// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "settings.h"

namespace RE
{
	class InputEvent;
	class MenuOpenCloseEvent;
}

namespace SimpleLoadPlus::LoadCompletionPause
{
	void Install(const Settings& settings);
	void OnMenuOpenClose(const RE::MenuOpenCloseEvent& event);
	void OnLoadingMenuOpen();
	bool OnLoadingMenuClose();
	void OnNewGame();
	void ProcessInputEvents(RE::InputEvent* const* events);
}
