#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "PropertyEditor/DetailLayoutBuilder.h"

namespace Durin
{
	// Configures a shared object-details draw.
	struct FDetailPanelOptions
	{
		std::string_view SearchText;
		const char* PropertyTableId = "DetailsProperties";
		IDetailHostContext* HostContext = nullptr;
		bool bShowEmptyMessage = true;
		// The host context is borrowed during construction only. Cached rows must own their
		// captures and use a validator or explicit invalidation for changing dependencies.
		bool bCacheLayout = false;
	};

	// Reports draw readiness and changes without transferring ownership of the property view.
	struct FDetailPanelResult
	{
		uint32 VisibleRowCount = 0;
		bool bChanged = false;
		bool bOwnerReady = false;
		bool bTableDrawn = false;
		bool bActionInvoked = false;
		bool bRefreshRequested = false;
	};

	class IDetailsView
	{
	public:
		virtual ~IDetailsView() = default;
		virtual auto SetObject(DObject* Object) -> void = 0;
		// Rebuilds the layout on the next draw without ending the active edit.
		virtual auto InvalidateLayoutCache() -> void = 0;
		// Hosts may check readiness before drawing separate object headers or controls.
		virtual auto PrepareToDraw(const FPropertyViewContext& Context) -> bool = 0;
		virtual auto Draw(const FPropertyViewContext& Context, const FDetailPanelOptions& Options = {}) -> FDetailPanelResult = 0;
		// Completes a prepared frame when the host clips the property table.
		virtual auto EndInteractionFrame(const FPropertyViewContext& Context) -> void = 0;
		virtual auto FinishActiveEdit(const FPropertyViewContext& Context, bool bCancel) -> bool = 0;
	};

	DURINED_API auto CreateDetailView() -> std::unique_ptr<IDetailsView>;

}
