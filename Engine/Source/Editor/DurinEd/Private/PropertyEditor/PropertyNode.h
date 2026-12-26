#pragma once

#include "PropertyEditor/ResolvedPropertyValue.h"
#include "DObject/ObjectKey.h"

namespace Durin::PropertyEditor
{
	// Passive projections share only within one uninterrupted traversal.
	struct FPropertyReadScope
	{
		FPropertyReadScope() { Invalidate(); }
		~FPropertyReadScope() { Invalidate(); }
		static auto Invalidate() -> void { ++Pass; }
		static inline thread_local uint64 Pass = 0;
	};

	class FPropertyNode;
	class FItemPropertyNode;
	class FComplexPropertyNode;
	struct FRootPropertyNodeList;

	enum class EPropertyNodeFlags : uint8 { None, RequiresValidation };

	// One address per root. Multi-object handles compose roots in selection order.
	// The tuple preserves the property-specific accessor and the physical array index.
	struct FAddressPair
	{
		FObjectKey Object;
		FResolvedPropertyValue Value;
	};
	using FReadAddressListData = std::optional<FAddressPair>;
	using FReadAddressList = std::optional<FResolvedPropertyValue>;

	struct FPropertyNodeInitParams
	{
		FPropertyEditTarget Target;
		const FProperty* Projection = nullptr;
	};

	// Layouts own their roots. Independent handles keep the tree alive themselves.
	struct FPropertyNodeBinding
	{
		std::weak_ptr<FItemPropertyNode> Node;
		std::shared_ptr<FComplexPropertyNode> StandaloneRoot;
		// Independent forms can still own the root after its view has closed.
		std::optional<std::weak_ptr<FRootPropertyNodeList>> View;
		auto Pin() const -> std::shared_ptr<FItemPropertyNode>
		{
			return View && View->expired() ? nullptr : Node.lock();
		}
	};

	class FPropertyNode : public std::enable_shared_from_this<FPropertyNode>
	{
	public:
		virtual ~FPropertyNode() = default;
		auto ClearCachedReadAddresses(bool bRecursive = true) -> void;
		auto RequiresValidation() const -> bool { return Flags == EPropertyNodeFlags::RequiresValidation; }
		auto HasCachedReadAddress() const -> bool { return CachedReadAddresses.has_value(); }
		auto GetParentNodeSharedPtr() const -> std::shared_ptr<FPropertyNode> { return ParentNode.lock(); }
		auto GetChildNode(FPropertyNodeInitParams Params) -> std::shared_ptr<FItemPropertyNode>;

	protected:
		virtual auto GetObjectRoot() -> std::shared_ptr<FComplexPropertyNode> = 0;
		std::weak_ptr<FPropertyNode> ParentNode;
		EPropertyNodeFlags Flags = EPropertyNodeFlags::None;
		FReadAddressListData CachedReadAddresses;

		auto InitNode(FPropertyNodeInitParams Params) -> std::shared_ptr<FItemPropertyNode>;

	private:
		std::vector<std::shared_ptr<FItemPropertyNode>> ChildNodes;
	};

	class FComplexPropertyNode : public FPropertyNode
	{
	public:
		virtual auto GetObject() const -> DObject* = 0;
		virtual auto GetReadAddressUncached(const FPropertyEditTarget& Target) const -> FReadAddressList = 0;
		virtual auto RegisterContainer(const std::shared_ptr<FItemPropertyNode>& Node) -> void = 0;
	};
}
