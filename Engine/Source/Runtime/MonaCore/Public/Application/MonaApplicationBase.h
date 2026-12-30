#pragma once

#include "CoreMinimal.h"
#include "Application/MonaUser.h"
#include "Framework/Application/MenuStack.h"

namespace Durin
{
	namespace Mona { struct FMonaFontContext; }

	// Shared by the application or a group of headless surfaces. Roots unregister on teardown.
	class FMonaApplicationBase
	{
	public:
		MONACORE_API FMonaApplicationBase();
		DURIN_NONCOPYABLE(FMonaApplicationBase)
		auto IsDragDropping() const -> bool { return Event.Operation != nullptr; }
		virtual ~FMonaApplicationBase() = default;
		virtual auto GetMenuStack() -> FMenuStack& = 0;
		MONACORE_API auto PushMenu(const std::shared_ptr<MWidget>& ParentWidget, const FWidgetPath& OwnerPath,
			const std::shared_ptr<MWidget>& Content, FVector2d SummonLocation, const FPopupTransitionEffect& Effect,
			bool FocusImmediately = true, FVector2d SummonLocationSize = {},
			std::optional<EPopupMethod> Method = {}, bool CollapsedByParent = true, int32 FocusUserIndex = -1) -> std::shared_ptr<IMenu>;
		MONACORE_API auto PushMenu(const std::shared_ptr<IMenu>& Parent, const std::shared_ptr<MWidget>& Content, FVector2d SummonLocation,
			const FPopupTransitionEffect& Effect, bool FocusImmediately = true, FVector2d SummonLocationSize = {},
			bool CollapsedByParent = true, int32 FocusUserIndex = -1) -> std::shared_ptr<IMenu>;
		MONACORE_API auto PushHostedMenu(const std::shared_ptr<MWidget>& ParentWidget, const FWidgetPath& OwnerPath,
			const std::shared_ptr<IMenuHost>& Host, const std::shared_ptr<MWidget>& Content,
			std::shared_ptr<MWidget>& OutWrappedContent, const FPopupTransitionEffect& Effect,
			EShouldThrottle ShouldThrottle, bool CollapsedByParent = true) -> std::shared_ptr<IMenu>;
		MONACORE_API auto PushHostedMenu(const std::shared_ptr<IMenu>& Parent, const std::shared_ptr<IMenuHost>& Host,
			const std::shared_ptr<MWidget>& Content, std::shared_ptr<MWidget>& OutWrappedContent,
			const FPopupTransitionEffect& Effect, EShouldThrottle ShouldThrottle, bool CollapsedByParent = true) -> std::shared_ptr<IMenu>;
		auto DismissAllMenus() -> void { GetMenuStack().DismissAll(); }
		auto DismissMenu(const std::shared_ptr<IMenu>& Menu) -> void { GetMenuStack().DismissFrom(Menu); }
		auto DismissMenuByWidget(const std::shared_ptr<MWidget>& Widget) -> void { GetMenuStack().DismissMenuByWidget(Widget); }
		MONACORE_API auto GetUserFocusedWidget(uint32 Index = 0) const -> std::shared_ptr<MWidget>;
		MONACORE_API auto CaptureRoot(FMonaInputId Id = {}) const -> FMonaWidgetRoot*;
		MONACORE_API auto FocusRoot(uint32 User = 0) const -> FMonaWidgetRoot*;

	private:
		friend class FMonaWidgetRoot;
		friend struct FMonaEventRouter;
		friend class MWidget;
		friend class FMenuStack;
		std::shared_ptr<Mona::FMonaFontContext> FontContext;
		std::map<uint32, FMonaUser> Users;
		std::map<FMonaInputId, FMonaWidgetRoot*> Captors;
		FMonaDragDropEvent Event;
		const FMonaWidgetRoot* Target = nullptr; // Identity only. Never dereferenced.
	};

}
