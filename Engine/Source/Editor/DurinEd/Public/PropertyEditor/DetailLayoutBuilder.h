#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "PropertyEditor/DetailCustomization.h"
#include "PropertyEditor/DetailGroup.h"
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
		DURINED_API explicit FDetailLayoutBuilder(std::string_view InSearchText = {}, IDetailHostContext* InHostContext = nullptr);
		FDetailLayoutBuilder(const FDetailLayoutBuilder&) = delete;
		FDetailLayoutBuilder(FDetailLayoutBuilder&&) = delete;
		auto operator=(const FDetailLayoutBuilder&) -> FDetailLayoutBuilder& = delete;
		auto operator=(FDetailLayoutBuilder&&) -> FDetailLayoutBuilder& = delete;
		DURINED_API auto ApplyCustomization(DObject* Object, IDetailCustomization& Customization) -> void;
		DURINED_API auto ApplyRegisteredCustomizations(DObject* Object) -> void;
		auto GetObject() const -> DObject* override { return InspectedObject; }
		DURINED_API auto GetProperty(FName Member) const -> std::shared_ptr<PropertyEditor::IPropertyHandle> override;
		DURINED_API auto GetProperty(FName Member, uint32 ArrayIndex) const -> std::shared_ptr<PropertyEditor::IPropertyHandle> override;
		DURINED_API auto SetSearchText(std::string_view Text) -> void;
		DURINED_API auto RefreshSearchData() -> bool;
		// Returns whether dynamic search data still matches its previous snapshot.
		auto SetSearchValidator(std::function<bool()> Validator) -> void { SearchValidator = std::move(Validator); }
		auto GetHostContext() const -> IDetailHostContext* override { return HostContext; }
		auto ClearHostContext() -> void { HostContext = nullptr; }
		auto SetCacheValidator(std::function<bool()> Validator) -> void { CacheValidator = std::move(Validator); }
		auto IsCacheValid() const -> bool { return !CacheValidator || CacheValidator(); }
		// Retained hosts also check registrations before dispatching callbacks between frames.
		DURINED_API auto AreCustomizationsCurrent() const -> bool;
		DURINED_API auto EditCategory(std::string_view Name, std::string_view DisplayName = {}) -> IDetailCategoryBuilder& override;
		DURINED_API auto HideCategory(std::string_view Name) -> void override;
		DURINED_API auto IsCategoryHidden(std::string_view Name) const -> bool;
		DURINED_API auto AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex = 0,
			const FPropertyViewOptions& Options = {}, std::string_view SearchKeywords = {}) -> void;
		DURINED_API auto AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer = {},
			FDetailRowSearchKeywords DynamicKeywords = {}) -> FDetailWidgetRow& override;
		DURINED_API auto AddChildLayout(std::shared_ptr<FDetailLayoutBuilder> Child, std::string_view SearchKeywords,
			std::string_view GroupLabel = {}) -> void;
		// Suppresses the whole property across objects when composing a layout.
		DURINED_API auto HideProperty(FProperty* Property) -> void;
		DURINED_API auto HideProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle) -> void override;
		DURINED_API auto ReplaceDefaultProperties() -> void override;
		DURINED_API auto IsDefaultPropertySuppressed(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool;
		DURINED_API auto ShouldDrawDefaultProperty(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool;
		DURINED_API static auto IsDefaultProperty(const FProperty& Property, bool bIncludeTransient) -> bool;
		// Appends remaining reflected rows to the same category layout as custom rows.
		DURINED_API auto AddDefaultProperties(DObject* Object, bool bIncludeTransient = true) -> void;
		DURINED_API auto AddDefaultFunctions() -> void;
		DURINED_API auto AddFunction(const DFunction& Function) -> void override;
		DURINED_API auto GetVisibleRowCount() const -> uint32;
		// Borrowed for the duration of a visit, in the same filtered order as DrawRows.
		struct FVisibleProperty
		{
			DObject& Owner;
			FProperty& Property;
			uint32 ArrayIndex;
			const FPropertyViewOptions& Options;
			std::span<const FDetailGroup> Groups;
			std::string_view ChildFilter;
		};
		DURINED_API auto VisitVisibleRows(const std::function<void(const FVisibleProperty&)>& Visit,
			const std::function<void(DObject&, const FDetailWidgetRow&, std::span<const FDetailGroup>)>& VisitCustom = {}) const -> void;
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

		struct FFunctionButton
		{
			FEditorFunctionRequest Request;
			std::string Id;
			std::string Label;
			std::string Tooltip;
		};

		struct FFunctionGroup
		{
			std::vector<FFunctionButton> Buttons;
		};

		struct FPropertyRow
		{
			DObject* Object;
			FProperty* Property;
			uint32 ArrayIndex;
			FPropertyViewOptions Options;
		};

		struct FCustomRow
		{
			FDetailRowDrawer Draw;
			FDetailWidgetRow Widget;
			FDetailRowSearchKeywords DynamicKeywords;
		};

		struct FChildLayoutRow
		{
			DObject* Object;
			std::shared_ptr<FDetailLayoutBuilder> Layout;
			std::string GroupLabel;
		};

		struct FRow
		{
			const FCategory* Category = nullptr;
			std::string SearchText;
			std::variant<FPropertyRow, FCustomRow, FFunctionGroup, FChildLayoutRow> Content;
		};

		// Stores category presentation and forwards its rows to the host layout.
		class FCategory final : public IDetailCategoryBuilder
		{
		public:
			FCategory(FDetailLayoutBuilder& InOwner, std::string_view InName, std::string_view InLabel,
				const FCategory* Parent)
				: Owner(InOwner), Name(InName), Label(InLabel)
			{
				if (Parent) Path = Parent->Path;
				Path.push_back(this);
			}
			auto AddProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
				const FPropertyViewOptions& Options, std::string_view SearchKeywords) -> bool override;
			auto AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
				FDetailRowSearchKeywords DynamicKeywords = {}) -> FDetailWidgetRow& override;
			auto AddFunction(const DFunction& Function) -> void override;
			auto SetSortOrder(int32 InOrder) -> void override { SortOrder = InOrder; Owner.bVisibleRowsDirty = true; }
			auto SetTooltip(std::string_view InTooltip) -> void override { Tooltip = InTooltip; }
			auto SetInitiallyCollapsed(bool bCollapsed) -> void override { bInitiallyCollapsed = bCollapsed; }
			FDetailLayoutBuilder& Owner;
			std::string Name;
			std::string Label;
			std::string Tooltip;
			std::vector<const FCategory*> Path;
			mutable size_t VisibleRowEnd = 0;
			int32 SortOrder = 0;
			bool bInitiallyCollapsed = false;
		};

		auto MatchesSearch(std::string_view Candidate) const -> bool;
		auto MatchesPropertySearch(const FPropertyRow& Row, std::string_view Keywords) const -> bool;
		auto MatchesRow(const FRow& Row) const -> bool;
		auto FindOrAddCategory(std::string_view Name, std::string_view DisplayName = {}) -> FCategory&;
		auto AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex, const FPropertyViewOptions& Options,
			std::string_view SearchKeywords, const FCategory* Category) -> bool;
		auto AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
			FDetailRowSearchKeywords DynamicKeywords, const FCategory* Category) -> FDetailWidgetRow&;
		auto AddFunction(const DFunction& Function, const FCategory* Category) -> void;
		static auto DrawFunctionGroup(const FFunctionGroup& Group, FPropertyView& View,
			const FPropertyViewContext& Context) -> std::optional<FEditorFunctionRequest>;
		auto IsRowVisible(const FRow& Row) const -> bool;
		auto InvalidateSearch() -> void;
		auto PrepareVisibleRows() const -> void;

		std::string SearchText;
		std::deque<FRow> Rows;
		std::unordered_set<FPropertyRowKey, FPropertyRowKeyHash> SuppressedDefaultRows;
		mutable std::vector<const FRow*> VisibleRows;
		mutable bool bVisibleRowsDirty = true;
		std::unordered_set<const FProperty*> HiddenProperties;
		std::vector<FName> PlacedFunctionNames;
		bool bReplaceDefaultProperties = false;
		std::vector<std::unique_ptr<FCategory>> Categories;
		std::unordered_set<std::string> HiddenCategories;
		DObject* InspectedObject = nullptr;
		IDetailHostContext* HostContext = nullptr;
		std::optional<uint64> RegistryRevision;
		std::function<bool()> CacheValidator;
		std::function<bool()> SearchValidator;
		bool bCustomizationBound = false;
	};

}
