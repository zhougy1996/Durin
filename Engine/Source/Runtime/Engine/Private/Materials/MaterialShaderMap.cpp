#include "MaterialDiagnosticSources.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialProgramCompiler.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/Material.h"
#include "Shader/Shader.h"
#include "VertexFactory.h"
namespace Durin
{
	FMaterialShaderMap::FMaterialShaderMap()
		: RequiredEntries(GetDefaultMaterialShaderEntries())
	{}
	FMaterialShaderMap::~FMaterialShaderMap() = default;
	FMaterialShaderMap::FMaterialShaderMap(const FMaterialShaderMap& Other)
		: CompilationOutput(Other.CompilationOutput), Dependencies(Other.Dependencies), CompiledShaders(Other.CompiledShaders), ShaderMapId(Other.ShaderMapId),
          CompilerIdentity(Other.CompilerIdentity), Target(Other.Target), PassContractVersion(Other.PassContractVersion),
		  RequiredEntries(Other.RequiredEntries), TranslationData(Other.TranslationData), SourceMap(Other.SourceMap),
		  MaterialIdentity(Other.MaterialIdentity),
          CompileTime(Other.CompileTime) {}
	auto FMaterialCompilerResult::GetShaderMap() const -> const FMaterialShaderMap&
	{ static const FMaterialShaderMap Empty; return ShaderMap ? *ShaderMap : Empty; }
	auto FMaterialShaderMap::HasCompatibleParameters(const DMaterialInterface& Owner) const -> bool
	{
		FResolvedMaterialProperties Properties;
		if (!ResolveMaterialProperties(Owner, Properties)) return false;
		const auto* Root = Cast<DMaterial>(ResolveObjectKey(Properties.Root));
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
	auto FMaterialShaderMap::IsComplete(const FMaterialShaderEntrySet& Required) const -> bool
	{
		if (!ShaderMapId.IsValid() || Required.empty() || RequiredEntries != Required
			|| Required.size() != CompiledShaders.size()
			|| !std::ranges::equal(CompilationOutput.Entries, CompiledShaders,
				[](const auto& Entry, const auto& Stage) { return Entry.MatchesVariant(Stage.Variant); })) return false;
		for (const auto& Type : Required)
		{
			const auto* Stage = FindCompiledShader(Type);
			if (!Stage || Stage->Code.IsEmpty()) return false;
		}
		return true;
	}
	auto FMaterialShaderMap::FindParameterField(const FMaterialParameterInfo& Info) const -> std::optional<uint32>
	{
		if (!Info.IsGlobal()) return {};
		for (uint32 Index = 0; Index < CompilationOutput.UniformExpressionSet.ActiveParameters.size(); ++Index)
			if (const auto* Name = CompilationOutput.UniformExpressionSet.ActiveParameters[Index].Id.GetName(); Name && *Name == Info.Name) return Index;
		return {};
	}
	auto FMaterialShaderMap::FindShaderIndex(const FShaderType& Type, const FVertexFactoryType* Factory,
		uint32 PermutationId) const -> std::optional<size_t>
	{
		const auto Entry = std::ranges::find_if(CompilationOutput.Entries, [&](const FMaterialShaderEntryRequest& Candidate) {
			return Candidate.Shader.ShaderType == Type.GetName() && Candidate.Shader.PermutationId == PermutationId
				&& Candidate.Shader.Frequency == Type.GetFrequency() && Candidate.Shader.EntryPoint == Type.GetEntryPoint()
				&& (!Candidate.Mesh || (Factory && Candidate.Mesh->VertexFactoryType == Factory->GetName()));
		});
		if (Entry == CompilationOutput.Entries.end()) return {};
		const size_t Index = Entry - CompilationOutput.Entries.begin();
		if (Index >= CompiledShaders.size() || !Entry->MatchesVariant(CompiledShaders[Index].Variant) || CompiledShaders[Index].Frequency != Type.GetFrequency()
			|| CompiledShaders[Index].SourceEntryPoint != Type.GetEntryPoint()) return {};
		return Index;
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
		// Equivalent raw requests can share a final map. Retain the most recent source remap.
		struct FRetainedEntry {
			std::shared_ptr<const FMaterialShaderMap> Map;
			uint64 MapBytes;
			FMaterialCompileRequestKey RequestKey;
			std::vector<FMaterialTranslationSourceIndex> Sources;
			auto Size() const -> uint64 { return MapBytes + Sources.capacity() * sizeof(FMaterialTranslationSourceIndex); }
		};
		std::unordered_map<FMaterialShaderMapId, FRetainedEntry> Programs;
		std::deque<FMaterialShaderMapId> Order;
		uint64 Bytes = 0;
	}
	namespace
	{
		auto TranslationBytes(const FMaterialProgramTranslationData* Translation) -> uint64
		{
			if (!Translation) return 0;
			const auto& IR = Translation->IR;
			uint64 Bytes = sizeof(*Translation) + IR.Nodes.capacity() * sizeof(MIR::FNode)
				+ (IR.AttributeRoots.capacity() + IR.CustomOutputRoots.capacity()) * sizeof(MIR::FModule::FAttributeRoot);
			for (const auto& Node : IR.Nodes)
			{
				Bytes += Node.Inputs.capacity() * sizeof(uint32);
				if (const auto* Name = Node.GetParameterName()) Bytes += Name->capacity();
			}
			return Bytes;
		}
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
		uint64 Size = sizeof(*this) + CompilerIdentity.capacity() + Target.capacity() + TranslationBytes(TranslationData.get())
			+ CollectionBytes(CompilationOutput.UniformExpressionSet.CollectionLayouts)
			+ CompilationOutput.UniformExpressionSet.ActiveParameters.capacity() * sizeof(FMaterialCompilerParameterDeclaration)
			+ CompilationOutput.UniformExpressionSet.Layout.Fields.capacity() * sizeof(FMaterialRenderField) + CompiledShaders.capacity() * sizeof(FMaterialCompiledShader);
		if (SourceMap) Size += sizeof(*SourceMap) + SourceMap->capacity() * sizeof(FMaterialTranslationSourceIndex);
		Size += RequiredEntries.capacity() * sizeof(FMaterialShaderVariant) + CompilationOutput.Entries.capacity() * sizeof(FMaterialShaderEntryRequest);
		for (const auto& Parameter : CompilationOutput.UniformExpressionSet.ActiveParameters)
			if (const auto* Name = Parameter.Id.GetName()) Size += Name->capacity();
		for (const auto& Field : CompilationOutput.UniformExpressionSet.Layout.Fields)
			if (const auto* Name = Field.ParameterId.GetName()) Size += Name->capacity();
		for (const auto& Variant : RequiredEntries) Size += Variant.ShaderType.capacity() + Variant.VertexFactoryType.capacity();
		for (const auto& Entry : CompilationOutput.Entries)
		{
			const auto& Key = Entry.Shader; const auto& Q = Entry.Requirements;
			Size += Key.ShaderType.capacity() + Key.EntryPoint.capacity() + Key.Target.capacity();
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
		for (const auto& Shader : CompiledShaders) {
			Size += Shader.Variant.ShaderType.capacity() + Shader.Variant.VertexFactoryType.capacity() + Shader.SourceEntryPoint.capacity() + Shader.BinaryEntryPoint.capacity() + Shader.DebugName.capacity() + Shader.Code.GetRetainedCapacityBytes();
			for (const auto& Binding : Shader.Reflection.ResourceBindings) {
				Size += sizeof(Binding) + Binding.Name.capacity() + Binding.ConstantMembers.capacity() * sizeof(FShaderConstantMember);
				for (const auto& M : Binding.ConstantMembers) Size += M.Name.capacity();
			}
			Size += Shader.Reflection.PushConstantRanges.capacity() * sizeof(FPushConstantRange) + Shader.PlatformData.GetRetainedCapacityBytes();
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

	auto MaterialBuildPrivate::FindRetainedShaderMapForRequest(FMaterialCompileRequestKey RequestKey,
		const MIR::FCompilerInput& Input, std::vector<FMaterialTranslationSourceIndex>& SourceIndices) -> std::shared_ptr<const FMaterialShaderMap>
	{
		std::lock_guard Lock(CacheMutex);
		const auto Entry = std::ranges::find_if(Programs, [&](const auto& Pair) { return Pair.second.RequestKey == RequestKey; });
		if (Entry == Programs.end()) return {};
		if (!CanRebindMaterialSources(Input.Sources, Entry->second.Sources)) return {};
		SourceIndices = Entry->second.Sources;
		return Entry->second.Map;
	}

	auto MaterialBuildPrivate::RecordShaderMapRequest(FMaterialCompileRequestKey RequestKey, const FMaterialShaderMap& Map,
		const std::vector<FMaterialTranslationSourceIndex>& SourceIndices) -> void
	{
		std::lock_guard Lock(CacheMutex);
		const auto Found = Programs.find(Map.ShaderMapId);
		if (Found == Programs.end() || Found->second.Map.get() != &Map) return;
		auto& Entry = Found->second;
		if (Entry.RequestKey == RequestKey) return;
		auto Indices = SourceIndices;
		const auto Size = Entry.MapBytes + Indices.capacity() * sizeof(FMaterialTranslationSourceIndex);
		if (Size > MaxMapBytes || Bytes - Entry.Size() + Size > MaxCacheBytes) return;
		Bytes = Bytes - Entry.Size() + Size;
		Entry.Sources = std::move(Indices);
		Entry.RequestKey = RequestKey;
	}

	auto FMaterialShaderMap::Register(std::shared_ptr<const FMaterialShaderMap> ShaderMap, bool Replace)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		if (!ShaderMap || !ShaderMap->ShaderMapId.IsValid()) return {};
		if (ShaderMap->CompiledShaders.empty()) return ShaderMap;
		const auto Size = ShaderMap->GetRetainedBytes(); if (Size > MaxMapBytes) return ShaderMap;
		std::lock_guard Lock(CacheMutex);
		const auto Found = Programs.find(ShaderMap->ShaderMapId);
		if (Found != Programs.end()) {
			// The same process can load stripped packages and author the same shader ID.
			// Keep one resident entry and preserve the data required by its current consumer.
			const auto& Resident = Found->second.Map;
			if (!Replace && bool(ShaderMap->TranslationData) == bool(Resident->TranslationData)
				&& bool(ShaderMap->SourceMap) == bool(Resident->SourceMap)) return Resident;
			Bytes -= Found->second.Size(); Programs.erase(Found); std::erase(Order, ShaderMap->ShaderMapId);
		}
		while (!Order.empty() && (Programs.size() >= 128 || Bytes + Size > MaxCacheBytes)) {
			const auto Old = Order.front(); Order.pop_front(); Bytes -= Programs.at(Old).Size(); Programs.erase(Old);
		}
		Bytes += Size; Programs.emplace(ShaderMap->ShaderMapId, FRetainedEntry{ShaderMap, Size}); Order.push_back(ShaderMap->ShaderMapId); return ShaderMap;
	}

	auto FMaterialShaderMap::ClearCache() -> void { std::lock_guard Lock(CacheMutex); Programs.clear(); Order.clear(); Bytes = 0; }
	auto FMaterialShaderMap::GetCacheStats() -> std::pair<uint32, uint64> { std::lock_guard Lock(CacheMutex); return {uint32(Programs.size()), Bytes}; }

}
