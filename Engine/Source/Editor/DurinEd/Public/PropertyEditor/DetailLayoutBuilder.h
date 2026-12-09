#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "PropertyEditor/DetailCustomization.h"
#include "PropertyEditor/EditorFunctionAction.h"

namespace Durin
{
	// Summarizes rows and changes produced by an object details builder.
	struct FDetailLayoutBuilderResult
	{
		uint32 VisibleRowCount = 0;
		bool bChanged = false;
		std::optional<FEditorFunctionRequest> FunctionRequest;
	};

	// Builds searchable reflected and custom rows for one details view.
	class FDetailLayoutBuilder : public IDetailLayoutBuilder
	{
	public:
		using FCustomRowDrawer = FDetailRowDrawer;

		DURINED_API explicit FDetailLayoutBuilder(std::string_view InSearchText = {}, IDetailHostContext* InHostContext = nullptr);
		FDetailLayoutBuilder(const FDetailLayoutBuilder&) = delete;
		FDetailLayoutBuilder(FDetailLayoutBuilder&&) = delete;
		auto operator=(const FDetailLayoutBuilder&) -> FDetailLayoutBuilder& = delete;
		auto operator=(FDetailLayoutBuilder&&) -> FDetailLayoutBuilder& = delete;
		DURINED_API auto ApplyCustomization(DObject* Object, IDetailCustomization& Customization) -> void;
		DURINED_API auto ApplyRegisteredCustomizations(DObject* Object) -> void;
		auto GetObject() const -> DObject* override { return InspectedObject; }
		DURINED_API auto GetProperty(FName Member, uint32 ArrayIndex = 0) const -> std::shared_ptr<PropertyEditor::IPropertyHandle> override;
		auto GetSearchText() const -> std::string_view { return SearchText; }
		DURINED_API auto SetSearchText(std::string_view Text) -> void;
		DURINED_API auto RefreshSearchData() -> void;
		// Returns whether dynamic search data still matches its previous snapshot.
		auto SetSearchValidator(std::function<bool()> Validator) -> void { SearchValidator = std::move(Validator); }
		auto GetHostContext() const -> IDetailHostContext* override { return HostContext; }
		auto ClearHostContext() -> void { HostContext = nullptr; }
		auto SetCacheValidator(std::function<bool()> Validator) -> void { CacheValidator = std::move(Validator); }
		auto IsCacheValid() const -> bool { return !CacheValidator || CacheValidator(); }
		DURINED_API auto EditCategory(std::string_view Name, std::string_view DisplayName = {}) -> IDetailCategoryBuilder& override;
		DURINED_API auto HideCategory(std::string_view Name) -> void override;
		DURINED_API auto IsCategoryHidden(std::string_view Name) const -> bool;
		DURINED_API auto AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex = 0,
			const FPropertyViewOptions& Options = {}, std::string_view SearchKeywords = {}) -> void override;
		DURINED_API auto AddCustomRow(std::string_view SearchKeywords, FCustomRowDrawer Drawer,
			FDetailRowSearchKeywords DynamicKeywords = {}) -> void override;
		DURINED_API auto AddChildLayout(std::shared_ptr<FDetailLayoutBuilder> Child, std::string_view SearchKeywords,
			std::string_view GroupLabel = {}) -> void;
		DURINED_API auto HideProperty(FProperty* Property) -> void override;
		DURINED_API auto ReplaceDefaultProperties() -> void override;
		DURINED_API auto IsPropertyHidden(const FProperty& Property) const -> bool;
		DURINED_API auto IsDefaultPropertyPlaced(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool;
		DURINED_API auto ShouldDrawDefaultProperty(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool;
		DURINED_API auto IsReplacingDefaultProperties() const -> bool;
		// Appends remaining reflected rows to the same category layout as custom rows.
		DURINED_API auto AddDefaultProperties(DObject* Object, bool bIncludeTransient = true) -> void;
		DURINED_API auto AddDefaultFunctions() -> void;
		DURINED_API auto AddFunction(const DFunction& Function) -> void override;
		DURINED_API auto HideFunction(const DFunction& Function) -> void override;
		DURINED_API auto GetVisibleRowCount() const -> uint32;
		DURINED_API auto DrawRows(FPropertyView& PropertyView,
			const FPropertyViewContext& ViewContext) const -> FDetailLayoutBuilderResult;

	private:
		class FCategory;
		struct FPropertyRowKey
		{
			const DObject* Object;
			const FProperty* Property;
			uint32 ArrayIndex;
			auto operator==(const FPropertyRowKey&) const -> bool = default;
		};
		struct FPropertyRowKeyHash
		{
			auto operator()(const FPropertyRowKey& Key) const -> size_t
			{
				return std::hash<const DObject*>{}(Key.Object) ^ (std::hash<const FProperty*>{}(Key.Property) << 1)
					^ (std::hash<uint32>{}(Key.ArrayIndex) << 2);
			}
		};

		// Stores either one reflected-property row or one custom drawer.
		struct FRow
		{
			DObject* Object = nullptr;
			FProperty* Property = nullptr;
			uint32 ArrayIndex = 0;
			FPropertyViewOptions Options;
			std::string SearchText;
			FCustomRowDrawer Drawer;
			const FCategory* Category = nullptr;
			const DFunction* Function = nullptr;
			FDetailRowSearchKeywords DynamicKeywords;
			std::shared_ptr<FDetailLayoutBuilder> ChildLayout;
			std::string GroupLabel;
		};

		// Stores category presentation and forwards its rows to the host layout.
		class FCategory final : public IDetailCategoryBuilder
		{
		public:
			FCategory(FDetailLayoutBuilder& InOwner, std::string_view InName, std::string_view InLabel)
				: Owner(InOwner), Name(InName), Label(InLabel) {}
			auto AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex,
				const FPropertyViewOptions& Options, std::string_view SearchKeywords) -> void override;
			auto AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
				FDetailRowSearchKeywords DynamicKeywords = {}) -> void override;
			auto AddFunction(const DFunction& Function) -> void override;
			auto SetSortOrder(int32 InOrder) -> void override { SortOrder = InOrder; Owner.bVisibleRowsDirty = true; }
			auto SetTooltip(std::string_view InTooltip) -> void override { Tooltip = InTooltip; }
			auto SetInitiallyCollapsed(bool bCollapsed) -> void override { bInitiallyCollapsed = bCollapsed; }
			FDetailLayoutBuilder& Owner;
			std::string Name;
			std::string Label;
			std::string Tooltip;
			int32 SortOrder = 0;
			bool bInitiallyCollapsed = false;
		};

		auto MatchesSearch(std::string_view Candidate) const -> bool;
		auto IsRowVisible(const FRow& Row) const -> bool;
		auto InvalidateSearch() -> void;
		auto PrepareVisibleRows() const -> void;

		std::string SearchText;
		std::vector<FRow> Rows;
		std::unordered_set<FPropertyRowKey, FPropertyRowKeyHash> PlacedProperties;
		mutable std::vector<const FRow*> VisibleRows;
		mutable bool bVisibleRowsDirty = true;
		std::unordered_set<FProperty*> HiddenProperties;
		std::unordered_set<const DFunction*> PlacedFunctions;
		std::unordered_set<const DFunction*> HiddenFunctions;
		bool bReplaceDefaultProperties = false;
		std::vector<std::unique_ptr<FCategory>> Categories;
		std::unordered_set<std::string> HiddenCategories;
		DObject* InspectedObject = nullptr;
		IDetailHostContext* HostContext = nullptr;
		std::function<bool()> CacheValidator;
		std::function<bool()> SearchValidator;
		bool bCustomizationBound = false;
	};

}
