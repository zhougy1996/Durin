#include "Materials/MaterialRenderTypes.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace Durin
{
	auto FUniformExpressionCache::UpdateUniformBuffer(FRHICommandListImmediate& Commands, const FMaterialRenderRepresentation& Material,
		std::span<FRHIResource* const> Resources, std::span<const FRHIUniformBufferResource> Members)
		-> bool
	{
		CheckRenderingThread();
		if (Commands.IsInsideRenderPass()) return false;
		// Retained commands share this logical binding. RHI replay owns the ordered physical versions.
		if (!UniformBuffer) UniformBuffer = FUniformBuffer::Create();
		if (!UniformBuffer->Update(Commands, Material.GetUniformPayload(), Resources, Members)) return false;
		CachedRepresentation = Material.GetRecordId();
		return true;
	}
	auto MakeErrorMaterialRenderLayout() -> FMaterialRenderLayout
	{
		static const FMaterialRenderLayout Layout = CompileMaterialLayout({}).Layout;
		return Layout;
	}

	auto ValidateMaterialRenderLayout(const FMaterialRenderLayout& Layout,
		FMaterialRenderValidationDiagnostic& OutDiagnostic) -> bool
	{
		OutDiagnostic = {};
		if (Layout.Identity.Version != CompiledMaterialRenderLayoutVersion)
		{
			OutDiagnostic.Message = "Material render layouts require compiled version 5; migrate and recompile older assets.";
			return false;
		}
		const auto Result = ValidateCompiledMaterialLayout(Layout);
		if (Result) return true;
		OutDiagnostic.Message = std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Result.Error),
			Result.ParameterId.IsValid() ? std::format(" [parameter {}]", Result.ParameterId.ToString()) : "", Result.FieldIndex);
		return false;
	}
}
