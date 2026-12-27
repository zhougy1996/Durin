#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinates.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "AssetForge/Builtins/MaterialExpressionRecipe.h"
#include "SurfaceProperties.h"
#include "Texture/Texture2D.h"

namespace Durin::AssetForge::Builtins::Private
{
	struct FMaterialExpressionRecipeBuilder
	{
		FMaterialExpressionRecipe& Recipe;
		FGuid (&ParameterId)(FName);

		template<typename T>
		auto Add(int32 X, int32 Y) -> T*
		{
			auto* N = NewObject<T>();
			N->Id = FGuid::NewGuid();
			Recipe.Expressions.emplace_back(N);
			Recipe.Presentation.Nodes.push_back({N->Id, X, Y});
			return N;
		}
		using UI = EMaterialParameterPresentation;
		auto Metadata(const FSurfaceProperty& Entry, const char* Suffix, std::string Label, int32 Offset, UI Presentation)
			-> FMaterialExpressionParameterMetadata
		{
			const FName Name(std::string(Entry.Name) + Suffix);
			const auto Id = ParameterId(Name);
			require(Id.IsValid());
			const FName Group("Surface/" + std::string(Entry.Property == EMaterialProperty::MP_BaseColor ? "Base" : Entry.DisplayName));
			return {Id, Name, std::move(Label), Group, Entry.SortOrder + Offset, Presentation};
		}

		auto Scalar(int32 X, int32 Y, FMaterialExpressionParameterMetadata Metadata,
			float Value, float Min, float Max) -> FMaterialExpressionInput
		{
			auto* N = Add<DMaterialExpressionScalarParameter>(X, Y);
			N->Metadata = std::move(Metadata);
			N->DefaultValue = Value;
			N->bHasRange = true;
			N->MinimumValue = Min;
			N->MaximumValue = Max;
			return {N};
		}

		auto Factor(const FSurfaceProperty& Entry, int32 X, int32 Y, const FMaterialProgramLiteral& Literal)
			-> FMaterialExpressionInput
		{
			const auto Value = Entry.Factor(Literal);
			const bool Color = Entry.Property == EMaterialProperty::MP_BaseColor || Entry.Property == EMaterialProperty::MP_EmissiveColor;
			auto Info = Metadata(Entry, "", Entry.DisplayName, 0, Color ? UI::Color : UI::Drag);
			if (Value.GetType() == EMaterialParameterType::Scalar)
				return Scalar(X, Y, std::move(Info), Value.GetScalar(), 0, 1);
			auto* N = Add<DMaterialExpressionVector4Parameter>(X, Y);
			N->Metadata = std::move(Info);
			N->DefaultValue = Value.GetVector4();
			return {N};
		}

		auto Texture(const FSurfaceProperty& Entry, int32 X, int32 Y, DTexture2D* Asset, ETextureUsage Usage,
			FMaterialExpressionInput UV, uint8 OutputIndex) -> DMaterialExpressionTextureSampleParameter2D*
		{
			auto* N = Add<DMaterialExpressionTextureSampleParameter2D>(X, Y);
			N->Metadata = Metadata(Entry, Entry.TextureSuffix(OutputIndex), std::string(Entry.DisplayName) + " Texture", 1, UI::AssetPicker);
			N->DefaultValue = FMaterialParameterValue::MakeTexture(Asset, {}, Entry.Fallback).GetTexture();
			N->TextureUsage = Usage;
			N->UV = UV;
			return N;
		}

		auto UVChannel(const FSurfaceProperty& Entry, int32 X, int32 Y, float Value) -> FMaterialExpressionInput
		{
			return Scalar(X, Y, Metadata(Entry, "UVChannel", "UV Channel", 2, UI::Integer), Value, 0, 3);
		}
		auto UVRotation(const FSurfaceProperty& Entry, int32 X, int32 Y, float Value) -> FMaterialExpressionInput
		{
			return Scalar(X, Y, Metadata(Entry, "UVRotation", "UV Rotation (Radians)", 5, UI::Drag), Value, -1024, 1024);
		}
		auto UVVector(int32 X, int32 Y, FMaterialExpressionParameterMetadata Info,
			const FMaterialProgramLiteral& Value) -> FMaterialExpressionInput
		{
			auto* N = Add<DMaterialExpressionVector4Parameter>(X, Y);
			N->Metadata = std::move(Info);
			N->DefaultValue = {Value.X, Value.Y, Value.Z, Value.W};
			auto* Mask = Add<DMaterialExpressionComponentMask>(X + 240, Y);
			Mask->Input = {N, 5};
			Mask->SelectFirstComponents(EMaterialProgramValueType::Float2);
			return {Mask};
		}
		auto UVScale(const FSurfaceProperty& Entry, int32 X, int32 Y, const FMaterialProgramLiteral& Value) -> FMaterialExpressionInput
		{
			return UVVector(X, Y, Metadata(Entry, "UVScale", "UV Scale", 3, UI::Drag), Value);
		}
		auto UVOffset(const FSurfaceProperty& Entry, int32 X, int32 Y, const FMaterialProgramLiteral& Value) -> FMaterialExpressionInput
		{
			return UVVector(X, Y, Metadata(Entry, "UVOffset", "UV Offset", 4, UI::Drag), Value);
		}
		// Preserve imported/template UV parameters as ordinary, shareable graph operations.
		auto TransformUV(int32 X, int32 Y, FMaterialExpressionInput Channel,
			FMaterialExpressionInput Scale, FMaterialExpressionInput Offset, FMaterialExpressionInput Rotation)
			-> FMaterialExpressionInput
		{
			auto* Coordinates = Add<DMaterialExpressionTextureCoordinates>(X, Y);
			Coordinates->Channel = Channel;
			FMaterialExpressionInput UV{Coordinates};
			if (Scale.IsConnected())
			{
				auto* N = Add<DMaterialExpressionMultiply>(X += 280, Y);
				N->A = UV; N->B = Scale; UV = {N};
			}
			if (Rotation.IsConnected())
			{
				auto* Sine = Add<DMaterialExpressionSine>(X, Y + 180);
				auto* Cosine = Add<DMaterialExpressionCosine>(X, Y + 360);

				Sine->Input = Cosine->Input = Rotation;
				Sine->Period = Cosine->Period = 0.f; // Imported UV rotation is in radians.
				auto* U = Add<DMaterialExpressionComponentMask>(X += 280, Y);
				auto* V = Add<DMaterialExpressionComponentMask>(X, Y + 180);
				U->Input = V->Input = UV;
				V->SetChannels({false, true, false, false});
				const auto Product = [&](DMaterialExpression* A, DMaterialExpression* B, int32 Row) {
					auto* N = Add<DMaterialExpressionMultiply>(X + 280, Y + Row);
					N->A = {A}; N->B = {B}; return FMaterialExpressionInput{N};
				};
				const auto CU = Product(Cosine, U, 0), SV = Product(Sine, V, 180);
				const auto SU = Product(Sine, U, 360), CV = Product(Cosine, V, 540);
				auto* RX = Add<DMaterialExpressionSubtract>(X += 560, Y);
				auto* RY = Add<DMaterialExpressionAdd>(X, Y + 180);

				RX->A = CU; RX->B = SV; RY->A = SU; RY->B = CV;
				auto* Rotated = Add<DMaterialExpressionAppendVector>(X += 280, Y);
				Rotated->A = {RX}; Rotated->B = {RY}; UV = {Rotated};
			}
			if (Offset.IsConnected())
			{
				auto* N = Add<DMaterialExpressionAdd>(X + 280, Y);
				N->A = UV; N->B = Offset; UV = {N};
			}
			return UV;
		}
	};
}
