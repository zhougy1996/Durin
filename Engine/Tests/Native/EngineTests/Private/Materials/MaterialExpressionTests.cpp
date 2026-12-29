#include "MaterialAuthoringEnvironment.h"
#include "MaterialExpressionTestFactory.h"
#include "Materials/MaterialExpression.h"
#include "DObject/Package.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionIO.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static FMaterialAuthoringEnvironments Environments;

	TEST(FMaterialExpressionTests, ReplacingFromOwnedExpressionsPreservesTheRootAndClearingRemovesIt)
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		auto Source = MakeGraphExpression<DMaterialExpressionScalarConstant>();
		Source->Value = .75f;
		FMaterialRootInputs Outputs;
		const auto Property = EMaterialProperty::MP_Roughness;
		Outputs.Get(Property) = {Source.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Source.Get()}, Outputs));

		auto* Owned = Material->GetExpressionInputForProperty(Property)->Expression.Get();
		ASSERT_NE(Owned, nullptr);
		Source->Value = .25f;
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Owned}, Material->CaptureRootInputs()));
		const auto* Current = Cast<DMaterialExpressionScalarConstant>(Material->GetExpressionInputForProperty(Property)->Expression.Get());
		ASSERT_NE(Current, nullptr);
		EXPECT_EQ(Current->Value, .75f);
		EXPECT_EQ(Current->GetOuter(), Material.Get());

		ASSERT_TRUE(Material->SetMaterialExpressions({}, {}));
		EXPECT_FALSE(Material->GetExpressionInputForProperty(Property)->IsConnected());
		EXPECT_TRUE(Material->GetExpressionCollection().Expressions.empty());
		EXPECT_TRUE(Material->ValidateLoadedObjectGraph({}));
	}

	TEST(FMaterialExpressionTests, RejectedRootDoesNotReplaceTheAuthoredGraph)
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		FMaterialRootInputs Root;
		Root.Get(EMaterialProperty::MP_Specular).SetConstant({.7f});
		ASSERT_TRUE(Material->SetMaterialExpressions({}, Root));
		const auto Before = Material->CaptureRootInputs();

		auto InvalidWidth = Root;
		InvalidWidth.Get(EMaterialProperty::MP_BaseColor).SetConstant({1.f});
		EXPECT_FALSE(Material->SetMaterialExpressions({}, InvalidWidth));
		EXPECT_EQ(Material->CaptureRootInputs(), Before);

		auto Unlisted = MakeGraphExpression<DMaterialExpressionScalarConstant>();
		Root.Get(EMaterialProperty::MP_Roughness) = {Unlisted.Get()};
		EXPECT_FALSE(Material->SetMaterialExpressions({}, Root));
		EXPECT_EQ(Material->CaptureRootInputs(), Before);
	}

	TEST(FMaterialExpressionTests, ReflectedInputsFollowTheDuplicateInsteadOfTheSource)
	{
		TStrongObjectPtr<DMaterial> Material(NewObject<DMaterial>());
		auto Source = MakeGraphExpression<DMaterialExpressionScalarConstant>();
		auto Negate = MakeGraphExpression<DMaterialExpressionNegate>();
		Negate->Input.Connection = {Source.Get()};
		FMaterialRootInputs Root;
		Root.Get(EMaterialProperty::MP_Roughness) = {Negate.Get()};
		ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Source.Get(), Negate.Get()}, Root));

		auto Copy = DuplicateObject(Material.Get(), GetTransientPackage(), "ExpressionCopy");
		ASSERT_TRUE(Copy);
		auto* Duplicate = Cast<DMaterial>(*Copy);
		ASSERT_NE(Duplicate, nullptr);
		auto* Node = Duplicate->GetExpressionInputForProperty(EMaterialProperty::MP_Roughness)->Expression.Get();
		ASSERT_NE(Node, nullptr);
		auto* Pin = Node->GetInput(0);
		ASSERT_NE(Pin, nullptr);
		ASSERT_TRUE(Pin->IsConnected());
		EXPECT_EQ(Pin->GetExpressionId(), Source->Id);
		EXPECT_EQ(Pin->Expression->GetOuter(), Duplicate);
		EXPECT_TRUE(Duplicate->ValidateLoadedObjectGraph({}));
	}
}
