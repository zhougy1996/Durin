#include "Application/MonaApplicationBase.h"
#include "Rendering/MonaFontContext.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	namespace
	{
		thread_local std::weak_ptr<Mona::FMonaFontContext> ThreadFonts;
	}

	auto Mona::FMonaFontContext::Current() -> std::shared_ptr<FMonaFontContext>
	{
		return ThreadFonts.lock();
	}

	FMonaApplicationBase::FMonaApplicationBase() : FontContext(ThreadFonts.lock())
	{
		if (!FontContext)
		{
			FontContext = std::make_shared<Mona::FMonaFontContext>();
			ThreadFonts = FontContext;
		}
	}

	FMonaFocusReturn::FMonaFocusReturn(const std::shared_ptr<MWidget>& Target)
		: Widget(Target), Mount(Target ? Target->MountGeneration : 0) {}

	auto FMonaFocusReturn::Restore() -> bool
	{
		auto Target = Widget.lock();
		Widget.reset();
		if (!Target || Target->MountGeneration != Mount || !Target->IsMounted()) return false;
		Target->RequestFocus();
		return true;
	}

	auto FMonaApplicationBase::GetUserFocusedWidget(uint32 Index) const -> std::shared_ptr<MWidget>
	{
		auto It = Users.find(Index);
		return It == Users.end() ? nullptr : It->second.Focus.Leaf();
	}

	auto FMonaApplicationBase::FocusRoot(uint32 Index) const -> FMonaWidgetRoot*
	{
		auto It = Users.find(Index);
		return It == Users.end() ? nullptr : It->second.FocusRoot();
	}

	auto FMonaApplicationBase::CaptureRoot(FMonaInputId Id) const -> FMonaWidgetRoot*
	{
		auto User = Users.find(Id.User);
		if (User == Users.end()) return nullptr;
		auto It = User->second.Pointers.find(Id);
		return It == User->second.Pointers.end() ? nullptr : It->second.CaptureRoot();
	}

}
