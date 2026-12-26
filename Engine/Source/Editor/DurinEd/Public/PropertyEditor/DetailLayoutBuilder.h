#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "PropertyEditor/PropertyView.h"
#include "PropertyEditor/DetailWidgetRow.h"
#include "DObject/Function.h"
#include "PropertyEditor/EditorFunctionAction.h"
#include "PropertyEditor/IDetailTreeNode.h"

namespace Durin::PropertyEditor { enum class EPropertyDataValidationResult : uint8; }

namespace Durin
{
	class IDetailCustomization;

	// Supplies optional host-specific services without a dependency on a feature editor.
	class IDetailHostContext
	{
	public:
		virtual ~IDetailHostContext() = default;
	};
	using FDetailRowDrawer = std::function<bool(FPropertyView&, const FPropertyViewContext&)>;
	using FDetailRowSearchKeywords = std::function<std::string()>;

	// Declares the contents and order of a named details category.
	class IDetailCategoryBuilder
	{
	public:
		virtual ~IDetailCategoryBuilder() = default;
		// Places a handle to an object member or fixed-array element.
		virtual auto AddProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
			const FPropertyViewOptions& Options = {}, std::string_view SearchKeywords = {}) -> bool = 0;
		// Places a member of another object and includes the object's name and type in search.
		DURINED_API auto AddExternalObjectProperty(DObject& Object, FName Member,
			const FPropertyViewOptions& Options = {}) -> bool;
		virtual auto AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer = {},
			FDetailRowSearchKeywords DynamicKeywords = {}) -> FDetailWidgetRow& = 0;
		virtual auto AddFunction(const DFunction& Function) -> void = 0;
		virtual auto SetSortOrder(int32 SortOrder) -> void = 0;
		virtual auto SetTooltip(std::string_view Tooltip) -> void = 0;
		virtual auto SetInitiallyCollapsed(bool bCollapsed) -> void = 0;
	};

	// Summarizes rows and changes produced by an object details builder.
	struct FDetailLayoutBuilderResult
	{
		uint32 VisibleRowCount = 0;
		bool bChanged = false;
		std::optional<FEditorFunctionRequest> FunctionRequest;
	};

	// Supplies the inspected object, host services, and declarative layout operations.
	class IDetailLayoutBuilder
	{
	public:
		virtual ~IDetailLayoutBuilder() = default;
		virtual auto ApplyCustomization(DObject* Object, IDetailCustomization& Customization) -> void = 0;
		virtual auto ApplyRegisteredCustomizations(DObject* Object) -> void = 0;
		virtual auto GetObject() const -> DObject* = 0;
		virtual auto GetProperty(FName Member) const -> std::shared_ptr<PropertyEditor::IPropertyHandle> = 0;
		virtual auto GetProperty(FName Member, uint32 ArrayIndex) const -> std::shared_ptr<PropertyEditor::IPropertyHandle> = 0;
		virtual auto SetSearchText(std::string_view Text) -> void = 0;
		virtual auto EnsureDataIsValid() const -> PropertyEditor::EPropertyDataValidationResult = 0;
		virtual auto RefreshSearchData() -> bool = 0;
		// Returns whether dynamic search data still matches its previous snapshot.
		virtual auto SetSearchValidator(std::function<bool()> Validator) -> void = 0;
		virtual auto GetHostContext() const -> IDetailHostContext* = 0;
		virtual auto SetCacheValidator(std::function<bool()> Validator) -> void = 0;
		virtual auto IsCacheValid() const -> bool = 0;
		// Retained hosts also check registrations before dispatching callbacks between frames.
		virtual auto AreCustomizationsCurrent() const -> bool = 0;
		virtual auto EditCategory(std::string_view Name, std::string_view DisplayName = {}) -> IDetailCategoryBuilder& = 0;
		virtual auto HideCategory(std::string_view Name) -> void = 0;
		virtual auto IsCategoryHidden(std::string_view Name) const -> bool = 0;
		virtual auto AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex = 0,
			const FPropertyViewOptions& Options = {}, std::string_view SearchKeywords = {}) -> void = 0;
		virtual auto AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer = {},
			FDetailRowSearchKeywords DynamicKeywords = {}) -> FDetailWidgetRow& = 0;
		virtual auto AddChildLayout(std::shared_ptr<IDetailLayoutBuilder> Child, std::string_view SearchKeywords,
			std::string_view GroupLabel = {}) -> void = 0;
		// Suppresses the whole property across objects when composing a layout.
		virtual auto HideProperty(FProperty* Property) -> void = 0;
		virtual auto HideProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle) -> void = 0;
		virtual auto ReplaceDefaultProperties() -> void = 0;
		virtual auto IsDefaultPropertySuppressed(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool = 0;
		virtual auto ShouldDrawDefaultProperty(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool = 0;
		DURINED_API static auto IsDefaultProperty(const FProperty& Property, bool bIncludeTransient) -> bool;
		// Appends remaining reflected rows to the same category layout as custom rows.
		virtual auto AddDefaultProperties(DObject* Object, bool bIncludeTransient = true) -> void = 0;
		virtual auto AddDefaultFunctions() -> void = 0;
		virtual auto AddFunction(const DFunction& Function) -> void = 0;
		virtual auto GetVisibleRowCount() const -> uint32 = 0;
		virtual auto DrawRows(FPropertyView& View, const FPropertyViewContext& Context) const -> FDetailLayoutBuilderResult = 0;
		virtual auto GetRootTreeNodes() const -> FDetailTreeNodes = 0;
		virtual auto CreateChildLayout(std::shared_ptr<IDetailHostContext> Host = {}) const
			-> std::shared_ptr<IDetailLayoutBuilder> = 0;
	};

	DURINED_API auto CreateDetailLayoutBuilder(std::string_view SearchText = {}, std::shared_ptr<IDetailHostContext> Host = {})
		-> std::shared_ptr<IDetailLayoutBuilder>;
}
