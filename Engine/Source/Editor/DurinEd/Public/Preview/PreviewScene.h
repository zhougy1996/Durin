#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"
#include "DObject/ObjectPtr.h"
#include "RHIFeatureLevel.h"

namespace Durin
{
	class DLevel;
	class DWorld;
	class FSceneInterface;
}

namespace Durin
{
	// Owns a preview World with its own renderer scene.
	class FPreviewScene
	{
	public:
		DURINED_API explicit FPreviewScene(FName Name, std::optional<ERHIFeatureLevel> FeatureLevel = {});
		DURINED_API ~FPreviewScene();

		FPreviewScene(const FPreviewScene&) = delete;
		FPreviewScene& operator=(const FPreviewScene&) = delete;

		auto IsAvailable() const -> bool { return Error.empty() && GetRenderScene() != nullptr; }
		auto GetDiagnostic() const -> const std::string& { return Error; }
		DURINED_API auto GetRenderScene() const -> FSceneInterface*;
		auto GetWorld() const -> DWorld* { return World.Get(); }
		auto GetLevel() const -> DLevel* { return Level.Get(); }

		DURINED_API auto BeginPlay() -> void;
		DURINED_API auto Tick(float DeltaSeconds) -> void;
		DURINED_API auto EndPlay() -> void;

	private:
		auto ReleaseResources() -> void;
		TObjectPtr<DWorld> World;
		TObjectPtr<DLevel> Level;
		std::string Error;
	};
} // namespace Durin
