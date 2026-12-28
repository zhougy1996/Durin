#include "ComputeShaderUtils.h"
#include "InstanceUniformShaderParameters.h"
#include "Math/Operations.h"
#include "PrimitiveSceneShaderData.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include <gtest/gtest.h>

namespace Durin
{
	TEST(FInstanceCullingTests, WrappedDispatchHonorsAxisAndLinearIndexLimits)
	{
		using namespace FComputeShaderUtils;
		constexpr FGroupCount Limits{65535, 65535, 65535};
		EXPECT_FALSE(GetGroupCountWrapped(0, Limits));
		EXPECT_EQ(GetGroupCountWrapped(65535, Limits), (FGroupCount{65535, 1, 1}));
		EXPECT_EQ(GetGroupCountWrapped(65536, Limits), (FGroupCount{128, 512, 1}));
		EXPECT_EQ(GetGroupCountWrapped(65537, Limits), (FGroupCount{128, 513, 1}));
		EXPECT_EQ(GetGroupCountWrapped(128ull * 65535, Limits), (FGroupCount{128, 65535, 1}));
		EXPECT_EQ(GetGroupCountWrapped(128ull * 65535 + 1, Limits), (FGroupCount{128, 128, 512}));
		EXPECT_EQ(GetGroupCountWrapped(128ull * 65536 + 1, Limits), (FGroupCount{128, 128, 513}));
		EXPECT_EQ(GetMaxGroupCountWrapped({128, 128, 2}), 32768u);
		EXPECT_FALSE(GetGroupCountWrapped(32769, {128, 128, 2}));
		EXPECT_EQ(GetMaxGroupCountWrapped({127, 65535, 65535}), 127u);
		EXPECT_EQ(GetMaxGroupCountWrapped({1026, 8, 65535}), 1026u);
		EXPECT_EQ(GetMaxGroupCountWrapped({128, 0, 1}), 0u);
		constexpr FGroupCount Large{65535, 65535, UINT32_MAX};
		EXPECT_EQ(GetGroupCountWrapped(UINT32_MAX, Large), (FGroupCount{128, 128, 262144}));
		EXPECT_FALSE(GetGroupCountWrapped(UINT32_MAX + 1ull, Large));
	}

	TEST(FPrimitiveUniformParameterTests, PacksSemanticParametersWithSplitOriginAndTypedIds)
	{
		const FVector3 Origin(1e12 + 0.125, -1e12 + 0.25, 1e12 + 0.5);
		const auto Transform = Math::TranslationMatrix(Origin) * Math::ScaleMatrix(FVector3(-2.0, 4.0, 0.5));
		const FBox Bounds(Origin - FVector3(2.0), Origin + FVector3(2.0));
		FPrimitiveCustomData Custom;
		Custom.Values.back() = -3.5f;
		const auto Packed = FPrimitiveUniformShaderParametersBuilder().CustomPrimitiveData(Custom)
			.WorldBounds(Bounds).InstanceSceneData(7, 3).Build(Transform);
		ASSERT_TRUE(Packed);
		const auto& Primitive = *Packed;
		EXPECT_EQ(std::bit_cast<uint32>(Primitive.Data[16].x), 7u);
		EXPECT_EQ(std::bit_cast<uint32>(Primitive.Data[16].y), 3u);
		for (uint32 Axis = 0; Axis < 3; ++Axis)
		{
			EXPECT_DOUBLE_EQ(double(Primitive.Data[12][Axis]) + double(Primitive.Data[13][Axis]), Origin[Axis]);
			EXPECT_FLOAT_EQ(Primitive.Data[14][Axis], -2.f);
			EXPECT_FLOAT_EQ(Primitive.Data[15][Axis], 2.f);
		}
		FInstanceSceneShaderData Instance;
		EXPECT_EQ(Instance.GetActiveDeterminantSign(), 0);
		ASSERT_TRUE(Instance.Build(17, 2, 24, {88}, Transform, Bounds));
		EXPECT_EQ(Instance.GetActiveDeterminantSign(), -1);
		EXPECT_EQ(std::bit_cast<uint32>(Instance.Data[16].x), 17u);
		EXPECT_EQ(std::bit_cast<uint32>(Instance.Data[16].w), 24u);
		EXPECT_EQ(std::bit_cast<uint32>(Instance.Data[17].y), 88u);
		const auto DefaultInstance = FInstanceSceneShaderData::FromPrimitive(Primitive, 17, 24);
		ASSERT_TRUE(Instance.Build(17, 0, 24, {}, Transform, Bounds));
		EXPECT_EQ(DefaultInstance.Data, Instance.Data);
		EXPECT_FLOAT_EQ(Primitive.Data[4].x, -0.5f);
		EXPECT_FLOAT_EQ(Primitive.Data[8].x, -0.5f);
		EXPECT_FLOAT_EQ(Primitive.Data[9].y, 0.25f);
		EXPECT_FLOAT_EQ(Primitive.Data[10].z, 2.f);
		EXPECT_FLOAT_EQ(Primitive.Data[15].w, -1.f);
		EXPECT_FLOAT_EQ(Primitive.Data.back().w, -3.5f);
		EXPECT_EQ(FInstanceSceneShaderData::FromPrimitive({}, 17, 24).Data, FInstanceSceneShaderData{}.Data);
		Custom.Values.back() = std::numeric_limits<float>::quiet_NaN();
		EXPECT_FALSE(FPrimitiveUniformShaderParametersBuilder().CustomPrimitiveData(Custom).Build(Transform));
		EXPECT_FALSE(FPrimitiveUniformShaderParametersBuilder().Build(FMatrix(0.0)));
		const auto Wide = Math::ScaleMatrix(FVector3(1e-40, 1e20, 1e20));
		EXPECT_FALSE(FPrimitiveUniformShaderParametersBuilder().Build(Wide));
	}

	TEST(FGPUSceneTests, InstancePacketsRejectInvalidRowsAndOwnTheirStorage)
	{
		std::array<FStaticMeshRenderInstance, 2> Rows{{{.Id = 7}, {.Id = 7}}};
		EXPECT_FALSE(FStaticMeshRenderInstances::TryCreate(Rows));
		Rows[1].Id = 0;
		EXPECT_FALSE(FStaticMeshRenderInstances::TryCreate(Rows));
		Rows[1].Id = 3;
		Rows[1].LocalToPrimitive = FMatrix(0.0);
		EXPECT_FALSE(FStaticMeshRenderInstances::TryCreate(Rows));
		Rows[1].LocalToPrimitive = FMatrix(1.0);
		Rows[1].LocalToPrimitive[3][0] = std::numeric_limits<double>::infinity();
		EXPECT_FALSE(FStaticMeshRenderInstances::TryCreate(Rows));
		Rows[1].LocalToPrimitive = FMatrix(1.0);
		Rows[1].CustomData.Values[2] = std::numeric_limits<float>::infinity();
		EXPECT_FALSE(FStaticMeshRenderInstances::TryCreate(Rows));
		Rows[1].CustomData.Values[2] = 42.f;
		auto Packet = FStaticMeshRenderInstances::TryCreate(Rows);
		ASSERT_TRUE(Packet);
		Rows[1] = Rows[0];
		FInstancedStaticMeshSceneProxy Proxy(nullptr, {}, std::move(*Packet));
		const auto* Source = Proxy.GetInstanceSceneDataBuffers();
		ASSERT_TRUE(Source);
		const auto& Instances = Source->GetInstances();
		ASSERT_EQ(Instances.size(), 2u);
		EXPECT_EQ(Instances[0].Id.Id, 7u);
		EXPECT_EQ(Instances[1].Id.Id, 3u);
		EXPECT_EQ(Instances[1].CustomData.Values[2], 42.f);
	}
}
