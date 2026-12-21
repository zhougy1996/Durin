#include "StaticMesh/StaticMeshPayloadFixtures.h"
#include "VulkanRenderingTest.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"

using FStaticMeshSceneVulkanTests = Durin::Testing::FVulkanRenderingTest;

namespace
{
	using namespace Durin;
	using namespace Durin::Tests::MeshPayload;

	void RunMeshCommand(std::function<void(FRHICommandListImmediate&)> Operation)
	{
		EnqueueRenderCommand("StaticMeshResourceCommand", std::move(Operation));
		FlushRenderingCommands();
	}
}

TEST_F(FStaticMeshSceneVulkanTests,
	ResourceReadinessRejectsEmptyMalformedAndPartialLODs)
{
	FStaticMeshRenderData Empty;
	EXPECT_FALSE(Empty.IsReadyForRendering());

	std::unique_ptr<FStaticMeshRenderData> RenderData;
	ASSERT_TRUE(MakeStaticMeshRenderData(
		MakeMultiMaterialFixture(), RenderData));
	ASSERT_NE(RenderData, nullptr);
	ASSERT_EQ(RenderData->LODResources.size(), 1u);
	FStaticMeshLODResources& LOD = RenderData->LODResources[0];

	auto& Normals =
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer
			.GetMutableNormals();
	const std::vector<FVector3f> SavedNormals =
		std::exchange(Normals, {});
	EXPECT_FALSE(RenderData->IsReadyForRendering());
	Normals = SavedNormals;
	EXPECT_FALSE(RenderData->IsReadyForRendering());

	RunMeshCommand([&](auto& Cmd) { LOD.VertexBuffers.InitResources(Cmd); });
	EXPECT_TRUE(LOD.VertexBuffers.IsReady());
	EXPECT_FALSE(LOD.IndexBuffer.IsReady());
	EXPECT_FALSE(RenderData->IsReadyForRendering());

	RunMeshCommand([&](auto& Cmd) { LOD.IndexBuffer.InitResource(Cmd); });
	EXPECT_TRUE(LOD.IndexBuffer.IsReady());
	EXPECT_FALSE(RenderData->IsReadyForRendering());
	RenderData->LODVertexFactories.resize(1);
	EXPECT_TRUE(RenderData->LODVertexFactories[0].VertexFactory.SetData(
		LOD.VertexBuffers));
	EXPECT_FALSE(RenderData->IsReadyForRendering());
	EXPECT_EQ(
		LOD.VertexBuffers.PositionVertexBuffer.GetFriendlyName(),
		"FPositionVertexBuffer");
	EXPECT_EQ(
		LOD.VertexBuffers.StaticMeshVertexBuffer
			.TangentsVertexBuffer.GetStride(),
		16u);
	EXPECT_EQ(
		LOD.VertexBuffers.StaticMeshVertexBuffer
			.TexCoordVertexBuffer.GetStride(),
		32u);
	EXPECT_EQ(
		LOD.VertexBuffers.ColorVertexBuffer.GetStride(),
		4u);
	EXPECT_EQ(LOD.IndexBuffer.GetStride(), 4u);

	RunMeshCommand([&](auto&) { RenderData->ReleaseResources(); });
	EXPECT_FALSE(RenderData->IsReadyForRendering());
}

TEST_F(FStaticMeshSceneVulkanTests, PositionBufferDiscardsCPUStorageOnlyAfterSuccessfulUpload)
{
	FPositionVertexBuffer Buffer;
	std::vector<FVector3f> Positions{{1, 2, 3}, {4, 5, 6}};
	const auto Expected = Positions;
	Buffer.Init(std::move(Positions), false);
	EXPECT_FALSE(Buffer.IsReady());
	EXPECT_TRUE(std::ranges::equal(std::as_bytes(Buffer.GetPositions()), std::as_bytes(std::span(Expected))));
	EXPECT_GT(Buffer.GetPositionCapacity(), 0u);
	RunMeshCommand([&](auto& Cmd) { Buffer.InitRHI(Cmd); });
	const FBufferRHIRef Uploaded = Buffer.GetRHI();
	ASSERT_TRUE(Uploaded);
	EXPECT_EQ(Uploaded->GetSize(), Expected.size() * sizeof(FVector3f));
	EXPECT_TRUE(Buffer.IsReady());
	EXPECT_EQ(Buffer.GetNumVertices(), 2u);
	EXPECT_EQ(Buffer.GetStride(), sizeof(FVector3f));
	EXPECT_TRUE(Buffer.GetPositions().empty());
	EXPECT_EQ(Buffer.GetPositionCapacity(), 0u);
	EXPECT_EQ(std::as_const(Buffer).GetVertexData(), nullptr);
	RunMeshCommand([&](auto& Cmd) { Buffer.InitRHI(Cmd); });
	EXPECT_EQ(Buffer.GetRHI(), Uploaded.GetReference());
	RunMeshCommand([&](auto&) { Buffer.ReleaseRHI(); });
	Buffer.Init(std::vector<FVector3f>{{7, 8, 9}}, true);
	EXPECT_EQ(Buffer.GetNumVertices(), 1u);
	RunMeshCommand([&](auto& Cmd) { Buffer.InitRHI(Cmd); });
	EXPECT_EQ(Buffer.GetPositions().size(), 1u);
	EXPECT_EQ(std::as_const(Buffer).VertexPosition(0).x, 7);
	RunMeshCommand([&](auto&) { Buffer.ReleaseRHI(); });
}

TEST_F(FStaticMeshSceneVulkanTests, PositionBufferReleasesSharedOwnerAndPreservesCPUAccessData)
{
	const auto Shared = FSharedByteBuffer::TakeNative(std::vector<FVector3f>{{1, 2, 3}});
	FPositionVertexBuffer Discarded;
	ASSERT_TRUE(Discarded.SetSharedPositions(Shared, false));
	EXPECT_EQ(Discarded.GetNumVertices(), 1u);
	EXPECT_FALSE(Discarded.SetSharedPositions(FSharedByteBuffer::Copy(Shared.GetBytes()), true));
	EXPECT_FALSE(Discarded.GetAllowCPUAccess());
	EXPECT_EQ(Discarded.GetNumVertices(), 1u);
	RunMeshCommand([&](auto& Cmd) { Discarded.InitRHI(Cmd); });
	EXPECT_TRUE(Discarded.GetPositions().empty());
	EXPECT_EQ(Discarded.GetPositionCapacity(), 0u);
	EXPECT_EQ(Discarded.GetNumVertices(), 1u);
	EXPECT_EQ((*Shared.GetNativeView<FVector3f>())[0].x, 1);
	FPositionVertexBuffer Retained;
	ASSERT_TRUE(Retained.SetSharedPositions(Shared));
	RunMeshCommand([&](auto& Cmd) { Retained.InitRHI(Cmd); });
	EXPECT_EQ(Retained.GetPositions().data(), Shared.GetNativeView<FVector3f>()->data());
	EXPECT_TRUE(Retained.GetAllowCPUAccess());
	RunMeshCommand([&](auto&) { Retained.ReleaseRHI(); });
	RunMeshCommand([&](auto& Cmd) { Retained.InitRHI(Cmd); });
	EXPECT_TRUE(Retained.IsReady());
	EXPECT_EQ(Retained.GetNumVertices(), 1u);
	RunMeshCommand([&](auto&) {
		Retained.ReleaseRHI();
		Discarded.ReleaseRHI();
	});
}

TEST_F(FStaticMeshSceneVulkanTests, RenderDataInitializationRemainsValidAfterPositionDiscard)
{
	std::unique_ptr<FStaticMeshRenderData> Data;
	ASSERT_TRUE(MakeStaticMeshRenderData(MakeSingleSectionFixture(), Data));
	auto& Position = Data->LODResources[0].VertexBuffers.PositionVertexBuffer;
	Position.Init(std::vector<FVector3f>(Position.GetPositions().begin(), Position.GetPositions().end()), false);
	bool FirstInit = false, RepeatedInit = false, Ready = false;
	RunMeshCommand([&](auto& Cmd) {
		FirstInit = Data->InitResources(Cmd);
		RepeatedInit = Data->InitResources(Cmd);
		Ready = Data->IsReadyForRendering();
		Data->ReleaseResources();
	});
	EXPECT_TRUE(FirstInit);
	EXPECT_TRUE(RepeatedInit);
	EXPECT_TRUE(Ready);
	EXPECT_EQ(Position.GetNumVertices(), 3u);
	EXPECT_TRUE(Position.GetPositions().empty());
}
