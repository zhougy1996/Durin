#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectGlobals.h"
#include "Engine/Engine.h"
#include "Materials/Material.h"
#include "Misc/MountPaths.h"
#include "Templates/GuardValue.h"

namespace Durin::Testing
{
	class FRenderTestEngine final : public DEngine
	{
	public:
		FRenderTestEngine(IRendererModule& Renderer, EWorldType Type)
			: DEngine(FObjectInitializer::Get()), WorldType(Type) { RendererModule = &Renderer; }

		auto GetInitialWorldType() const -> EWorldType override { return WorldType; }

	private:
		EWorldType WorldType;
	};

	// Borrowed hosts and queues must outlive the case-local bindings.
	class FEngineTestEnvironment final
	{
	public:
		FEngineTestEnvironment() = default;
		explicit FEngineTestEnvironment(DEngine* Engine) { SetEngine(Engine); }
		~FEngineTestEnvironment() { Reset(); }

		// CPU material tests can publish proxies without mounting engine content.
		[[nodiscard]] auto InitForMaterialTests() -> bool
		{
			return !FMountPaths::FindMountForVirtualPath(DMaterial::DefaultMaterialPackagePath)
				|| InitDefaultMaterials();
		}

		// Preserve the build's automatic component PSO policy unless a case needs a specific host.
		[[nodiscard]] auto InitForRendering(IRendererModule& Renderer,
			EWorldType Type = DURIN_WITH_EDITOR ? EWorldType::Editor : EWorldType::Game) -> bool
		{
			if (!InitDefaultMaterials()) return false;
			auto NewHost = std::make_unique<FRenderTestEngine>(Renderer, Type);
			SetEngine(NewHost.get());
			Host = std::move(NewHost);
			return true;
		}

		auto SetEngine(DEngine* Engine) -> void { EngineOverride.emplace(GEngine, Engine); }
		auto RestoreEngine() -> void { EngineOverride.reset(); }

		[[nodiscard]] auto InitDefaultMaterials() -> bool
		{
			if (DMaterial::GetDefaultMaterial()) return true;
			bOwnsDefaultMaterials = DMaterial::InitDefaultMaterials();
			return bOwnsDefaultMaterials;
		}

		auto Reset() -> void
		{
			RestoreEngine();
			Host.reset();
			if (std::exchange(bOwnsDefaultMaterials, false)) DMaterial::ShutdownDefaultMaterials();
		}

	private:
		std::unique_ptr<FRenderTestEngine> Host;
		std::optional<TGuardValue<DEngine*>> EngineOverride;
		bool bOwnsDefaultMaterials = false;
	};
}
