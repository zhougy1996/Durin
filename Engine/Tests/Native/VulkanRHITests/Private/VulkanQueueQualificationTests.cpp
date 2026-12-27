#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRHIEnvironment.h"
#include "Backend/RHIValidation.h"
#include "NativeTaskEnvironment.h"
#include "NativeRHIExecutionTestSupport.h"
#include "../../RDGTestParameters.h"
#include "CoreMinimal.h"
#include "RHITransition.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "NativeTestSupport.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/ShaderCompilingManager.h"
#include "Shader/Shader.h"
#include "RDG/RDG.h"
#include "RDG/RDGTextureTransfer.h"
#include "RDG/RDGParameterStruct.h"
#include "VulkanAliasImageAllocator.h"
#include "VulkanDevice.h"
#include "VulkanContext.h"
#include "VulkanQueue.h"
#include "VulkanSubmission.h"
#include "VulkanBuffer.h"
#include "VulkanTexture.h"
#include "VulkanTransition.h"
#include "VulkanValidationTestConfig.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin::VulkanRHI
{
	namespace
	{
		class FVulkanQueueQualificationTests : public ::testing::TestWithParam<const char*>
		{
		protected:
			auto SetUp() -> void override
			{
				ASSERT_TRUE(ValidationConfig.Set("on"));
				Device.emplace(ResolveRHIExecutionMode(GetParam()), [] { RHIInit(ERHIInitializationMode::Headless); });
				ASSERT_EQ(GetActiveRHIBackend(), ERHIBackend::Vulkan);
			}

		private:
			Testing::FScopedEnvironmentVariable Backend{"DURIN_RHI_BACKEND", "vulkan"};
			Testing::FScopedEnvironmentVariable Split{"DURIN_VULKAN_SPLIT_BARRIERS", "1"};
			FScopedVulkanValidationTestConfig ValidationConfig;
			std::optional<Testing::FScopedRHIEnvironment> Device;
		};
	}

	static auto MakeQueueCandidate() -> FVulkanPhysicalDeviceCandidateInput
	{
		FVulkanPhysicalDeviceCandidateInput Input;
		Input.ApiVersion = VK_API_VERSION_1_3;
		Input.bFillModeNonSolid = Input.bIndependentBlend = true;
		Input.MaxImageDimension2D = Input.MaxImageDimensionCube = 4096;
		Input.MaxImageArrayLayers = 256;
		Input.MaxComputeWorkGroupCount = {65535, 65535, 65535};
		Input.bRequirePresentation = false;
		Input.AvailableExtensions = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
		Input.QueueFamilies = {{vk::QueueFlagBits::eGraphics | vk::QueueFlagBits::eCompute, 1, false}};
		return Input;
	}

	TEST(FVulkanQueueAdmissionTests, MoltenVKRequiresNativeRetirementWithoutDisablingTimelines)
	{
		auto Input = MakeQueueCandidate();
		Input.bTimelineSemaphoreFeature = true;
		EXPECT_FALSE(EvaluateVulkanPhysicalDeviceCandidate(Input).bFenceEndOfPipe);
		Input.DriverId = vk::DriverId::eMoltenvk;
		const auto Result = EvaluateVulkanPhysicalDeviceCandidate(Input);
		ASSERT_TRUE(Result.IsSuitable());
		EXPECT_TRUE(Result.bEnableTimelineSemaphores);
		EXPECT_TRUE(Result.bFenceEndOfPipe);
		Input.bTimelineSemaphoreFeature = false;
		EXPECT_FALSE(EvaluateVulkanPhysicalDeviceCandidate(Input).bFenceEndOfPipe);
	}

	TEST(FVulkanQueueAdmissionTests, MissingDrawParametersKeepsDirectComputeButDisablesIndirectGraphics)
	{
		auto Input = MakeQueueCandidate();
		auto Result = EvaluateVulkanPhysicalDeviceCandidate(Input);
		ASSERT_TRUE(Result.IsSuitable());
		EXPECT_FALSE(Result.bEnableShaderDrawParameters);
		Input.bShaderDrawParameters = true;
		EXPECT_TRUE(EvaluateVulkanPhysicalDeviceCandidate(Input).bEnableShaderDrawParameters);
		Input.bRequirePortabilitySubset = true;
		EXPECT_FALSE(EvaluateVulkanPhysicalDeviceCandidate(Input).IsSuitable());
	}

	static void CheckReadbackPublication()
	{
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Texture = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("ReadbackPublication", 64, 64, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Texture);
			FByteBuffer Expected(64 * 64 * 4);
			for (uint32 Index = 0; Index < 64; ++Index)
			{
				SCOPED_TRACE(Index);
				std::ranges::fill(Expected, std::byte(Index + 1));
				Commands.UpdateTexture2D(Texture, 0, 0, {0, 0, 0, 0, 64, 64}, 256, Expected);
				FByteBuffer Actual;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Texture, 0, 0, Actual));
				ASSERT_EQ(Actual, Expected);
			}
		});
	}

	TEST_P(FVulkanQueueQualificationTests, DiscardReleasesOwnersBeforeCancelingAllPayloadSignals)
	{
		Testing::RunOnRHIRenderingThreadForTests([] {
			GCommandListExecutor.ExecuteSynchronousOperation(false, [] {
				auto& Context = FVulkanCommandListContext::FromContext(*GDynamicRHI->RHIGetDefaultContext());
				auto& Queue = *Context.GetQueue();
				const auto Primary = Queue.CreateSyncPoint();
				const auto Logical = FRHIGPUSyncPoint::Create();
				{
					FVulkanPayload Payload(Queue, Primary);
					ASSERT_TRUE(Payload.AddSyncPoint(Logical));
					struct FOwner
					{
						FRHIGPUSyncPointRef Primary, Logical;
						~FOwner()
						{
							EXPECT_EQ(Primary.GetState(), ERHIGPUSubmissionState::Pending);
							EXPECT_EQ(Logical.GetState(), ERHIGPUSubmissionState::Pending);
						}
					};
					Payload.RetainAllocation(std::make_shared<FOwner>(Primary, Logical));
				}
				EXPECT_EQ(Primary.GetState(), ERHIGPUSubmissionState::Canceled);
				EXPECT_EQ(Logical.GetState(), ERHIGPUSubmissionState::Canceled);
			});
		});
	}

	TEST_P(FVulkanQueueQualificationTests, PackedVolumeUploadPreservesPitchedSlices)
	{
		Testing::RunOnRHIRenderingThreadForTests([] {
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Volume = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create3D("PackedVolume")
				.SetExtent(4, 4).SetDepth(4).SetFormat(EPixelFormat::R8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy));
			auto Slice = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("Slice", 2, 2, EPixelFormat::R8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Volume && Slice);
			FByteBuffer Source(64);
			for (size_t i = 0; i < Source.size(); ++i) Source[i] = std::byte(i);
			Commands.UpdateTexture3D(Volume, 0, {1, 1, 1, 1, 1, 1, 2, 2, 2}, 4, 16, Source);
			std::ranges::fill(Source, std::byte{0});
			Commands.Transition(FRHITransitionInfo::Whole(Volume, ERHIAccess::TransferWrite, ERHIAccess::TransferRead));
			for (int32 Z : {1, 2})
			{
				Commands.Transition(FRHITransitionInfo::Whole(Slice, ERHIAccess::Discard, ERHIAccess::TransferWrite));
				Commands.CopyTexture(Volume, Slice, std::array{FRHITextureCopyRegion{
					.SourceOffset = {1, 1, Z}, .Extent = {2, 2, 1}}});
				FByteBuffer Actual;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Slice, 0, 0, Actual));
				const int32 Base = 16 * Z + 5;
				const FByteBuffer Expected{std::byte(Base), std::byte(Base + 1), std::byte(Base + 4), std::byte(Base + 5)};
				EXPECT_EQ(Actual, Expected);
			}
		});
	}

	TEST_P(FVulkanQueueQualificationTests, SynchronousReadbackWaitsForPublishedCompletion)
	{
		CheckReadbackPublication();
	}

	TEST(FVulkanQueueCompletionTests, FenceOnlyReadbackWaitsForPublishedCompletion)
	{
		Testing::FScopedEnvironmentVariable Timeline("DURIN_VULKAN_TIMELINE_SEMAPHORES", "off");
		Testing::FScopedRHIEnvironment Device(ERHIBackend::Vulkan, ERHIExecutionMode::Inline);
		CheckReadbackPublication();
	}

	TEST_P(FVulkanQueueQualificationTests, SplitAfterPartialPatchOnRenamedBuffer)
	{
		Testing::RunOnRHIRenderingThreadForTests([&] {
			ASSERT_TRUE(GDynamicRHI->RHIGetQueueCapabilities().bSplitBarriers);
			auto& Commands = FRHICommandListImmediate::Get();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			auto Desc = FRHIBufferCreateDesc::CreateVertex("SplitDiscardPrefix", 256);
			Desc.Usage |= EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard;
			auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			ASSERT_TRUE(Buffer);
			std::memset(Commands.LockBuffer(Buffer, 0, 16, EResourceLockMode::WriteOnlyDiscard), 7, 16);
			Commands.UnlockBuffer(Buffer);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const auto* Logical = FVulkanBuffer::Cast(Buffer.GetReference());
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				EXPECT_EQ(Logical->GetMappedSize(), 256u);
			});
			FRHITransitionDesc Split{ERHIPipeline::Graphics, ERHIPipeline::Graphics};
			Split.Infos.push_back({Buffer, ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead});
			auto Transition = GDynamicRHI->RHICreateTransition(Split);
			ASSERT_TRUE(Transition);
#if ENABLE_RHI_VALIDATION
			if (RHIValidation::IsEnabled())
			{
				EXPECT_DEATH({
					Commands.BeginTransition(Transition);
					std::memset(Commands.LockBuffer(Buffer, 0, 16, EResourceLockMode::WriteOnlyDiscard), 8, 16);
					Commands.UnlockBuffer(Buffer);
					Commands.EndTransition(Transition);
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				}, "Buffer use overlaps an open split");
			}
#endif
			const std::array Patch{std::byte{9}};
			Commands.WriteBuffer(Buffer, 32, Patch);
			FRHICommandList Producer, Consumer;
			Consumer.SwitchPipeline(ERHIPipeline::Graphics);
			Consumer.EndTransition(Transition);
			Consumer.FinishRecording();
			Producer.SwitchPipeline(ERHIPipeline::Graphics);
			Producer.BeginTransition(Transition);
			Producer.FinishRecording();
			Commands.QueueCommandList(std::move(Producer));
			Commands.QueueCommandList(std::move(Consumer));
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				EXPECT_NE(Logical->GetBackingBuffer(), Logical);
				ERHIAccess Tracked = ERHIAccess::None;
#if ENABLE_RHI_VALIDATION
				if (RHIValidation::IsEnabled()) EXPECT_TRUE(Logical->GetValidationState().Validate(ERHIAccess::VertexBufferRead, Tracked));
#endif
			});
			EXPECT_FALSE(std::static_pointer_cast<FVulkanTransition>(Transition)->GetEvent());
		});
	}

	TEST_P(FVulkanQueueQualificationTests, NativeSplitMatchesFullComputeBufferAndImage)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		const auto Code = FShaderCompilingManager::Get().CompileMountedSync("/Engine/Qualification/QueueProducer", Options);
		ASSERT_TRUE(Code) << FormatShaderCompilerErrors(Code.Errors);
		Testing::RunOnRHIRenderingThreadForTests([&] {
			ASSERT_TRUE(GDynamicRHI->RHIGetQueueCapabilities().bSplitBarriers)
				<< "Native event qualification requires a supporting ICD; fallback is a different gate.";

			auto Shader = GDynamicRHI->RHICreateShader(Code.CompiledShaders[0]);
			ASSERT_TRUE(Shader);
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader;
			auto Pipeline = GDynamicRHI->RHICreateComputePipelineState("QueueQualification", Initializer);
			ASSERT_TRUE(Pipeline);
			auto& Commands = FRHICommandListImmediate::Get();
			std::array<FByteBuffer, 2> Reference;
			for (uint32 Shape = 0; Shape < 3; ++Shape)
			for (bool Split : {false, true})
			{
				SCOPED_TRACE(::testing::Message() << "shape=" << Shape << " split=" << Split << " mode=" << GetParam());
				auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create("EventBuffer", 512, 4,
					EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy));
				ASSERT_TRUE(Buffer);
				auto View = Commands.CreateUnorderedAccessView(Buffer,
					FRHIViewDesc::CreateBufferUAV().SetOffsetInBytes(256).SetNumElements(64));
				ASSERT_TRUE(View);
				auto Image = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("EventImage", 8, 8, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::Storage | ETextureCreateFlags::SourceCopy | ETextureCreateFlags::CPUReadback));
				auto Readback = GDynamicRHI->RHICreateTexture(Commands,
					FRHITextureCreateDesc::Create2D("EventBufferReadback", 8, 8, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
				ASSERT_TRUE(Image); ASSERT_TRUE(Readback);
				const FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 1, 0, 1};
				Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.TransitionInternal({Buffer, ERHIAccess::None, ERHIAccess::ComputeShaderReadWrite});
				Commands.Transition(std::array{FRHITransitionInfo{Image, Whole, ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite},
					FRHITransitionInfo{Readback, Whole, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.SetComputePipelineState(*Pipeline);
                const auto& Bindings = Code.CompiledShaders[0]->Reflection.ResourceBindings;
                const auto Bind = [&](std::string_view Name, FRHIResource* Resource) {
                    const auto Found = std::ranges::find(Bindings, Name, &FShaderResourceBinding::Name);
                    requiref(Found != Bindings.end(), "Queue fixture binding is missing");
                    return FRHIShaderParameterResource{.Resource = Resource, .SetIndex = Found->SetIndex,
                        .BindingIndex = Found->BindingIndex, .Type = Found->Type};
                };
                const auto ImageView = Commands.CreateUnorderedAccessView(Image, FRHIViewDesc::CreateTextureUAV());
                const std::array Parameters{Bind("Values", View.GetReference()), Bind("Image", ImageView.GetReference())};
				Commands.SetShaderParameters(Shader, Parameters);
				Commands.Dispatch(1, 1, 1);
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				FRHITransitionDesc Desc{ERHIPipeline::Graphics, ERHIPipeline::Graphics};
				const FRHITransitionInfo BufferBarrier{Buffer, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::TransferRead};
				const FRHITransitionInfo ImageBarrier{Image, Whole, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::TransferRead};
				if (Shape != 1) Desc.Infos.push_back(BufferBarrier);
				if (Shape != 0) Desc.Infos.push_back(ImageBarrier);
				if (Shape == 1) Commands.TransitionInternal(BufferBarrier);
				if (Shape == 0) Commands.Transition(ImageBarrier);
				std::shared_ptr<FRHITransition> Transition;
				if (Split)
				{
					Transition = GDynamicRHI->RHICreateTransition(Desc);
					ASSERT_TRUE(Transition);
					Commands.BeginTransition(Transition);
					Commands.EndTransition(Transition);
				}
				else
				{
					Commands.TransitionInternal(Desc.Infos);
				}
				if (Shape != 0) Commands.SetTrackedAccess(std::array{
					FRHITrackedAccessInfo{Image.GetReference(), ERHIAccess::TransferRead, ERHIPipeline::Graphics}});
				Commands.CopyBufferToTexture(Buffer, Readback, std::array{FRHIBufferTextureCopyRegion{
					.BufferOffset = 256, .TextureExtent = {8, 8, 1}}});
				std::weak_ptr<FRHITransition> Weak = Transition;
				Transition.reset();
				if (Split)
				{
					// After submission the interrupt thread may already have retired the event.
					Commands.EnqueueLambda([Weak] {
						auto Native = std::static_pointer_cast<FVulkanTransition>(Weak.lock());
						ASSERT_TRUE(Native);
						ASSERT_TRUE(Native->GetEvent()) << "This gate must actually create a Vulkan event.";
					}, 0);
				}
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				std::array<FByteBuffer, 2> Actual;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Readback, 0, 0, Actual[0]));
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Image, 0, 0, Actual[1]));
				ASSERT_EQ(Actual[0].size(), 256u); ASSERT_EQ(Actual[1].size(), 256u);
				for (uint32 Index = 0; Index < 256; ++Index)
				{
					EXPECT_EQ(Actual[0][Index], std::byte(Index / 4 + 1));
					EXPECT_EQ(Actual[1][Index], std::byte(Index % 4 == 1 || Index % 4 == 3 ? 255 : 0));
				}
				if (Split) EXPECT_EQ(Actual, Reference); else Reference = Actual;
			}
			std::cout << "NATIVE_SPLIT_EQUIVALENCE mode=" << GetParam() << " pairs=3 buffers=3 images=3\n";
		});
	}

	TEST_P(FVulkanQueueQualificationTests, RDGSplitPlanExecutesAcrossNativeSubmissionBatches)
	{
		Testing::RunOnRHIRenderingThreadForTests([&] {
			ASSERT_TRUE(GDynamicRHI->RHIGetQueueCapabilities().bSplitBarriers);
			auto& Commands = FRHICommandListImmediate::Get();
			auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create("GraphEventBuffer", 512, 4,
				EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::SourceCopy));
			auto Output = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("GraphEventOutput", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Buffer); ASSERT_TRUE(Output);
			Commands.Transition({Buffer, ERHIAccess::None, ERHIAccess::TransferRead});
			const FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 1, 0, 1};
			Commands.Transition({Output, Whole, ERHIAccess::Discard, ERHIAccess::TransferWrite});
			FRDGBuilder Graph;
			const auto B = Graph.RegisterExternalBuffer(Buffer, "Buffer", ERHIAccess::TransferRead, ERHIAccess::TransferRead);
			const auto T = Graph.RegisterExternalTexture(Output, "Output", ERHIAccess::TransferWrite, ERHIAccess::TransferRead);
			const FByteBuffer Expected(256, std::byte{123});
			const auto Producer = RDGTest::AddPass(Graph, "Producer", ERDGPassType::Copy,
				RDGTest::FBuffer{{B, 256, 256, ERDGUse::Write, ERHIAccess::TransferWrite}},
				[&](FRHICommandListImmediate& C) { C.WriteBuffer(Buffer, 256, Expected); });
			Graph.MarkPassRoot(Producer, "native split producer");
			for (uint32 I = 0; I < 7; ++I)
			{
				const auto Independent = RDGTest::AddPass(Graph, std::format("Independent{}", I), ERDGPassType::Graphics, RDGTest::FEmpty{});
				Graph.MarkPassRoot(Independent, "bounded native batch boundary");
			}
			const auto Consumer = RDGTest::AddPass(Graph, "Consumer", ERDGPassType::Copy,
				RDGTest::FBufferTexture{
					{B, 256, 256, ERDGUse::Read, ERHIAccess::TransferRead},
					{T, Whole, ERDGUse::Write, ERHIAccess::TransferWrite}},
				[&](FRHICommandListImmediate& C) { C.CopyBufferToTexture(Buffer, Output,
					std::array{FRHIBufferTextureCopyRegion{.BufferOffset = 256, .TextureExtent = {8, 8, 1}}}); });
			Graph.MarkPassRoot(Consumer, "native readback");
			Graph.Execute(Commands);

			const auto& Plan = Graph.GetExecutionPlan();
			ASSERT_GE(Plan.Batches.size(), 2u);
			const auto& Begins = Plan.Batches.front().Schedule.EpilogueBegins;
			ASSERT_EQ(Begins.size(), 1u);
			EXPECT_EQ(Begins, Plan.Batches[1].Schedule.PrologueEnds);
			const auto& Split = Plan.ResourceTransitions.at(Begins.front());
			EXPECT_TRUE(Split.bAllowLocalSplit);
			ASSERT_EQ(Split.HandoffIndices.size(), 1u);
			const auto& Handoff = Plan.Handoffs.at(Split.HandoffIndices.front());
			EXPECT_FALSE(Handoff.bTexture);
			EXPECT_EQ(Handoff.Consumer, Plan.Batches[1].Id);
			ASSERT_EQ(Handoff.GetProducers().size(), 1u);
			EXPECT_EQ(Handoff.GetProducers().front(), Plan.Batches.front().Id);
			FByteBuffer Actual;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Actual));
			EXPECT_EQ(Actual, Expected);
			std::cout << "RDG_NATIVE_SPLIT mode=" << GetParam() << " split_batches=2 bytes=" << Actual.size() << '\n';
		});
	}

	TEST_P(FVulkanQueueQualificationTests, NativeAliasingPreservesBuffersAndImagesAcrossGraphs)
	{
		Testing::RunOnRHIRenderingThreadForTests([&] {
			ASSERT_TRUE(GDynamicRHI->RHISupportsTransientAliasing());
			auto& Commands = FRHICommandListImmediate::Get();
			auto Desc = FRHIBufferCreateDesc::Create("AliasBuffer", 256, 4,
				EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::SourceCopy);
			Desc.Aliasing = ERHITransientAliasing::Enabled;
			auto Root = GDynamicRHI->RHICreateBuffer(Commands, Desc);
			auto Alias = Root ? GDynamicRHI->RHICreateAliasedBuffer(Desc, Root) : FBufferRHIRef{};
			ASSERT_TRUE(Root); ASSERT_TRUE(Alias);
			EXPECT_NE(FVulkanBuffer::Cast(Root)->GetHandle(), FVulkanBuffer::Cast(Alias)->GetHandle());
			EXPECT_TRUE(FVulkanBuffer::Cast(Root)->SharesBackingAllocationWith(*FVulkanBuffer::Cast(Alias)));
			auto Readback = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("AliasBufferReadback", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Readback);
			for (uint32 Reuse = 0; Reuse < 4; ++Reuse)
			{
				const FByteBuffer Initial(256, std::byte{17}), Expected(256, std::byte(91 + Reuse));
				Commands.AliasingBarrier({nullptr, Root});
				Commands.WriteBuffer(Root, 0, Initial);
				Commands.AliasingBarrier({Root, Alias});
				Commands.WriteBuffer(Alias, 0, Expected);
				Commands.Transition({Alias, ERHIAccess::TransferWrite, ERHIAccess::TransferRead});
				Commands.Transition({Readback, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIAccess::Discard, ERHIAccess::TransferWrite});
				Commands.CopyBufferToTexture(Alias, Readback, std::array{FRHIBufferTextureCopyRegion{.TextureExtent = {8, 8, 1}}});
				Commands.AliasingBarrier({Alias, nullptr});
				FByteBuffer Actual;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Readback, 0, 0, Actual));
				EXPECT_EQ(Actual, Expected);
			}
			FVulkanAliasImageAllocator Allocator;
			for (uint32 Reuse = 0; Reuse < 4; ++Reuse)
			{
				FRDGBuilder Graph;
				Graph.Configure({.bEnableTransientAliasing = true});
				auto Snapshot = std::make_shared<FByteBuffer>();
				for (uint32 Index = 0; Index < 3; ++Index)
				{
					const auto Color = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D("AliasImage", 8, 8, EPixelFormat::RGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::SourceCopy)}, std::format("Color{}", Index));
					auto P = Graph.AllocParameters<FRenderTargetBindingSlots>();
					P->Output[0] = {Color, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
					FRDGRasterPassOptions Options;
					Options.ColorClearValues[0] = FClearValueBinding(Reuse % 2 ? 0.0f : 1.0f, Reuse % 2 ? 1.0f : 0.0f, Index / 2.0f, 1.0f);
					if (Reuse < 2)
						Graph.AddRasterPass(std::format("Clear{}", Index), P,
							[](FRHICommandListImmediate&, const FRenderTargetBindingSlots&) {}, Options);
					else
					{
						// A physical alias handoff must separate otherwise compatible pass sets.
						Options.Workload = 1;
						Graph.AddRasterPass(std::format("Clear{}", Index), P, [](FRHICommandList&) {}, Options);
					}
					if (Index == 2)
						AddReadbackTexturePass(Graph, "SnapshotLastAlias", Color, {}, {8, 8, 1},
							[Snapshot](FByteBuffer Data) { *Snapshot = std::move(Data); });
				}
				Graph.Execute(Commands, &Allocator);

				EXPECT_EQ(Graph.GetExecutionPlan().AliasingHandoffs.size(), 2u);
				for (const auto& [Id, Texture] : Allocator.Textures)
					EXPECT_TRUE(static_cast<FVulkanTexture*>(Texture.GetReference())->SharesBackingAllocationWith(*static_cast<FVulkanTexture*>(Allocator.Root.GetReference())));
				Commands.BlockUntilGPUIdle();
				Commands.PollReadbacks();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				const auto& Pixels = *Snapshot;
				ASSERT_EQ(Pixels.size(), 256u);
				for (size_t I = 0; I < Pixels.size(); I += 4)
				{
					EXPECT_EQ(Pixels[I], Reuse % 2 ? std::byte{0} : std::byte{255});
					EXPECT_EQ(Pixels[I + 1], Reuse % 2 ? std::byte{255} : std::byte{0});
					EXPECT_EQ(Pixels[I + 2], std::byte{255}); EXPECT_EQ(Pixels[I + 3], std::byte{255});
				}
			}
			std::cout << "NATIVE_ALIASING mode=" << GetParam() << " buffer_reuses=4 graph_reuses=4 image_handoffs=8\n";
		});
	}
	INSTANTIATE_TEST_SUITE_P(ReplayModes, FVulkanQueueQualificationTests,
		::testing::Values("inline", "threaded"), [](const auto& Info) { return std::string(Info.param); });
}
