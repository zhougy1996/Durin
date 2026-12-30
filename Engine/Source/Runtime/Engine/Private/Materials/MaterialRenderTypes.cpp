#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialUniformInputs.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace Durin
{
	auto FUniformExpressionCache::IsEvaluatedFor(const FMaterialShaderMap* Map) const -> bool
	{
		return Map && EvaluatedMap.lock().get() == Map;
	}

	auto FUniformExpressionCache::Evaluate(const std::shared_ptr<const FMaterialShaderMap>& Map,
		const FMaterialUniformInputs& Parameters) -> bool
	{
		InvalidateUniformExpressionCache();
		if (!Map || !FUniformExpressionSet::Evaluate(Map->GetUniformProgram(), Parameters, Representation)) return false;
		EvaluatedMap = Map;
		return true;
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
		bPublished = UniformBuffer->GetRHI() != nullptr;
	}
}
