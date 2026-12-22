#pragma once

#include "Materials/Material.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionVector.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
inline void BuildFadeMaterial(DMaterial* Base)
{
	FMaterialConfiguration Config{.Domain = EMaterialDomain::PostProcess};
	Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
	Config.Properties.BlendableLocation = EBlendableLocation::BL_SceneColorBeforeBloom;
	ASSERT_TRUE(Base->SetMaterialConfiguration(Config));

	// Linear output = Input0.rgb + Amount * Tint.rgb. Both defaults are zero.
	auto* Input = NewObject<DMaterialExpressionSceneTexture>();
	auto* Amount = NewObject<DMaterialExpressionScalarParameter>();
	auto* Tint = NewObject<DMaterialExpressionVector4Parameter>();
	auto* Offset = NewObject<DMaterialExpressionMultiply>();
	auto* Sum = NewObject<DMaterialExpressionAdd>();
	auto* RGB = NewObject<DMaterialExpressionComponentMask>();
	const std::array<DMaterialExpression*, 6> Expressions{Input, Amount, Tint, Offset, Sum, RGB};
	for (auto* Expression : Expressions) Expression->Id = FGuid::NewGuid();
	Amount->Metadata = {.Id = FGuid::NewGuid(), .Name = "Amount"};
	Tint->Metadata = {.Id = FGuid::NewGuid(), .Name = "Tint"};
	Offset->A = {Amount};
	Offset->B = {Tint};
	Sum->A = {Input};
	Sum->B = {Offset};
	RGB->Input = {Sum};
	RGB->SetChannels({true, true, true, false});
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_EmissiveColor) = {RGB};
	ASSERT_TRUE(Base->SetMaterialExpressions(Expressions, Outputs));
}
}
