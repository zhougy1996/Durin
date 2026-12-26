#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailCustomization.h"
#include "PropertyEditor/DetailTreeNode.h"
#include "PropertyEditor/EditorFunctionAction.h"

namespace Durin::PropertyEditor { enum class EPropertyDataValidationResult : uint8; struct FRootPropertyNodeList; }

namespace Durin
{
	// Builds searchable reflected and custom rows for one details view.
	class FDetailLayoutBuilderImpl final : public IDetailLayoutBuilder
	{
	public:
		explicit FDetailLayoutBuilderImpl(std::string_view InSearchText = {}, std::shared_ptr<IDetailHostContext> InHostContext = {},
			const FDetailLayoutBuilderImpl* Parent = nullptr);
		FDetailLayoutBuilderImpl(const FDetailLayoutBuilderImpl&) = delete;
		FDetailLayoutBuilderImpl(FDetailLayoutBuilderImpl&&) = delete;
		auto operator=(const FDetailLayoutBuilderImpl&) -> FDetailLayoutBuilderImpl& = delete;
		auto operator=(FDetailLayoutBuilderImpl&&) -> FDetailLayoutBuilderImpl& = delete;
		auto ApplyCustomization(DObject* Object, IDetailCustomization& Customization) -> void override;
		auto ApplyRegisteredCustomizations(DObject* Object) -> void override;
		auto GetObject() const -> DObject* override { return InspectedObject; }
		auto GetProperty(FName Member) const -> std::shared_ptr<PropertyEditor::IPropertyHandle> override;
		auto GetProperty(FName Member, uint32 ArrayIndex) const -> std::shared_ptr<PropertyEditor::IPropertyHandle> override;
		auto SetSearchText(std::string_view Text) -> void override;
		auto EnsureDataIsValid() const -> PropertyEditor::EPropertyDataValidationResult override;
		auto RefreshSearchData() -> bool override;
		// Returns whether dynamic search data still matches its previous snapshot.
		auto SetSearchValidator(std::function<bool()> Validator) -> void override { SearchValidator = std::move(Validator); }
		auto GetHostContext() const -> IDetailHostContext* override { return HostContext; }
		auto SetHostContext(IDetailHostContext* Host) -> void { HostContext = Host; }
		auto SetCacheValidator(std::function<bool()> Validator) -> void override { CacheValidator = std::move(Validator); }
		auto IsCacheValid() const -> bool override { return !CacheValidator || CacheValidator(); }
		// Retained hosts also check registrations before dispatching callbacks between frames.
		auto AreCustomizationsCurrent() const -> bool override;
		auto EditCategory(std::string_view Name, std::string_view DisplayName = {}) -> IDetailCategoryBuilder& override;
		auto HideCategory(std::string_view Name) -> void override;
		auto IsCategoryHidden(std::string_view Name) const -> bool override;
		auto AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex = 0,
			const FPropertyViewOptions& Options = {}, std::string_view SearchKeywords = {}) -> void override;
		auto AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer = {},
			FDetailRowSearchKeywords DynamicKeywords = {}) -> FDetailWidgetRow& override;
		auto AddChildLayout(std::shared_ptr<IDetailLayoutBuilder> Child, std::string_view SearchKeywords,
			std::string_view GroupLabel = {}) -> void override;
		// Suppresses the whole property across objects when composing a layout.
		auto HideProperty(FProperty* Property) -> void override;
		auto HideProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle) -> void override;
		auto ReplaceDefaultProperties() -> void override;
		auto IsDefaultPropertySuppressed(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool override;
		auto ShouldDrawDefaultProperty(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool override;
		// Appends remaining reflected rows to the same category layout as custom rows.
		auto AddDefaultProperties(DObject* Object, bool bIncludeTransient = true) -> void override;
		auto AddDefaultFunctions() -> void override;
		auto AddFunction(const DFunction& Function) -> void override;
		auto GetVisibleRowCount() const -> uint32 override;

		auto GetRootTreeNodes() const -> FDetailTreeNodes override;
		auto CreateChildLayout(std::shared_ptr<IDetailHostContext> Host) const -> std::shared_ptr<IDetailLayoutBuilder> override;
		auto DrawRows(FPropertyView& PropertyView,
			const FPropertyViewContext& ViewContext) const -> FDetailLayoutBuilderResult override;

	private:
		friend class FDetailCategoryImpl;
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

		auto MatchesSearch(std::string_view Candidate) const -> bool;
		auto MatchesPropertySearch(const FDetailPropertyRow& Row, std::string_view Keywords) const -> bool;
		auto MatchesRow(const FDetailItemNode& Row) const -> bool;
		auto FindOrAddCategory(std::string_view Name, std::string_view DisplayName = {}) -> FDetailCategoryImpl&;
		auto AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex, const FPropertyViewOptions& Options,
			std::string_view SearchKeywords, const FDetailCategoryImpl* Category) -> bool;
		auto AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
			FDetailRowSearchKeywords DynamicKeywords, const FDetailCategoryImpl* Category) -> FDetailWidgetRow&;
		auto AddFunction(const DFunction& Function, const FDetailCategoryImpl* Category) -> void;
		static auto DrawFunctionGroup(const FFunctionGroup& Group, FPropertyView& View,
			const FPropertyViewContext& Context) -> std::optional<FEditorFunctionRequest>;
		auto IsRowVisible(const FDetailItemNode& Row) const -> bool;
		auto InvalidateSearch() -> void;
		auto FilterDetailLayout() const -> void;

		std::string SearchText;
		std::deque<FDetailItemNode> Rows;
		std::unordered_set<FPropertyRowKey, FPropertyRowKeyHash> SuppressedDefaultRows;
		mutable std::vector<const IDetailTreeNode*> FilteredRootTreeNodes;
		mutable std::vector<const FDetailWidgetRow*> SearchDependencies;
		mutable uint32 VisibleRowCount = 0;
		mutable bool bFilterDirty = true;
		std::unordered_set<const FProperty*> HiddenProperties;
		std::vector<FName> PlacedFunctionNames;
		bool bReplaceDefaultProperties = false;
		std::vector<std::unique_ptr<FDetailCategoryImpl>> Categories;
		std::unordered_set<std::string> HiddenCategories;
		auto BindProperty(DObject* Owner, FName Member, std::optional<uint32> Index = {}) const
			-> std::shared_ptr<PropertyEditor::IPropertyHandle>;
		std::shared_ptr<PropertyEditor::FRootPropertyNodeList> RootPropertyNodes;
		DObject* InspectedObject = nullptr;
		std::shared_ptr<IDetailHostContext> OwnedHost;
		IDetailHostContext* HostContext = nullptr;
		std::optional<uint64> RegistryRevision;
		std::function<bool()> CacheValidator;
		std::function<bool()> SearchValidator;
		bool bCustomizationBound = false;
	};

}
