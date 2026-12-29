#pragma once

#include "PropertyEditor/PropertyNode.h"
#include "DObject/WeakObjectPtr.h"
#include "Delegates/Delegate.h"

namespace Durin::PropertyEditor
{
	// Multi-selection composes one root per actual owner in selection order.
	class FObjectPropertyNode final : public FComplexPropertyNode
	{
	public:
		explicit FObjectPropertyNode(DObject* InObject);
		~FObjectPropertyNode() override;
		auto GetObject() const -> DObject* override;
		auto GetReadAddressUncached(const FPropertyEditTarget& Target) const -> FReadAddressList override;
		auto EnsureDataIsValid() -> EPropertyDataValidationResult;
		auto RegisterContainer(const std::shared_ptr<FItemPropertyNode>& Node) -> void override;
		auto FindPropertyNode(FName Member, std::optional<uint32> Index) -> std::shared_ptr<FItemPropertyNode>;

	private:
		auto GetObjectRoot() -> std::shared_ptr<FComplexPropertyNode> override
		{
			return std::static_pointer_cast<FObjectPropertyNode>(shared_from_this());
		}
		TWeakObjectPtr<DObject> Object;
		const DClass* ObjectClass;
		std::vector<std::weak_ptr<FItemPropertyNode>> Containers;
		FDelegateHandle Reinstanced, Replayed, Changed;
		bool bReplaced = false;
	};

	struct FRootPropertyNodeList
	{
		bool bRebuildRequested = false;
		auto EnsureDataIsValid() -> EPropertyDataValidationResult;
		auto FindOrAdd(DObject& Owner) -> FObjectPropertyNode&;
	private:
		std::vector<std::shared_ptr<FObjectPropertyNode>> Roots;
	};
}
