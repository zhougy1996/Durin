#pragma once
#include "CoreMinimal.h"
#include "RHIDefinitions.h"
#include "Materials/MaterialCompileLifecycle.h"

namespace Durin { struct FMaterialCompilerDependency; struct FMaterialCompilerEnvironment; }

namespace Durin::MaterialReload
{
	auto LoadFunctionBody(std::string_view Path) -> std::expected<std::string_view, std::string>;
	// Game-thread subscriptions cover the accepted map and any replacement in flight.
	auto Track(const std::shared_ptr<FMaterial>& Resource, const FMaterialCompilerEnvironment* Pending = nullptr) -> void;
	auto TrackFailedEnvironment(const std::shared_ptr<FMaterial>& Resource) -> void;
	auto Forget(FMaterial& Resource) -> void;
	auto AreCurrent(const FShaderTargetIdentity& Target, std::span<const FMaterialCompilerDependency> Dependencies) -> bool;
	auto Discover() -> void;
	auto TakeAffected() -> std::vector<std::weak_ptr<FMaterial>>;
	ENGINE_API auto IsSourcePathIndexedForTests(std::string_view Path) -> bool;
}
