#include "MaterialShaderSelection.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialCustomOutput.h"
#include "Shader/MaterialShader.h"

namespace Durin
{
	auto ResolveMaterialEntryRoots(const FMaterialShaderEntryDescriptor& Entry,
		const FMaterialStaticProperties& Properties) -> FMaterialEntryRootSelection
	{
		FMaterialEntryRootSelection Roots;
		for (const auto Property : Entry.GetRequiredProperties(Properties))
			Roots.Attributes.push_back(FMaterialAttributeDefinitionMap::GetID(Property));
		for (const auto& Family : GetMaterialCustomOutputs())
			if (Family.Entry == Entry.Entry)
				for (const auto& Slot : Family.Outputs) Roots.CustomOutputs.push_back(Slot.Id);
		return Roots;
	}

	auto FMaterialEntryRootSelection::GetRequiredIDs() const -> std::vector<FGuid>
	{
		auto IDs = Attributes;
		IDs.insert(IDs.end(), CustomOutputs.begin(), CustomOutputs.end());
		std::ranges::sort(IDs);
		IDs.erase(std::ranges::unique(IDs).begin(), IDs.end());
		return IDs;
	}

	auto ValidateCookedMaterial(const FMaterialShaderMap& Map, std::span<const FMaterialShaderRecord> Shaders,
		size_t StageCount) -> bool
	{
		const auto& Output = Map.GetCompilationOutput();
		if (!ValidateMaterialConfiguration(Output.Domain, Output.StaticProperties)
			|| Output.StaticProperties != CanonicalizeMaterialShaderProperties(Output.StaticProperties)
			|| (Output.Domain == EMaterialDomain::Surface && !Output.SceneTextures.empty())
			|| (Output.Domain == EMaterialDomain::PostProcess && Output.bModifiesMeshPosition)
			|| !StageCount || StageCount > Shaders.size()) return false;
		for (const auto& Read : Output.SceneTextures)
			if (!IsValidMaterialSceneTextureRead(Read.InputId, Read.Filter)) return false;

		FGuid Previous;
		for (const auto& Collection : Output.CollectionLayouts)
		{
			if (!Collection.CollectionId.IsValid() || (Previous.IsValid() && !(Previous < Collection.CollectionId))
				|| Collection.SchemaVersion != CurrentMaterialParameterCollectionSchemaVersion
				|| !ValidateCollectionLayout(Collection.UniformLayout)) return false;
			Previous = Collection.CollectionId;
		}

		auto Required = SelectMaterialShaderEntries(Output.StaticProperties, Output.Domain, Output.GetShaderSelection(Map.Target));
		std::vector<bool> Used(StageCount);
		for (const auto& Shader : Shaders)
		{
			if (Shader.ResourceIndex >= StageCount || !Required.erase(Shader.Variant)) return false;
			Used[Shader.ResourceIndex] = true;
		}
		return Required.empty() && !std::ranges::contains(Used, false);
	}
}
