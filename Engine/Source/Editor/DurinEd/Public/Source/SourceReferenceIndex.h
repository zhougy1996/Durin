#pragma once

#include "CoreMinimal.h"

#include "DObject/AssetPath.h"
#include "DurinEdAPI.h"

namespace Durin
{
	namespace SourceReferencePrivate { struct FSourceReferenceSnapshot; }

	// Reads a process-shared immutable reverse index of serialized source provenance.
	// UI callers request asynchronous revision-driven rebuilds; explicit asset mutation
	// workflows may use Refresh when they must synchronously obtain a current snapshot.
	class FSourceReferenceIndex
	{
	public:
		// GameThread lifecycle boundary before asset services or DurinEd retire.
		static DURINED_API auto Drain() -> void;
		DURINED_API auto RequestRefresh() -> void;
		DURINED_API auto Refresh() -> void;
		DURINED_API auto Invalidate() -> void;
		DURINED_API auto FindReferences(std::string_view SourceVirtualPath) const
			-> std::span<const FTopLevelAssetPath>;

		DURINED_API auto IsBuilding() const -> bool;
		DURINED_API auto IsCurrent() const -> bool;
		DURINED_API auto GetRegistryRevision() const -> uint64;
		DURINED_API auto GetWarning() const -> const std::string&;

	private:
		std::shared_ptr<const SourceReferencePrivate::FSourceReferenceSnapshot> Snapshot;
		uint64 RequestedGeneration = 0;
	};
} // namespace Durin
