#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialParameterValues.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace Durin
{
	void FUniformExpressionCache::ReleaseIncompatibleBuffer(const FMaterialShaderMap* Map)
	{
		if (UniformBuffer && UniformBuffer->GetRHI() && (!Map || !Map->GetUniformProgram()
			|| PublishedLayout != Map->GetUniformExpressionSet().Layout.Identity))
			UniformBuffer->ReleaseRHI();
	}

	auto FUniformExpressionCache::HasNumericSnapshot(const FMaterialShaderMap* Map) const -> bool
	{
		return Map && EvaluatedMap.lock().get() == Map && Representation.GetProgram() == Map->GetUniformProgram().get();
	}

	auto FUniformExpressionCache::IsEvaluatedFor(const FMaterialShaderMap* Map) const -> bool
	{
		return HasNumericSnapshot(Map) && Representation.HasBindings();
	}

	auto FUniformExpressionCache::Evaluate(const std::shared_ptr<const FMaterialShaderMap>& Map,
		const FMaterialUniformInputs& Parameters) -> bool
	{
		if (!Map || !Map->GetUniformProgram() || !Parameters.IsCompleteFor(Map->GetUniformExpressionSet()))
		{
			InvalidateUniformExpressionCache();
			return false;
		}
		if (HasNumericSnapshot(Map.get()))
		{
			if (!Representation.HasBindings()) Representation.BindResources(Parameters);
			return true;
		}
		InvalidateUniformExpressionCache();
		if (!FUniformExpressionSet::Evaluate(Map->GetUniformProgram(), Parameters, Representation)) return false;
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
		PublishedLayout = Material.GetLayout().Identity;
		bPublished = UniformBuffer->GetRHI() != nullptr;
	}
}
