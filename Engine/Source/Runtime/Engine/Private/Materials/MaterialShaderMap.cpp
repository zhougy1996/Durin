#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialParameters.h"
#include "MaterialShaderMapRegistry.h"

namespace Durin
{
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

	namespace
	{
		std::mutex ResidentMutex;
		std::unordered_map<FMaterialShaderMapId, std::weak_ptr<const FMaterialShaderMap>> ResidentMaps;
		size_t NextSweep = 64;
	}

	auto FMaterialShaderMapRegistry::Find(FMaterialShaderMapId Id) -> std::shared_ptr<const FMaterialShaderMap>
	{
		std::lock_guard Lock(ResidentMutex);
		const auto It = ResidentMaps.find(Id);
		return It == ResidentMaps.end() ? nullptr : It->second.lock();
	}

	auto FMaterialShaderMapRegistry::Register(std::shared_ptr<const FMaterialShaderMap> Map)
		-> std::shared_ptr<const FMaterialShaderMap>
	{
		if (!Map || !Map->GetShaderMapId().IsValid()) return {};
		std::lock_guard Lock(ResidentMutex);
		if (ResidentMaps.size() >= NextSweep)
		{
			std::erase_if(ResidentMaps, [](const auto& Pair) { return Pair.second.expired(); });
			NextSweep = std::max<size_t>(64, ResidentMaps.size() * 2);
		}
		auto& Slot = ResidentMaps[Map->GetShaderMapId()];
		if (auto Existing = Slot.lock()) return Existing;
		Slot = Map;
		return Map;
	}

	auto FMaterialShaderMapRegistry::Clear() -> void
	{
		std::lock_guard Lock(ResidentMutex);
		ResidentMaps.clear();
		NextSweep = 64;
	}
}
