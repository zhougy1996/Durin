#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "RHIDefinitions.h"
#include "Materials/MaterialCompileLifecycle.h"

namespace Durin { struct FMaterial; struct FMaterialCompilerDependency; struct FMaterialShaderMapInputs; }

namespace Durin::MaterialReload
{
	auto LoadFunctionBody(std::string_view Path) -> std::expected<std::string_view, std::string>;
	// Game-thread subscriptions cover the accepted map and any replacement in flight.
	auto Track(const std::shared_ptr<FMaterial>& Resource, const FMaterialShaderMapInputs* Pending = nullptr) -> void;
	auto TrackFailedEnvironment(const std::shared_ptr<FMaterial>& Resource) -> void;
	auto Forget(FMaterial& Resource) -> void;
	auto AreCurrent(const FShaderTargetIdentity& Target, std::span<const FMaterialCompilerDependency> Dependencies) -> bool;
	auto Discover() -> void;
	auto TakeAffected() -> std::vector<std::weak_ptr<FMaterial>>;
}
#endif
