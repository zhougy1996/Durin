#pragma once

#include "CoreMinimal.h"
#include "Application/MonaUser.h"

namespace Durin
{
	class FMonaMenuStack;

	// Shared by the application or a group of headless surfaces. Roots unregister on teardown.
	class FMonaApplicationBase
	{
	public:
		FMonaApplicationBase() = default;
		DURIN_NONCOPYABLE(FMonaApplicationBase)
		auto IsDragDropping() const -> bool { return Event.Operation != nullptr; }
		virtual ~FMonaApplicationBase() = default;
		virtual auto GetMenuStack() -> FMonaMenuStack& = 0;
		MONACORE_API auto GetUserFocusedWidget(uint32 Index = 0) const -> std::shared_ptr<MWidget>;
		MONACORE_API auto CaptureRoot(FMonaInputId Id = {}) const -> FMonaWidgetRoot*;
		MONACORE_API auto FocusRoot(uint32 User = 0) const -> FMonaWidgetRoot*;

	private:
		friend class FMonaWidgetRoot;
		friend struct FMonaEventRouter;
		friend class MWidget;
		friend class FMonaMenuStack;
		std::map<uint32, FMonaUser> Users;
		std::map<FMonaInputId, FMonaWidgetRoot*> Captors;
		FMonaDragDropEvent Event;
		const FMonaWidgetRoot* Target = nullptr; // Identity only. Never dereferenced.
	};

}
