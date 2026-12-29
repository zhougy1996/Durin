#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailGroup.h"
#include "PropertyEditor/PropertyHandle.h"

namespace Durin
{
	namespace PropertyEditor
	{
		struct FDetailRowContext;
		struct FRetainedPropertyRow;
	}

	struct FDetailNodeGeneration;
	class FDetailWidgetRow;
	class IDetailTreeNode;
	using FDetailTreeNodes = std::span<const IDetailTreeNode* const>;

	struct FDetailPropertyOptions
	{
		std::string Label;
	};

	class IDetailPropertyRow
	{
	public:
		virtual ~IDetailPropertyRow() = default;
		// Fixed slots share the member handle for collection operations.
		virtual auto GetPropertyHandle() const -> std::shared_ptr<PropertyEditor::IPropertyHandle> = 0;
		virtual auto GetArrayIndex() const -> uint32 = 0;
		virtual auto GetOptions() const -> const FDetailPropertyOptions& = 0;
	};

	enum class EDetailNodeType : uint8 { Category, Item, Object };

	// Nodes belong to the layout. Reacquire filtered spans after changing the query.
	class IDetailTreeNode
	{
	public:
		virtual ~IDetailTreeNode() = default;
		// Defer structural changes until the next validation pass, outside input dispatch.
		virtual auto RequestRebuildChildren() const -> void = 0;
		virtual auto GetRebuildRevision() const -> uint64 { return 0; }
		virtual auto GenerateChildren(FDetailNodeGeneration& Generation) const -> void = 0;
		virtual auto GetPropertyEditor() const -> const PropertyEditor::FRetainedPropertyRow* = 0;
		virtual auto GenerateWidgetForTableView(PropertyEditor::FDetailRowContext& Context) const -> void = 0;
		virtual auto GetNodeType() const -> EDetailNodeType = 0;
		virtual auto GetChildren() const -> FDetailTreeNodes = 0;
		virtual auto GetRow() const -> const IDetailPropertyRow* = 0;
		virtual auto GetWidgetRow() const -> const FDetailWidgetRow* = 0;
		virtual auto GetObject() const -> DObject* = 0;
		virtual auto GetGroup() const -> FDetailGroup = 0;
		virtual auto GetChildFilter() const -> std::string_view = 0;
	};
}
