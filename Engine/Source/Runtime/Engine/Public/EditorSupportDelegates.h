#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Delegates/Delegate.h"
#include "EngineAPI.h"
#include "Misc/Guid.h"

namespace Durin
{
	class DLevel;
	class AActor;

	enum class EActorHierarchyChange : uint8 { Added, Removed, Moved, Updated, FullRefresh };

	// Actor is valid only for the synchronous notification. Queue an object key for deferred work.
	struct FActorHierarchyChange
	{
		EActorHierarchyChange Type = EActorHierarchyChange::FullRefresh;
		AActor* Actor = nullptr;
	};

	// Restored requests reconciliation of folder records after level history replay.
	// All other notifications identify one folder by its persistent ID.
	enum class EActorFolderChange : uint8 { Created, Renamed, Moved, Deleted, Restored };

	struct FEditorSupportDelegates
	{
		static ENGINE_API TMulticastDelegate<void()> PackagesReloaded;
		static ENGINE_API TMulticastDelegate<void()> RedrawAllViewports;
		// Game-thread request for viewports displaying this level to discard cached and pending picks.
		static ENGINE_API TMulticastDelegate<void(DLevel&)> InvalidateHitProxies;
		static ENGINE_API TMulticastDelegate<void(DLevel&, FActorHierarchyChange)> ActorHierarchyChanged;
		static ENGINE_API TMulticastDelegate<void(DLevel&, EActorFolderChange, FGuid)> ActorFolderChanged;
	};
}
#endif
