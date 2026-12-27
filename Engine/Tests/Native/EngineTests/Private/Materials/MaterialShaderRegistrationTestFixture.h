#pragma once

#include "Shader/MaterialShader.h"
#include "Renderers/SurfaceMaterial.h"

namespace
{
	using namespace Durin;
    auto GetM15TestFactory() -> const FVertexFactoryType*;
    struct FM15Binding : FVertexFactoryBinding
    {
        FRHIUniformBufferRange Offset;
        auto GetType() const -> const FVertexFactoryType& override { return *GetM15TestFactory(); }
    };
    class FM15VFParameterOwner {
    public:
        BEGIN_SHADER_PARAMETERS(FM15VFParameterOwner)
#include "Tests/M15VFParameters.inl"
        END_SHADER_PARAMETERS();
        static auto GetParametersMetadata() -> const FShaderParametersMetadata*
        { return GetShaderParametersMetadataOrNull<FM15VFParameterOwner>(); }
        static auto GetElementShaderBindings(const FVertexFactoryBinding& Binding, FParameters& Out) -> bool
        {
            const auto* Element = dynamic_cast<const FM15Binding*>(&Binding);
            if (!Element) return false;
            Out.M15Offset = Element->Offset;
            return true;
        }
    };
}
namespace Durin
{
    DURIN_IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FM15Binding, EShaderFrequency::Vertex, FM15VFParameterOwner);
}
namespace
{
	std::atomic<bool> UseAlternateShaderMacro = false;
	std::atomic<bool> UseAlternateShaderType = false;
	// A registered extension reuses Local geometry code without changing compiler selection.
	auto GetM15TestFactory() -> const Durin::FVertexFactoryType*
	{
		using namespace Durin;
		static const FVertexFactoryType Type("M15TestVertexFactory", EVertexFactoryFlags::None, nullptr,
			FVertexFactoryShaderDescription{.ShaderModules = {"VertexFactory.LocalVertexFactory"}, .MaterialEntryInclude = "Tests/M15MaterialEntry.slang",
			 .ShouldCompile = [](const FShaderPermutationParameters& P) { return (P.Target == VulkanShaderTarget || IsMetalShaderTarget(P.Target)) && (P.Frequency == EShaderFrequency::Fragment || P.PermutationId == 37 || P.PermutationId == 38); },
			 .ModifyEnvironment = [](const FShaderPermutationParameters& P, FShaderCompileOptions& O) {
				O.Macros.emplace_back("DURIN_M15_VF_PROOF", std::to_string(P.PermutationId));
			 }}.RegisterParameters<FM15Binding, EShaderFrequency::Vertex>());
		return &Type;
	}
	class FM15TestVertexShader final : public Durin::FMeshMaterialShader
	{
	public:
		static auto GetMaterialCompilationDescription() -> Durin::FMaterialShaderEntryDescriptor
		{ return {.Entry = Durin::EMaterialShaderEntry::LocalVertex, .GetRequiredProperties = [](const FMaterialStaticProperties&) {
				return std::vector{EMaterialProperty::MP_WorldPositionOffset};
			},
			.GeometryUsage = 8, .PassUsage = 3,
			.PermutationId = 37, .AdditionalPermutationIds = {38}}; }
		static auto ShouldCompileMaterialPermutation(const Durin::FMaterialShaderPermutationParameters& P) -> bool
		{
			return P.Domain == Durin::EMaterialDomain::Surface && P.Quality == Durin::EMaterialQualityLevel::Low
				&& P.FeatureLevel == Durin::ERHIFeatureLevel::SM5 && (P.PermutationId == 37 || (P.PermutationId == 38 && (P.Properties.PassUsage & 2)))
				&& ((P.ShaderType->GetName() == "FM15AlternateVertexShader") == UseAlternateShaderType.load())
				&& (P.Properties.GeometryUsage & 8) && P.VertexFactoryType == GetM15TestFactory();
		}
		static auto ModifyMaterialCompilationEnvironment(const Durin::FMaterialShaderPermutationParameters& P,
			Durin::FShaderCompileOptions& O) -> void
		{
			O.Macros.emplace_back("DURIN_M15_POLICY_PROOF", std::to_string(uint8(P.Quality)));
			if (UseAlternateShaderMacro.load()) O.Macros.emplace_back("DURIN_M15_ALTERNATE", "1");
		}
        BEGIN_SHADER_PARAMETERS(FM15TestVertexShader)
#include "Material/ViewParameters.inl"
#include "Material/GPUSceneParameters.inl"
        END_SHADER_PARAMETERS();
		DURIN_DECLARE_MESH_MATERIAL_SHADER(FM15TestVertexShader, RendererPrivate::ResolveSurfaceStaticUniform,
			"/Engine/StaticMeshBasePass", Durin::EShaderFrequency::Vertex, "VertexMain");
	};
	DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FM15TestVertexShader);
	std::optional<FMeshMaterialShaderPass> M15Forward(std::in_place, *GetM15TestFactory(), FM15TestVertexShader::StaticType(), 1, 37);
	const FMeshMaterialShaderPass M15Geometry(*GetM15TestFactory(), FM15TestVertexShader::StaticType(), 2, 38);

}
