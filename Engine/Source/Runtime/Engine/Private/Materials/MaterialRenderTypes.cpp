#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace Durin
{
	auto FUniformExpressionCache::UpdateUniformBuffer(FRHICommandListImmediate& Commands, const std::shared_ptr<const FMaterialShaderMap>& Map,
		std::span<FRHIResource* const> Resources)
		-> void
	{
		CheckRenderingThread();
		require(!Commands.IsInsideRenderPass());
		const auto& Material = Representation;
		require(Map && Material.GetRecordId());
		require(Map->GetUniformExpressionSet().Layout.Identity == Material.GetLayout().Identity);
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
		CachedShaderMap = Map;
	}
	auto MakeErrorMaterialRenderLayout() -> FMaterialRenderLayout
	{
		static const FMaterialRenderLayout Layout = CompileMaterialLayout({}).Layout;
		return Layout;
	}

}
