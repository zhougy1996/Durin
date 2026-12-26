#include "PropertyEditor/DetailPanel.h"
#include "PropertyEditor/DetailLayoutBuilderImpl.h"
#include "PropertyEditor/PropertyEditing.h"
#include "DObject/Object.h"
#include "DObject/WeakObjectPtr.h"
#include "Profiling/Profiling.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiPropertyTable.h"

namespace Durin
{
	namespace
	{
		class FDetailsView final : public IDetailsView
		{
		public:
			auto SetObject(DObject* Object) -> void override
			{
				if (SelectedObject.Get() != Object || !Object) CachedLayout.reset();
				SelectedObject = TWeakObjectPtr<DObject>(Object);
			}

			auto InvalidateLayoutCache() -> void override
			{
				bLayoutCacheInvalidated = true;
			}

			auto PrepareToDraw(const FPropertyViewContext& Context) -> bool override
			{
				return PropertyView.HandleOwnerContext(Context, SelectedObject.Get());
			}

			auto Draw(const FPropertyViewContext& Context, const FDetailPanelOptions& Options) -> FDetailPanelResult override;

			auto EndInteractionFrame(const FPropertyViewContext& Context) -> void override
			{
				PropertyView.EndInteractionFrame(Context);
			}

			auto FinishActiveEdit(const FPropertyViewContext& Context, bool bCancel) -> bool override
			{
				return PropertyView.FinishActiveEdit(&Context, bCancel ? PropertyEditor::EEditEndReason::Cancel : PropertyEditor::EEditEndReason::Commit);
			}

		private:
			TWeakObjectPtr<DObject> SelectedObject;
			FPropertyView PropertyView;
			std::optional<FDetailLayoutBuilderImpl> CachedLayout;
			const DClass* CachedClass = nullptr;
			bool bLayoutCacheInvalidated = false;
		};
	}

	auto CreateDetailView() -> std::unique_ptr<IDetailsView>
	{
		return std::make_unique<FDetailsView>();
	}

	auto FDetailsView::Draw(const FPropertyViewContext& Context, const FDetailPanelOptions& Options) -> FDetailPanelResult
	{
		FDetailPanelResult Result;
		Result.bOwnerReady = PrepareToDraw(Context);
		if (!Result.bOwnerReady) return Result;

		DObject* Object = SelectedObject.Get();
		const bool bCacheLayout = Options.bCacheLayout && Object;
		if (std::exchange(bLayoutCacheInvalidated, false)) CachedLayout.reset();
		if (!bCacheLayout) CachedLayout.reset();
		else
		{
			const DClass* Class = Object->GetClass();
			if (CachedClass != Class || (CachedLayout && (!CachedLayout->IsCacheValid()
				|| CachedLayout->EnsureDataIsValid() != PropertyEditor::EPropertyDataValidationResult::DataValid)))
				CachedLayout.reset();
			CachedClass = Class;
		}

		std::optional<FDetailLayoutBuilderImpl> FrameLayout;
		auto& Layout = bCacheLayout ? CachedLayout : FrameLayout;
		if (!Layout)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Details.BuildLayout");
			Layout.emplace();
			Layout->SetHostContext(Options.HostContext);
			Layout->ApplyRegisteredCustomizations(Object);
			Layout->AddDefaultProperties(Object);
			Layout->AddDefaultFunctions();
			if (bCacheLayout) Layout->SetHostContext(nullptr);
		}
		FDetailLayoutBuilderResult Declared;
		Result.bTableDrawn = MonaImGui::PropertyEdit::BeginTable(Options.PropertyTableId);
		if (Result.bTableDrawn)
		{
			Layout->SetSearchText(Options.SearchText);
			Layout->RefreshSearchData();
			Declared = Layout->DrawRows(PropertyView, Context);
			Result.VisibleRowCount = Declared.VisibleRowCount;
			Result.bChanged = Declared.bChanged;
			MonaImGui::PropertyEdit::EndTable();
		}
		const bool bSettled = PropertyView.EndInteractionFrame(Context, &Result.bChanged);
		if (!Result.bTableDrawn) return Result;
		if (bSettled && Declared.FunctionRequest)
		{
			const auto Action = ExecuteEditorFunction(PropertyView, Context, *Declared.FunctionRequest);
			Result.bActionInvoked = Action.bInvoked;
			if (Result.bActionInvoked) CachedLayout.reset();
		}
		if (Options.bShowEmptyMessage && Result.VisibleRowCount == 0)
			ImGui::TextDisabled(!Options.SearchText.empty() ? "No properties or actions match the current search."
				: "This object has no reflected Edit properties or editor actions.");
		return Result;
	}
}
