#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/PropertyNode.h"

namespace Durin::PropertyEditor
{
	struct FRotationCache;

	class FItemPropertyNode final : public FPropertyNode
	{
	public:
		FItemPropertyNode(const std::shared_ptr<FPropertyNode>& Parent, const std::shared_ptr<FComplexPropertyNode>& InRoot,
			FPropertyNodeInitParams Params);
		~FItemPropertyNode() override;
		auto GetReadAddress() -> FReadAddressList;
		auto EnsureDataIsValid() -> EPropertyDataValidationResult;
		auto ResolveTarget() const -> FPropertyEditTarget;
		auto GetEditState() -> EPropertyEditState;
		auto IsContainerRow() const -> bool { return Target.BoundRevision || Target.MatchesRow; }
		auto TrackContainer() -> void;
		auto HasValidatedCount(uint64 Revision) const -> bool;
		auto GetRevision() const -> uint64;
		auto GetNumElements() -> std::optional<uint64>;
		auto RebuildChildren(bool bNotifyView = true) -> void;
		auto GetElementNode(FPropertyEditTarget Target) -> std::shared_ptr<FItemPropertyNode>;
		auto FindChildPropertyNode(FName Name) -> std::shared_ptr<FItemPropertyNode>;
		auto GetProjection() const -> const FProperty* { return Projection; }
		auto GetObject() const -> DObject*;
		auto GetPath() const -> const FPropertyEditTarget& { return Target; }
		std::shared_ptr<FRotationCache> RotationCache;

	private:
		friend class FPropertyHandleBase;
		auto GetObjectRoot() -> std::shared_ptr<FComplexPropertyNode> override { return Root.lock(); }
		auto ReadCount() const -> std::optional<uint64>;
		struct FContainerData;
		std::unique_ptr<FContainerData> Container;
		std::weak_ptr<FComplexPropertyNode> Root;
		uint64 UpdateEditConstStateEpoch = 0;
		EPropertyEditState CachedEditState = EPropertyEditState::ReadOnly;
		FPropertyEditTarget Target;
		const FProperty* Projection;
	};
}
