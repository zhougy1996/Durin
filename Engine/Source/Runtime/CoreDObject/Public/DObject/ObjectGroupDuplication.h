#pragma once

#include "DObject/Archive.h"
#include "DObject/ObjectKey.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	// Validated copies held until the caller finishes preparing their attachments.
	class FDuplicatePostLoad
	{
	public:
		FDuplicatePostLoad() = default;
		FDuplicatePostLoad(FDuplicatePostLoad&&) = default;
		auto operator=(FDuplicatePostLoad&&) -> FDuplicatePostLoad& = default;
		COREDOBJECT_API auto Run() -> void;

	private:
		struct FPending
		{
			FObjectKey Root;
			FObjectKey Object;
		};
		std::vector<std::vector<FPending>> ByDepth;
		std::vector<FStrongObjectPtr> KeepAlive;
		auto Dispatch(bool bAtomic) -> bool;
		friend COREDOBJECT_API auto DuplicateObjectGroup(const FObjectDuplicationParameters&, std::span<DObject* const>,
			FDuplicatePostLoad*) -> std::expected<DObject*, FObjectGraphError>;
	};

	// Additional siblings share the first root's flags, destination and PostLoad policy.
	// Passing Deferred queues the validated copies for one independent dispatch per live root.
	COREDOBJECT_API auto DuplicateObjectGroup(const FObjectDuplicationParameters& Parameters,
		std::span<DObject* const> AdditionalRoots, FDuplicatePostLoad* Deferred = nullptr) -> std::expected<DObject*, FObjectGraphError>;

	// Duplicate sibling roots in one identity map so references between their
	// subtrees resolve before validation and PostLoad on any member.
	COREDOBJECT_API auto DuplicateObjectGroup(std::span<DObject* const> Roots, DObject& Destination,
		std::unordered_map<DObject*, DObject*>& Copies, EDuplicateMode Mode = EDuplicateMode::Normal) -> std::expected<DObject*, FObjectGraphError>;
}
