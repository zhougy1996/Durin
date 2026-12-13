#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialCompileLifecycle.h"

namespace Durin { struct FMaterialCompilerDependency; }

namespace Durin::MaterialReload
{
	auto LoadFunctionBody(std::string_view Path) -> std::expected<std::string_view, std::string>;
	// Game-thread subscriptions cover the accepted map and any replacement in flight.
	auto Track(const std::shared_ptr<FMaterialResource>& Resource) -> void;
	auto TrackFailedEnvironment(const std::shared_ptr<FMaterialResource>& Resource) -> void;
	auto Forget(FMaterialResource& Resource) -> void;
	auto AreCurrent(const std::string& Target, std::span<const FMaterialCompilerDependency> Dependencies) -> bool;
	auto Discover() -> void;
	auto TakeAffected() -> std::vector<std::weak_ptr<FMaterialResource>>;
	ENGINE_API auto IsSourcePathIndexedForTests(std::string_view Path) -> bool;
}
