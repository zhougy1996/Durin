#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailGroup.h"
#include "PropertyEditor/PropertyHandle.h"

namespace Durin
{
	class IDetailTreeNode;
	using FDetailTreeNodes = std::vector<std::shared_ptr<IDetailTreeNode>>;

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

	class IDetailTreeNode
	{
	public:
		virtual ~IDetailTreeNode() = default;
		virtual auto GetNodeType() const -> EDetailNodeType = 0;
		virtual auto GetNodeName() const -> FName = 0;
		virtual auto CreatePropertyHandle() const -> std::shared_ptr<PropertyEditor::IPropertyHandle> = 0;
		virtual auto GetRow() const -> std::shared_ptr<IDetailPropertyRow> = 0;
		virtual auto GetChildren(FDetailTreeNodes& OutChildren, bool bIgnoreVisibility = false) const -> void = 0;
		virtual auto GetInitiallyCollapsed() const -> bool = 0;
		// Defer structural changes until the next validation pass, outside input dispatch.
		virtual auto RequestRebuildChildren() const -> void = 0;
	};
}
