#include "MaterialCompileTypes.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/Material.h"
#include "Shader/MaterialShader.h"
#include "Shader/ShaderData.h"
#include "VertexFactory.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataRequestOwner.h"
#endif
namespace Durin
{
	FMaterialShaderMap::FMaterialShaderMap() = default;
	FMaterialShaderMap::~FMaterialShaderMap() = default;
	FMaterialShaderMap::FMaterialShaderMap(const FMaterialShaderMap& Other)
		: FMaterialShaderMapContent(Other) {}
	auto FMaterialShaderMap::HasCompatibleParameters(const DMaterialInterface& Owner) const -> bool
	{
		FResolvedMaterialProperties Properties;
		if (!ResolveMaterialProperties(Owner, Properties)) return false;
		const auto* Root = Cast<DMaterial>(Properties.Root.ResolveObjectPtr());
		if (!Root || Root->GetDomain() != CompilationOutput.Domain) return false;
		const auto& Uniforms = GetUniformExpressionSet();
		if (Uniforms.ActiveParameters.size() != Uniforms.Layout.Fields.size()) return false;
		for (uint32 Index = 0; Index < Uniforms.ActiveParameters.size(); ++Index)
		{
			const auto& Parameter = Uniforms.ActiveParameters[Index];
			const auto* Name = Parameter.Id.GetName();
			const auto* Definition = Name ? Root->FindParameterDefinitionByInfo({.Name = *Name}) : nullptr;
			if (!Definition || !Parameter.MatchesValue(Definition->Value) || Parameter.Id != Uniforms.Layout.Fields[Index].ParameterId)
				return false;
		}
		return true;
	}
	auto FMaterialShaderMap::IsCompleteDefaultSurface() const -> bool
	{
		const auto& Output = CompilationOutput;
		const auto& Properties = Output.StaticProperties;
		if (!ShaderContent || Target != GetRuntimeShaderTarget() || Output.Domain != EMaterialDomain::Surface
			|| Properties.BlendMode != EMaterialBlendMode::Opaque || Properties.ShadingModel != EMaterialShadingModel::DefaultLit
			|| Properties.bIsSky || MaterialModifiesMeshPosition())
			return false;
		FMaterialCompilerEnvironment Environment;
		Environment.Target = Target;
		Environment.Quality = Output.Quality;
		Environment.FeatureLevel = Output.FeatureLevel;
		Environment.bIncludeEditorPasses = DURIN_WITH_EDITOR != 0;
		return IsComplete(SelectMaterialShaderEntries({}, Environment.bIncludeEditorPasses, Output.Domain, &Environment));
	}

	auto FMaterialShaderMap::IsComplete(const FMaterialShaderEntrySet& Required) const -> bool
	{
		return ShaderMapId.IsValid() && !Required.empty() && RequiredEntries == Required
			&& ShaderContent && ShaderContent->GetResource()->GetNumShaders() == Required.size();
	}
	auto FMaterialShaderMap::FindParameterField(const FMaterialParameterInfo& Info) const -> std::optional<uint32>
	{
		if (!Info.IsGlobal()) return {};
		for (uint32 Index = 0; Index < CompilationOutput.UniformExpressionSet.ActiveParameters.size(); ++Index)
			if (const auto* Name = CompilationOutput.UniformExpressionSet.ActiveParameters[Index].Id.GetName(); Name && *Name == Info.Name) return Index;
		return {};
	}
	auto FMaterialShaderMap::CanBlendPostProcessPrograms(const FMaterialShaderMap* A, const FMaterialShaderMap* B) -> bool
	{
		if (!A || !B || !A->ShaderContent || !B->ShaderContent || !A->ShaderMapId.IsValid() || !B->ShaderMapId.IsValid()
			|| A->CompilationOutput.Domain != EMaterialDomain::PostProcess || B->CompilationOutput.Domain != EMaterialDomain::PostProcess)
			return false;
		if (A->ShaderMapId == B->ShaderMapId) return true;
		const auto& Left = A->GetCompilationOutput();
		const auto& Right = B->GetCompilationOutput();
		if (A->Target != B->Target || A->RequiredEntries != B->RequiredEntries
			|| CanonicalizeMaterialShaderProperties(Left.StaticProperties) != CanonicalizeMaterialShaderProperties(Right.StaticProperties)
			|| Left.UniformExpressionSet.Layout != Right.UniformExpressionSet.Layout
			|| Left.UniformExpressionSet.CollectionLayouts != Right.UniformExpressionSet.CollectionLayouts)
			return false;
		const auto* X = A->ShaderContent->GetResource();
		const auto* Y = B->ShaderContent->GetResource();
		if (X->GetNumShaders() != Y->GetNumShaders()) return false;
		for (uint32 Index = 0; Index < X->GetNumShaders(); ++Index)
			if (X->GetStage(Index).GetCodeHash() != Y->GetStage(Index).GetCodeHash()) return false;
		return true;
	}

	auto FMaterialShaderMap::GetShaderMapId() const -> FMaterialShaderMapId
	{
		return ShaderMapId;
	}
	auto FMaterialShaderMap::SetCollectionLayouts(std::span<const FMaterialParameterCollectionLayout> Collections) -> void
	{
		CompilationOutput.UniformExpressionSet.CollectionLayouts.assign(Collections.begin(), Collections.end());
		for (auto& Schema : CompilationOutput.UniformExpressionSet.CollectionLayouts) {
			Schema.AssetPath.clear(); Schema.AssetPath.shrink_to_fit();
			Schema.DefaultPayload.clear(); Schema.DefaultPayload.shrink_to_fit();
		}
	}

	namespace
	{
		std::mutex CacheMutex;
		constexpr uint64 MaxMapBytes = 8ull * 1024 * 1024;
		constexpr uint64 MaxCacheBytes = 256ull * 1024 * 1024;
		struct FRetainedEntry {
			std::shared_ptr<const FMaterialShaderMap> Map;
			uint64 MapBytes;
		};
		std::unordered_map<FMaterialShaderMapId, FRetainedEntry> Programs;
		std::deque<FMaterialShaderMapId> Order;
		uint64 Bytes = 0;

		auto CollectionBytes(std::span<const FMaterialParameterCollectionLayout> Collections) -> uint64
		{
			uint64 Bytes = 0;
			for (const auto& Collection : Collections) Bytes += sizeof(Collection) + Collection.AssetPath.capacity()
				+ Collection.DefaultPayload.capacity() + Collection.UniformLayout.Fields.capacity() * sizeof(FMaterialRenderField);
			return Bytes;
		}
	}

	auto FMaterialShaderMap::GetRetainedBytes() const -> uint64
	{
		uint64 Size = sizeof(*this) + CompilerIdentity.capacity()
			+ CollectionBytes(CompilationOutput.UniformExpressionSet.CollectionLayouts)
			+ CompilationOutput.UniformExpressionSet.ActiveParameters.capacity() * sizeof(FMaterialCompilerParameterDeclaration)
			+ CompilationOutput.UniformExpressionSet.Layout.Fields.capacity() * sizeof(FMaterialRenderField) + CompiledShaders.capacity() * sizeof(FMaterialCompiledShader);
		Size += RequiredEntries.capacity() * sizeof(FMaterialShaderVariant) + CompilationOutput.Entries.capacity() * sizeof(FMaterialShaderEntryRequest);
		for (const auto& Parameter : CompilationOutput.UniformExpressionSet.ActiveParameters)
			if (const auto* Name = Parameter.Id.GetName()) Size += Name->capacity();
		for (const auto& Field : CompilationOutput.UniformExpressionSet.Layout.Fields)
			if (const auto* Name = Field.ParameterId.GetName()) Size += Name->capacity();
		for (const auto& Variant : RequiredEntries) Size += Variant.ShaderType.capacity() + Variant.VertexFactoryType.capacity();
		for (const auto& Entry : CompilationOutput.Entries)
		{
			const auto& Key = Entry.Shader; const auto& Q = Entry.Requirements;
			Size += Key.ShaderType.capacity() + Key.EntryPoint.capacity();
			if (Entry.Mesh) Size += Entry.Mesh->VertexFactoryType.capacity();
			for (const auto& Parameter : Q.ParameterIDs)
				if (const auto* Name = Parameter.GetName()) Size += Name->capacity();
			Size += (Q.AttributeIDs.capacity() + Q.CollectionIDs.capacity()) * sizeof(FGuid)
				+ Q.ParameterIDs.capacity() * sizeof(FMaterialFieldKey)
				+ Q.ResourceIndices.capacity() * sizeof(uint16) + Q.SceneTextures.capacity() * sizeof(FMaterialSceneTextureRequirement)
				+ Q.Interpolators.capacity() * sizeof(FMaterialValueSemantics) + Entry.Bindings.capacity() * sizeof(FMaterialShaderBinding);
			for (const auto& Binding : Entry.Bindings)
				Size += Binding.Name.capacity() + Binding.QualifiedName.capacity() + Binding.OwnerName.capacity();
		}
		for (const auto& Dependency : Dependencies) Size += sizeof(Dependency) + Dependency.VirtualPath.capacity();
		for (const auto& Shader : CompiledShaders)
		{
			Size += Shader.Variant.ShaderType.capacity() + Shader.Variant.VertexFactoryType.capacity() + Shader.Stage.GetCode().GetRetainedCapacityBytes();
			if (!ShaderContent && Shader.Stage) Size += Shader.Stage->GetRetainedSize();
		}
		if (ShaderContent)
		{
			const auto* Resource = ShaderContent->GetResource();
			for (uint32 Index = 0; Index < Resource->GetNumShaders(); ++Index)
				Size += Resource->GetStage(Index)->GetRetainedSize();
		}
		return Size;
	}
	auto FMaterialShaderMap::FindId(FMaterialShaderMapId Identity) -> std::shared_ptr<const FMaterialShaderMap>
	{
		if (!Identity.IsValid()) return {};
		std::lock_guard Lock(CacheMutex);
		const auto Found = Programs.find(Identity);
		return Found == Programs.end() ? nullptr : Found->second.Map;
	}

	auto FMaterialShaderMap::Register(std::shared_ptr<const FMaterialShaderMap> ShaderMap)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		if (!ShaderMap || !ShaderMap->ShaderMapId.IsValid() || !ShaderMap->ShaderContent) return {};
		const auto Size = ShaderMap->GetRetainedBytes();
		std::lock_guard Lock(CacheMutex);
		if (const auto Found = Programs.find(ShaderMap->ShaderMapId); Found != Programs.end()) return Found->second.Map;
		if (Size > MaxMapBytes) return ShaderMap;
		while (!Order.empty() && (Programs.size() >= 128 || Bytes + Size > MaxCacheBytes)) {
			const auto Old = Order.front(); Order.pop_front(); Bytes -= Programs.at(Old).MapBytes; Programs.erase(Old);
		}
		Bytes += Size; Programs.emplace(ShaderMap->ShaderMapId, FRetainedEntry{ShaderMap, Size}); Order.push_back(ShaderMap->ShaderMapId); return ShaderMap;
	}

	auto FMaterialShaderMap::ClearCache() -> void { std::lock_guard Lock(CacheMutex); Programs.clear(); Order.clear(); Bytes = 0; }

}
