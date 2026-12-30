#if DURIN_WITH_EDITOR
#include "MaterialShaderMapLayout.h"
#include "VertexFactory.h"
#include "Serialization/MemoryArchive.h"
#include "Hash/XxHash.h"

namespace Durin
{
	auto MakeMaterialShaderMacroOptions(FShaderTargetIdentity Target, const FMaterialStaticProperties& Properties) -> FShaderCompileOptions
	{
		FShaderCompileOptions Options(Target);
		Options.Macros.emplace_back("DURIN_BLENDABLE_OUTPUT_ALPHA", Properties.bBlendableOutputAlpha ? "1" : "0");
		Options.Macros.emplace_back("DURIN_MATERIAL_TWO_SIDED", Properties.bTwoSided ? "1" : "0");
		Options.Macros.emplace_back("DURIN_MATERIAL_BLEND_MODE", std::to_string(static_cast<uint8>(Properties.BlendMode)));
		Options.Macros.emplace_back("DURIN_MATERIAL_SHADING_MODEL", std::to_string(static_cast<uint8>(Properties.ShadingModel)));
		Options.Macros.emplace_back("DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS", std::to_string(std::bit_cast<uint32>(Properties.OpacityMaskThreshold)));
		Options.Macros.emplace_back("DURIN_MATERIAL_REFRACTION_METHOD", std::to_string(uint8(Properties.RefractionMethod)));
		Options.Macros.emplace_back("DURIN_MATERIAL_REFRACTION_DEPTH_BIAS_BITS", std::to_string(std::bit_cast<uint32>(Properties.RefractionDepthBias)));
		return Options;
	}

	static auto GetMaterialShaderSourceRoots(const FMaterialShaderEntryDescriptor& Entry) -> std::vector<std::string>
	{
		std::set<std::string> Roots;
		if (!Entry.PassSource.empty()) Roots.insert("/Engine/" + std::string(Entry.PassSource));
		if (Entry.Frequency == EShaderFrequency::Vertex && Entry.VertexFactory)
		{
			const auto& VF = Entry.VertexFactory->GetShaderDescription();
			for (const auto ModuleName : VF.ShaderModules)
			{
				std::string Module(ModuleName);
				std::ranges::replace(Module, '.', '/');
				Roots.insert("/Engine/" + Module);
			}
			std::string Include(VF.MaterialEntryInclude);
			if (Include.ends_with(".slang")) Include.resize(Include.size() - 6);
			Roots.insert("/Engine/" + Include);
		}
		return {Roots.begin(), Roots.end()};
	}

	// Only permutation inputs belong here. File hashes are specific to a compilation.
	using FLayoutKey = std::tuple<FMaterialStaticProperties, FMaterialShaderSelectionContext, EMaterialDomain>;
	static std::mutex LayoutMutex;
	static std::vector<std::pair<FLayoutKey, std::shared_ptr<const FMaterialShaderMapLayout>>> Layouts;

	auto ClearMaterialShaderMapLayouts() -> void
	{
		std::lock_guard Lock(LayoutMutex);
		Layouts.clear();
	}

	auto AcquireMaterialShaderMapLayout(const FMaterialStaticProperties& Properties, const FMaterialShaderSelectionContext& Context,
		EMaterialDomain Domain) -> std::shared_ptr<const FMaterialShaderMapLayout>
	{
		const FLayoutKey Key{Properties, Context, Domain};
		std::lock_guard Lock(LayoutMutex);
		for (const auto& [Existing, Layout] : Layouts)
			if (Existing == Key) return Layout;
		auto Layout = std::make_shared<FMaterialShaderMapLayout>(Properties, Context, Domain);
		// Animated mask thresholds and refraction bias can produce arbitrarily many keys.
		if (Layouts.size() == 256) Layouts.erase(Layouts.begin());
		Layouts.emplace_back(Key, Layout);
		return Layout;
	}

	// Hash the immutable selection once for all maps sharing this layout.
	FMaterialShaderMapLayout::FMaterialShaderMapLayout(const FMaterialStaticProperties& Properties,
		const FMaterialShaderSelectionContext& Context, EMaterialDomain Domain)
		: ShaderProperties(Properties), ManifestOptions(MakeMaterialManifestOptions(Context.Target))
	{
		Select(Properties, Context, Domain);
		FByteBuffer ContractStorage;
		FMemoryWriter Contract(ContractStorage);
		Contract.WriteInteger<uint32>(uint32(Domain));
		Contract.WriteInteger<uint8>(ShaderProperties.GeometryUsage);
		Contract.WriteInteger<uint8>(ShaderProperties.PassUsage);
		Contract.WriteInteger<uint32>(uint32(ShaderProperties.RefractionMethod));
		Contract.WriteInteger<uint32>(std::bit_cast<uint32>(ShaderProperties.RefractionDepthBias));
		Contract.WriteInteger<uint8>(Context.bIncludeEditorPasses);
		Contract.WriteInteger<uint32>(uint32(ShaderProperties.BlendMode));
		Contract.WriteInteger<uint32>(uint32(ShaderProperties.ShadingModel));
		Contract.WriteInteger<uint8>(ShaderProperties.bTwoSided);
		Contract.WriteInteger<uint8>(ShaderProperties.bBlendableOutputAlpha);
		Contract.WriteInteger<uint32>(std::bit_cast<uint32>(ShaderProperties.OpacityMaskThreshold));
		Contract.WriteInteger<uint32>(static_cast<uint32>(RequiredCustomOutputs.size()));
		for (const auto& Family : RequiredCustomOutputs)
		{
			Contract.WriteInteger<uint32>(static_cast<uint32>(Family.Outputs.size()));
			for (const auto& Slot : Family.Outputs) Contract.WriteGuid(Slot.Id);
		}
		Contract.WriteInteger<uint32>(static_cast<uint32>(Entries.size()));
		for (auto& [Variant, Entry] : Entries)
		{
			const auto& D = Entry.Descriptor;
			Entry.SourceRoots = GetMaterialShaderSourceRoots(D);
			SourceRoots.insert(Entry.SourceRoots.begin(), Entry.SourceRoots.end());
			const auto Schema = D.ParameterSignature;
			Contract.WriteString(D.ShaderType);
			Contract.WriteString(D.Name);
			Contract.WriteString(D.PassSource);
			Contract.WriteHash128(Schema);
			Contract.WriteInteger<uint8>(static_cast<uint8>(D.Frequency));
			Contract.WriteInteger<uint32>(Variant.PermutationId);
			const auto Required = Entry.Roots.GetRequiredIDs();
			Contract.WriteInteger<uint32>(static_cast<uint32>(Required.size()));
			for (const auto& Id : Required) Contract.WriteGuid(Id);
			Contract.WriteInteger<uint32>(uint32(Entry.Macros.size()));
			for (const auto& Macro : Entry.Macros)
			{
				Contract.WriteString(Macro.Name);
				Contract.WriteInteger<uint8>(Macro.Value.has_value());
				if (Macro.Value) Contract.WriteString(*Macro.Value);
			}
			Contract.WriteInteger<uint8>(D.VertexFactory != nullptr);
			if (const auto* VF = D.VertexFactory)
			{
				Contract.WriteString(Variant.VertexFactoryType);
				const auto& Modules = VF->GetShaderDescription().ShaderModules;
				Contract.WriteInteger<uint32>(uint32(Modules.size()));
				for (const auto Module : Modules) Contract.WriteString(Module);
				Contract.WriteString(VF->GetShaderDescription().MaterialEntryInclude);
			}
		}
		ContractHash = FXxHash128::HashBuffer(ContractStorage);
	}
}
#endif
