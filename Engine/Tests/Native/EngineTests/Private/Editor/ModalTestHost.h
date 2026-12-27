#pragma once

#include "Application/MonaApplication.h"
#include "CoreGlobals.h"
#include "Rendering/MonaNullRenderer.h"
#include "Widgets/MWindow.h"
#include "Window/GenericWindow.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	struct FModalTestHost
	{
		struct FWindow final : FGenericWindow
		{
			bool Visible = false;
			std::function<void()> Pump;
			auto IsVisible() const -> bool override { return Visible; }
			auto IsFocused() const -> bool override { return Visible; }
			auto Show() -> void override { Visible = true; }
			auto Hide() -> void override { Visible = false; }
			auto Focus() -> void override {}
			auto GetWindowSize() const -> FIntPoint override { return {560, 380}; }
			auto GetViewportSize() const -> FIntPoint override { return {1120, 760}; }
			auto PollEvents() const -> void override { if (Pump) Pump(); }
			auto WaitEventsTimeout(double) const -> void override { if (Pump) Pump(); }
		};
		struct FSession
		{
			bool Exit = GIsRequestingExit;
			FSession() { GIsRequestingExit = false; Mona::FMonaApplication::Create(); }
			~FSession() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = Exit; }
		} Session;
		Mona::FMonaApplication& App = Mona::FMonaApplication::Get();
		std::shared_ptr<MWindow> Owner = std::make_shared<MWindow>();
		std::shared_ptr<FWindow> Native = std::make_shared<FWindow>();

		FModalTestHost()
		{
			App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
			Owner->SetNativeWindow(Native);
			EXPECT_TRUE(App.AddNativeWindow(Owner, nullptr));
			App.OnWindowFocus(Native, true);
		}

		auto Mount(const std::shared_ptr<MWindow>& Window, const std::shared_ptr<MWidget>& Content) -> bool
		{
			Window->SetNativeWindow(std::make_shared<FWindow>());
			return Window->SetContent(Content) && App.AddNativeWindow(Window, nullptr, false);
		}

		auto Key(const std::shared_ptr<FGenericWindow>& Target, EKey Code) -> void
		{
			App.GetMessageHandler()->OnKeyDown(Target, Code, {}, false);
			App.GetMessageHandler()->OnKeyUp(Target, Code, {});
		}
	};
}
