#include "Application/MonaApplicationBase.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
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
		auto* Owner = FocusRoot(Index);
		return Owner ? Owner->GetUserFocus(Index) : nullptr;
	}

	auto FMonaApplicationBase::AddPreprocessor(int Priority, FPreprocessor Process) -> uint64
	{
		if (!Process) return 0;
		const auto Handle = ++NextHandle;
		auto Where = std::ranges::upper_bound(Processors, Priority, {}, &FProcessor::Priority);
		Processors.insert(Where, std::make_shared<FProcessor>(Priority, Handle, std::move(Process)));
		return Handle;
	}

	auto FMonaApplicationBase::RemovePreprocessor(uint64 Handle) -> void
	{
		std::erase_if(Processors, [Handle](const auto& Entry) { return Entry->Handle == Handle; });
	}

	auto FMonaApplicationBase::FocusRoot(uint32 Index) const -> FMonaWidgetRoot*
	{
		auto It = Users.find(Index);
		return It == Users.end() ? nullptr : It->second.FocusOwner;
	}

	auto FMonaApplicationBase::CaptureRoot(FMonaInputId Id) const -> FMonaWidgetRoot*
	{
		auto It = Captors.find(Id);
		return It == Captors.end() ? nullptr : It->second;
	}

}
