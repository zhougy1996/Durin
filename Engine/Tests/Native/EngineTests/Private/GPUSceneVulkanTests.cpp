#include "NativeTaskScheduler.h"
#include "NativeRHITestTiming.h"
#include "GPUScene.h"
#include "RDG/RDGBufferTransfer.h"
#include "RDG/RDGParameterStruct.h"
#include "SceneInfo.h"
#include "SceneTestAccess.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "Rendering/InstancedStaticMeshSceneProxy.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Resources/RendererResourceCoordinator.h"
#include "VulkanEngineTestSupport.h"
#include "Modules/ModuleManager.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Misc/MountPaths.h"
#include <gtest/gtest.h>

namespace Durin
{
	namespace
	{
		struct FGPUSceneReadbackParameters
		{
			FRDGBufferAccess Source;
			FRDGTextureAccess Destination;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				using P = FGPUSceneReadbackParameters;
				static const std::array Members{
					MakeRDGBufferAccessMetadata<P, decltype(Source)>("Source", offsetof(P, Source)),
					MakeRDGTextureAccessMetadata<P, decltype(Destination)>("Destination", offsetof(P, Destination))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FGPUSceneReadbackParameters", Members);
				return &Metadata;
			}
		};
		BEGIN_RDG_PARAMETERS(FBufferReadbackParameters)
			RDG_PARAMETER_FIELD(Source, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FBufferReadbackParameters)

		void CheckPartialBufferCopy(FRHICommandListImmediate& Commands)
		{
			FRendererResourceCoordinator Coordinator;
			FRendererRDGAllocator Allocator(Coordinator);
			FRDGBuilder Graph;
			Graph.BeginCapture();
			Graph.Configure({.bEnablePassCulling = true});
			std::array<uint8, 32> Input{}, Expected;
			for (uint8 I = 0; I < Input.size(); ++I) Input[I] = I;
			Expected.fill(0xee);
			const auto Desc = FRHIBufferDesc(32, 4, EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DestinationCopy);
			const auto Source = Graph.CreateBuffer({.Buffer = Desc}, "Partial.Source");
			const auto Destination = Graph.CreateBuffer({.Buffer = Desc}, "Partial.Destination");
			Graph.QueueBufferUpload(Source, 0, std::as_bytes(std::span(Input)));
			Graph.QueueBufferUpload(Destination, 0, std::as_bytes(std::span(Expected)));
			AddCopyBufferPass(Graph, "Partial.Copy", {Source, 4, 12}, {Destination, 12, 12});
			FRHIGPUBufferReadback Completed, Canceled, Whole;
			const auto Read = [&](const char* Name, FRHIGPUBufferReadback& Request, uint32 Offset, uint32 Size) {
				auto Params = Graph.AllocParameters<FBufferReadbackParameters>();
				Params->Source = RDGCopySource({Destination, Offset, Size});
				const auto Pass = Graph.AddPass(Name, ERDGPassType::Copy, Params,
					[&Request](FRHICommandListImmediate& List, const FBufferReadbackParameters& P) {
						EnqueueRDGBufferReadback(List, P.Source, Request);
					});
				Graph.MarkPassRoot(Pass, "Observe copied bytes");
			};
			Read("Partial.Completed", Completed, 16, 8);
			Read("Partial.Canceled", Canceled, 16, 8);
			Read("Partial.Whole", Whole, 0, 32);
			Graph.Execute(Commands, &Allocator);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			Canceled.Cancel();
			ASSERT_TRUE(Whole.Wait(Commands));
			ASSERT_TRUE(Completed.Wait(Commands));
			Commands.PollReadbacks();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_FALSE(Canceled.IsInFlight());
			EXPECT_EQ(Canceled.GetState(), ERHIGPUReadbackState::Canceled);
			EXPECT_EQ(Canceled.Lock(8), nullptr);
			EXPECT_EQ(Canceled.GetDataSize(), 0u);
			std::copy_n(Input.begin() + 4, 12, Expected.begin() + 12);
			const auto Check = [](FRHIGPUBufferReadback& Request, std::span<const uint8> Bytes) {
				ASSERT_EQ(Request.GetDataSize(), Bytes.size());
				const auto* Data = static_cast<const uint8*>(Request.Lock(static_cast<uint32>(Bytes.size())));
				ASSERT_TRUE(Data);
				EXPECT_TRUE(std::ranges::equal(std::span(Data, Bytes.size()), Bytes));
				Request.Unlock();
			};
			Check(Completed, std::span(Expected).subspan(16, 8));
			Check(Whole, Expected);

			const auto Capture = Graph.Capture();
			const auto CheckRange = [&](const char* Name, ERHIAccess Access, uint64 Offset, uint64 Size) {
				SCOPED_TRACE(Name);
				const auto Pass = std::ranges::find(Capture.Passes, Name, &FRDGPassCapture::Name);
				ASSERT_NE(Pass, Capture.Passes.end());
				EXPECT_TRUE(std::ranges::any_of(Capture.Parameters, [&](const FRDGParameterCapture& Use) {
					return Use.PassDeclarationIndex == Pass->DeclarationIndex && Use.Access == Access
						&& Use.BufferOffset == Offset && Use.BufferSize == Size;
				}));
			};
			CheckRange("Partial.Copy", ERHIAccess::TransferRead, 4, 12);
			CheckRange("Partial.Copy", ERHIAccess::TransferWrite, 12, 12);
			CheckRange("Partial.Completed", ERHIAccess::TransferRead, 16, 8);
			CheckRange("Partial.Canceled", ERHIAccess::TransferRead, 16, 8);
			CheckRange("Partial.Whole", ERHIAccess::TransferRead, 0, 32);
			Allocator.Release_RenderThread();
		}
	}

	TEST(FGPUSceneVulkanTests, UploadsPatchesGrowthAndRecoveryMatchMirrorBytes)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
		FModuleManager::Get().LoadModule("RenderCore");
		ASSERT_EQ(GDynamicRHI, nullptr);
		Durin::Testing::FScopedTestTaskScheduler Scheduler;
		Durin::Testing::InitializeTestRHI(Tests::GetVulkanEngineTestInitializationContext());
		ASSERT_NE(GDynamicRHI, nullptr);
		InitRenderingThread();
		{
			EnqueueRenderCommand("CheckPartialBufferCopy", CheckPartialBufferCopy);
			FlushRenderingCommands();
			FSceneTestOwner Scene;
			FStaticMeshRenderData RenderData;
			RenderData.LocalBounds = FBox(FVector3(-1.0), FVector3(1.0));
			auto Add = [&](uint64 Id) {
				std::unique_ptr<FStaticMeshSceneProxy> Proxy;
				if (Id == 1)
				{
					auto Initial = std::make_shared<const std::vector<FStaticMeshRenderInstance>>(
						std::vector{FStaticMeshRenderInstance{.Id = 10}});
					Proxy = std::make_unique<FInstancedStaticMeshSceneProxy>(
						&RenderData, std::vector<FMaterialRenderProxyRef>{}, std::move(Initial));
				}
				else
					Proxy = std::make_unique<FStaticMeshSceneProxy>(&RenderData, std::vector<FMaterialRenderProxyRef>{});
				FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId{Id}, std::move(Proxy),
					Math::TranslationMatrix(FVector3(1e12 + Id, 0.0, 0.0)), false);
			};
			std::array<FRHIGPUBufferReadback, 3> BufferReadbacks;
			auto Run = [&](bool ExpectUpload, bool Recover = false, bool Reject = false, bool CancelReadbacks = false,
				FGPUSceneDynamicAllocation* Recycle = nullptr) {
				EnqueueRenderCommand("GPUSceneNativeUpload", [&](FRHICommandListImmediate& Commands) {
					FRendererResourceCoordinator Coordinator;
					FRendererRDGAllocator Allocator(Coordinator);
					Scene->UpdateAllPrimitiveSceneInfos();
					if (Recover) Scene->GPUScene->ReleaseRHI();
					FRDGBuilder Graph;
					Graph.Configure({.bEnablePassCulling = true});
					auto Update = Scene->GPUScene->Update(Graph);
					if (Reject)
					{
						EXPECT_FALSE(Scene->GPUScene->CompleteUpdate(Graph, Update));
						return;
					}
					EXPECT_EQ(Update.UploadBytes != 0, ExpectUpload);
					if (Recover) EXPECT_EQ(Update.BufferRebuilds, 3u);
					const auto SceneParameters = Scene->GPUScene->GetShaderParameters(Graph);
					const std::array Buffers{SceneParameters.GPUScenePrimitiveSceneData,
						SceneParameters.GPUSceneInstanceSceneData, SceneParameters.GPUSceneInstancePayloadData};
					std::array<FTextureRHIRef, 3> Readback;
					for (uint32 Index = 0; Index < Buffers.size(); ++Index)
					{
						ASSERT_TRUE(Buffers[Index]);
						const auto& View = *Buffers[Index];
						const uint32 Width = View.Size / 4;
						const auto Texture = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
							"GPUSceneReadback", Width, 1, EPixelFormat::RGBA8_UNORM)
							.SetFlags(ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback)}, std::format("GPUScene.Readback{}", Index));
						auto Parameters = Graph.AllocParameters<FGPUSceneReadbackParameters>();
						Parameters->Source = RDGCopySource({View.Buffer, View.Offset, View.Size});
						Parameters->Destination = {Texture, {.Aspects = ERHITextureAspect::Color, .NumMips = 1, .NumArrayLayers = 1}, ERDGUse::Write, ERHIAccess::TransferWrite, true};
						Graph.AddPass(std::format("GPUScene.Copy{}", Index), ERDGPassType::Copy, Parameters,
							[Request = &BufferReadbacks[Index]](FRHICommandListImmediate& List, const FGPUSceneReadbackParameters& P) {
								const std::array Regions{FRHIBufferTextureCopyRegion{.BufferOffset = P.Source.Offset,
									.TextureAspect = P.Destination.Range.Aspects, .TextureMip = P.Destination.Range.FirstMip,
									.TextureFirstArrayLayer = P.Destination.Range.FirstArrayLayer, .TextureNumArrayLayers = P.Destination.Range.NumArrayLayers,
									.TextureExtent = {static_cast<uint32>(P.Source.Size / 4), 1, 1}}};
								List.CopyBufferToTexture(P.Source.Buffer->GetRHI(), P.Destination.Texture->GetRHI(), Regions);
								EnqueueRDGBufferReadback(List, P.Source, *Request);
							});
						Graph.QueueTextureExtraction(Texture, &Readback[Index], ERHIAccess::TransferRead);
					}
					Graph.Execute(Commands, &Allocator);

					ASSERT_TRUE(Scene->GPUScene->CompleteUpdate(Graph, Update));
                    if (CancelReadbacks) {
                        Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
                        for (auto& Readback : BufferReadbacks) Readback.Cancel();
                    }
					auto& GPU = *Scene->GPUScene;
					std::array Expected{
						std::as_bytes(Scene->GPUScene->GetPrimitiveSceneData()),
						std::as_bytes(Scene->GPUScene->GetInstanceSceneData()),
						std::as_bytes(Scene->GPUScene->GetInstancePayloadData())};
					// Queue a second graph over the same storage before waiting for the first readback.
					std::array<FByteBuffer, 3> Snapshot;
					if (Recycle)
					{
						for (size_t Index = 0; Index < Expected.size(); ++Index)
						{
							Snapshot[Index].assign(Expected[Index].begin(), Expected[Index].end());
							Expected[Index] = Snapshot[Index];
						}
						const auto Previous = *Recycle;
						const auto Storage = GPU.GetResourceBuffers();
						GPU.ReleaseDynamicPrimitiveRange(Previous);
						*Recycle = GPU.AllocateDynamicPrimitiveRange(Previous.Count);
						ASSERT_EQ(Recycle->PrimitiveOffset, Previous.PrimitiveOffset);
						ASSERT_EQ(Recycle->InstanceOffset, Previous.InstanceOffset);
						ASSERT_TRUE(GPU.WriteDynamicPrimitive(*Recycle, 0, Math::TranslationMatrix(FVector3(79.0, 0.0, 0.0)),
							RenderData.LocalBounds, {}, {}));
						FRDGBuilder Overwrite;
						auto Patch = GPU.Update(Overwrite);
						ASSERT_GT(Patch.UploadBytes, 0u);
						ASSERT_EQ(Patch.BufferRebuilds, 0u);
						Overwrite.Execute(Commands, &Allocator);
						ASSERT_TRUE(GPU.CompleteUpdate(Overwrite, Patch));
						EXPECT_EQ(GPU.GetResourceBuffers(), Storage);
					}
					std::array<FByteBuffer, 3> Pixels;
					for (uint32 Index = 0; Index < Readback.size(); ++Index)
					{
						ASSERT_TRUE(Commands.ReadTexture2D(Readback[Index], 0, 0, Pixels[Index]));
					}
					Commands.PollReadbacks();
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					for (uint32 Index = 0; Index < Readback.size(); ++Index)
					{
						const auto& Bytes = Pixels[Index];
						auto& Request = BufferReadbacks[Index];
						EXPECT_FALSE(Request.IsInFlight());
						if (CancelReadbacks) EXPECT_EQ(Request.GetState(), ERHIGPUReadbackState::Canceled);
						else
						{
							ASSERT_TRUE(Request.IsReady());
							const auto* Direct = static_cast<const std::byte*>(Request.Lock(static_cast<uint32>(Bytes.size())));
							ASSERT_TRUE(Direct);
							EXPECT_TRUE(std::equal(Bytes.begin(), Bytes.end(), Direct));
							Request.Unlock();
						}
						ASSERT_GE(Bytes.size(), Expected[Index].size());
						EXPECT_TRUE(std::ranges::equal(Expected[Index], std::span(Bytes).first(Expected[Index].size())));
						EXPECT_TRUE(std::ranges::all_of(std::span(Bytes).subspan(Expected[Index].size()), [](std::byte Byte) { return Byte == std::byte{0}; }));
					}
					Allocator.Release_RenderThread();
				});
				FlushRenderingCommands();
			};
			Add(1); Run(true, false, true); Run(true); Run(false); Run(false, false, false, true); Run(false);
			FPrimitiveCustomData Custom; Custom.Values[4] = 42.f;
			Scene->UpdatePrimitiveCustomData(FPrimitiveComponentId{1}, Custom);
			Run(true); Run(false);
			Add(2); Add(3); Run(true); Run(false);
			auto Instances = std::make_shared<std::vector<FStaticMeshRenderInstance>>();
			Instances->push_back({10, Math::TranslationMatrix(FVector3(7.0, 0.0, 0.0)), Custom});
			Instances->push_back({20, FMatrix(1.0), {}});
			Scene->UpdateInstancedStaticMeshInstances(FPrimitiveComponentId{1}, Instances);
			Run(true); Run(false); Run(true, true); Run(false);
            FGPUSceneDynamicAllocation Dynamic;
            EnqueueRenderCommand("GPUSceneNativeUpload", [&](FRHICommandListImmediate&) {
                Dynamic = Scene->GPUScene->AllocateDynamicPrimitiveRange(4);
                for (uint32 Index = 0; Index < Dynamic.Count; ++Index) {
                    FPrimitiveCustomData PrimitiveData, InstanceData; PrimitiveData.Values[2] = 11.f + Index; InstanceData.Values[7] = 9.f + Index;
                    EXPECT_TRUE(Scene->GPUScene->WriteDynamicPrimitive(Dynamic, Index,
                        Math::TranslationMatrix(FVector3(1e12 + 13.0 + Index, 0.0, 0.0)), RenderData.LocalBounds, PrimitiveData, InstanceData));
                }
            });
            FlushRenderingCommands(); Run(true, false, false, false, &Dynamic); Run(false);
            EnqueueRenderCommand("GPUSceneNativeUpload", [&](FRHICommandListImmediate&) { Scene->GPUScene->ReleaseDynamicPrimitiveRange(Dynamic); });
            FlushRenderingCommands(); Run(false);
            Add(4); Run(true); Run(false);
			Scene.Reset();
			FlushRenderingCommands();
		}
		ShutdownRenderingThread();
		Durin::Testing::ExitTestRHI();
	}
}
