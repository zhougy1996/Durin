#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "AssetForge/Builtins/ImportedSurfaceRecipe.h"
#include "MaterialExpressionRecipeBuilder.h"

namespace Durin::AssetForge::Builtins
{
	namespace
	{
		using Type = EMaterialProgramValueType;
		using Kind = MaterialParameters::EMaterialBuiltinParameterKind;
		using Link = FMaterialExpressionInput;
		auto SameFetch(const FImportedSurfaceSample& A, const FImportedSurfaceSample& B) -> bool
		{
			return A.ResourceIdentity == B.ResourceIdentity && A.Usage == B.Usage &&
				A.Sampler == B.Sampler && A.UVChannel == B.UVChannel && A.UVScale == B.UVScale &&
				A.UVOffset == B.UVOffset && A.UVRotation == B.UVRotation;
		}

		struct FSurfaceRoleLayout
		{
			uint32 SampleGroup = 0;
			uint32 SampleOwner = 0;
			uint32 UVMask = 0;
			bool bValueParameter = false;
		};

		struct FImportedSurfaceLayout
		{
			std::array<FSurfaceRoleLayout, 8> Roles;
			std::string Key = "Durin.ImportedSurface:4";
		};

		auto DescribeSurface(const std::array<FImportedSurfaceRole, 8>& Roles) -> FImportedSurfaceLayout
		{
			FImportedSurfaceLayout Layout;
			std::vector<uint32> Groups;
			const FMaterialAttributeValues Defaults;
			for (uint32 I = 0; I < Roles.size(); ++I)
			{
				const auto Role = MaterialParameters::PBRMaterialProperties.at(I);
				const auto& Input = Roles[I];
				auto& Entry = Layout.Roles[I];
				if (!Input.Sample)
				{
					Entry.bValueParameter = Input.Value != GetMaterialSurfaceOutputDefault(Defaults, Role);
					Layout.Key += Entry.bValueParameter ? ";v" : ";d";
					continue;
				}

				const auto& Sample = *Input.Sample;
				const auto Found = std::ranges::find_if(Groups, [&](uint32 Other) { return SameFetch(Sample, *Roles[Other].Sample); });
				Entry.SampleGroup = static_cast<uint32>(Found - Groups.begin());
				if (Found == Groups.end()) Groups.push_back(I);
				Entry.SampleOwner = Groups[Entry.SampleGroup];
				const std::array UVValues{Sample.UVChannel, Sample.UVScale, Sample.UVOffset, Sample.UVRotation};
				const std::array UVDefaults{FMaterialProgramLiteral{}, FMaterialProgramLiteral{1, 1},
					FMaterialProgramLiteral{}, FMaterialProgramLiteral{}};
				for (uint32 U = 0; U < UVValues.size(); ++U)
					if (UVValues[U] != UVDefaults[U]) Entry.UVMask |= 1u << U;

				const bool bNormal = Role == EMaterialProperty::MP_Normal;
				const FMaterialProgramLiteral Identity = GetMaterialSurfaceOutputType(Role) == Type::Float3
					? FMaterialProgramLiteral{1, 1, 1} : FMaterialProgramLiteral{1};
				Entry.bValueParameter = !bNormal && Input.Value != Identity;
				Layout.Key += std::format(";s{},{},{},{},{},{}", Entry.SampleGroup, Sample.OutputIndex,
					static_cast<uint32>(Sample.Usage), Entry.UVMask, bNormal ? "normal" : "c", Entry.bValueParameter ? "f" : "i");
			}
			return Layout;
		}
	}

	auto MakeImportedSurfaceKey(const std::array<FImportedSurfaceRole, 8>& Roles) -> std::string
	{
		return DescribeSurface(Roles).Key;
	}

	auto MakeImportedSurfaceRecipe(const std::array<FImportedSurfaceRole, 8>& Roles)
		-> FImportedSurfaceRecipe
	{
		FImportedSurfaceRecipe Result;
		auto Layout = DescribeSurface(Roles);
		Result.CanonicalKey = std::move(Layout.Key);
		Result.Graph.OutputPosition = {1000, 0};
		const auto Definitions = MakePBRMaterialParameterDefinitions();
		std::vector<Link> Samples;
		Private::FMaterialExpressionRecipeBuilder Builder{Result.Graph, 0x36b41f8e, 0x71984aca};
		const auto PositionX = [&] { return static_cast<int32>((Result.Graph.Expressions.size() + 1) % 4) * 240; };
		const auto DefinitionFor = [&](EMaterialProperty Role, Kind ParameterKind) -> const FMaterialParameterDefinition& {
			const auto Id = GetMaterialSurfaceParameterId(Role, ParameterKind);
			const auto It = std::ranges::find(Definitions, Id, &FMaterialParameterDefinition::Id);
			require(It != Definitions.end());
			return *It;
		};
		const auto Parameter = [&](uint32 Role, Kind ParameterKind) {
			const auto SurfaceRole = MaterialParameters::PBRMaterialProperties.at(Role);
			const auto& Definition = DefinitionFor(SurfaceRole, ParameterKind);
			const auto Output = Builder.Parameter(Definition, Role, PositionX(), static_cast<int32>(Role) * 300, ParameterKind == Kind::UVScale || ParameterKind == Kind::UVOffset
					? EMaterialProgramValueType::Float2 : ParameterKind == Kind::Value ? GetMaterialSurfaceOutputType(SurfaceRole) : EMaterialProgramValueType::Float4);
			Result.Owners.push_back({SurfaceRole, ParameterKind, Definition.GetParameterInfo()});
			return Output;
		};
		for (uint32 I = 0; I < Roles.size(); ++I)
		{
			const auto Role = MaterialParameters::PBRMaterialProperties.at(I);
			const auto& Entry = Layout.Roles[I];
			const auto& Input = Roles[I];
			auto& Output = Result.Graph.Outputs.Get(Role).Connection;
			if (!Input.Sample)
			{
				if (Entry.bValueParameter) Output = Parameter(I, Kind::Value);
				continue;
			}
			const auto& Sample = *Input.Sample;
			constexpr std::array UVKinds{Kind::UVChannel, Kind::UVScale, Kind::UVOffset, Kind::UVRotation};
			if (Entry.SampleOwner == I)
			{
				Link UV;
				if (Entry.UVMask)
				{
					std::vector<Link> Inputs(4);
					for (uint32 U = 0; U < 4; ++U)
						if (Entry.UVMask & (1u << U)) Inputs[U] = Parameter(I, UVKinds[U]);
					UV = Builder.TransformUV(I, PositionX() - 2240, static_cast<int32>(I) * 900,
						Inputs[0], Inputs[1], Inputs[2], Inputs[3]);
				}
				auto Fetch = Parameter(I, Kind::Texture);
				auto* Texture = Cast<DMaterialExpressionTextureSampleParameter2D>(Result.Graph.Expressions.back().Get());
				Texture->TextureUsage = Sample.Usage; Texture->UV = UV;
				Samples.push_back(Fetch);
			}
			else
			{
				const auto OwnerRole = MaterialParameters::PBRMaterialProperties.at(Entry.SampleOwner);
				Result.Owners.push_back({Role, Kind::Texture, DefinitionFor(OwnerRole, Kind::Texture).GetParameterInfo()});
				for (uint32 U = 0; U < 4; ++U)
					if (Entry.UVMask & (1u << U)) Result.Owners.push_back({Role, UVKinds[U], DefinitionFor(OwnerRole, UVKinds[U]).GetParameterInfo()});
			}
			Output = Samples[Entry.SampleGroup];
			Output.OutputIndex = Sample.OutputIndex;
			if (Entry.bValueParameter)
			{
				const auto Factor = Parameter(I, Kind::Value);
				auto* Product = Builder.Add<DMaterialExpressionMultiply>(I, PositionX(), static_cast<int32>(I) * 300);
				Product->A = Output; Product->B = Factor;
				Output = {Product};
			}
		}
		return Result;
	}
}
