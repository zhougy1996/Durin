#pragma once

#include "CoreMinimal.h"
#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA

#include "EngineAPI.h"

namespace Durin
{
	class DObject;

	// Layout preserves pins. Every other publication invalidates the complete projection.
	enum class EMaterialGraphChange : uint8 { Layout, Graph };

	class FMaterialGraphChangeSource
	{
	public:
		ENGINE_API FMaterialGraphChangeSource();
		ENGINE_API ~FMaterialGraphChangeSource();
		FMaterialGraphChangeSource(const FMaterialGraphChangeSource&) = delete;
		auto operator=(const FMaterialGraphChangeSource&) -> FMaterialGraphChangeSource& = delete;
		ENGINE_API auto Subscribe(std::function<void(EMaterialGraphChange)> Callback) -> FDelegateHandle;
		ENGINE_API auto Unsubscribe(FDelegateHandle Handle) -> void;
		ENGINE_API auto Publish(EMaterialGraphChange Change = EMaterialGraphChange::Graph) -> void;
		// Starts tracking authored publications even without a graph observer.
		ENGINE_API auto GetEditRevision() -> uint64;
		ENGINE_API auto BeginBatch() -> void;
		ENGINE_API auto EndBatch() -> void;
	private:
		auto Flush() -> void;
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};

	ENGINE_API auto GetMaterialGraphChangeSource(DObject& Owner) -> FMaterialGraphChangeSource&;
	class FScopedMaterialGraphChange
	{
	public:
		ENGINE_API explicit FScopedMaterialGraphChange(DObject& Owner);
		ENGINE_API ~FScopedMaterialGraphChange();
		FScopedMaterialGraphChange(const FScopedMaterialGraphChange&) = delete;
		auto operator=(const FScopedMaterialGraphChange&) -> FScopedMaterialGraphChange& = delete;
	private:
		FMaterialGraphChangeSource& Source;
	};
}

#endif
