#include "Backend/RHIValidation.h"
#include "NativeTaskScheduler.h"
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
#include "Experimental/RHITransition.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "VulkanDevice.h"
#include "VulkanBuffer.h"
#include "VulkanTexture.h"
#include "VulkanTransition.h"
#include "VulkanValidationTestConfig.h"
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	namespace
	{
		class FEnvironment final
		{
		public:
			FEnvironment(const char* Name, const char* Value) : Key(Name)
			{
				if (const char* Old = std::getenv(Name)) Previous = Old;
				Set(Value);
			}
			~FEnvironment() { Set(Previous ? Previous->c_str() : ""); }
		private:
			auto Set(const char* Value) -> void
			{
#ifdef _WIN32
				_putenv_s(Key.c_str(), Value);
#else
				if (*Value) setenv(Key.c_str(), Value, 1); else unsetenv(Key.c_str());
#endif
			}
			std::string Key;
			std::optional<std::string> Previous;
		};
		class FVulkanQueueQualificationTests : public ::testing::TestWithParam<const char*>
		{
		protected:
			Durin::Testing::FScopedTestTaskScheduler Scheduler;
			auto SetUp() -> void override
			{
				Backend = std::make_unique<FEnvironment>("DURIN_RHI_BACKEND", "vulkan");
				Execution = std::make_unique<FEnvironment>("DURIN_RHI_EXECUTION", GetParam());
				Split = std::make_unique<FEnvironment>("DURIN_VULKAN_SPLIT_BARRIERS", "1");
				ASSERT_TRUE(ValidationConfig.Set("on"));
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
				ASSERT_TRUE(RHIInit(FRHIInitializationContext::Headless()));
				FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::Graphics);
			}
			auto TearDown() -> void override
			{
				if (GDynamicRHI) RHIExit();
				Split.reset(); Execution.reset(); Backend.reset();
			}
		private:
			std::unique_ptr<FEnvironment> Backend, Execution, Split;
			FScopedVulkanValidationTestConfig ValidationConfig;
		};
		class FVulkanAliasImageAllocator final : public FRDGResourceAllocator
		{
		public:
			FTextureRHIRef Root;
			std::map<uint32, FTextureRHIRef> Textures;
			auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
				std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override
			{
				auto Desc = FRHITextureCreateDesc::Create("AliasingTest", Request.TextureDesc.Dimension);
				static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
				Desc.Aliasing = ERHITransientAliasing::Enabled;
				if (Source) Backing.Texture = GDynamicRHI->RHICreateAliasedTexture(Desc, Source->Texture);
				else
				{
					if (!Root) Root = GDynamicRHI->RHICreateTexture(FRHICommandListImmediate::Get(), Desc);
					Backing.Texture = Root;
				}
				Textures[Request.ResourceId] = Backing.Texture;
				Backing.PhysicalAllocationId = 1;
				Backing.bAliasRoot = !Source && Request.bHasAliasSuccessor;
				Backing.AliasSourceId = Request.AliasSourceId;
				Backing.AllocationDisposition = "fixture";
			}
		};

	}

	TEST(FVulkanQueueAdmissionTests, MissingDrawParametersKeepsDirectComputeButDisablesIndirectGraphics)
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
		auto Result = EvaluateVulkanPhysicalDeviceCandidate(Input);
		ASSERT_TRUE(Result.IsSuitable());
		EXPECT_FALSE(Result.bEnableShaderDrawParameters);
		Input.bShaderDrawParameters = true;
		EXPECT_TRUE(EvaluateVulkanPhysicalDeviceCandidate(Input).bEnableShaderDrawParameters);
		Input.bRequirePortabilitySubset = true;
		EXPECT_FALSE(EvaluateVulkanPhysicalDeviceCandidate(Input).IsSuitable());
	}

	TEST_P(FVulkanQueueQualificationTests, SplitEndPreservesDisjointPatchOnRenamedBuffer)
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
			FRHITransitionDesc Split;
			Split.Infos.push_back({Buffer, 0, 16, ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead});
			auto Transition = GDynamicRHI->RHICreateTransition(Split);
			ASSERT_TRUE(Transition);
			Commands.BeginTransition(Transition);
			const std::array Patch{std::byte{9}};
			Commands.WriteBuffer(Buffer, 32, Patch);
			Commands.EndTransition(Transition);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			GCommandListExecutor.ExecuteSynchronousOperation(false, [&] {
				EXPECT_NE(Logical->GetBackingBuffer(), Logical);
				ERHIAccess Tracked = ERHIAccess::None;
				if (RHIValidation::IsEnabled()) EXPECT_TRUE(Logical->GetValidationState().Validate(0, 16, ERHIAccess::VertexBufferRead, Tracked));
				if (RHIValidation::IsEnabled()) EXPECT_TRUE(Logical->GetValidationState().Validate(32, 1, ERHIAccess::TransferWrite, Tracked));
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

			auto Shader = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(Code.CompiledShaders[0]));
			ASSERT_TRUE(Shader);
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader;
			ASSERT_TRUE(BuildPipelineLayoutFromShaders(Code.CompiledShaders, Initializer.PipelineLayout));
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
				auto View = GDynamicRHI->RHICreateBufferView(Buffer,
					{.Offset = 256, .Size = 256, .Type = ERHIBufferViewType::StructuredStorage});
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
				Commands.TransitionInternal(std::array{FRHITransitionInfo{Buffer, 256, 256, ERHIAccess::None, ERHIAccess::ComputeShaderReadWrite}});
				Commands.Transition(std::array{FRHITransitionInfo{Image, Whole, ERHIAccess::Discard, ERHIAccess::ComputeShaderReadWrite},
					FRHITransitionInfo{Readback, Whole, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.SetComputePipelineState(*Pipeline);
                const auto& Bindings = Code.CompiledShaders[0].Reflection.ResourceBindings;
                const auto Bind = [&](std::string_view Name, FRHIResource* Resource) {
                    const auto Found = std::ranges::find(Bindings, Name, &FShaderResourceBinding::Name);
                    requiref(Found != Bindings.end(), "Queue fixture binding is missing");
                    return FRHIShaderParameterResource{.Resource = Resource, .SetIndex = Found->SetIndex,
                        .BindingIndex = Found->BindingIndex, .Type = Found->Type};
                };
                const std::array Parameters{Bind("Values", View.GetReference()), Bind("Image", Image.GetReference())};
				Commands.SetShaderParameters(Shader, Parameters);
				Commands.Dispatch(1, 1, 1);
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				FRHITransitionDesc Desc;
				const FRHITransitionInfo BufferBarrier{Buffer, 256, 256, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::TransferRead};
				const FRHITransitionInfo ImageBarrier{Image, Whole, ERHIAccess::ComputeShaderReadWrite, ERHIAccess::TransferRead};
				if (Shape != 1) Desc.Infos.push_back(BufferBarrier);
				if (Shape != 0) Desc.Infos.push_back(ImageBarrier);
				if (Shape == 1) Commands.TransitionInternal(std::array{BufferBarrier});
				if (Shape == 0) Commands.Transition(std::array{ImageBarrier});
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
				Commands.EndGPUSubmission();
				std::weak_ptr<FRHITransition> Weak = Transition;
				Transition.reset();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				if (Split)
				{
					ASSERT_FALSE(Weak.expired()) << "Recorded native event must survive RHI replay until GPU retirement.";
					auto Native = std::static_pointer_cast<FVulkanTransition>(Weak.lock());
					ASSERT_TRUE(Native->GetEvent()) << "This gate must actually create a Vulkan event.";
				}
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
			Commands.Transition(std::array{FRHITransitionInfo{Buffer, 0, 512, ERHIAccess::None, ERHIAccess::TransferRead}});
			const FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 1, 0, 1};
			Commands.Transition(std::array{FRHITransitionInfo{Output, Whole, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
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

			ASSERT_EQ(Graph.GetExecutionPlan().SplitBarriers.size(), 2u);
			EXPECT_GE(Graph.GetExecutionPlan().Batches.size(), 2u);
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
				Commands.Transition(std::array{FRHITransitionInfo{Alias, 0, 256, ERHIAccess::TransferWrite, ERHIAccess::TransferRead}});
				Commands.Transition(std::array{FRHITransitionInfo{Readback, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIAccess::Discard, ERHIAccess::TransferWrite}});
				Commands.CopyBufferToTexture(Alias, Readback, std::array{FRHIBufferTextureCopyRegion{.TextureExtent = {8, 8, 1}}});
				FByteBuffer Actual;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Readback, 0, 0, Actual));
				EXPECT_EQ(Actual, Expected);
			}
			FVulkanAliasImageAllocator Allocator;
			for (uint32 Reuse = 0; Reuse < 4; ++Reuse)
			{
				FRDGBuilder Graph;
				Graph.Configure({.bEnableTransientAliasing = true});
				for (uint32 Index = 0; Index < 3; ++Index)
				{
					const auto Color = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D("AliasImage", 8, 8, EPixelFormat::RGBA8_UNORM)
						.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback)}, std::format("Color{}", Index));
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
				}
				Graph.Execute(Commands, &Allocator);

				EXPECT_EQ(Graph.GetExecutionPlan().AliasingHandoffs.size(), 2u);
				for (const auto& [Id, Texture] : Allocator.Textures)
					EXPECT_TRUE(static_cast<FVulkanTexture*>(Texture.GetReference())->SharesBackingAllocationWith(*static_cast<FVulkanTexture*>(Allocator.Root.GetReference())));
				FByteBuffer Pixels;
				auto* Last = Allocator.Textures.rbegin()->second.GetReference();
				Commands.Transition(std::array{FRHITransitionInfo::Whole(Last, ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::TransferRead)});
				ASSERT_TRUE(Commands.ReadTexture2D(Last, 0, 0, Pixels));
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
