#include "SceneInfo.h"
#include "Renderers/GPUSceneRendering.h"
#include "RDG/RDG.h"
#include "GPUScene.h"
#include "PrimitiveSceneShaderData.h"

namespace Durin
{
	FGPUSceneDynamicContext::FGPUSceneDynamicContext(std::shared_ptr<FGPUScene> InGPUScene) : GPUScene(InGPUScene ? InGPUScene : CreateRenderResource<FGPUScene>()) {}

	auto FGPUSceneResourceParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FGPUSceneResourceParameters;
		static const std::array Members{
#define GPU_SCENE_UNIFORM_PARAMETER(Owner, Name, ...) MakeRDGBufferSRVMetadata<P, decltype(Name)>(#Name, offsetof(P, Name)),
#include "Material/GPUSceneUniformParameters.inl"
#undef GPU_SCENE_UNIFORM_PARAMETER
		};
		static const FRDGUniformBufferLayout Layout(Members, ERHIUniformBufferStaticSlot::Scene);
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FGPUSceneResourceParameters", Members, &Layout);
		return &Metadata;
	}

	auto FGPUScenePrimitiveCollector::GetPersistentInstance(const FPrimitiveSceneInfo& Info, const FMeshBatch& Mesh) const
		-> FResolvedSceneInstance
	{
		using E = EInstanceSelectionError;
		if ((Mesh.InstanceSceneDataId.IsValid() && (Mesh.bFetchInstanceCountFromScene || Mesh.InstanceRuns))
			|| (Mesh.bFetchInstanceCountFromScene && (Mesh.InstanceRuns || (Mesh.Winding != 1 && Mesh.Winding != -1))))
			return std::unexpected(E::InvalidAddress);
		if (!Info.NumInstanceSceneDataEntries) return std::unexpected(E::Empty);
		if (Mesh.bFetchInstanceCountFromScene)
		{
			if (!Info.GetInstanceRangeCount(Mesh.Winding)) return std::unexpected(E::Empty);
			if (Info.InstanceGroups)
			{
				const auto& Group = (*Info.InstanceGroups)[Mesh.Winding < 0];
				return FGPUScenePrimitiveData{Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries, {Info.InstanceGroups, &Group}};
			}
			return FGPUScenePrimitiveData{Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries};
		}
		if (Mesh.InstanceRuns)
		{
			// Published runs already exclude inactive rows and fit this primitive.
			if (Info.InstanceGroups && std::ranges::any_of(*Info.InstanceGroups, [&](const auto& Group) {
				return &Group == Mesh.InstanceRuns.get() && Group.NumInstances;
			})) return FGPUScenePrimitiveData{Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries, Mesh.InstanceRuns};
			if (Info.bHasInactiveInstances) return std::unexpected(E::InvalidAddress);
			uint64 Count = 0;
			for (const auto& Page : Mesh.InstanceRuns->Pages)
			{
				for (const auto& Run : Page.GetRuns(Mesh.InstanceRuns->Sign))
				{
					if (Run.LastRelativeInstance < Run.FirstRelativeInstance || Run.LastRelativeInstance >= Info.NumInstanceSceneDataEntries)
						return std::unexpected(E::InvalidAddress);
					Count += Run.GetNumInstances();
				}
			}
			if (!Count || Count != Mesh.InstanceRuns->NumInstances) return std::unexpected(E::InvalidAddress);
			return FGPUScenePrimitiveData{Info.InstanceSceneDataOffset, Info.NumInstanceSceneDataEntries, Mesh.InstanceRuns};
		}
		const auto& GPUScene = Context.GetGPUScene();
		const auto Id = Mesh.InstanceSceneDataId.IsValid()
			? GPUScene.FindInstanceId(Info.GetPersistentIndex(), Mesh.InstanceSceneDataId).value_or(INDEX_NONE_U32)
			: Info.InstanceSceneDataOffset;
		if (Id == INDEX_NONE_U32) return std::unexpected(E::InvalidAddress);
		if (!GPUScene.IsInstanceActive(Info, Id)) return std::unexpected(E::Empty);
		return FGPUScenePrimitiveData{.InstanceId = Id, .bSceneRow = Mesh.InstanceSceneDataId.IsValid()};
	}

}
