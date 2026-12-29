#include "Components/StaticMeshComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/TransactionSerialization.h"
#include "NativeObjectEnvironment.h"
#include "NativeTestEnvironments.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FObjectEnvironment> Environments;

	TEST(FStaticMeshComponentTests, InvalidPrimitiveWritesLeaveThePreviousChannelsIntact)
	{
		TStrongObjectPtr<DStaticMeshComponent> Component(NewObject<DStaticMeshComponent>());
		const std::array Values{1.f, 2.f, 3.f, 4.f};
		constexpr uint32 LastGroup = PrimitiveCustomDataFloatCount - Values.size();
		ASSERT_TRUE(Component->SetCustomPrimitiveData(LastGroup, Values));
		const auto Before = Component->GetCustomPrimitiveData();
		EXPECT_FALSE(Component->SetCustomPrimitiveData(LastGroup + 1, Values));
		EXPECT_FALSE(Component->SetCustomPrimitiveData(0, std::array{9.f, std::numeric_limits<float>::infinity()}));
		EXPECT_EQ(Component->GetCustomPrimitiveData(), Before);
	}

	TEST(FInstancedStaticMeshComponentTests, RejectedBatchLeavesStableIdsAndValuesIntact)
	{
		TStrongObjectPtr<DInstancedStaticMeshComponent> Component(NewObject<DInstancedStaticMeshComponent>());
		std::array<FStaticMeshRenderInstance, 2> Rows{{{.Id = 11}, {.Id = 22}}};
		ASSERT_TRUE(Component->SetRenderInstances(Rows));
		auto Invalid = Rows;
		Invalid.front().CustomData.Values[0] = 1.f;
		Invalid.back().Id = 11;
		EXPECT_FALSE(Component->SetRenderInstances(Invalid));
		Invalid.back().Id = 22;
		Invalid.back().LocalToPrimitive = FMatrix(0.0);
		EXPECT_FALSE(Component->SetRenderInstances(Invalid));
		EXPECT_FALSE(Component->SetInstanceTransform(33, FMatrix(1.0)));
		EXPECT_FALSE(Component->SetInstanceTransform(11, FMatrix(0.0)));
		EXPECT_FALSE(Component->SetInstanceCustomData(22, PrimitiveCustomDataFloatCount - 1, std::array{1.f, 2.f}));
		ASSERT_TRUE(Component->SetInstanceCustomData(22, 0, std::array{2.f}));
		Rows.back().CustomData.Values[0] = 2.f;
		EXPECT_TRUE(std::ranges::equal(Component->ExportRenderInstances(), Rows));
	}

	TEST(FInstancedStaticMeshComponentTests, LoadingRestoresAuthoredOrderTransformsAndCustomData)
	{
		TStrongObjectPtr<DInstancedStaticMeshComponent> Component(NewObject<DInstancedStaticMeshComponent>());
		std::array<FStaticMeshRenderInstance, 2> Rows{{{.Id = 90}, {.Id = 2}}};
		Rows.back().LocalToPrimitive[3] = FVector4(1, 2, 3, 1);
		Rows.back().CustomData.Values.back() = 5.f;
		ASSERT_TRUE(Component->SetRenderInstances(Rows));
		const auto Saved = CaptureSerializedObject(*Component);
		ASSERT_TRUE(Saved) << Saved.error();
		ASSERT_TRUE(Component->SetRenderInstances({}));
		LoadSerializedObject(*Component, *Saved);
		EXPECT_TRUE(std::ranges::equal(Component->ExportRenderInstances(), Rows));
	}
}
