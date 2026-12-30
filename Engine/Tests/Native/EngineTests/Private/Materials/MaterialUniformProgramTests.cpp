#include "../../../MaterialTestGraph.h"
#include "Materials/MaterialUniformInputs.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"
#include <gtest/gtest.h>

TEST(FMaterialUniformProgramTests, ConcurrentEvaluationsIsolateArithmeticFailures)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	auto* Scale = Graph.Parameter("Scale");
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection =
		{Graph.Binary<DMaterialExpressionMultiply>(Scale, Scale)};
	const auto Map = Graph.Compile();
	ASSERT_TRUE(Map);
	const auto Input = Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Scale"});
	ASSERT_TRUE(Input);
	const auto& Program = Map->GetUniformProgram();
	FMaterialUniformInputs Valid(Program), Overflow(Program);
	ASSERT_TRUE(Valid.SetParameter(*Input, .5f));
	ASSERT_TRUE(Overflow.SetParameter(*Input, 1.e30f));
	EXPECT_FALSE(Valid.SetParameter(*Input, FVector3(1)));
	EXPECT_FALSE(Valid.SetParameter(*Input, std::numeric_limits<float>::infinity()));

	const auto Evaluate = [&](const FMaterialUniformInputs& Values, bool Expected) {
		FMaterialRenderRepresentation Result;
		for (int I = 0; I < 64; ++I)
			ASSERT_EQ(FUniformExpressionSet::Evaluate(Program, Values, Result), Expected);
	};
	std::jthread Worker([&] { Evaluate(Overflow, false); });
	Evaluate(Valid, true);
}

TEST(FMaterialUniformProgramTests, CacheRecoversWithoutChangingRetainedTextureBindings)
{
	using namespace Durin;
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor).Connection =
		{Graph.Parameter<DMaterialExpressionTextureSampleParameter2D>("Albedo")};
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = {Graph.Parameter("Roughness")};
	const auto Map = Graph.Compile();
	ASSERT_TRUE(Map);
	const auto Texture = Map->FindParameterInput(EMaterialParameterType::Texture, {.Name = "Albedo"});
	const auto Roughness = Map->FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Roughness"});
	ASSERT_TRUE(Texture);
	ASSERT_TRUE(Roughness);

	FUniformExpressionCache Cache;
	FMaterialUniformInputs Values(Map->GetUniformProgram());
	ASSERT_TRUE(Values.SetParameter(*Roughness, .5f));
	ASSERT_TRUE(Cache.Evaluate(Map, Values));
	const auto Retained = Cache.GetRepresentation();
	ASSERT_EQ(Retained.GetResources().size(), 1u);
	EXPECT_EQ(Retained.GetResources().front().Fallback, EMaterialTextureFallback::White);

	ASSERT_TRUE(Values.SetParameter(*Texture, FMaterialParameterValue::MakeTexture(
		nullptr, ESamplerSourceMode::SharedClamp, EMaterialTextureFallback::FlatRGNormal)));
	EXPECT_FALSE(Values.SetParameter(*Texture, FMaterialParameterValue::MakeTextureCube(nullptr)));
	Cache.InvalidateUniformExpressionCache();
	ASSERT_TRUE(Cache.Evaluate(Map, Values));
	const auto Rebound = Cache.GetRepresentation();
	EXPECT_TRUE(std::ranges::equal(Rebound.GetUniformPayload(), Retained.GetUniformPayload()));
	ASSERT_EQ(Rebound.GetResources().size(), 1u);
	EXPECT_EQ(Rebound.GetResources().front().Fallback, EMaterialTextureFallback::FlatRGNormal);

	EXPECT_FALSE(Cache.Evaluate(Map, FMaterialUniformInputs(Map->GetUniformProgram())));
	EXPECT_TRUE(Cache.GetRepresentation().GetResources().empty());
	ASSERT_TRUE(Cache.Evaluate(Map, Values));
	ASSERT_EQ(Cache.GetRepresentation().GetResources().size(), 1u);
	EXPECT_EQ(Cache.GetRepresentation().GetResources().front().Fallback, EMaterialTextureFallback::FlatRGNormal);
	EXPECT_EQ(Retained.GetResources().front().Fallback, EMaterialTextureFallback::White);
}
