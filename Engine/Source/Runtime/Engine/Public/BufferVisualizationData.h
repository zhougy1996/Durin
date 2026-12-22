#pragma once

#include "CoreMinimal.h"
#include "DObject/StrongObjectPtr.h"
#include "EngineAPI.h"
#include "SceneView.h"

namespace Durin
{
	class DMaterialInterface;
	class FYamlNodeView;

	// Game-thread catalog. Record addresses remain stable until shutdown.
	class FBufferVisualizationData
	{
	public:
		struct FRecord
		{
			FName Name;
			TStrongObjectPtr<DMaterialInterface> Material;
			std::string DisplayName;
			bool bApplyAutoExposure = false;
			bool bEnableOnMobile = true;
			EGroundTruthAmbientOcclusionDebugMode Occlusion = EGroundTruthAmbientOcclusionDebugMode::Disabled;
		};

		ENGINE_API bool Initialize();
		ENGINE_API bool Initialize(const FYamlNodeView& Config);
		ENGINE_API void Shutdown();
		bool IsInitialized() const { return bInitialized; }

		ENGINE_API const FRecord* GetRecord(FName Name) const;
		ENGINE_API DMaterialInterface* GetMaterial(FName Name) const;
		ENGINE_API std::string_view GetMaterialDisplayName(FName Name) const;
		static constexpr std::string_view GetMaterialDefaultDisplayName() { return "Overview"; }
		ENGINE_API bool GetMaterialApplyAutoExposure(FName Name) const;
		ENGINE_API bool GetMaterialEnableOnMobile(FName Name) const;
		static constexpr std::string_view GetVisualizationTargetConsoleCommandName() { return "r.BufferVisualizationTarget"; }

		template<class T> void IterateOverAvailableMaterials(T& Iterator) const
		{
			for (const auto& Entry : Records)
				Iterator.ProcessValue(Entry.Name, Entry.Material.Get(), Entry.DisplayName);
		}

		ENGINE_API std::string_view GetUnavailableReason(const FSceneViewSettings& Settings) const;
		ENGINE_API bool SetVisualizationTarget(FSceneViewSettings& Settings, std::string_view Target) const;
		ENGINE_API void SetCurrentOverviewMaterialNames(std::string_view Names);
		bool IsDifferentToCurrentOverviewMaterialNames(std::string_view Names) const { return Names != OverviewNames; }
		auto GetOverviewMaterials() const -> std::span<const FName> { return Overview; }

	private:
		bool bInitialized = false;
		std::vector<FRecord> Records;
		std::string OverviewNames;
		std::vector<FName> Overview;
	};

	ENGINE_API FBufferVisualizationData& GetBufferVisualizationData();
}
