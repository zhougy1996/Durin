#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Client/GameLayer.h"
#include "DObject/WeakObjectPtr.h"
#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	class DGameEngine;
	class DWorld;
	class APlayerController;
	class FGenericWindow;
	enum class EMenuAction;

	// Application-thread interaction and paint lifetime, independent of RHI availability.
	class FGameLayerHost
	{
	public:
		explicit FGameLayerHost(DGameEngine& InEngine) : Engine(InEngine) {}
		ENGINE_API virtual ~FGameLayerHost();
		DURIN_NONCOPYABLE(FGameLayerHost)
		ENGINE_API auto Bind(const std::shared_ptr<FGenericWindow>& Native) -> void;
		ENGINE_API auto Detach() -> void;
		ENGINE_API auto Paint(FVector2f Logical) -> std::shared_ptr<const FMonaWindowElementList>;
		ENGINE_API auto Keyboard(FMonaInput Event) -> bool;
		ENGINE_API auto Navigate(EMenuAction Action) -> void;
		ENGINE_API auto Pointer(EMonaInput Type, FVector2d Position, float WheelDelta = 0, EKeyModFlags Mods = EKeyModFlags::None) -> void;
		auto PointerLeave() -> void { Root.PointerLeave(); }
		auto LoseCapture() -> void { Root.LoseCapture(); }
		ENGINE_API auto FocusLost() -> void;
		auto IsModal() const -> bool { return bMenu; }

	protected:
		auto IsCurrent() const -> bool;
		auto GetWidgetRoot() const -> const FMonaWidgetRoot& { return Root; }
		DGameEngine& Engine;
		TWeakObjectPtr<DWorld> World;
		TWeakObjectPtr<APlayerController> Player;
		std::weak_ptr<FGenericWindow> Window;
		std::shared_ptr<IGameLayer> Layer;

	private:
		auto Toggle(EMonaInputSource Source) -> void;
		auto Dispatch(FMonaInput Event) -> void;
		FMonaWidgetRoot Root;
		bool bMenu = false;
		bool bRestoreCapture = false;
		bool bPausedHere = false;
		bool bRestoreInput = false;
	};
}
