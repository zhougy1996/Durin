#include "Materials/MaterialShaderMap.h"
#include "MaterialShaderMapRegistry.h"
#include "Materials/Material.h"

namespace Durin
{
	auto FMaterialShaderMap::HasCompatibleParameters(const DMaterialInterface& Owner) const -> bool
	{
		FResolvedMaterialProperties Properties;
		if (!ResolveMaterialProperties(Owner, Properties)) return false;
		const auto* Root = Cast<DMaterial>(Properties.Root.ResolveObjectPtr());
		if (!UniformProgram || !Root || Root->GetDomain() != CompilationOutput.Domain) return false;
		const auto& Uniforms = GetUniformExpressionSet();
		bool Compatible = true;
		Uniforms.VisitInputs([&](const FMaterialInputIndex& Input) {
			const auto* Name = Input.Id.GetName();
			const auto* Definition = Name ? Root->FindParameterDefinition(Input.Type, FName(*Name)) : nullptr;
			if (!Definition || !Uniforms.Matches(Input, Definition->Value)) Compatible = false;
		});
		return Compatible;
	}
	auto FMaterialShaderMap::FindParameterInput(EMaterialParameterType Type, const FMaterialParameterInfo& Info) const -> std::optional<FMaterialInputIndex>
	{
		if (!Info.IsGlobal()) return {};
		if (!UniformProgram) return {};
		return GetUniformExpressionSet().FindInput(Type, Info.Name.ToString());
	}
	auto FMaterialShaderMap::CanBlendPostProcessPrograms(const FMaterialShaderMap* A, const FMaterialShaderMap* B) -> bool
	{
		if (!A || !B
			|| A->CompilationOutput.Domain != EMaterialDomain::PostProcess || B->CompilationOutput.Domain != EMaterialDomain::PostProcess)
			return false;
		return A->ShaderMapId == B->ShaderMapId;
	}

	auto FMaterialShaderMap::GetShaderMapId() const -> FMaterialShaderMapId
	{
		return ShaderMapId;
	}

	std::mutex FMaterialShaderMapRegistry::Mutex;
	namespace
	{
		std::unordered_map<FMaterialShaderMapId, FMaterialShaderMapRegistry::FEntry> Maps;
		size_t NextSweep = 64;
	}

	auto FMaterialShaderMapRegistry::Find(FMaterialShaderMapId Id) -> FEntry*
	{
		const auto It = Maps.find(Id);
		return It == Maps.end() ? nullptr : &It->second;
	}

	auto FMaterialShaderMapRegistry::FindOrAdd(FMaterialShaderMapId Id) -> FEntry&
	{
		if (auto* Entry = Find(Id)) return *Entry;
		if (Maps.size() >= NextSweep)
		{
			std::erase_if(Maps, [](const auto& Pair) {
				return !Pair.second.CompilingId && Pair.second.Resident.expired();
			});
			NextSweep = std::max<size_t>(64, Maps.size() * 2);
		}
		return Maps[Id];
	}

	auto FMaterialShaderMapRegistry::FEntry::Publish(std::shared_ptr<const FMaterialShaderMap> Map)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		if (!Map->IsComplete()) return Map;
		if (auto Existing = Resident.lock()) return Existing;
		Resident = Map;
		return Map;
	}

	auto FMaterialShaderMapRegistry::RegisterCooked(std::shared_ptr<const FMaterialShaderMap> Map)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		if (!Map || !Map->GetShaderMapId().IsValid()) return {};
		std::lock_guard Lock(Mutex);
		return FindOrAdd(Map->GetShaderMapId()).Publish(std::move(Map));
	}

	auto FMaterialShaderMapRegistry::Clear() -> void
	{
		std::lock_guard Lock(Mutex);
		Maps.clear();
		NextSweep = 64;
	}

}
