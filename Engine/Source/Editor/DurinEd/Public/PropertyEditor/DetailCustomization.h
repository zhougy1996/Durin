#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "PropertyEditor/PropertyView.h"
#include "PropertyEditor/DetailWidgetRow.h"
#include "DObject/Function.h"

namespace Durin
{
	class FDetailLayoutBuilder;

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

	// Supplies the inspected object, host services, and declarative layout operations.
	class IDetailLayoutBuilder
	{
	public:
		virtual ~IDetailLayoutBuilder() = default;
		virtual auto GetObject() const -> DObject* = 0;
		// Without an index, a fixed array is addressed as a whole.
		virtual auto GetProperty(FName Member) const -> std::shared_ptr<PropertyEditor::IPropertyHandle> = 0;
		virtual auto GetProperty(FName Member, uint32 ArrayIndex) const -> std::shared_ptr<PropertyEditor::IPropertyHandle> = 0;
		virtual auto GetHostContext() const -> IDetailHostContext* = 0;
		// A path such as "Rendering|Shadows" creates a child category under Rendering.
		virtual auto EditCategory(std::string_view Name, std::string_view DisplayName = {}) -> IDetailCategoryBuilder& = 0;
		virtual auto HideCategory(std::string_view Name) -> void = 0;
		virtual auto AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer = {},
			FDetailRowSearchKeywords DynamicKeywords = {}) -> FDetailWidgetRow& = 0;
		virtual auto HideProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle) -> void = 0;
		virtual auto ReplaceDefaultProperties() -> void = 0;
		virtual auto AddFunction(const DFunction& Function) -> void = 0;
	};

	// Defines an editor-side layout for one reflected object class.
	class IDetailCustomization
	{
	public:
		virtual ~IDetailCustomization() = default;
		virtual auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void = 0;
		// Runs after every registered customization has declared its rows and targets.
		virtual auto FinalizeDetails(FDetailLayoutBuilder&) -> void {}
	};
}
