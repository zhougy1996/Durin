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
		const auto Payload = Material.GetUniformPayload();
		require(Resources.size() == 2 * Material.GetResources().size() && Resources.size() <= 2 * MaterialRenderMaxResourceCount);

		// Material layouts always use texture/sampler pairs, so the two sizes determine compatibility.
		if (UniformBuffer && UniformBuffer->GetSize() == Payload.size()
			&& UniformBuffer->GetLayout().Resources.size() == Resources.size())
		{
			Commands.UpdateUniformBuffer(UniformBuffer.GetReference(), Payload, Resources);
		}
		else
		{
			FRHIUniformBufferLayout Layout{static_cast<uint32>(Payload.size())};
			Layout.Resources.reserve(Resources.size());
			for (size_t Index = 0; Index < Resources.size(); Index += 2)
			{
				Layout.Resources.push_back({ERHIBindingType::Texture});
				Layout.Resources.push_back({ERHIBindingType::Sampler});
			}
			UniformBuffer = Commands.CreateUniformBuffer(Layout, ERHIBufferLifetimeUsage::MultiFrame, Payload, Resources);
			require(UniformBuffer);
		}
		bPublished = true;
	}
}
