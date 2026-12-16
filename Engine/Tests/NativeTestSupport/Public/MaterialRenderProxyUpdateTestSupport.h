#pragma once
#include "CoreMinimal.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShaderMap.h"
#include "RenderingThread.h"
namespace Durin::Testing
{
	struct FMaterialTestParameter
	{
		FMaterialFieldKey Id;
		FMaterialParameterValue Value;
		auto GetType() const -> EMaterialParameterType { return Value.GetType(); }
		auto operator==(const FMaterialTestParameter&) const -> bool = default;
	};
	inline auto MakeMaterialTestParameters(const FMaterialInstanceParameterSet& Parameters, const FMaterialShaderMap* Program) -> std::vector<FMaterialTestParameter>
	{
		std::vector<FMaterialTestParameter> Result;
		if (Program)
			Parameters.VisitParameters([&](uint32 Index, const FMaterialParameterValue& Value) {
				Result.push_back({Program->CompilationOutput.UniformExpressionSet.Layout.Fields.at(Index).ParameterId, Value});
			});
		std::ranges::sort(Result, {}, &FMaterialTestParameter::Id);
		return Result;
	}
	inline auto MakeMaterialParameterSet(std::span<const FMaterialTestParameter> Parameters, const FMaterialShaderMap* Program) -> FMaterialInstanceParameterSet
	{
		FMaterialInstanceParameterSet Result;
		if (!Program) return Result;
		const auto& Map = *Program;
		for (const auto& Parameter : Parameters)
		{
			const auto Field = std::ranges::find(Map.GetUniformExpressionSet().Layout.Fields, Parameter.Id, &FMaterialRenderField::ParameterId);
			const auto Active = std::ranges::find(Map.GetUniformExpressionSet().ActiveParameters, Parameter.Id, &FMaterialCompilerParameterDeclaration::Id);
			if (Field != Map.GetUniformExpressionSet().Layout.Fields.end() && Active != Map.GetUniformExpressionSet().ActiveParameters.end() && Active->Type == Parameter.GetType())
				Result.SetParameter(static_cast<uint32>(Field - Map.GetUniformExpressionSet().Layout.Fields.begin()), Parameter.Value);
		}
		return Result;
	}
	// Test-only setup/assertion value. Runtime consumers query the resource directly.
	struct FMaterialTestState
	{
		std::vector<FMaterialTestParameter> Parameters;
		std::optional<FMaterialStaticProperties> StaticProperties;
		std::shared_ptr<const FMaterialShaderMap> ShaderMap;
		bool bIsCompiling = false;
		auto HasValidGameThreadShaderMap() const -> bool { return bool(ShaderMap); }
		auto GetStaticProperties() const -> FMaterialStaticProperties { return StaticProperties.value_or(FMaterialStaticProperties{}); }
		auto GetBlendMode() const -> EMaterialBlendMode { return GetStaticProperties().BlendMode; }
		auto IsTwoSided() const -> bool { return GetStaticProperties().bTwoSided; }
		auto operator==(const FMaterialTestState&) const -> bool = default;
	};
	inline auto CaptureMaterialTestState(const DMaterialInterface& Material) -> FMaterialTestState
	{
		const auto* Resource = Material.GetMaterialResource();
		if (!Resource) return {};
		const auto& Map = Resource->GetGameThreadShaderMap();
		return {MakeMaterialTestParameters(Material.GetMaterialRenderParameters(), Map.get()), Resource->GetEffectiveProperties(), Map,
			Material.GetMaterialCompileStatus().State == EMaterialCompileState::Running};
	}
	inline auto CaptureMaterialTestState(const DMaterialInterface& Material, ERHIFeatureLevel Level, EMaterialQualityLevel Quality = GetMaterialQualityLevel()) -> FMaterialTestState
	{
		const auto* Resource = Material.GetMaterialResource(Level, Quality);
		if (!Resource) return {};
		const auto& Map = Resource->GetGameThreadShaderMap();
		return {MakeMaterialTestParameters(Material.GetMaterialRenderParameters(Level, Quality), Map.get()), Resource->GetEffectiveProperties(), Map,
			Material.GetMaterialCompileStatus(Level, Quality).State == EMaterialCompileState::Running};
	}

	inline auto QueueMaterialTestState(FMaterialRenderProxy& Proxy, Durin::Testing::FMaterialTestState Values) -> void
	{
		auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
		EnqueueRenderCommand("InstallTestMaterial", [Resource, Map = Values.ShaderMap, Properties = Values.GetStaticProperties(), Compiling = Values.bIsCompiling](FRHICommandListImmediate&) {
			Resource->SetRenderingThreadShaderMap(Map, Properties, Compiling, Resource->GetPSORevision());
		});
		Proxy.SetMaterial_GameThread(std::move(Resource));
		Proxy.InitParameters_GameThread(MakeMaterialParameterSet(Values.Parameters, Values.ShaderMap.get()));
	}
	inline auto ApplyMaterialTestState(FMaterialRenderProxy& Proxy, Durin::Testing::FMaterialTestState Values) -> void
	{
		auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
		Resource->SetRenderingThreadShaderMap(Values.ShaderMap, Values.GetStaticProperties(), Values.bIsCompiling, Resource->GetPSORevision());
		Proxy.SetMaterial_RenderThread(std::move(Resource));
		Proxy.InitParameters_RenderThread(MakeMaterialParameterSet(Values.Parameters, Values.ShaderMap.get()));
	}
}
