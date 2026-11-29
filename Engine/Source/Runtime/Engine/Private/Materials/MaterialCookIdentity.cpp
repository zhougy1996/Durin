#include "Asset/CookSchema.h"
#include "Asset/Load.h"
#include "MaterialPreparedProgram.h"
#if DURIN_WITH_EDITOR
#include "TargetPlatform.h"
#include "Misc/TargetIdentity.h"
#endif
#include "Materials/MaterialInterface.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialCustomVersion.h"
#include "Materials/MaterialCookedProgram.h"
#include "Serialization/BinaryFormat.h"

namespace Durin
{
	auto DMaterialInterface::AppendToClassSchema(FObjectCookContext& Context) -> void
	{
		Context.VersionCoveredClasses.insert("Durin::DMaterialInterface");
		Context.UsedCustomVersions.insert(FMaterialGraphVersion::Guid);
		Context.UsedCustomVersions.insert(FMaterialOutputVersion::Guid);
		Context.UsedCustomVersions.insert(FMaterialFunctionVersion::Guid);
		Context.UsedCustomVersions.insert(FMaterialInstanceVersion::Guid);
		(void)Context.RequireRequestValue("material/configurations");
		if (!Context.Result) return;
		AssetPrivate::AppendCookSchemaVersion(Context, "material", 10);
		FBinaryWriter Recipe;
		Recipe.WriteU64(GetMaterialBuildVersion());
		Recipe.WriteU32(GetMaterialCompileAdapterVersion());
		Recipe.WriteU32(MIR::CurrentVersion);
		Recipe.WriteU32(MaterialCookedProgramPayloadSchemaVersion);
		Recipe.WriteU32(CurrentMaterialPassContractVersion);
		Context.Dependencies.push_back({ECookBuildDependencyKind::SchemaProducerVersion, "recipe/material", {}, Recipe.TakeBytes()});
	}
	auto DMaterialInterface::OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void
	{
		Super::OnCookEvent(Event, Context);
		if (Event != ECookEvent::PlatformCookDependencies || !Context.bCooking || IsDynamicInstance()
			|| GetAssetRuntimeConfiguration().RequiresCookedPayload() || !Context.Result) return;
#if DURIN_WITH_EDITOR
		const auto Platform = ParseTargetPlatform(Context.Target.Platform);
		const auto* Target = Platform ? ResolveTargetPlatform(*Platform) : nullptr;
		const auto Configurations = Context.FindRequestValue("material/configurations");
		FBinaryReader Reader(Configurations);
		uint32 Count;
		if (!Target || !Reader.ReadU32(Count) || !Count || Count > MaterialSupportedConfigurationCount)
		{
			Context.Result = {EObjectCookError::InvalidInput, "Invalid material Cook target or configuration set."};
			return;
		}
		FResolvedMaterialProperties Resolved;
		if (auto Result = ResolveMaterialProperties(*this, Resolved); !Result) {
			Context.Result = {EObjectCookError::InvalidInput, Result.error()}; return;
		}
		const auto* Root = Cast<DMaterial>(ResolveObjectKey(Resolved.Root));
		if (!Root) { Context.Result = {EObjectCookError::InvalidInput, "Material Cook root is unavailable."}; return; }
		FBinaryWriter Inputs;
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			if (Context.CheckCancellation()) return;
			uint32 Quality, Level;
			if (!Reader.ReadU32(Quality) || !Reader.ReadU32(Level)
				|| Quality > uint32(EMaterialQualityLevel::High) || Level > uint32(ERHIFeatureLevel::SM6))
			{
				Context.Result = {EObjectCookError::InvalidInput, "Invalid material Cook configuration."}; return;
			}
			const FMaterialCookConfiguration Configuration{EMaterialQualityLevel(Quality), ERHIFeatureLevel(Level)};
			FMaterialCompilerEnvironment Environment;
			FMaterialShaderSelection Selection;
			if (auto Built = BuildMaterialCompilerEnvironment(Environment, *this, Configuration, Target->GetCookedShaderTarget(), Selection); !Built) {
				Context.Result = {EObjectCookError::Preparation, Built.error()}; return;
			}
			// The package and its imports already identify authored data. Hash only the external compiler inputs here.
			const auto ConfigHash = BuildMaterialConfigurationIdentity(Resolved.Properties, Environment, {}, {}, *Selection);
			const auto Identity = BuildMaterialShaderMapIdentity(HashMaterialIdentity({}, ConfigHash), *Selection, nullptr);
			Inputs.WriteHash128(Identity.Digest);
		}
		if (!Reader.IsAtEnd()) { Context.Result = {EObjectCookError::InvalidInput, "Trailing material Cook configurations."}; return; }
		Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue, "material/shaders/" + GetObjectPath(), {}, Inputs.TakeBytes()});
#else
		(void)Context.RequireRequestValue("shader-build");
#endif
	}
	auto DMaterial::AppendToClassSchema(FObjectCookContext& Context) -> void
	{ Context.VersionCoveredClasses.insert("Durin::DMaterial"); }
	auto DMaterialInstance::AppendToClassSchema(FObjectCookContext& Context) -> void
	{ Context.VersionCoveredClasses.insert("Durin::DMaterialInstance"); }
	auto DMaterialInstanceConstant::AppendToClassSchema(FObjectCookContext& Context) -> void
	{ Context.VersionCoveredClasses.insert("Durin::DMaterialInstanceConstant"); }

}
