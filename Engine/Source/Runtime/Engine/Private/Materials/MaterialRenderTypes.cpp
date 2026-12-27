#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace Durin
{
	// The layout is an aliasing reference into the owning map. Its address
	// identifies the program even when different maps have equal layouts.
	auto FUniformExpressionCache::IsEvaluatedFor(const FMaterialShaderMap* Map) const -> bool
	{
		return Map && &Representation.GetLayout() == &Map->GetUniformExpressionSet().Layout
			&& Representation.GetResources().size() == Representation.GetLayout().Resources.size();
	}

	auto FUniformExpressionCache::Evaluate(const std::shared_ptr<const FMaterialShaderMap>& Map,
		const FMaterialInstanceParameterSet& Parameters) -> bool
	{
		if (IsEvaluatedFor(Map.get())) return true;
		if (Map && &Representation.GetLayout() == &Map->GetUniformExpressionSet().Layout)
		{
			if (Representation.BindResources(Map->GetUniformExpressionSet(), Parameters)) return true;
			InvalidateUniformExpressionCache();
			return false;
		}
		InvalidateUniformExpressionCache();
		return Map && FUniformExpressionSet::Evaluate({Map, &Map->GetUniformExpressionSet()}, Parameters, Representation);
	}

	auto FUniformExpressionCache::UpdateUniformBuffer(FRHICommandListImmediate& Commands, const std::shared_ptr<const FMaterialShaderMap>& Map,
		std::span<FRHIResource* const> Resources)
		-> void
	{
		CheckRenderingThread();
		require(!Commands.IsInsideRenderPass());
		const auto& Material = Representation;
		require(IsEvaluatedFor(Map.get()));
		// Every accepted layout uses a prefix of the same texture/sampler pairs.
		static const auto Members = [] {
			std::array<FRHIUniformBufferResource, 2 * MaterialRenderMaxResourceCount> Pairs{};
			for (size_t Index = 0; Index < Pairs.size(); Index += 2)
			{
				Pairs[Index].Type = ERHIBindingType::Texture;
				Pairs[Index + 1].Type = ERHIBindingType::Sampler;
			}
			return Pairs;
		}();
		require(Resources.size() == 2 * Material.GetResources().size() && Resources.size() <= Members.size());
		// Retained commands share this logical binding. RHI replay owns the ordered physical versions.
		if (!UniformBuffer) UniformBuffer = FUniformBuffer::Create();
		UniformBuffer->Update(Commands, Material.GetUniformPayload(), Resources, std::span(Members).first(Resources.size()));
		PublishedLayout = Material.GetLayout().Identity;
		bPublished = UniformBuffer->GetRHI() != nullptr;
	}
	auto MakeErrorMaterialRenderLayout() -> FMaterialRenderLayout
	{
		static const FMaterialRenderLayout Layout = [] {
			FUniformExpressionSet Empty;
			const auto Result = Empty.Finalize();
			require(static_cast<bool>(Result));
			return Empty.Layout;
		}();
		return Layout;
	}

}
