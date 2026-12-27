#pragma once

#include "Editor/ModalTestHost.h"
#include "Framework/ContentConfirmation.h"
#include "Widgets/MControls.h"

namespace Durin::Testing
{
	class FContentConfirmationTestHost : public FModalTestHost
	{
		FContentConfirmation Confirmation{[this](const auto& Prompt) { return Present(Prompt); }};

		auto Present(const std::shared_ptr<FContentConfirmation::FPrompt>& Prompt) -> bool
		{
			++Prompts;
			EXPECT_EQ(Prompt->Title, Title);
			auto Window = std::make_shared<MWindow>();
			if (!Mount(Window, Prompt->Content)) return false;
			auto Dialog = Window->GetNativeWindow();
			int Pumps = 0;
			Native->Pump = [&] {
				if (++Pumps > 1) return Window->RequestDestroyWindow();
				EXPECT_EQ(App.GetActiveModalWindow(), Window);
				EXPECT_EQ(Window->GetParentWindow(), Owner);
				EXPECT_TRUE(Prompt->InitialFocus->HasFocus());
				EXPECT_EQ(std::static_pointer_cast<MButton>(Prompt->InitialFocus)->GetCaption(), "Cancel");
				if (BeforeDecision) BeforeDecision();
				switch (Choice)
				{
				case EChoice::Escape: Key(Dialog, EKey::Escape); break;
				case EChoice::Cancel: Key(Dialog, EKey::Enter); break;
				case EChoice::Close: App.OnWindowCloseRequested(Dialog); break;
				case EChoice::Accept: Key(Dialog, EKey::Tab); Key(Dialog, EKey::Enter); break;
				}
				if (AfterDecision) AfterDecision();
			};
			const bool Result = FContentConfirmation::ShowModal(Prompt, Window);
			Native->Pump = {};
			EXPECT_EQ(Pumps, 1);
			EXPECT_FALSE(App.GetActiveModalWindow());
			EXPECT_EQ(App.GetFocusedWindow(), Native);
			return Result;
		}

	public:
		enum class EChoice { Escape, Cancel, Close, Accept };
		EChoice Choice = EChoice::Escape;
		std::string Title;
		int Prompts = 0;
		std::function<void()> BeforeDecision;
		std::function<void()> AfterDecision;

		explicit FContentConfirmationTestHost(std::string InTitle) : Title(std::move(InTitle)) {}
	};
}
