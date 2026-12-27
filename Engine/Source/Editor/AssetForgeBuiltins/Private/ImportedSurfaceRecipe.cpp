#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "AssetForge/Builtins/ImportedSurfaceRecipe.h"
#include "MaterialExpressionRecipeBuilder.h"

namespace Durin::AssetForge::Builtins
{
	namespace
	{
		using Type = EMaterialProgramValueType;
		using Link = FMaterialExpressionInput;
		auto NewParameterId(FName) -> FGuid { return FGuid::NewGuid(); }

		auto SameFetch(const FImportedSurfaceSample& A, const FImportedSurfaceSample& B) -> bool
		{
			return A.Texture == B.Texture && A.Usage == B.Usage &&
				A.UVChannel == B.UVChannel && A.UVScale == B.UVScale &&
				A.UVOffset == B.UVOffset && A.UVRotation == B.UVRotation;
		}
	}

	auto MakeImportedSurfaceRecipe(const FImportedSurface& Surface) -> FMaterialExpressionRecipe
	{
		FMaterialExpressionRecipe Result;
		Result.OutputPosition = {1000, 0};
		std::vector<std::pair<const FImportedSurfaceSample*, Link>> Fetches;
		Private::FMaterialExpressionRecipeBuilder Builder{Result, NewParameterId};
		const auto PositionX = [&] { return static_cast<int32>((Result.Expressions.size() + 1) % 4) * 240; };
		int32 Row = 0;
		for (const auto& Entry : Private::SurfaceProperties)
		{
			const auto Property = Entry.Property;
			const auto& Attribute = *FMaterialAttributeDefinitionMap::Find(Property);
			const auto Y = Row++ * 300;
			const auto& Value = Surface.Values.Get(Property).Literal;
			auto& Output = Result.Outputs.Get(Property).Connection;
			const auto It = Surface.Samples.find(Property);
			if (It == Surface.Samples.end())
			{
				if (Value != Attribute.DefaultValue) Output = Builder.Factor(Entry, PositionX(), Y, Value);
				continue;
			}
			const auto& Sample = It->second;
			const auto Found = std::ranges::find_if(Fetches, [&](const auto& Fetch) { return SameFetch(Sample, *Fetch.first); });
			if (Found != Fetches.end()) Output = Found->second;
			else
			{
				Link UV;
				const FImportedSurfaceSample Defaults;
				const auto Channel = Sample.UVChannel != Defaults.UVChannel ? Builder.UVChannel(Entry, PositionX(), Y, Sample.UVChannel.X) : Link{};
				const auto Scale = Sample.UVScale != Defaults.UVScale ? Builder.UVScale(Entry, PositionX(), Y, Sample.UVScale) : Link{};
				const auto Offset = Sample.UVOffset != Defaults.UVOffset ? Builder.UVOffset(Entry, PositionX(), Y, Sample.UVOffset) : Link{};
				const auto Rotation = Sample.UVRotation != Defaults.UVRotation ? Builder.UVRotation(Entry, PositionX(), Y, Sample.UVRotation.X) : Link{};
				if (Channel.IsConnected() || Scale.IsConnected() || Offset.IsConnected() || Rotation.IsConnected())
					UV = Builder.TransformUV(PositionX() - 2240, Y * 3, Channel, Scale, Offset, Rotation);
				Output = {Builder.Texture(Entry, PositionX(), Y, Sample.Texture, Sample.Usage, UV, Sample.OutputIndex)};
				Fetches.emplace_back(&Sample, Output);
			}
			Output.OutputIndex = Sample.OutputIndex;
			const FMaterialProgramLiteral Identity = Attribute.Semantics.Type == Type::Float3
				? FMaterialProgramLiteral{1, 1, 1} : FMaterialProgramLiteral{1};
			const bool bFactor = Property != EMaterialProperty::MP_Normal && Value != Identity;
			if (bFactor)
			{
				const auto Factor = Builder.Factor(Entry, PositionX(), Y, Value);
				auto* Product = Builder.Add<DMaterialExpressionMultiply>(PositionX(), Y);
				Product->A = Output; Product->B = Factor;
				Output = {Product};
			}
		}
		return Result;
	}
}
