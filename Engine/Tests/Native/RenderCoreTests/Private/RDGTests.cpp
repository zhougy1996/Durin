#include "RDGParameterTestSupport.h"
#include "RDGCompileTestSupport.h"
#include "../../RDGTestAccess.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"

#include "RHICommandList.h"
#include "RHIContext.h"
#include "Shader/Shader.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Threading/TaskRuntime.h"
#include "Threading/ThreadEvent.h"

#include <gtest/gtest.h>
#include "RHIThread.h"

// Exercise optional authoring diagnostics without submitting invalid work to the GPU.
#if DO_CHECK
#define EXPECT_RDG_CHECK(statement, message) EXPECT_DEATH(statement, message)
#else
#define EXPECT_RDG_CHECK(statement, message) EXPECT_NO_FATAL_FAILURE(statement)
#endif

namespace Durin
{

	namespace
	{
		auto MakeTestShaderBindings(std::span<const FShaderParameterBinding> Resources) -> FShaderParameterBindings
		{
			std::vector<FShaderParameterMemberMetadata> Members;
			FShaderParameterMap Map;
			uint32 Offset = 0;
			for (const auto& Resource : Resources)
			{
				const uint32 Size = sizeof(FRHIStorageBufferRange) * Resource.ArraySize;
				Members.push_back({.Name = Resource.Name.c_str(), .Offset = Offset, .Size = Size,
					.ArraySize = Resource.ArraySize, .Type = Resource.Type, .bGraphResource = Resource.bGraphResource});
				EXPECT_TRUE(Map.AddParameterAllocation(Resource.Name, {Resource.SetIndex, Resource.BindingIndex, Resource.ArraySize, Resource.Type}));
				Offset += Size;
			}
			const FShaderParametersMetadata Metadata{.StructName = "Fixture", .StructSize = Offset,
				.StructAlignment = 8, .Members = Members};
			FShaderParameterBindings Bindings;
			EXPECT_TRUE(Bindings.Bind(&Metadata, Map));
			return Bindings;
		}

		template<typename Builder>
		concept CPublicRawPass = requires(Builder& Graph) {
			Graph.AddPass("Raw", ERDGPassType::Graphics);
		};
		template<typename Builder>
		concept CPublicManualUse = requires(Builder& Graph, FRDGPassHandle Pass,
			FRDGTokenHandle Token) { Graph.UseToken(Pass, Token, ERDGUse::Write); };
		static_assert(!CPublicRawPass<FRDGBuilder>);
		static_assert(!CPublicManualUse<FRDGBuilder>);

		auto ExpectCapturedBarriersMatchPlan(const FRDGBuilder& Builder) -> void
		{
			const auto Capture = Builder.Capture();
			EXPECT_EQ(Capture.ExecutionPlan, Builder.GetExecutionPlan());
			size_t HandoffCount = 0;
			for (const auto& Handoff : Capture.ExecutionPlan.Handoffs)
			{
				ASSERT_LT(Handoff.Consumer.Index, Capture.ExecutionPlan.Batches.size());
				for (const auto Producer : Handoff.GetProducers())
					EXPECT_LT(Producer.Index, Handoff.Consumer.Index);
				const auto& Batch = Capture.ExecutionPlan.Batches[Handoff.Consumer.Index];
				if (Batch.Type != ERDGSubmissionBatchType::Epilogue)
				{
					ASSERT_GE(Handoff.ConsumerPass, Batch.FirstPass);
					ASSERT_LT(Handoff.ConsumerPass, Batch.FirstPass + Batch.NumPasses);
				}
				const auto& Barriers = Batch.Type == ERDGSubmissionBatchType::Epilogue ? Builder.GetFinalBarriers()
					: Builder.GetPasses()[Handoff.ConsumerPass].Barriers;
				if (Handoff.bTexture)
				{
					ASSERT_LT(Handoff.TransitionIndex, Barriers.GetTextureTransitions().size());
					EXPECT_EQ(Handoff.ResourceId, Barriers.GetTextureTransitions()[Handoff.TransitionIndex].ResourceId);
				}
				else
				{
					ASSERT_LT(Handoff.TransitionIndex, Barriers.GetBufferTransitions().size());
					EXPECT_EQ(Handoff.ResourceId, Barriers.GetBufferTransitions()[Handoff.TransitionIndex].ResourceId);
				}
				++HandoffCount;
			}
			EXPECT_EQ(HandoffCount, Capture.Statistics.BufferTransitions + Capture.Statistics.TextureTransitions);
			for (uint32 PassIndex = 0; PassIndex <= Builder.GetPasses().size(); ++PassIndex)
			{
				const bool bFinal = PassIndex == Builder.GetPasses().size();
				const auto Buffers = bFinal ? Builder.GetFinalBarriers().GetBufferTransitions()
					: std::span<const FRDGBufferTransition>(Builder.GetPasses()[PassIndex].Barriers.GetBufferTransitions());
				const auto Textures = bFinal ? Builder.GetFinalBarriers().GetTextureTransitions()
					: std::span<const FRDGTextureTransition>(Builder.GetPasses()[PassIndex].Barriers.GetTextureTransitions());
				std::vector<FRDGTextureTransition> ExpandedTextures;
				for (const auto& Barrier : Textures)
					for (uint32 Mip = 0; Mip < Barrier.Range.NumMips; ++Mip)
						for (uint32 Layer = 0; Layer < Barrier.Range.NumArrayLayers; ++Layer)
						{
							auto Cell = Barrier;
							Cell.Range = {Barrier.Range.Aspects, Barrier.Range.FirstMip + Mip, 1,
								Barrier.Range.FirstArrayLayer + Layer, 1};
							ExpandedTextures.push_back(Cell);
						}
				size_t BufferIndex = 0;
				size_t TextureIndex = 0;
				for (const auto& Event : Capture.Transitions)
				{
					if (Event.Kind != ERDGTransitionKind::RHIBarrier || Event.bFinal != bFinal
						|| (!bFinal && Event.PassIndex != PassIndex)) continue;
					ASSERT_LT(Event.ResourceId, Capture.Resources.size());
					if (Capture.Resources[Event.ResourceId].Kind == ERDGResourceKind::Texture)
					{
						ASSERT_LT(TextureIndex, ExpandedTextures.size());
						const auto& Barrier = ExpandedTextures[TextureIndex++];
						EXPECT_EQ(Barrier, (FRDGTextureTransition{Event.ResourceId, Event.TextureRange,
							Event.Before, Event.After, Event.bDiscardContents}));
					}
					else
					{
						ASSERT_LT(BufferIndex, Buffers.size());
						const auto& Barrier = Buffers[BufferIndex++];
						EXPECT_EQ(Barrier, (FRDGBufferTransition{Event.ResourceId, Event.BufferOffset,
							Event.BufferSize, Event.Before, Event.After, Event.bDiscardContents}));
					}
				}
				EXPECT_EQ(BufferIndex, Buffers.size());
				EXPECT_EQ(TextureIndex, ExpandedTextures.size());
			}
		}

		// Captures backend payloads after RDG scratch storage and graph storage expire.
		class FBarrierRecordingContext : public IRHICommandContext
		{
		public:
			std::vector<std::string> BarrierOperations;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override
			{ ADD_FAILURE() << "Unexpected render pass"; }
			auto RHIBindVertexBuffer(uint32, FRHIBuffer*, uint32) -> void override
			{ ADD_FAILURE() << "Unexpected vertex buffer binding"; }
			std::vector<std::vector<FRHIBufferTransition>> BufferBatches;
			std::vector<std::vector<FRHITextureTransition>> TextureBatches;
			auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginFrame"; }
			auto RHISubmitCommands() -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHISubmitCommands"; }
			auto RHIEndFrame() -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIEndFrame"; }
			auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginDiagnosticRegion"; }
			auto RHIEndDiagnosticRegion() -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIEndDiagnosticRegion"; }
			auto RHIEndRenderPass() -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIEndRenderPass"; }
			auto RHIBeginDrawingViewport(FRHIViewport* InViewport, FRHITexture* InRenderTargetRHI) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginDrawingViewport"; }
			auto RHIEndDrawingViewport(FRHIViewport* InViewport, bool bInPresent, bool bInLockToVsync) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIEndDrawingViewport"; }
			auto RHISetViewport(float InMinX, float InMinY, float InMinZ, float InMaxX, float InMaxY, float InMaxZ) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHISetViewport"; }
			auto RHISetScissor(float InMinX, float InMinY, float InWidth, float InHeight) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHISetScissor"; }
			auto RHISetDepthBias(float InConstantFactor, float InClamp, float InSlopeFactor) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHISetDepthBias"; }
			auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& InGraphicsPipelineState) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHISetGraphicsPipelineState"; }
			auto RHIBindIndexBuffer(FRHIBuffer* IndexBuffer, uint32 Offset) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBindIndexBuffer"; }
			auto RHITransitionBuffers(std::span<const FRHIBufferTransition> Transitions) -> void override
			{ BarrierOperations.emplace_back("FullBuffer"); BufferBatches.emplace_back(Transitions.begin(), Transitions.end()); }
			auto RHITransitionTextures(std::span<const FRHITextureTransition> Transitions) -> void override
			{ BarrierOperations.emplace_back("FullTexture"); TextureBatches.emplace_back(Transitions.begin(), Transitions.end()); }
			auto RHIBeginTransition(const std::shared_ptr<FRHITransition>&) -> void override
			{ BarrierOperations.emplace_back("BeginSplit"); }
			auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
			{
				BarrierOperations.emplace_back("EndSplit");
				IRHICommandContext::RHIEndTransition(Transition);
			}
			auto RHICopyBuffer(FRHIBuffer* Source, FRHIBuffer* Destination, std::span<const FRHIBufferCopyRegion> Regions) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHICopyBuffer"; }
			auto RHICopyBufferToTexture(FRHIBuffer* Source, FRHITexture* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHICopyBufferToTexture"; }
			auto RHICopyTextureToBuffer(FRHITexture* Source, FRHIBuffer* Destination, std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHICopyTextureToBuffer"; }
			auto RHICopyTexture(FRHITexture* Source, FRHITexture* Destination, std::span<const FRHITextureCopyRegion> Regions) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHICopyTexture"; }
			auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, FByteView Data) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIWriteBuffer"; }
			auto RHIInitializeTexture(FRHITexture* Texture) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIInitializeTexture"; }
			auto RHIUpdateTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, const FUpdateTextureRegion2D& UpdateRegion, uint32 SourcePitch, FByteView SourceData) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIUpdateTexture2D"; }
			auto RHIUpdateTexture3D(FRHITexture* Texture, uint32 MipIndex, const FUpdateTextureRegion3D& UpdateRegion, uint32 SourceRowPitch, uint32 SourceDepthPitch, FByteView SourceData) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIUpdateTexture3D"; }
			auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIReadTexture2D"; return {}; }

			auto RHIBlockUntilGPUIdle() -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBlockUntilGPUIdle"; }
			auto RHIPushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIPushConstants"; }
			auto RHISetShaderParameters(FRHIShader* InShader, const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHISetShaderParameters"; }
			auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIDraw"; }
			auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIDrawIndexed"; }
		};

		class FSplitBarrierTestRHI final : public FDynamicRHI
		{
		public:
			explicit FSplitBarrierTestRHI(bool bExplicitSubmissions = false, bool bIndependentCompute = false)
			{
				Queues.bSplitBarriers = true;
				if (bExplicitSubmissions) Queues.Queues.push_back({.Id = {}, .bGraphics = true});
				if (bIndependentCompute)
				{
					Queues.bIndependentCompute = true;
					Queues.Compute = {1};
					Queues.Queues.push_back({.Id = Queues.Compute, .bCompute = true});
				}
				FRHICapabilities Capabilities;
				Capabilities.SupportedTextureDimensions =
					ERHITextureDimensionFlags::Texture2D
					| ERHITextureDimensionFlags::TextureCube;
				Capabilities.MaxTextureDimension2D = 4096;
				Capabilities.MaxTextureDimensionCube = 4096;
				Capabilities.MaxTextureArrayLayers = 256;
				Capabilities.ColorSampleCounts = ERHISampleCountFlags::Samples1;
				Capabilities.DepthSampleCounts = ERHISampleCountFlags::Samples1;
				Capabilities.MaxComputeWorkGroupCount = {65535, 65535, 65535};
				Capabilities.bSupportsIndirectDraw = true;
				Capabilities.bSupportsIndirectDispatch = true;
				PublishCapabilities(Capabilities);
			}
			~FSplitBarrierTestRHI() override { ClearCapabilities(); }
			auto Init(const FRHIInitializationContext&) -> void override {}
			auto Shutdown() -> void override {}
			auto RHIGetQueueCapabilities() const -> const FRHIQueueCapabilities& override { return Queues; }
			auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
			auto RHIEndFrame() -> void override {}
			auto RHICreateViewport(const FRHIViewportCreateInfo&) -> TRefCountPtr<FRHIViewport> override { return {}; }
			auto RHIResizeViewport(FRHIViewport*, uint32, uint32, bool) -> void override {}
			auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState> override { return {}; }
			auto RHIGetDefaultContext() -> IRHICommandContext* override { return nullptr; }
			auto RHIGetViewportBackBuffer(FRHIViewport*) -> TRefCountPtr<FRHITexture> override { return {}; }
			auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> TRefCountPtr<FRHIVertexDeclaration> override { return {}; }
			auto RHIIsTextureSupported(const FRHITextureCreateDesc&) const -> bool override { return false; }
			auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc&) noexcept -> FTextureRHIRef override
			{ return {}; }
			auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> TRefCountPtr<FRHISampler> override { return {}; }
			auto RHICreateShader(const FRHIShaderCreateDesc&) noexcept -> TRefCountPtr<FRHIShader> override { return {}; }
			auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc&) noexcept -> FBufferRHIRef override
			{ return {}; }
		private:
			FRHIQueueCapabilities Queues;
		};

		class FUploadRecordingContext final : public FBarrierRecordingContext
		{
		public:
			struct FUpload
			{
				FRHIBuffer* Buffer = nullptr;
				uint32 Offset = 0;
				FByteBuffer Data;
			};
			std::vector<FUpload> Uploads;
			auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset,
				FByteView Data) -> void override
			{
				Uploads.push_back({Buffer, Offset,
					FByteBuffer(Data.begin(), Data.end())});
			}
		};

		class FTextureUploadRecordingContext final : public FBarrierRecordingContext
		{
		public:
			struct FUpload
			{
				uint32 Mip, Layer;
				FByteBuffer Data;
			};
			std::vector<FUpload> Uploads;
			auto RHIUpdateTexture2D(FRHITexture*, uint32 Mip, uint32 Layer,
				const FUpdateTextureRegion2D&, uint32, FByteView Data) -> void override
			{ Uploads.push_back({Mip, Layer, FByteBuffer(Data.begin(), Data.end())}); }
			auto RHIUpdateTexture3D(FRHITexture*, uint32 Mip,
				const FUpdateTextureRegion3D&, uint32, uint32, FByteView Data) -> void override
			{ Uploads.push_back({Mip, 0, FByteBuffer(Data.begin(), Data.end())}); }
		};

		class FIndirectRecordingContext final : public FBarrierRecordingContext
		{
		public:
			std::vector<std::string> Operations;
			std::vector<std::pair<FRHIBuffer*, uint64>> IndirectOperations;
			auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState&) -> void override
			{ Operations.emplace_back("GraphicsPipeline"); }
			auto RHISetComputePipelineState(FRHIComputePipelineState&) -> void override
			{ Operations.emplace_back("ComputePipeline"); }
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override
			{ Operations.emplace_back("BeginRenderPass"); }
			auto RHIEndRenderPass() -> void override
			{ Operations.emplace_back("EndRenderPass"); }
			auto RHIDispatch(uint32, uint32, uint32) -> void override
			{ Operations.emplace_back("Dispatch"); }
			auto RHIDrawIndexedIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
			{
				Operations.emplace_back("DrawIndexedIndirect");
				IndirectOperations.emplace_back(Buffer, Offset);
			}
			auto RHIDispatchIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
			{
				Operations.emplace_back("DispatchIndirect");
				IndirectOperations.emplace_back(Buffer, Offset);
			}
		};

		class FRDGTests : public testing::Test
		{
		protected:
			auto GetCommandList() -> FRHICommandListImmediate&
			{
				return Executor.GetImmediateCommandList();
			}

		private:
			FRHICommandListExecutor Executor;
		};

		struct alignas(64) FTypedValuePayload final
		{
			explicit FTypedValuePayload(int* InDestructions = nullptr)
				: Destructions(InDestructions) {}
			int Value = 0;
			int* Destructions = nullptr;
			~FTypedValuePayload()
			{
				if (Destructions != nullptr) ++*Destructions;
			}
		};

		struct FTypedValueWriteParameters final
		{
			TRDGValueWrite<FTypedValuePayload> Output;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGValueParameterMemberMetadata<
						FTypedValueWriteParameters, decltype(Output),
						FTypedValuePayload>("Output", offsetof(
							FTypedValueWriteParameters, Output)),
				};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<
						FTypedValueWriteParameters>(
							"FTypedValueWriteParameters", Members);
				return &Metadata;
			}
		};

		struct FTypedValueReadParameters final
		{
			TRDGValueRead<FTypedValuePayload> Input;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGValueParameterMemberMetadata<
						FTypedValueReadParameters, decltype(Input),
						FTypedValuePayload>("Input", offsetof(
							FTypedValueReadParameters, Input)),
				};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<
						FTypedValueReadParameters>(
							"FTypedValueReadParameters", Members);
				return &Metadata;
			}
		};

		auto WholeColor(uint32 Mips = 1) -> FRHITextureSubresourceRange
		{
			return {ERHITextureAspect::Color, 0, Mips, 0, 1};
		}

		auto MakeGraphTexture(const char* Name, uint8 Mips = 1) -> FTextureRHIRef
		{
			return MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
				Name, 64, 64, EPixelFormat::RGBA8_UNORM)
				.SetNumMips(Mips)
				.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::Storage
					| ETextureCreateFlags::SourceCopy
					| ETextureCreateFlags::DestinationCopy));
		}

		auto DescribeGraphTexture(const FRHITexture& Texture)
			-> FRDGTextureDesc
		{
			FRHITextureDesc Desc(Texture.GetDimension());
			Desc.Extent = {static_cast<int32>(Texture.GetSizeX()),
				static_cast<int32>(Texture.GetSizeY())};
			Desc.Depth = static_cast<uint16>(Texture.GetSizeZ());
			Desc.Format = Texture.GetFormat();
			Desc.ArraySize = Texture.GetArraySize();
			Desc.NumMips = Texture.GetNumMips();
			Desc.NumSamples = Texture.GetNumSamples();
			Desc.Flags = Texture.GetFlags();
			return {.Texture = Desc};
		}

		auto CreateTestTexture(FRDGBuilder& Builder, std::string_view Name,
			const FTextureRHIRef& Texture,
			ERHIAccess FinalAccess = ERHIAccess::None) -> FRDGTextureRef
		{
			return Builder.CreateTexture(DescribeGraphTexture(*Texture), Name, FinalAccess);
		}

		auto CreateTestBuffer(FRDGBuilder& Builder, std::string_view Name,
			const FBufferRHIRef& Buffer,
			ERHIAccess FinalAccess = ERHIAccess::None) -> FRDGBufferRef
		{
			return Builder.CreateBuffer({.Buffer = Buffer->GetDesc()}, Name, FinalAccess);
		}

		class FTestRDGAllocator final : public FRDGAllocator
		{
		public:
			bool bFail = false;
			bool bOmitResources = false;
			bool bAliasResources = false;
			uint32 AllocationCount = 0;
			std::function<void()> OnAllocate;
			std::function<void(uint32)> OnRelease;
			auto Release(const FRDGAllocationRequest& Request, const FRDGResourceBacking&) -> void override
			{
				if (OnRelease) OnRelease(Request.ResourceId);
			}
			std::vector<FRDGAllocationRequest> LastRequests;
			std::vector<FTextureRHIRef> CreatedTextures;
			FTextureRHIRef TextureOverride;
			FBufferRHIRef BufferOverride;
			std::unordered_map<uint32, FTextureRHIRef> TextureOverrides;
			std::unordered_map<uint32, FBufferRHIRef> BufferOverrides;

			auto Acquire(const FRDGAllocationRequest& Request, const FRDGResourceBacking* Source,
				std::shared_ptr<const FRDGAllocationRetirement>, FRDGResourceBacking& Backing, FRDGAllocationStatistics& Statistics) -> void override
			{
				if (OnAllocate) OnAllocate();
				LastRequests.push_back(Request);
				requiref(!bFail, "Test RDG allocation failed.");
				if (bOmitResources) return;
				++AllocationCount;
				Backing.AliasSourceId = bAliasResources ? Request.AliasSourceId : UINT32_MAX;
				Backing.PhysicalAllocationId = bAliasResources && Source ? Source->PhysicalAllocationId : AllocationCount;
				Backing.bAliasRoot = bAliasResources && !Source && Request.bHasAliasSuccessor;
				Backing.AllocationDisposition = "allocated";
				if (Request.Kind == ERDGResourceKind::Texture)
				{
					FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create(
						"TestRDG", Request.TextureDesc.Dimension);
					static_cast<FRHITextureDesc&>(Desc) = Request.TextureDesc;
					const auto Override = TextureOverrides.find(Request.ResourceId);
					auto Texture = Override != TextureOverrides.end()
						? Override->second : (TextureOverride
							? TextureOverride : MakeRefCount<FRHITexture>(Desc));
					CreatedTextures.push_back(Texture);
					Backing.Texture = std::move(Texture);
				}
				else
				{
					const auto Override = BufferOverrides.find(Request.ResourceId);
					auto Buffer = Override != BufferOverrides.end()
						? Override->second : (BufferOverride
							? BufferOverride : MakeRefCount<FRHIBuffer>(
								FRHIBufferCreateDesc::Create("TestRDG",
									Request.BufferDesc)));
					Backing.Buffer = std::move(Buffer);
				}
			}
		};

		struct FNestedGraphParameters final
		{
			FRDGTokenParameter Completion;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*;
		};

		auto FNestedGraphParameters::GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*
		{
			static const std::array Members{
				MakeRDGResourceParameterMemberMetadata<
					FNestedGraphParameters, decltype(Completion),
					FRDGTokenParameter>("Completion",
						offsetof(FNestedGraphParameters, Completion),
						ERDGParameterMemberKind::Token,
						ERDGResourceKind::Token,
						ERDGParameterRangeKind::None,
						ERDGUse::Write, ERHIAccess::None, true),
			};
			static const auto Metadata =
				MakeInlineRDGParametersMetadata<FNestedGraphParameters>(
					"FNestedGraphParameters", Members);
			return &Metadata;
		}

		struct alignas(64) FGraphParameterLayoutFixture final
		{
			FRDGTextureParameter Input;
			std::array<FRDGBufferParameter, 2> Buffers;
			FRDGColorAttachmentParameter Color;
			FRDGDepthStencilAttachmentParameter Depth;
			FRDGManagedTextureParameter Managed;
			FNestedGraphParameters Nested;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*;
		};

		auto FGraphParameterLayoutFixture::GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*
		{
			static const std::array Members{
				MakeRDGResourceParameterMemberMetadata<
					FGraphParameterLayoutFixture, decltype(Input),
					FRDGTextureParameter>("Input",
						offsetof(FGraphParameterLayoutFixture, Input),
						ERDGParameterMemberKind::Texture,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::Read,
						ERHIAccess::GraphicsShaderRead),
				MakeRDGResourceParameterMemberMetadata<
					FGraphParameterLayoutFixture, decltype(Buffers),
					FRDGBufferParameter>("Buffers",
						offsetof(FGraphParameterLayoutFixture, Buffers),
						ERDGParameterMemberKind::Buffer,
						ERDGResourceKind::Buffer,
						ERDGParameterRangeKind::BufferBytes,
						ERDGUse::ReadWrite,
						ERHIAccess::ComputeShaderReadWrite),
				MakeRDGResourceParameterMemberMetadata<
					FGraphParameterLayoutFixture, decltype(Color),
					FRDGColorAttachmentParameter>("Color",
						offsetof(FGraphParameterLayoutFixture, Color),
						ERDGParameterMemberKind::ManagedColorAttachment,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::ReadWrite,
						ERHIAccess::ColorAttachmentReadWrite, true,
						ERHIRenderTargetLoadAction::Clear,
						ERHIRenderTargetStoreAction::Store, true,
						ERHIAccess::GraphicsShaderRead),
				MakeRDGResourceParameterMemberMetadata<
					FGraphParameterLayoutFixture, decltype(Depth),
					FRDGDepthStencilAttachmentParameter>("Depth",
						offsetof(FGraphParameterLayoutFixture, Depth),
						ERDGParameterMemberKind::DepthStencilAttachment,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::ReadWrite,
						ERHIAccess::DepthStencilReadWrite, false,
						ERHIRenderTargetLoadAction::Load,
						ERHIRenderTargetStoreAction::Store),
				MakeRDGResourceParameterMemberMetadata<
					FGraphParameterLayoutFixture, decltype(Managed),
					FRDGManagedTextureParameter>("Managed",
						offsetof(FGraphParameterLayoutFixture, Managed),
						ERDGParameterMemberKind::ManagedTexture,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::Write,
						ERHIAccess::GraphicsShaderReadWrite, true,
						ERHIRenderTargetLoadAction::Load,
						ERHIRenderTargetStoreAction::Store, true,
						ERHIAccess::GraphicsShaderRead),
				MakeRDGNestedParameterMemberMetadata<
					FGraphParameterLayoutFixture, decltype(Nested)>("Nested",
						offsetof(FGraphParameterLayoutFixture, Nested),
						FNestedGraphParameters::GetRDGParametersMetadata()),
			};
			static const auto Metadata =
				MakeInlineRDGParametersMetadata<FGraphParameterLayoutFixture>(
					"FGraphParameterLayoutFixture", Members);
			return &Metadata;
		}

		std::vector<int>* GParameterDestructionOrder = nullptr;

		struct FFirstLifetimeGraphParameters final
		{
			~FFirstLifetimeGraphParameters()
			{
				if (GParameterDestructionOrder) GParameterDestructionOrder->push_back(1);
			}

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array<FRDGParameterMemberMetadata, 0> Members{};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FFirstLifetimeGraphParameters>(
						"FFirstLifetimeGraphParameters", Members);
				return &Metadata;
			}
		};

		struct FSecondLifetimeGraphParameters final
		{
			~FSecondLifetimeGraphParameters()
			{
				if (GParameterDestructionOrder) GParameterDestructionOrder->push_back(2);
			}

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array<FRDGParameterMemberMetadata, 0> Members{};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FSecondLifetimeGraphParameters>(
						"FSecondLifetimeGraphParameters", Members);
				return &Metadata;
			}
		};

		struct FMalformedGraphParameters final
		{
			FRDGTextureParameter Texture;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					FRDGParameterMemberMetadata{
						.Name = "Texture",
						.Offset = static_cast<uint32>(sizeof(FMalformedGraphParameters)),
						.ElementSize = static_cast<uint32>(sizeof(Texture)),
						.Kind = ERDGParameterMemberKind::Texture,
						.ResourceKind = ERDGResourceKind::Texture,
						.RangeKind = ERDGParameterRangeKind::TextureSubresource,
						.Access = ERHIAccess::GraphicsShaderRead,
					},
				};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FMalformedGraphParameters>(
						"FMalformedGraphParameters", Members);
				return &Metadata;
			}
		};

		// Coverage fixtures: these declare only part of their fields. The metadata
		// contract must reject them instead of silently dropping the omitted
		// field's graph use, dependency and barrier.
		struct FGappedGraphParameters final
		{
			FRDGTextureParameter First;
			FRDGTextureParameter Second;
			FRDGTextureParameter Third;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGTextureReadMetadata<FGappedGraphParameters,
						decltype(First)>("First",
							offsetof(FGappedGraphParameters, First)),
					MakeRDGTextureReadMetadata<FGappedGraphParameters,
						decltype(Third)>("Third",
							offsetof(FGappedGraphParameters, Third))};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FGappedGraphParameters>(
						"FGappedGraphParameters", Members);
				return &Metadata;
			}
		};

		struct FTruncatedTailGraphParameters final
		{
			FRDGTextureParameter First;
			FRDGTextureParameter Last;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGTextureReadMetadata<FTruncatedTailGraphParameters,
						decltype(First)>("First",
							offsetof(FTruncatedTailGraphParameters, First))};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FTruncatedTailGraphParameters>(
						"FTruncatedTailGraphParameters", Members);
				return &Metadata;
			}
		};

		struct FManagedRasterParameters final
		{
			FRDGManagedTextureParameter Color;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGManagedTextureMetadata<FManagedRasterParameters,
						decltype(Color)>("Color",
							offsetof(FManagedRasterParameters, Color),
							ERHIAccess::GraphicsShaderRead,
							true,
							ERHIAccess::GraphicsShaderRead)};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FManagedRasterParameters>(
						"FManagedRasterParameters", Members);
				return &Metadata;
			}
		};

		struct FReadOnlyRasterParameters final
		{
			FRDGTextureParameter Input;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGTextureReadMetadata<FReadOnlyRasterParameters,
						decltype(Input)>("Input",
							offsetof(FReadOnlyRasterParameters, Input))};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FReadOnlyRasterParameters>(
						"FReadOnlyRasterParameters", Members);
				return &Metadata;
			}
		};

		// CPU-only members are declared so that coverage can be proven without
		// turning them into graph uses.
		struct FOpaqueDataGraphParameters final
		{
			FRDGTextureParameter Texture;
			uint32 Count = 0;
			uint64 Generation = 0;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGTextureReadMetadata<FOpaqueDataGraphParameters,
						decltype(Texture)>("Texture",
							offsetof(FOpaqueDataGraphParameters, Texture)),
					MakeRDGOpaqueMemberMetadata<FOpaqueDataGraphParameters,
						decltype(Count)>("Count",
							offsetof(FOpaqueDataGraphParameters, Count)),
					MakeRDGOpaqueMemberMetadata<FOpaqueDataGraphParameters,
						decltype(Generation)>("Generation",
							offsetof(FOpaqueDataGraphParameters, Generation))};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FOpaqueDataGraphParameters>(
						"FOpaqueDataGraphParameters", Members);
				return &Metadata;
			}
		};

		struct FAllGraphUseParameters final
		{
			std::array<FRDGTextureParameter, 2> Inputs;
			FRDGBufferParameter Buffer;
			FRDGColorAttachmentParameter Color;
			FRDGDepthStencilAttachmentParameter Depth;
			FRDGColorAttachmentParameter ManagedColor;
			FRDGDepthStencilAttachmentParameter ManagedDepth;
			FRDGManagedTextureParameter ManagedTexture;
			FNestedGraphParameters Nested;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*;
		};

		auto FAllGraphUseParameters::GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*
		{
			static const std::array Members{
				MakeRDGResourceParameterMemberMetadata<
					FAllGraphUseParameters, decltype(Inputs),
					FRDGTextureParameter>("Inputs",
						offsetof(FAllGraphUseParameters, Inputs),
						ERDGParameterMemberKind::Texture,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::Read, ERHIAccess::GraphicsShaderRead),
				MakeRDGResourceParameterMemberMetadata<
					FAllGraphUseParameters, decltype(Buffer),
					FRDGBufferParameter>("Buffer",
						offsetof(FAllGraphUseParameters, Buffer),
						ERDGParameterMemberKind::Buffer,
						ERDGResourceKind::Buffer,
						ERDGParameterRangeKind::BufferBytes,
						ERDGUse::ReadWrite,
						ERHIAccess::GraphicsShaderReadWrite),
				MakeRDGResourceParameterMemberMetadata<
					FAllGraphUseParameters, decltype(Color),
					FRDGColorAttachmentParameter>("Color",
						offsetof(FAllGraphUseParameters, Color),
						ERDGParameterMemberKind::ColorAttachment,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::ReadWrite,
						ERHIAccess::ColorAttachmentReadWrite, false,
						ERHIRenderTargetLoadAction::Clear,
						ERHIRenderTargetStoreAction::Store),
				MakeRDGResourceParameterMemberMetadata<
					FAllGraphUseParameters, decltype(Depth),
					FRDGDepthStencilAttachmentParameter>("Depth",
						offsetof(FAllGraphUseParameters, Depth),
						ERDGParameterMemberKind::DepthStencilAttachment,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::ReadWrite,
						ERHIAccess::DepthStencilReadWrite, false,
						ERHIRenderTargetLoadAction::Clear,
						ERHIRenderTargetStoreAction::Store),
				MakeRDGResourceParameterMemberMetadata<
					FAllGraphUseParameters, decltype(ManagedColor),
					FRDGColorAttachmentParameter>("ManagedColor",
						offsetof(FAllGraphUseParameters, ManagedColor),
						ERDGParameterMemberKind::ManagedColorAttachment,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::ReadWrite,
						ERHIAccess::ColorAttachmentReadWrite, false,
						ERHIRenderTargetLoadAction::Clear,
						ERHIRenderTargetStoreAction::Store, true,
						ERHIAccess::GraphicsShaderRead),
				MakeRDGResourceParameterMemberMetadata<
					FAllGraphUseParameters, decltype(ManagedDepth),
					FRDGDepthStencilAttachmentParameter>("ManagedDepth",
						offsetof(FAllGraphUseParameters, ManagedDepth),
						ERDGParameterMemberKind::ManagedDepthStencilAttachment,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::ReadWrite,
						ERHIAccess::DepthStencilReadWrite, false,
						ERHIRenderTargetLoadAction::Clear,
						ERHIRenderTargetStoreAction::Store, true,
						ERHIAccess::GraphicsShaderRead),
				MakeRDGResourceParameterMemberMetadata<
					FAllGraphUseParameters, decltype(ManagedTexture),
					FRDGManagedTextureParameter>("ManagedTexture",
						offsetof(FAllGraphUseParameters, ManagedTexture),
						ERDGParameterMemberKind::ManagedTexture,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::Write,
						ERHIAccess::GraphicsShaderReadWrite, true,
						ERHIRenderTargetLoadAction::Load,
						ERHIRenderTargetStoreAction::Store, true,
						ERHIAccess::GraphicsShaderRead),
				MakeRDGNestedParameterMemberMetadata<
					FAllGraphUseParameters, decltype(Nested)>("Nested",
						offsetof(FAllGraphUseParameters, Nested),
						FNestedGraphParameters::GetRDGParametersMetadata()),
			};
			static const auto Metadata =
				MakeInlineRDGParametersMetadata<FAllGraphUseParameters>(
					"FAllGraphUseParameters", Members);
			return &Metadata;
		}

		struct FTwoTextureGraphParameters final
		{
			std::array<FRDGTextureParameter, 2> Textures;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGResourceParameterMemberMetadata<
						FTwoTextureGraphParameters, decltype(Textures),
						FRDGTextureParameter>("Textures",
							offsetof(FTwoTextureGraphParameters, Textures),
							ERDGParameterMemberKind::Texture,
							ERDGResourceKind::Texture,
							ERDGParameterRangeKind::TextureSubresource,
							ERDGUse::Read,
							ERHIAccess::GraphicsShaderRead),
				};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FTwoTextureGraphParameters>(
						"FTwoTextureGraphParameters", Members);
				return &Metadata;
			}
		};

		struct FComposedTextureArrayParameters final
		{
			std::array<FRDGTextureParameter, 2> Textures;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					WithRDGShaderBinding(MakeRDGTextureReadMetadata<FComposedTextureArrayParameters, decltype(Textures)>(
						"Textures", offsetof(FComposedTextureArrayParameters, Textures)),
						ERHIBindingType::Texture),
				};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<
						FComposedTextureArrayParameters>(
							"FComposedTextureArrayParameters", Members);
				return &Metadata;
			}
		};

		template<typename Owner, typename Member>
		auto MakeGraphSampledTextureMetadata(const char* Name, uint32 Offset)
			-> FRDGParameterMemberMetadata
		{
			return WithRDGShaderBinding(MakeRDGTextureReadMetadata<Owner, Member>(Name, Offset),
				ERHIBindingType::Texture);
		}

		BEGIN_RDG_PARAMETERS(FPrunedPassParameters)
			RDG_PARAMETER_FIELD(Nested, (FComposedTextureArrayParameters), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(FirstInput, (FRDGTextureParameter), MakeGraphSampledTextureMetadata)
			RDG_PARAMETER_FIELD(SecondInput, (FRDGTextureParameter), MakeGraphSampledTextureMetadata)
			RDG_PARAMETER_FIELD(PassInput, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
			RDG_PARAMETER_FIELD(Arguments, (FRDGBufferParameter), MakeRDGIndirectArgumentMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FPrunedPassParameters)

		struct FPruningTestShader final : FShader
		{
			explicit FPruningTestShader(std::span<const FShaderParameterBinding> Resources)
				: FShader(nullptr, nullptr, {})
			{
				Bindings = MakeTestShaderBindings(Resources);
			}
		};

		struct FMalformedComposedAccessParameters final
		{
			FRDGTextureParameter Texture;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					WithRDGShaderBinding(MakeRDGTextureReadMetadata<FMalformedComposedAccessParameters, decltype(Texture)>(
						"Texture", offsetof(FMalformedComposedAccessParameters, Texture)),
						ERHIBindingType::StorageImage),
				};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<
						FMalformedComposedAccessParameters>(
							"FMalformedComposedAccessParameters", Members);
				return &Metadata;
			}
		};

		struct FComposedComputeBufferParameters final
		{
			FRDGBufferParameter InputBuffer;
			FRDGBufferParameter OutputBuffer;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					WithRDGShaderBinding(MakeRDGResourceParameterMemberMetadata<
						FComposedComputeBufferParameters, decltype(InputBuffer), FRDGBufferParameter>(
						"InputBuffer", offsetof(FComposedComputeBufferParameters, InputBuffer),
						ERDGParameterMemberKind::Buffer, ERDGResourceKind::Buffer,
						ERDGParameterRangeKind::BufferBytes, ERDGUse::Read,
						ERHIAccess::ComputeShaderRead),
						ERHIBindingType::StorageBuffer),
					WithRDGShaderBinding(MakeRDGResourceParameterMemberMetadata<
						FComposedComputeBufferParameters, decltype(OutputBuffer), FRDGBufferParameter>(
						"OutputBuffer", offsetof(FComposedComputeBufferParameters, OutputBuffer),
						ERDGParameterMemberKind::Buffer, ERDGResourceKind::Buffer,
						ERDGParameterRangeKind::BufferBytes, ERDGUse::Write,
						ERHIAccess::ComputeShaderReadWrite, true),
						ERHIBindingType::StorageBuffer),
				};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<
						FComposedComputeBufferParameters>(
							"FComposedComputeBufferParameters", Members);
				return &Metadata;
			}
		};

		struct FIndirectArgumentParameters final
		{
			FRDGBufferParameter Arguments;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGIndirectArgumentMetadata<FIndirectArgumentParameters,
						decltype(Arguments)>("Arguments",
						offsetof(FIndirectArgumentParameters, Arguments)),
				};
				static const auto Metadata = MakeInlineRDGParametersMetadata<
					FIndirectArgumentParameters>("FIndirectArgumentParameters", Members);
				return &Metadata;
			}
		};

		struct FComputeBufferWriteParameters final
		{
			FRDGBufferParameter Output;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGResourceParameterMemberMetadata<
						FComputeBufferWriteParameters, decltype(Output),
						FRDGBufferParameter>("Output",
							offsetof(FComputeBufferWriteParameters, Output),
							ERDGParameterMemberKind::Buffer,
							ERDGResourceKind::Buffer,
							ERDGParameterRangeKind::BufferBytes,
							ERDGUse::Write,
							ERHIAccess::ComputeShaderReadWrite, true),
				};
				static const auto Metadata = MakeInlineRDGParametersMetadata<
					FComputeBufferWriteParameters>(
						"FComputeBufferWriteParameters", Members);
				return &Metadata;
			}
		};

		struct FComputeResolutionParameters final
		{
			FRDGTextureParameter Texture;
			FRDGBufferParameter Buffer;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGResourceParameterMemberMetadata<
						FComputeResolutionParameters, decltype(Texture),
						FRDGTextureParameter>("Texture",
							offsetof(FComputeResolutionParameters, Texture),
							ERDGParameterMemberKind::Texture,
							ERDGResourceKind::Texture,
							ERDGParameterRangeKind::TextureSubresource,
							ERDGUse::Read, ERHIAccess::ComputeShaderRead),
					MakeRDGResourceParameterMemberMetadata<
						FComputeResolutionParameters, decltype(Buffer),
						FRDGBufferParameter>("Buffer",
							offsetof(FComputeResolutionParameters, Buffer),
							ERDGParameterMemberKind::Buffer,
							ERDGResourceKind::Buffer,
							ERDGParameterRangeKind::BufferBytes,
							ERDGUse::Read, ERHIAccess::ComputeShaderRead),
				};
				static const auto Metadata = MakeInlineRDGParametersMetadata<
					FComputeResolutionParameters>("FComputeResolutionParameters", Members);
				return &Metadata;
			}
		};

		struct FUnavailableBufferParameters final
		{
			FRDGBufferParameter Buffer;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGResourceParameterMemberMetadata<
						FUnavailableBufferParameters, decltype(Buffer),
						FRDGBufferParameter>("Buffer",
							offsetof(FUnavailableBufferParameters, Buffer),
							ERDGParameterMemberKind::Buffer,
							ERDGResourceKind::Buffer,
							ERDGParameterRangeKind::BufferBytes,
							ERDGUse::Write,
							ERHIAccess::ComputeShaderReadWrite, true),
				};
				static const auto Metadata = MakeInlineRDGParametersMetadata<
					FUnavailableBufferParameters>("FUnavailableBufferParameters", Members);
				return &Metadata;
			}
		};

		struct FCopyResolutionParameters final
		{
			FRDGTextureParameter Texture;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGResourceParameterMemberMetadata<
						FCopyResolutionParameters, decltype(Texture),
						FRDGTextureParameter>("Texture",
							offsetof(FCopyResolutionParameters, Texture),
							ERDGParameterMemberKind::Texture,
							ERDGResourceKind::Texture,
							ERDGParameterRangeKind::TextureSubresource,
							ERDGUse::Read, ERHIAccess::TransferRead),
				};
				static const auto Metadata = MakeInlineRDGParametersMetadata<
					FCopyResolutionParameters>("FCopyResolutionParameters", Members);
				return &Metadata;
			}
		};

		template<typename Argument>
		concept CTextureResolverArgument = requires(
			const FRDGParameterResolver& Resolver, const Argument& Value)
		{
			Resolver.GetTexture(Value);
		};

	} // namespace

	TEST_F(FRDGTests, GraphRasterOwnsBoundariesAndMergesOnlyCompatibleAttachments)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			uint32 Begins = 0, Ends = 0;
			bool bInside = false;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo& Info, FName) -> void override
			{
				EXPECT_FALSE(bInside);
				bInside = true;
				++Begins;
				EXPECT_EQ(Info.ColorRenderTargetViews[0]->GetDesc().Range.FirstMip, 0u);
			}
			auto RHIEndRenderPass() -> void override { EXPECT_TRUE(bInside); bInside = false; ++Ends; }
			auto RHITransitionTextures(std::span<const FRHITextureTransition> Transitions) -> void override
			{ EXPECT_FALSE(bInside); FBarrierRecordingContext::RHITransitionTextures(Transitions); }
		};
		for (uint32 Scenario = 0; Scenario != 4; ++Scenario)
		{
			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Builder;
			auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Raster", 16, 16,
				EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
			const auto Texture = Builder.RegisterExternalTexture(Physical, "Raster", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
			for (uint32 Index = 0; Index != 2; ++Index)
			{
				auto Parameters = Builder.AllocParameters<FRuntimeAttachmentParameters>();
				Parameters->Color = FRDGColorAttachmentBinding{Texture, WholeColor(),
					Index == 0 || Scenario == 1 || Scenario == 3 ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load,
					Scenario == 3 && Index == 0 ? ERHIRenderTargetStoreAction::DontCare : ERHIRenderTargetStoreAction::Store};
				FRDGRasterPassOptions Options;
				Options.bAllowMerge = Scenario != 2;
				Builder.AddRasterPass(std::format("Raster{}", Index), Parameters,
					[](FRHICommandListImmediate& Commands) {
						EXPECT_TRUE(Commands.IsInsideRenderPass());
					}, Options);
			}
			Builder.Execute(Executor.GetImmediateCommandList());
			const bool bMerged = Scenario == 0;
			EXPECT_EQ(Builder.GetPasses()[0].bRasterEnd, !bMerged);
			EXPECT_EQ(Builder.GetPasses()[1].bRasterBegin, !bMerged);
			EXPECT_EQ(Builder.Capture().Passes[1].bRasterBegin, !bMerged);
			ExpectCapturedBarriersMatchPlan(Builder);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Backend.Begins, bMerged ? 1u : 2u);
			EXPECT_EQ(Backend.Begins, Backend.Ends);
			EXPECT_FALSE(Backend.bInside);
		}
	}

	TEST_F(FRDGTests, RasterGroupBindsColorSlotsInOrderAcrossDepthAttachment)
	{
		struct FParameters
		{
			FRDGColorAttachmentBinding First;
			FRDGDepthStencilAttachmentBinding Depth;
			FRDGColorAttachmentBinding Second;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGColorAttachmentBindingMetadata<FParameters, decltype(First)>("First", offsetof(FParameters, First)),
					MakeRDGDepthStencilAttachmentBindingMetadata<FParameters, decltype(Depth)>("Depth", offsetof(FParameters, Depth)),
					MakeRDGColorAttachmentBindingMetadata<FParameters, decltype(Second)>("Second", offsetof(FParameters, Second))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>("RasterSlots", Members);
				return &Metadata;
			}
		};
		class FContext final : public FBarrierRecordingContext
		{
		public:
			uint32 Begins = 0;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo& Info, FName) -> void override
			{
				++Begins;
				const auto& Layout = Info.RenderTargetLayout;
				ASSERT_EQ(Layout.NumColorRenderTargets, 2u);
				ASSERT_TRUE(Layout.bHasDepthStencil);
				ASSERT_TRUE(Info.DepthStencilRenderTargetView);
				EXPECT_EQ(Info.DepthStencilRenderTargetView->GetDesc().Range.Aspects, ERHITextureAspect::Depth);
				for (uint32 Slot = 0; Slot < 2; ++Slot)
				{
					ASSERT_TRUE(Info.ColorRenderTargetViews[Slot]);
					EXPECT_EQ(Info.ColorRenderTargetViews[Slot]->GetDesc().Range.FirstArrayLayer, 1u - Slot);
					EXPECT_EQ(Layout.ColorAttachments[Slot].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Clear);
				}
				EXPECT_EQ(Layout.ColorAttachments[1].RenderTarget.StoreAction, ERHIRenderTargetStoreAction::DontCare);
			}
			auto RHIEndRenderPass() -> void override { EXPECT_EQ(Begins, 1u); }
		} Backend;
		FRHICommandListExecutor Executor(Backend);
		FRDGBuilder Builder;
		auto Color = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Layers")
			.SetExtent(16, 16).SetArraySize(2).SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
		auto Depth = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Depth", 16, 16, EPixelFormat::D24S8)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		const auto Layers = Builder.RegisterExternalTexture(Color, "Layers", ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite);
		const auto DepthHandle = Builder.RegisterExternalTexture(Depth, "Depth", ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite);
		auto Parameters = Builder.AllocParameters<FParameters>();
		Parameters->First = {Layers, {ERHITextureAspect::Color, 0, 1, 1, 1}, ERHIRenderTargetLoadAction::Clear};
		Parameters->Depth = {DepthHandle, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		Parameters->Second = {Layers, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::DontCare};
		Builder.AddRasterPass("Raster", Parameters,
			[](FRHICommandListImmediate&, const FParameters&, const FRDGParameterResolver&) {});
		Builder.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Backend.Begins, 1u);
	}

	TEST_F(FRDGTests, MergedRasterReturnsFirstPassInputsAtGroupEnd)
	{
		struct FParameters
		{
			FRDGColorAttachmentBinding Color;
			FRDGBufferAccess Input;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGColorAttachmentBindingMetadata<FParameters, decltype(Color)>("Color", offsetof(FParameters, Color)),
					MakeRDGBufferAccessMetadata<FParameters, decltype(Input)>("Input", offsetof(FParameters, Input))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>("RasterWithInput", Members);
				return &Metadata;
			}
		};
		FRDGBuilder Builder;
		const auto Input = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource)}, "Input");
		const auto Color = CreateTestTexture(Builder, "Color", MakeGraphTexture("Color"));
		const auto Produce = FRDGBuilderTestAccessor::AddPass(Builder, "Produce", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Produce, Input, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			auto Parameters = Builder.AllocParameters<FParameters>();
			Parameters->Color = {Color, WholeColor(), Index == 0
				? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
			if (Index == 0) Parameters->Input = {Input, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
			Builder.AddRasterPass("Raster", Parameters,
				[](FRHICommandListImmediate&, const FParameters&, const FRDGParameterResolver&) {});
		}
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
		const auto& Events = Builder.GetExecutionPlan().PassResourceEvents;
		ASSERT_EQ(Events.size(), 4u);
		ASSERT_TRUE(Builder.GetPasses()[1].bRasterBegin);
		ASSERT_FALSE(Builder.GetPasses()[2].bRasterBegin);
		ASSERT_FALSE(Builder.GetPasses()[2].bRasterEnd);
		ASSERT_TRUE(Builder.GetPasses()[3].bRasterEnd);
		EXPECT_EQ(Events[1].Acquire, (std::vector<uint32>{1}));
		EXPECT_TRUE(Events[1].Release.empty());
		EXPECT_TRUE(Events[2].Acquire.empty());
		EXPECT_TRUE(Events[2].Release.empty());
		EXPECT_TRUE(Events[3].Acquire.empty());
		EXPECT_EQ(Events[3].Release, (std::vector<uint32>{0, 1}));
	}

	TEST_F(FRDGTests, TransientAliasingRequiresAllTerminalQueueUsersAndExcludesExports)
	{
		for (uint32 Scenario = 0; Scenario != 5; ++Scenario)
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnableAsyncCompute = Scenario != 0, .bEnableTransientAliasing = true});
			const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc{64, 4, EBufferUsageFlags::UnorderedAccess}};
			const auto A = Builder.CreateBuffer(Desc, "A");
			const auto B = Builder.CreateBuffer(Desc, "B");
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "WriteA", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Write, A, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			Builder.SetPassAsyncComputeEligible(Write);
			const auto GraphicsRead = FRDGBuilderTestAccessor::AddPass(Builder, "GraphicsReadA", ERDGPassType::Graphics);
			FRDGBuilderTestAccessor::UseBuffer(Builder, GraphicsRead, A, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead);
			const auto AsyncRead = FRDGBuilderTestAccessor::AddPass(Builder, "AsyncReadA", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, AsyncRead, A, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead);
			Builder.SetPassAsyncComputeEligible(AsyncRead);
			if (Scenario >= 2)
			{
				const auto Join = FRDGBuilderTestAccessor::AddPass(Builder, "GraphicsJoinA", ERDGPassType::Graphics);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Join, A, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead);
			}
			const auto WriteB = FRDGBuilderTestAccessor::AddPass(Builder, "WriteB", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, WriteB, B, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			if (Scenario >= 2) Builder.AddPassDependency(AsyncRead, WriteB);
			FBufferRHIRef Export;
			if (Scenario == 3) Builder.QueueBufferExtraction(A, &Export, ERHIAccess::GraphicsShaderRead);
			if (Scenario == 4) Builder.QueueBufferExtraction(B, &Export, ERHIAccess::GraphicsShaderRead);
			ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
			const auto& Plan = Builder.GetExecutionPlan();
			ASSERT_EQ(Plan.PassResourceEvents.size(), Builder.GetPasses().size());
			ASSERT_EQ(Plan.AliasingHandoffs.size(), Scenario == 0 || Scenario == 2 ? 1u : 0u);
			EXPECT_EQ(Plan.PassResourceEvents.front().Acquire, (std::vector<uint32>{0u}));
			if (!Plan.AliasingHandoffs.empty())
			{
				const auto& Events = Plan.PassResourceEvents[Plan.AliasingHandoffs.front().ConsumerPass];
				EXPECT_EQ(Events.Acquire, (std::vector<uint32>{1u}));
				EXPECT_EQ(Events.Release, (std::vector<uint32>{0u, 1u}));
			}
			if (Scenario == 1) EXPECT_EQ(Plan.EpilogueReleases, (std::vector<uint32>{0u}));
			if (Scenario >= 3)
			{
				const uint32 ExportId = Scenario == 3 ? 0u : 1u;
				for (const auto& Events : Plan.PassResourceEvents)
					EXPECT_FALSE(std::ranges::contains(Events.Release, ExportId));
				EXPECT_FALSE(std::ranges::contains(Plan.EpilogueReleases, ExportId));
			}
		}
	}

	TEST_F(FRDGTests, PhysicalAliasingRecordsAcquireBeforeFirstUseAndPreservesIndependentFallback)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			uint32 Acquires = 0, Handoffs = 0;
			auto RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void override
			{ EXPECT_NE(Barrier.Before, Barrier.After); if (Barrier.Before) ++Handoffs; else ++Acquires; }
		};
		for (bool bAlias : {false, true})
		{
			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Builder;
			Builder.Configure({.bEnableTransientAliasing = true});
			const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc{64, 4, EBufferUsageFlags::UnorderedAccess}};
			for (uint32 Index = 0; Index != 3; ++Index)
			{
				const auto Buffer = Builder.CreateBuffer(Desc, std::format("Buffer{}", Index));
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, std::format("Write{}", Index), ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			}
			FTestRDGAllocator Allocator;
			Allocator.bAliasResources = bAlias;
			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
			EXPECT_EQ(Builder.GetExecutionPlan().AliasingHandoffs.size(), 2u);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Backend.Acquires, bAlias ? 1u : 0u);
			EXPECT_EQ(Backend.Handoffs, bAlias ? 2u : 0u);
		}
	}

	TEST_F(FRDGTests, RuntimeAttachmentFreezesNativePolicyAndExactView)
	{
		FRDGBuilder Builder;
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Attachment")
			.SetExtent(64, 64).SetArraySize(2).SetNumMips(2).SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
		const auto Handle = Builder.RegisterExternalTexture(Texture, "Attachment",
			ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FRuntimeAttachmentParameters>();
		Parameters->Color = FRDGColorAttachmentBinding{Handle, {ERHITextureAspect::Color, 1, 1, 1, 1},
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
		auto* Payload = &Parameters.Get();
		uint32 Calls = 0;
		Builder.AddPass("Attachment", ERDGPassType::Graphics, Parameters,
			[&](FRHICommandListImmediate&, const FRuntimeAttachmentParameters& Values, const FRDGParameterResolver& Resolver) {
				const auto Attachment = Resolver.GetColorAttachment(Values.Color);
				EXPECT_EQ(Attachment.LoadAction, ERHIRenderTargetLoadAction::Clear);
				EXPECT_EQ(Attachment.Range.FirstMip, 1u);
				EXPECT_EQ(Attachment.Range.FirstArrayLayer, 1u);
				EXPECT_FALSE(Attachment.bPassManagedTransition);
				EXPECT_TRUE(Attachment.bGraphBoundary);
				EXPECT_FALSE(Resolver.GetDepthStencilAttachment(Values.Depth));
				const auto Native = MakeRDGNativeAttachmentBinding(Attachment);
				EXPECT_EQ(Native.View->GetDesc().Range.FirstMip, 1u);
				EXPECT_EQ(Native.View->GetDesc().Range.FirstArrayLayer, 1u);
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget = Native.Layout;
				Native.BindColor(Pass, 0);
				EXPECT_EQ(Pass.ColorRenderTargetViews[0], Native.View.GetReference());
				EXPECT_EQ(Native.Layout.InitialAccess, ERHIAccess::ColorAttachmentReadWrite);
				EXPECT_EQ(Native.Layout.FinalAccess, ERHIAccess::ColorAttachmentReadWrite);
				EXPECT_DEATH({ Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.LoadAction = ERHIRenderTargetLoadAction::Load;
					Native.BindColor(Pass, 0); }, "does not match");
				++Calls;
			});
		// The resolver and lazy diagnostics consume the submission snapshot, even
		// if an escaped mutable pointer changes the original attachment field.
		Payload->Color = {};
		Builder.Execute(GetCommandList());

		EXPECT_EQ(Calls, 1u);
		const auto& Capture = Builder.Capture();
		ASSERT_EQ(Capture.Parameters.size(), 2u);
		EXPECT_EQ(Capture.Parameters[0].LoadAction, ERHIRenderTargetLoadAction::Clear);
		EXPECT_EQ(Capture.Parameters[0].StoreAction, ERHIRenderTargetStoreAction::Store);
		EXPECT_EQ(Capture.Parameters[0].Use, ERDGUse::Write);
		EXPECT_TRUE(Capture.Parameters[0].bDiscard);
		EXPECT_FALSE(Capture.Parameters[0].bPassManagedTransition);
		ASSERT_EQ(Builder.GetFinalBarriers().GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetFinalBarriers().GetTextureTransitions()[0].ExpectedBefore, ERHIAccess::ColorAttachmentReadWrite);
	}

	TEST_F(FRDGTests, RuntimeAttachmentLoadRetainsContentsAndDontCareStoreInvalidatesThem)
	{
		for (const auto Store : {ERHIRenderTargetStoreAction::Store, ERHIRenderTargetStoreAction::DontCare})
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true});
			const auto Handle = CreateTestTexture(Builder, "Color", MakeGraphTexture("Color"));
			for (uint32 Index = 0; Index < 2; ++Index)
			{
				auto Parameters = Builder.AllocParameters<FRuntimeAttachmentParameters>();
				Parameters->Color = FRDGColorAttachmentBinding{Handle, WholeColor(),
					Index == 0 ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load,
					Index == 0 ? Store : ERHIRenderTargetStoreAction::Store};
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, Index == 0 ? "Clear" : "Load",
					ERDGPassType::Graphics, Parameters);
				if (Index == 1) Builder.MarkPassRoot(Pass, "result");
			}
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			if (Store == ERHIRenderTargetStoreAction::Store)
			{
				ASSERT_TRUE(Result.has_value()) << Result.error();
				ASSERT_EQ(Builder.GetPasses().size(), 2u);
				EXPECT_EQ(Builder.GetPasses()[0].Name, "Clear");
				EXPECT_EQ(Builder.GetPasses()[1].Name, "Load");
			}
			else
			{
				ASSERT_FALSE(Result.has_value());
				EXPECT_TRUE(Result.error().contains("resource producer missing"));
			}
		}
	}

	TEST_F(FRDGTests, RuntimeAttachmentRejectsUnrepresentableRangesAndPoliciesBeforeCulling)
	{
		for (uint32 Case = 0; Case < 4; ++Case)
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true});
			const auto Handle = CreateTestTexture(Builder, "Dead", MakeGraphTexture("Dead", 2));
			auto Parameters = Builder.AllocParameters<FRuntimeAttachmentParameters>();
			Parameters->Color = FRDGColorAttachmentBinding{Handle, WholeColor(), ERHIRenderTargetLoadAction::Clear};
			if (Case == 0) Parameters->Color.Range.NumMips = 2;
			if (Case == 1) Parameters->Color.LoadAction = static_cast<ERHIRenderTargetLoadAction>(255);
			if (Case == 2) Parameters->Color.Access = ERHIAccess::GraphicsShaderRead;
			if (Case == 3) Parameters->Color.StoreAction = static_cast<ERHIRenderTargetStoreAction>(255);
			EXPECT_DEATH(FRDGBuilderTestAccessor::AddPass(Builder, "Dead", ERDGPassType::Graphics, Parameters), Case == 0 ? "texture range invalid" : "required access invalid");
		}
		EXPECT_FALSE(NormalizeRDGAttachment(ERHIAccess::GraphicsShaderRead,
			ERHIRenderTargetLoadAction::Load, ERHIRenderTargetStoreAction::Store));
	}

	TEST_F(FRDGTests, RuntimeDepthAttachmentPreservesConservativeAccessAndRejectsStencilIntent)
	{
		for (const auto Aspect : {ERHITextureAspect::Depth, ERHITextureAspect::Stencil,
			ERHITextureAspect::Depth | ERHITextureAspect::Stencil})
		{
			FRDGBuilder Builder;
			auto Depth = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Depth", 64, 64,
				EPixelFormat::D24S8).SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource));
			const auto Handle = Builder.RegisterExternalTexture(Depth, "Depth", ERHIAccess::DepthStencilReadWrite,
				ERHIAccess::DepthStencilReadWrite);
			auto Parameters = Builder.AllocParameters<FRuntimeAttachmentParameters>();
			Parameters->Depth = FRDGDepthStencilAttachmentBinding{Handle, {Aspect, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Load};
			auto Add = [&] {
				Builder.AddPass("Depth", ERDGPassType::Graphics, Parameters,
					[](FRHICommandListImmediate&, const FRuntimeAttachmentParameters& Values, const FRDGParameterResolver& Resolver) {
						const auto Attachment = Resolver.GetDepthStencilAttachment(Values.Depth);
						EXPECT_EQ(Attachment.Access, ERHIAccess::DepthStencilReadWrite);
						EXPECT_EQ(Attachment.LoadAction, ERHIRenderTargetLoadAction::Load);
						const auto Native = MakeRDGNativeAttachmentBinding(Attachment);
						FRHIRenderPassInfo Pass;
						Pass.RenderTargetLayout.bHasDepthStencil = true;
						Pass.RenderTargetLayout.DepthStencilAttachment = Native.Layout;
						Native.BindDepthStencil(Pass);
						EXPECT_EQ(Pass.DepthStencilRenderTargetView->GetDesc().Range.Aspects, ERHITextureAspect::Depth);
						EXPECT_DEATH({ const auto Copy = Values.Depth; Resolver.GetDepthStencilAttachment(Copy); }, "not declared");
					});
			};
			if (Aspect != ERHITextureAspect::Depth)
			{
				EXPECT_DEATH(Add(), "texture range");
				continue;
			}
			Add();
			Builder.Execute(GetCommandList());
		}
	}

	TEST_F(FRDGTests, ManyAliasReadsKeepExactRangesAndReportConflictingWriter)
	{
		struct FParameters
		{
			std::array<FRDGBufferAccess, 256> Reads;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{MakeRDGBufferAccessMetadata<FParameters, decltype(Reads)>("Reads", offsetof(FParameters, Reads))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>("AliasReads", Members);
				return &Metadata;
			}
		};
		for (bool bConflict : {false, true})
		{
			FRDGBuilder Graph;
			const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Aliases", 4096, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::UnorderedAccess));
			const auto Handle = Graph.RegisterExternalBuffer(Buffer, "Aliases", ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Graph.AllocParameters<FParameters>();
			for (uint32 Index = 0; Index < 256; ++Index)
				Parameters->Reads[Index] = {Handle, Index * 4, 2048, ERDGUse::Read,
					Index % 2 ? ERHIAccess::VertexBufferRead : ERHIAccess::GraphicsShaderRead};
			if (bConflict) Parameters->Reads.back() = {Handle, 1020, 2048, ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite};
			auto Add = [&] {
				return Graph.AddPass("Aliases", ERDGPassType::Graphics, Parameters,
					[](FRHICommandListImmediate&, const FParameters&, const FRDGParameterResolver&) {});
			};
			if (bConflict)
			{
				EXPECT_RDG_CHECK(Add(), R"(uses overlap.*field=AliasReads\.Reads\[255\])");
				continue;
			}
			Graph.MarkPassRoot(Add());
			const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
			ASSERT_TRUE(Result) << Result.error();
			const auto Capture = Graph.Capture();
			ASSERT_EQ(Capture.Uses.size(), 256u);
			EXPECT_EQ(Capture.Uses.back().BufferOffset, 1020u);
			EXPECT_EQ(Capture.Uses.back().BufferSize, 2048u);
			const auto Barriers = Graph.GetPasses()[0].Barriers.GetBufferTransitions();
			ASSERT_EQ(Barriers.size(), 1u);
			EXPECT_EQ(Barriers[0].RequiredAfter, ERHIAccess::GraphicsShaderRead | ERHIAccess::VertexBufferRead);
		}
	}

	TEST_F(FRDGTests, ComposedJoinDoesNotOwnTransientLayoutsAndCopiedBindingsDetachOnRebind)
	{
		const std::array Resources{FShaderParameterBinding{.Name = "Textures", .Type = ERHIBindingType::Texture, .ArraySize = 2, .bGraphResource = true}};
		auto Bindings = MakeTestShaderBindings(Resources);
		const auto* Layout = GetRDGParameterLayout<FComposedTextureArrayParameters>();
		std::weak_ptr<const uint8> Identity;
		std::weak_ptr<const std::vector<uint32>> ExpiredJoin;
		{
			auto Transient = BuildRDGParameterLayout(Layout->Metadata, Layout->Metadata->StructSize, Layout->Metadata->StructAlignment);
			ASSERT_TRUE(Transient);
			Identity = Transient->Identity;
			const auto Join = Bindings.GetRDGLayoutBindings(*Transient);
			ASSERT_TRUE(Join); ExpiredJoin = *Join;
		}
		EXPECT_TRUE(Identity.expired());
		const auto StableJoin = Bindings.GetRDGLayoutBindings(*Layout);
		ASSERT_TRUE(StableJoin);
		EXPECT_TRUE(ExpiredJoin.expired());
		auto Copy = Bindings;
		EXPECT_EQ(*Copy.GetRDGLayoutBindings(*Layout), *StableJoin);
		ASSERT_TRUE(Copy.Bind(nullptr, FShaderParameterMap{}));
		const auto Empty = Copy.GetRDGLayoutBindings(*Layout);
		ASSERT_TRUE(Empty); EXPECT_TRUE((*Empty)->empty());
		EXPECT_EQ(*Bindings.GetRDGLayoutBindings(*Layout), *StableJoin);
		EXPECT_EQ(Bindings.GetResources().size(), 1u);
	}

	TEST_F(FRDGTests, ComposedLayoutJoinIsProductLocalAndInvalidatedOnRebind)
	{
		const std::array Resources{FShaderParameterBinding{.Name = "Textures", .Type = ERHIBindingType::Texture, .ArraySize = 2, .bGraphResource = true}};
		auto Bindings = MakeTestShaderBindings(Resources);
		const auto* Layout = GetRDGParameterLayout<FComposedTextureArrayParameters>();
		const auto First = Bindings.GetRDGLayoutBindings(*Layout);
		ASSERT_TRUE(First) << First.error();
		EXPECT_EQ(*First, *Bindings.GetRDGLayoutBindings(*Layout));
		// Same metadata at a distinct immutable layout identity cannot reuse a join.
		const auto OtherLayout = BuildRDGParameterLayout(Layout->Metadata, Layout->Metadata->StructSize, Layout->Metadata->StructAlignment);
		ASSERT_TRUE(OtherLayout);
		const auto Other = Bindings.GetRDGLayoutBindings(*OtherLayout);
		ASSERT_TRUE(Other); EXPECT_NE(*First, *Other); EXPECT_EQ(**First, **Other);
		auto Relocated = Resources; Relocated[0].BindingIndex = 37;
		auto OtherProduct = MakeTestShaderBindings(Relocated);
		ASSERT_TRUE(OtherProduct.GetRDGLayoutBindings(*Layout));
		EXPECT_EQ(OtherProduct.GetResources()[0].BindingIndex, 37u);
		EXPECT_EQ(Bindings.GetResources()[0].BindingIndex, 0u);
		// Rebinding a product clears successful and failed joins alike.
		auto Wrong = Resources; Wrong[0].ArraySize = 1;
		Bindings = MakeTestShaderBindings(Wrong);
		EXPECT_FALSE(Bindings.GetRDGLayoutBindings(*Layout));
		ASSERT_TRUE(Bindings.Bind(nullptr, FShaderParameterMap{}));
		const auto Cleared = Bindings.GetRDGLayoutBindings(*Layout);
		ASSERT_TRUE(Cleared); EXPECT_TRUE((*Cleared)->empty());
		Bindings = MakeTestShaderBindings(Resources);
		EXPECT_TRUE(Bindings.GetRDGLayoutBindings(*Layout));
	}

	TEST_F(FRDGTests, CompatibleBufferReadsMergeAccessAndKeepDeclarationRanges)
	{
		for (uint32 Variant = 0; Variant < 5; ++Variant)
		{
			SCOPED_TRACE(Variant);
			FRDGBuilder Graph;
			const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("SharedRead", 64, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource
				| EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::UnorderedAccess));
			const auto Handle = Graph.RegisterExternalBuffer(Buffer, "SharedRead",
				ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Graph.AllocParameters<FNestedInstanceAccessParameters>();
			Parameters->Inputs[0].Buffer = FRDGBufferAccess{Handle, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
			const uint64 Offset = Variant == 1 ? 16 : Variant == 4 ? 64 : 0;
			const uint64 Size = Variant == 1 ? 32 : 64;
			const auto Access = Variant == 2 ? ERHIAccess::VertexBufferRead
				: Variant == 3 ? ERHIAccess::GraphicsShaderReadWrite : ERHIAccess::GraphicsShaderRead;
			Parameters->Inputs[1].Buffer = FRDGBufferAccess{Handle, Offset, Size,
				Variant == 3 ? ERDGUse::Write : ERDGUse::Read, Access};
			auto Add = [&] {
				return Graph.AddPass("Read", ERDGPassType::Graphics, Parameters,
					[](FRHICommandListImmediate&, const FNestedInstanceAccessParameters&, const FRDGParameterResolver&) {});
			};
			if (Variant >= 3)
			{
				if (Variant == 3)
					EXPECT_RDG_CHECK(Add(), R"(uses overlap.*Inputs\[1\]\.Buffer.*other-field=.*Inputs\[0\]\.Buffer)");
				else
					EXPECT_DEATH(Add(), R"(buffer range invalid.*Inputs\[1\]\.Buffer)");
				continue;
			}
			Graph.MarkPassRoot(Add());
			const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
			ASSERT_TRUE(Result) << Result.error();
			const auto Capture = Graph.Capture();
			ASSERT_EQ(Capture.Uses.size(), 2u);
			EXPECT_EQ(Capture.Uses[1].BufferOffset, Offset);
			EXPECT_EQ(Capture.Uses[1].BufferSize, Size);
			const auto Transitions = Graph.GetPasses()[0].Barriers.GetBufferTransitions();
			ASSERT_EQ(Transitions.size(), 1u);
			EXPECT_EQ(Transitions[0].RequiredAfter, ERHIAccess::GraphicsShaderRead | Access);
		}
	}

	TEST_F(FRDGTests, InstanceAccessSharesLayoutAcrossDomainsAndResolvesExactMembers)
	{
		const auto* Layout = GetRDGParameterLayout<FInstanceAccessParameters>();
		ASSERT_NE(Layout, nullptr);
		EXPECT_EQ(Layout->TextureElements.size(), 2u);
		EXPECT_EQ(Layout->BufferElements.size(), 1u);
		for (const auto Domain : {ERDGPassType::Graphics, ERDGPassType::Compute, ERDGPassType::Copy})
		{
			const auto Access = Domain == ERDGPassType::Graphics ? ERHIAccess::GraphicsShaderRead
				: Domain == ERDGPassType::Compute ? ERHIAccess::ComputeShaderRead : ERHIAccess::TransferRead;
			auto Texture = MakeGraphTexture("Instance", 2);
			auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Buffer", 256, 4, EBufferUsageFlags::UnorderedAccess));
			FRDGBuilder Builder;
			const auto Handle = Builder.RegisterExternalTexture(Texture, "Instance", Access, Access);
			const auto BufferHandle = Builder.RegisterExternalBuffer(Buffer, "Buffer", Access, Access);
			auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
			Parameters->Textures[1] = FRDGTextureAccess{Handle, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, Access};
			Parameters->Buffer = FRDGBufferAccess{BufferHandle, 32, 128, ERDGUse::Read, Access};
			uint32 Calls = 0;
			Builder.AddPass("Instance", Domain, Parameters,
				[&](FRHICommandListImmediate&, const FInstanceAccessParameters& Values, const FRDGParameterResolver& Resolver) {
					EXPECT_EQ(Resolver.GetTexture(Values.Textures[0]), nullptr);
					EXPECT_EQ(Resolver.GetTexture(Values.Textures[1]), Texture.GetReference());
					EXPECT_EQ(Resolver.GetBuffer(Values.Buffer), Buffer.GetReference());
					++Calls;
				});
			Builder.Execute(GetCommandList());

			EXPECT_EQ(Calls, 1u);
			const auto& Capture = Builder.Capture();
			ASSERT_EQ(Capture.Parameters.size(), 3u);
			EXPECT_FALSE(Capture.Parameters[0].bPresent);
			EXPECT_EQ(Capture.Parameters[1].Access, Access);
			EXPECT_EQ(Capture.Parameters[1].TextureRange.FirstMip, 1u);
			EXPECT_EQ(Capture.Parameters[2].BufferOffset, 32u);
			EXPECT_EQ(Capture.Parameters[2].BufferSize, 128u);
			EXPECT_EQ(GetRDGParameterLayout<FInstanceAccessParameters>(), Layout);
		}
	}

	TEST_F(FRDGTests, InstanceAccessFreezesNestedOptionalArrayDeclarationsAtSubmission)
	{
		FRDGBuilder Builder;
		const auto Handle = Builder.RegisterExternalTexture(MakeGraphTexture("Frozen", 2), "Frozen",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		auto Parameters = Builder.AllocParameters<FNestedInstanceAccessParameters>();
		Parameters->Inputs[1].Textures[1] = FRDGTextureAccess{Handle,
			{ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead};
		auto* Payload = &Parameters.Get();
		FRDGBuilderTestAccessor::AddPass(Builder, "Frozen", ERDGPassType::Compute, Parameters);
		// Change all runtime authority before compilation, not just after Capture.
		Payload->Inputs[1].Textures[1].Access = ERHIAccess::None;
		Payload->Inputs[1].Textures[1].Range.FirstMip = 99;
		Payload->Inputs[0].Textures[0] = Payload->Inputs[1].Textures[1];
		Payload->Inputs[1].Textures[1] = {};
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto& Capture = Builder.Capture();
		ASSERT_EQ(Capture.Parameters.size(), 6u);
		EXPECT_FALSE(Capture.Parameters[0].bPresent);
		EXPECT_TRUE(Capture.Parameters[4].bPresent);
		EXPECT_EQ(Capture.Parameters[4].FieldPath, "FNestedInstanceAccessParameters.Inputs[1].Textures[1]");
		EXPECT_EQ(Capture.Parameters[4].Access, ERHIAccess::ComputeShaderRead);
		EXPECT_EQ(Capture.Parameters[4].TextureRange.FirstMip, 1u);
	}

	TEST_F(FRDGTests, InstanceAccessRejectsMalformedDeclarationsEvenWhenPassWouldBeCulled)
	{
		struct FCase { ERDGUse Use; ERHIAccess Access; bool bDiscard; std::string_view Error; };
		const std::array Cases{
			FCase{ERDGUse::Read, ERHIAccess::None, false, "required access invalid"},
			FCase{ERDGUse::Read, ERHIAccess::VertexBufferRead, false, "required access invalid"},
			FCase{ERDGUse::ReadWrite, ERHIAccess::GraphicsShaderReadWrite | ERHIAccess::GraphicsShaderRead, false, "required access invalid"},
			FCase{ERDGUse::ReadWrite, ERHIAccess::DepthStencilReadWrite, false, "required access invalid"},
			FCase{ERDGUse::Read, ERHIAccess::ComputeShaderRead, false, "pass access incompatible"},
			FCase{ERDGUse::Read, ERHIAccess::GraphicsShaderReadWrite, false, "use access mismatch"},
			FCase{ERDGUse::Write, ERHIAccess::GraphicsShaderRead, false, "use access mismatch"},
			FCase{ERDGUse::ReadWrite, ERHIAccess::GraphicsShaderRead, false, "use access mismatch"},
			FCase{ERDGUse::Read, ERHIAccess::GraphicsShaderRead, true, "read discard invalid"},
			FCase{static_cast<ERDGUse>(255), ERHIAccess::GraphicsShaderRead, false, "use access mismatch"}};
		for (const auto& Case : Cases)
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true});
			const auto Handle = CreateTestTexture(Builder, "Dead", MakeGraphTexture("Dead"));
			auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
			Parameters->Textures[0] = FRDGTextureAccess{Handle, WholeColor(), Case.Use, Case.Access, Case.bDiscard};
			auto Declare = [&] { FRDGBuilderTestAccessor::AddPass(Builder, "Dead", ERDGPassType::Graphics, Parameters); };
			if (Case.Access == ERHIAccess::None)
				EXPECT_DEATH(Declare(), "required access invalid");
			else
				EXPECT_RDG_CHECK(Declare(), std::string(Case.Error));
		}
	}

	TEST_F(FRDGTests, InstanceShaderDecorationCannotWidenDeclaredAccess)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Handle = CreateTestTexture(Builder, "Dead", MakeGraphTexture("Dead"));
		auto Parameters = Builder.AllocParameters<FInstanceShaderAccessParameters>();
		ASSERT_TRUE(Parameters);
		Parameters->Texture = {Handle, WholeColor(), ERDGUse::Read, ERHIAccess::TransferRead};
		EXPECT_RDG_CHECK(FRDGBuilderTestAccessor::AddPass(Builder, "Dead", ERDGPassType::Copy, Parameters), "use access mismatch");
	}

	TEST_F(FRDGTests, InstanceAccessPreservesDiscardVersioningAndDeclarationOrder)
	{
		for (const bool bDiscard : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true});
			const auto Handle = CreateTestTexture(Builder, "Versioned", MakeGraphTexture("Versioned"));
			for (const auto* Name : {"First", "Second"})
			{
				auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
				const bool bFirst = std::string_view(Name) == "First";
				Parameters->Textures[0] = FRDGTextureAccess{Handle, WholeColor(), ERDGUse::ReadWrite,
					ERHIAccess::ComputeShaderReadWrite, bFirst || bDiscard};
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, Name, ERDGPassType::Compute, Parameters);
				if (!bFirst) Builder.MarkPassRoot(Pass, "result");
			}
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			ASSERT_EQ(Builder.GetPasses().size(), bDiscard ? 1u : 2u);
			EXPECT_EQ(Builder.GetPasses().back().Name, "Second");
			if (!bDiscard) EXPECT_EQ(Builder.GetPasses().front().Name, "First");
			EXPECT_EQ(Builder.GetCullingDecisions().front().bCulled, bDiscard);
		}
	}

	TEST_F(FRDGTests, InstanceAccessRejectsExactRangeOverflowAndForeignHandles)
	{
		for (uint32 Case = 0; Case < 4; ++Case)
		{
			FRDGBuilder Builder, Other;
			Builder.Configure({.bEnablePassCulling = true});
			auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
			if (Case < 2)
			{
				const auto Handle = CreateTestTexture(Case == 1 ? Other : Builder, "Texture", MakeGraphTexture("Texture"));
				Parameters->Textures[0] = FRDGTextureAccess{Handle,
					{ERHITextureAspect::Color, Case == 0 ? 1u : 0u, 1, 0, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead};
			}
			else
			{
				auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Buffer", 64, 4, EBufferUsageFlags::UnorderedAccess));
				const auto Handle = Builder.RegisterExternalBuffer(Buffer, "Buffer", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
				Parameters->Buffer = FRDGBufferAccess{Handle, 32,
					Case == 2 ? 33u : 0u, ERDGUse::Read, ERHIAccess::ComputeShaderRead};
			}
			EXPECT_DEATH(FRDGBuilderTestAccessor::AddPass(Builder, "Dead", ERDGPassType::Compute, Parameters), Case == 0 ? "texture range invalid" : Case == 1 ? "resource handle invalid" : "buffer range invalid");
		}
	}

	TEST_F(FRDGTests, InstanceShaderAccessSubmitsExactTextureView)
	{
		FRDGBuilder Builder;
		const auto Handle = Builder.RegisterExternalTexture(MakeGraphTexture("Sampled", 2), "Sampled",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Buffer", 256, 4, EBufferUsageFlags::StructuredBuffer));
		const auto BufferHandle = Builder.RegisterExternalBuffer(Buffer, "Buffer",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FInstanceShaderAccessParameters>();
		Parameters->Texture = {Handle, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
		Parameters->Buffer = FRDGBufferAccess{BufferHandle, 32, 128, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
		uint32 Calls = 0;
		Builder.AddPass("Sampled", ERDGPassType::Graphics, Parameters,
			[&](FRHICommandListImmediate& Commands, const FInstanceShaderAccessParameters& Values, const FRDGParameterResolver&) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
				const std::array Bindings{FShaderParameterBinding{
					.Name = "Texture", .Type = ERHIBindingType::Texture, .bGraphResource = true},
					FShaderParameterBinding{.Name = "Buffer", .BindingIndex = 1,
						.Type = ERHIBindingType::StorageBuffer, .bGraphResource = true}};
				SetRDGShaderParametersImpl(Commands, Shader.GetReference(), "FInstanceFixture",
					EShaderFrequency::Fragment, MakeTestShaderBindings(Bindings), Values.GetRDGParametersMetadata(), nullptr, &Values);
				EXPECT_GT(Commands.GetNumRecordedCommands(), 0u);
				++Calls;
			});
		Builder.Execute(GetCommandList());

		EXPECT_EQ(Calls, 1u);
	}

	TEST_F(FRDGTests, InstanceAccessMatchesStaticDeclarationAndRejectsCopiedResolverMember)
	{
		auto Capture = [](bool bDynamic) {
			FRDGBuilder Builder;
			const auto Handle = Builder.RegisterExternalTexture(MakeGraphTexture("Input"), "Input",
				ERHIAccess::TransferRead, ERHIAccess::TransferRead);
			if (bDynamic)
			{
				auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
				Parameters->Textures[0] = FRDGTextureAccess{Handle, WholeColor(), ERDGUse::Read, ERHIAccess::TransferRead};
				FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Copy, Parameters);
			}
			else
			{
				auto Parameters = Builder.AllocParameters<FCopyResolutionParameters>();
				Parameters->Texture = {Handle, WholeColor()};
				FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Copy, Parameters);
			}
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_TRUE(Result.has_value());
			return Builder.Capture().ExecutionPlan;
		};
		EXPECT_EQ(Capture(false), Capture(true));
		FRDGBuilder Builder;
		const auto Handle = Builder.RegisterExternalTexture(MakeGraphTexture("Input"), "Input",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
		Parameters->Textures[0] = FRDGTextureAccess{Handle, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
		Builder.AddPass("Copied", ERDGPassType::Graphics, Parameters,
			[](FRHICommandListImmediate&, const FInstanceAccessParameters& Values, const FRDGParameterResolver& Resolver) {
				const auto Copy = Values.Textures[0];
				Resolver.GetTexture(Copy);
			});
		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())), "not declared");
	}

	TEST_F(FRDGTests, ExecuteConsumesEmptyManualParameterizedAndTypedGraphs)
	{
		for (int Shape = 0; Shape < 4; ++Shape)
		{
			int Calls = 0;
			FRDGBuilder Builder;
			EXPECT_EQ(Builder.GetState(), ERDGBuilderState::Building);
			EXPECT_FALSE(Builder.Capture().bCompiled);
			EXPECT_TRUE(Builder.GetPasses().empty());
			if (Shape == 1)
				FRDGBuilderTestAccessor::AddPass(Builder, "Manual", ERDGPassType::Copy,
					[&](FRHICommandListImmediate&, const FRDGPassResources&) { ++Calls; });
			if (Shape == 2)
			{
				auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();
				Parameters->Completion = {Builder.CreateToken("Done")};
				const auto* Submitted = &Parameters.Get();
				Builder.AddPass("Parameterized", ERDGPassType::Copy, Parameters,
					[&, Submitted](FRHICommandListImmediate&, const FNestedGraphParameters& Values,
						const FRDGParameterResolver&) { EXPECT_EQ(&Values, Submitted); ++Calls; });
			}
			if (Shape == 3)
			{
				const auto Value = Builder.CreateValue<int>("Value", "int", 0);
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Typed", ERDGPassType::Copy,
					[&, Value](FRHICommandListImmediate&, const FRDGPassResources& Resources) {
						Resources.WriteValue(Value) = 42;
						++Calls;
					});
				FRDGBuilderTestAccessor::UseValue(Builder, Pass, Value, ERDGUse::Write);
			}
			Builder.Execute(GetCommandList());
			EXPECT_EQ(Builder.GetState(), ERDGBuilderState::Recorded);
			const auto Capture = Builder.Capture();
			EXPECT_DEATH(Builder.Execute(GetCommandList()), "Building state");
			EXPECT_EQ(Calls, Shape == 0 ? 0 : 1);
			EXPECT_EQ(Builder.GetStatistics().ExecuteMicroseconds, Capture.Statistics.ExecuteMicroseconds);
		}
	}


	TEST_F(FRDGTests, PhaseTimingsSeparatePreparationRecordingAndFailedCompilation)
	{
		for (bool FailAllocation : {false, true})
		{
			FRDGBuilder Builder;
			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "TimedBuffer");
			int Calls = 0;
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "TimedPass", ERDGPassType::Compute,
				[&](FRHICommandListImmediate&, const FRDGPassResources&) {
					++Calls;
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				});
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64,
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			FTestRDGAllocator Allocator;
			Allocator.bFail = FailAllocation;
			Allocator.OnAllocate = [] { std::this_thread::sleep_for(std::chrono::milliseconds(2)); };

			if (FailAllocation)
			{
				EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "allocation");
				continue;
			}
			Builder.Execute(GetCommandList(), &Allocator);
			const auto Stats = Builder.GetStatistics();
			EXPECT_GE(Stats.Phases.PreparationMicroseconds, 1000u);
			EXPECT_GE(Stats.Phases.RecordingMicroseconds, 1000u);
			EXPECT_EQ(Calls, 1);
			EXPECT_GE(Stats.ExecuteMicroseconds,
				Stats.Phases.PreparationMicroseconds + Stats.Phases.RecordingMicroseconds);
			EXPECT_GE(Stats.CompileMicroseconds, Stats.Phases.ValidationMicroseconds
				+ Stats.Phases.RangeMicroseconds + Stats.Phases.DependencyMicroseconds
				+ Stats.Phases.CullingMicroseconds + Stats.Phases.PlanMicroseconds);
			EXPECT_EQ(Builder.Capture().Statistics.Phases.PreparationMicroseconds,
				Stats.Phases.PreparationMicroseconds);
			EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "Building state");
			EXPECT_EQ(Builder.GetStatistics().Phases.RecordingMicroseconds, Stats.Phases.RecordingMicroseconds);
		}
		FRDGBuilder Invalid;
		Invalid.CreateValue<int>("Unwritten", "int", 0);
		EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Invalid));
		const auto Stats = Invalid.GetStatistics();
		EXPECT_GE(Stats.CompileMicroseconds, Stats.Phases.ValidationMicroseconds);
		EXPECT_EQ(Stats.Phases.RangeMicroseconds, 0u);
		EXPECT_EQ(Stats.Phases.DependencyMicroseconds, 0u);
		EXPECT_EQ(Stats.Phases.CullingMicroseconds, 0u);
		EXPECT_EQ(Stats.Phases.PlanMicroseconds, 0u);
		EXPECT_EQ(Stats.ExecuteMicroseconds, 0u);
		EXPECT_FALSE(Invalid.Capture().bCompiled);
	}

	TEST_F(FRDGTests, StorageConstructorReentryConsumesWithoutRecordingIncompleteValues)
	{
		struct FReentrantValue
		{
			FReentrantValue(FRDGBuilder& Builder, FRHICommandListImmediate& Commands,
				int& InDestructions) : Destructions(InDestructions)
			{
				Builder.Execute(Commands);
			}
			~FReentrantValue() { ++Destructions; }
			int& Destructions;
		};
		int Destructions = 0;
		int Calls = 0;
		{
			FRDGBuilder Builder;
			FRDGBuilderTestAccessor::AddPass(Builder, "MustNotRun", ERDGPassType::Copy,
				[&](FRHICommandListImmediate&, const FRDGPassResources&) { ++Calls; });
			EXPECT_DEATH(Builder.CreateValue<FReentrantValue>("Reentrant", "constructor", Builder, GetCommandList(), Destructions), "storage");
		}
	}


	TEST_F(FRDGTests, CompileOnlyEvidenceSealsWithoutExecutableOwnership)
	{
		FRDGBuilder Builder;
		FRDGBuilderTestAccessor::AddPass(Builder, "Diagnostic", ERDGPassType::Copy);
		const auto Evidence = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Evidence.has_value()) << Evidence.error();
		EXPECT_TRUE(Builder.Capture().bCompiled);
		EXPECT_DEATH(Builder.Execute(GetCommandList()), "Building state");
		EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Builder).has_value());
	}

	TEST_F(FRDGTests, QueuedTextureUploadsOwnPitchedCubeSourcesAndTransitionToCompute)
	{
		FTextureUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		const uint64 BeforeBytes = GetBufferUploadStats().LiveBytes;
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 1, 1, 2, 1};
		{
			FRDGBuilder Builder;
			const auto Texture = Builder.CreateTexture({.Texture =
				FRHITextureCreateDesc::CreateCube("UploadCube").SetExtent(4)
					.SetFormat(EPixelFormat::R8_UNORM).SetNumMips(2)
					.SetFlags(ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::ShaderResource)}, "Cube");
			FByteBuffer Source(16);
			for (size_t Index = 0; Index < Source.size(); ++Index) Source[Index] = std::byte(Index);
			Builder.QueueTextureUpload(Texture, 1, 2, {0, 0, 1, 1, 2, 2}, 4, Source);
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, BeforeBytes + 4);
			std::fill(Source.begin(), Source.end(), std::byte{99});
			auto Params = Builder.AllocParameters<FInstanceAccessParameters>();
			Params->Textures[0] = FRDGTextureAccess{Texture, Range, ERDGUse::Read,
				ERHIAccess::ComputeShaderRead, false};
			Builder.AddPass("ComputeConsumer", ERDGPassType::Compute, Params,
				[](FRHICommandList&, const FInstanceAccessParameters&, const FRDGParameterResolver&) {});
			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

			EXPECT_EQ(GetBufferUploadStats().LiveBytes, BeforeBytes + 4);
			const auto Capture = Builder.Capture();
			ASSERT_EQ(Capture.Uses.size(), 2u);
			EXPECT_EQ(Capture.Uses[0].TextureRange, Range);
			EXPECT_TRUE(Capture.Uses[0].bDiscard);
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, BeforeBytes + 4);
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 1u);
		EXPECT_EQ(Context.Uploads[0].Mip, 1u);
		EXPECT_EQ(Context.Uploads[0].Layer, 2u);
		EXPECT_EQ(Context.Uploads[0].Data,
			(FByteBuffer{std::byte{5}, std::byte{6}, std::byte{9}, std::byte{10}}));
		ASSERT_EQ(Context.TextureBatches.size(), 2u);
		EXPECT_EQ(Context.TextureBatches[0][0].Range, Range);
		EXPECT_EQ(Context.TextureBatches[0][0].RequiredAfter, ERHIAccess::TransferWrite);
		EXPECT_EQ(Context.TextureBatches[1][0].ExpectedBefore, ERHIAccess::TransferWrite);
		EXPECT_EQ(Context.TextureBatches[1][0].RequiredAfter, ERHIAccess::ComputeShaderRead);
	}

	TEST_F(FRDGTests, QueuedVolumePatchRetainsItsInitialProducerWhenCulling)
	{
		FTextureUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Texture = Builder.CreateTexture({.Texture =
			FRHITextureCreateDesc::Create3D("Volume").SetExtent(2, 2).SetDepth(2)
				.SetFormat(EPixelFormat::R8_UNORM).SetFlags(ETextureCreateFlags::DestinationCopy)}, "Volume");
		FByteBuffer Source(40, std::byte{99});
		for (const size_t Index : {17u, 18u, 21u, 22u, 29u, 30u, 33u, 34u})
			Source[Index] = std::byte{7};
		Builder.QueueTextureUpload(Texture, 0, {0, 0, 0, 1, 1, 1, 2, 2, 2}, 4, 12, Source);
		std::fill(Source.begin(), Source.end(), std::byte{0});
		const auto Patch = Builder.QueueTextureUpload(Texture, 0,
			{1, 1, 1, 0, 0, 0, 1, 1, 1}, 1, 1, FByteBuffer{std::byte{9}});
		Builder.MarkPassRoot(Patch);
		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 2u);
		EXPECT_EQ(Context.Uploads[0].Data, FByteBuffer(8, std::byte{7}));
		EXPECT_EQ(Context.Uploads[1].Data, FByteBuffer{std::byte{9}});
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Uses.size(), 2u);
		EXPECT_EQ(Capture.Uses[1].Use, ERDGUse::ReadWrite);
		EXPECT_FALSE(Capture.Uses[1].bDiscard);
	}

	TEST_F(FRDGTests, QueuedCompressedTextureUploadPacksSourceBlocks)
	{
		FTextureUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		FRDGBuilder Builder;
		const auto Texture = Builder.CreateTexture({.Texture =
			FRHITextureCreateDesc::Create2D("Compressed", 8, 8, EPixelFormat::BC7_UNORM)
				.SetFlags(ETextureCreateFlags::DestinationCopy)}, "Compressed");
		FByteBuffer Source(144, std::byte{99});
		FByteBuffer Expected(64);
		for (size_t Index = 0; Index < Expected.size(); ++Index)
		{
			Expected[Index] = std::byte(Index);
			Source[64 + (Index / 32) * 48 + Index % 32] = Expected[Index];
		}
		Builder.QueueTextureUpload(Texture, 0, 0, {0, 0, 4, 4, 8, 8}, 48, Source);
		std::fill(Source.begin(), Source.end(), std::byte{0});
		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 1u);
		EXPECT_EQ(Context.Uploads[0].Data, Expected);
	}

	TEST_F(FRDGTests, QueuedTexturePatchRequiresExistingContents)
	{
		FRDGBuilder Builder;
		const auto Texture = Builder.CreateTexture({.Texture =
			FRHITextureCreateDesc::Create2D("Patch", 2, 2, EPixelFormat::R8_UNORM)
				.SetFlags(ETextureCreateFlags::DestinationCopy)}, "Patch");
		Builder.QueueTextureUpload(Texture, 0, 0, {0, 0, 0, 0, 1, 1}, 1, FByteBuffer(1));
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_FALSE(Result.has_value());
		EXPECT_NE(Result.error().find("resource producer missing"), std::string::npos);
	}

	TEST_F(FRDGTests, QueuedTextureUploadsRejectInvalidRegionsSourcesAndHandles)
	{
		for (uint32 Case = 0; Case < 5; ++Case)
		{
			SCOPED_TRACE(Case);
			FRDGBuilder Builder;
			const auto Texture = Builder.CreateTexture({.Texture =
				FRHITextureCreateDesc::Create2D("Invalid", 2, 2, EPixelFormat::R8_UNORM)
					.SetFlags(Case == 3 ? ETextureCreateFlags::ShaderResource : ETextureCreateFlags::DestinationCopy)}, "Invalid");
			EXPECT_DEATH(Builder.QueueTextureUpload(Case == 4 ? FRDGTextureRef{} : Texture, Case == 0 ? 1 : 0, 0,
				{0, 0, 0, 0, 2, 2}, Case == 1 ? 1 : 2, FByteBuffer(Case == 2 ? 3 : 4)),
				Case == 4 ? "resource handle invalid" : Case == 3 ? "required access invalid" : "texture range invalid");
		}
	}

	TEST_F(FRDGTests, QueuedBufferUploadsCopySourcesAndDeclareExactRanges)
	{
		FUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		FRDGBuilder Builder;
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			16, 4, EBufferUsageFlags::DestinationCopy
				| EBufferUsageFlags::UnorderedAccess)}, "UploadTarget");
		std::array<std::byte, 4> Source{
			std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
		Builder.QueueBufferUpload(Buffer, 0, Source);
		Builder.QueueBufferUploadOwned(Buffer, 8,
			FByteBuffer{std::byte{5}, std::byte{6}});
		std::fill(Source.begin(), Source.end(), std::byte{9});

		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 2u);
		EXPECT_EQ(Context.Uploads[0].Offset, 0u);
		EXPECT_EQ(Context.Uploads[0].Data,
			(FByteBuffer{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}}));
		EXPECT_EQ(Context.Uploads[1].Offset, 8u);
		EXPECT_EQ(Context.Uploads[1].Data,
			(FByteBuffer{std::byte{5}, std::byte{6}}));
		ASSERT_FALSE(Context.BufferBatches.empty());
		EXPECT_EQ(Context.BufferBatches.front().front().RequiredAfter,
			ERHIAccess::TransferWrite);
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Uses.size(), 2u);
		EXPECT_EQ(Capture.Uses[0].BufferOffset, 0u);
		EXPECT_EQ(Capture.Uses[0].BufferSize, 4u);
		EXPECT_EQ(Capture.Uses[1].BufferOffset, 8u);
		EXPECT_EQ(Capture.Uses[1].BufferSize, 2u);
	}

	TEST_F(FRDGTests, QueuedUploadsTransferSourceOwnershipWithoutCpuShadows)
	{
		for (int Index = 0; Index < 3; ++Index)
		{
			std::vector<FRHIResource*> Pending;
			FRHIResource::GatherResourcesToDelete(Pending);
			FRHIResource::DeleteResources(Pending);
		}
		ASSERT_EQ(GetBufferUploadStats().LiveBytes, 0u);
		constexpr uint32 Size = 64;
		FUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		{
			FRDGBuilder Graph;
			const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc(Size, 4, EBufferUsageFlags::DestinationCopy)};
			Graph.QueueBufferUploadOwned(Graph.CreateBuffer(Desc, "SharedUpload"), 0, FByteBuffer(Size));
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Size);
			Graph.QueueBufferUploadOwned(Graph.CreateBuffer(Desc, "AdditionalUpload"), 0, FByteBuffer(4));
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Size + 4u);
			Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
			// Recording transfers the source owners without copying their bytes.
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Size + 4u);
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Size + 4u);
		Executor.Submit({}, ERHISubmitFlags::None);
		Executor.CreateFence().Wait();
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, 0u);
		std::vector<FRHIResource*> Pending;
		FRHIResource::GatherResourcesToDelete(Pending);
		FRHIResource::DeleteResources(Pending);
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, 0u);
	}

	TEST_F(FRDGTests, QueuedUploadsBatchWithinBoundsAndOwnReplayData)
	{
		const std::array<std::vector<uint32>, 3> Cases{
			std::vector<uint32>{16, 16, 16}, std::vector<uint32>(65, 16),
			std::vector<uint32>{9 * 1024 * 1024, 8 * 1024 * 1024}};
		for (const bool bThreaded : {false, true})
		for (size_t Case = 0; Case < Cases.size(); ++Case)
		{
			SCOPED_TRACE(std::format("threaded={} case={}", bThreaded, Case));
			FUploadRecordingContext Context;
			FRHIThread Thread;
			if (bThreaded) ASSERT_TRUE(Thread.Start());
			auto Executor = bThreaded
				? std::make_unique<FRHICommandListExecutor>(Context, Thread)
				: std::make_unique<FRHICommandListExecutor>(Context);
			{
				FTestRDGAllocator Allocator;
				FRDGBuilder Builder;
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					*std::ranges::max_element(Cases[Case]), 4, EBufferUsageFlags::DestinationCopy)}, "BatchTarget");
				for (size_t Index = 0; Index < Cases[Case].size(); ++Index)
					Builder.QueueBufferUploadOwned(Buffer, 0,
						FByteBuffer(Cases[Case][Index], static_cast<std::byte>(Index + 1)));
				Builder.Execute(Executor->GetImmediateCommandList(), &Allocator);

				EXPECT_EQ(Builder.Capture().Passes.size(), Cases[Case].size());
				EXPECT_EQ(Executor->GetStats().PendingBatchCount, Case == 0 ? 1u : 2u);
				EXPECT_TRUE(Context.Uploads.empty());
			}
			// Graph source owners are gone before replay, including overlapping updates.
			Executor->Submit({}, ERHISubmitFlags::None);
			Executor->CreateFence().Wait();
			ASSERT_EQ(Context.Uploads.size(), Cases[Case].size());
			for (size_t Index = 0; Index < Context.Uploads.size(); ++Index)
			{
				EXPECT_EQ(Context.Uploads[Index].Data.size(), Cases[Case][Index]);
				EXPECT_TRUE(std::ranges::all_of(Context.Uploads[Index].Data,
					[Index](std::byte Value) { return Value == static_cast<std::byte>(Index + 1); }));
			}
		}
	}

	TEST_F(FRDGTests, QueuedUploadBatchingPreservesCullingAndInterveningCallbacks)
	{
		FUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc(16, 4, EBufferUsageFlags::DestinationCopy)};
		const auto Live = Builder.CreateBuffer(Desc, "Live");
		const auto Dead = Builder.CreateBuffer(Desc, "Dead");
		const auto First = Builder.QueueBufferUploadOwned(Live, 0, FByteBuffer(16, std::byte{1}));
		Builder.QueueBufferUploadOwned(Dead, 0, FByteBuffer(16, std::byte{99}));
		size_t ObservedUploads = 0;
		const auto Observe = FRDGBuilderTestAccessor::AddPass(Builder, "Observe", ERDGPassType::Copy,
			[&](FRHICommandListImmediate& Commands, const FRDGPassResources&) {
				Commands.EnqueueLambda([&] { ObservedUploads = Context.Uploads.size(); });
			});
		const auto Second = Builder.QueueBufferUploadOwned(Live, 0, FByteBuffer(16, std::byte{2}));
		const auto Third = Builder.QueueBufferUploadOwned(Live, 0, FByteBuffer(16, std::byte{3}));
		EXPECT_NE(First, Second);
		EXPECT_NE(Second, Third);
		Builder.AddPassDependency(First, Observe);
		Builder.AddPassDependency(Observe, Second);
		Builder.MarkPassRoot(First);
		Builder.MarkPassRoot(Second);
		Builder.MarkPassRoot(Third);
		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

		EXPECT_EQ(Executor.GetStats().PendingBatchCount, 3u);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(ObservedUploads, 1u);
		ASSERT_EQ(Context.Uploads.size(), 3u);
		for (size_t Index = 0; Index < 3; ++Index)
			EXPECT_EQ(Context.Uploads[Index].Data.front(), static_cast<std::byte>(Index + 1));
	}

	TEST_F(FRDGTests, BufferUploadSeparatesOwnedRecordingGroups)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		FUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		FRDGBuilder Builder;
		std::vector<size_t> Replay;
		auto AddObserver = [&] {
			Builder.AddPass("Observer", ERDGPassType::Copy, Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
				[&](FRHICommandList& Commands, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
					Commands.EnqueueLambda([&] { Replay.push_back(Context.Uploads.size()); });
				});
		};
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(16, 4, EBufferUsageFlags::DestinationCopy)}, "Upload");
		AddObserver();
		Builder.QueueBufferUploadOwned(Buffer, 0, FByteBuffer(16));
		AddObserver();
		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
		Executor.Submit({}, ERHISubmitFlags::None);
		EXPECT_EQ(Replay, (std::vector<size_t>{0, 1}));
		ASSERT_EQ(Context.Uploads.size(), 1u);
	}

	TEST_F(FRDGTests, DispatchHintClosesBatchWithoutRetainingDeadPasses)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Dead = FRDGBuilderTestAccessor::AddPass(Builder, "Dead", ERDGPassType::Copy);
		const auto First = FRDGBuilderTestAccessor::AddPass(Builder, "First", ERDGPassType::Copy);
		const auto Feedback = FRDGBuilderTestAccessor::AddPass(Builder, "Feedback", ERDGPassType::Copy);
		const auto Tail = FRDGBuilderTestAccessor::AddPass(Builder, "Tail", ERDGPassType::Copy);
		Builder.AddPassDependency(First, Feedback);
		Builder.AddPassDependency(Feedback, Tail);
		Builder.MarkPassRoot(Tail);
		Builder.AddDispatchHint(Dead);
		Builder.AddDispatchHint(Feedback);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result) << Result.error();
		const auto& Batches = Builder.GetExecutionPlan().Batches;
		ASSERT_EQ(Batches.size(), 4u);
		EXPECT_FALSE(Batches[0].bDispatchAfter);
		EXPECT_TRUE(Batches[1].bDispatchAfter);
		EXPECT_EQ(Batches[1].FirstPass + Batches[1].NumPasses, Batches[2].FirstPass);
		EXPECT_FALSE(Batches[2].bDispatchAfter);
		EXPECT_EQ(Batches[3].Type, ERDGSubmissionBatchType::Epilogue);
	}

	TEST_F(FRDGTests, QueuedUploadBatchesKeepExactCrossQueueHandoffs)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnableAsyncCompute = true});
		const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc(16, 4,
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DestinationCopy)};
		const auto A = Builder.CreateBuffer(Desc, "A");
		const auto B = Builder.CreateBuffer(Desc, "B");
		const auto Producer = FRDGBuilderTestAccessor::AddPass(Builder, "ComputeProducer", ERDGPassType::Compute);
		Builder.SetPassAsyncComputeEligible(Producer);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Producer, A, 0, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Producer, B, 0, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite);
		Builder.QueueBufferUploadOwned(A, 0, FByteBuffer(16));
		Builder.QueueBufferUploadOwned(B, 0, FByteBuffer(16));
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result) << Result.error();
		const auto& Plan = Builder.GetExecutionPlan();
		ASSERT_EQ(Plan.Batches.size(), 3u);
		EXPECT_EQ(Plan.Batches[0].Type, ERDGSubmissionBatchType::Ordinary);
		EXPECT_EQ(Plan.Batches[1].Type, ERDGSubmissionBatchType::Upload);
		EXPECT_EQ(Plan.Batches[2].Type, ERDGSubmissionBatchType::Epilogue);
		EXPECT_EQ(Plan.Batches[1].NumPasses, 2u);
		size_t Acquires = 0;
		for (const auto& Handoff : Plan.Handoffs)
		{
			if (Handoff.SourceQueue != ERDGQueueAssignment::AsyncCompute) continue;
			EXPECT_EQ(Handoff.Consumer.Index, 1u);
			EXPECT_EQ(Handoff.ConsumerPass, Builder.Capture().Resources[Handoff.ResourceId].Name == "A" ? 1u : 2u);
			EXPECT_TRUE(std::ranges::equal(Handoff.GetProducers(), (std::vector<FRDGSubmissionId>{{0}})));
			++Acquires;
		}
		EXPECT_EQ(Acquires, 2u);
		for (const auto& Edge : Plan.Dependencies) EXPECT_LT(Edge.Before.Index, Edge.After.Index);
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, QueuedBufferUploadRejectsOutOfRangeData)
	{
		FRDGBuilder Builder;
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			16, 4, EBufferUsageFlags::DestinationCopy)}, "UploadTarget");
		const std::array Data{std::byte{1}, std::byte{2}};
		EXPECT_DEATH(Builder.QueueBufferUpload(Buffer, 15, Data), "buffer range invalid");
		FRDGBuilder EmptyBuilder;
		const auto EmptyBuffer = EmptyBuilder.CreateBuffer({.Buffer = FRHIBufferDesc(
			16, 4, EBufferUsageFlags::DestinationCopy)}, "EmptyTarget");
		EXPECT_DEATH(EmptyBuilder.QueueBufferUpload(EmptyBuffer, 0, {}), "Data.empty");
		EXPECT_DEATH(EmptyBuilder.QueueBufferUploadOwned(EmptyBuffer, 0, {}), "Data.empty");
	}

	TEST_F(FRDGTests, StructuredBufferHelperCopiesAndUploadsInitialContents)
	{
		FUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		FRDGBuilder Builder;
		std::array<std::byte, 8> Source{
			std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4},
			std::byte{5}, std::byte{6}, std::byte{7}, std::byte{8}};
		Builder.CreateStructuredBuffer("Elements", 4, Source);
		std::fill(Source.begin(), Source.end(), std::byte{0});
		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 1u);
		EXPECT_EQ(Context.Uploads[0].Data,
			(FByteBuffer{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4},
				std::byte{5}, std::byte{6}, std::byte{7}, std::byte{8}}));
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Resources.size(), 1u);
		EXPECT_EQ(Capture.Resources[0].BufferSize, 8u);
		EXPECT_EQ(Capture.Resources[0].BufferStride, 4u);
	}

	TEST_F(FRDGTests, FinalizedDeclarationsRejectLateMutation)
	{
		FRDGBuilder Builder;
		const auto Token = Builder.CreateToken("Token");
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Copy);
		FRDGBuilderTestAccessor::UseToken(Builder, Pass, Token, ERDGUse::Write);
		Builder.Execute(GetCommandList());
		EXPECT_DEATH(FRDGBuilderTestAccessor::AddPass(Builder, "Late", ERDGPassType::Copy), "require Building state");
		EXPECT_DEATH(Builder.CreateValue<int>("Late", "int"), "require Building state");
		EXPECT_DEATH(Builder.AllocParameters<FNestedGraphParameters>(), "require Building state");
		EXPECT_DEATH(Builder.Configure({}), "require Building state");
		EXPECT_DEATH(Builder.AddPassDependency(Pass, Pass), "require Building state");
		EXPECT_DEATH(Builder.MarkPassRoot(Pass), "require Building state");
		EXPECT_DEATH(FRDGBuilderTestAccessor::UseToken(Builder, Pass, Token, ERDGUse::Read), "require Building state");
		EXPECT_DEATH(Builder.QueueBufferExtraction({}, nullptr, ERHIAccess::None), "require Building state");
	}

	TEST_F(FRDGTests, AllocatorAndCallbackReentryCannotExecuteOrAlterEvidence)
	{
		FRDGBuilder Builder;
		FTestRDGAllocator Allocator;

		FBufferRHIRef Extraction;
		int Calls = 0;
		int AllocatorCalls = 0;
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "Output");
		Builder.QueueBufferExtraction(Buffer, &Extraction, ERHIAccess::ComputeShaderReadWrite);
		Allocator.OnAllocate = [&] {
			++AllocatorCalls;
			EXPECT_EQ(Builder.GetState(), ERDGBuilderState::Recording);
			const auto Before = Builder.Capture();
			const auto CommandCount = GetCommandList().GetNumRecordedCommands();
			EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "Building state");
			EXPECT_EQ(GetCommandList().GetNumRecordedCommands(), CommandCount);
			EXPECT_FALSE(Extraction);
			EXPECT_EQ(Calls, 0);
		};
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute,
			[&](FRHICommandListImmediate&, const FRDGPassResources&) {
				++Calls;
				EXPECT_EQ(Builder.GetState(), ERDGBuilderState::Recording);
				EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "Building state");
				EXPECT_FALSE(Extraction);
			});
		FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		Builder.Execute(GetCommandList(), &Allocator);
		EXPECT_EQ(AllocatorCalls, 1);
		EXPECT_EQ(Calls, 1);
		EXPECT_TRUE(Extraction);
		EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "Building state");
		EXPECT_EQ(AllocatorCalls, 1);
		EXPECT_EQ(Calls, 1);
	}

	TEST_F(FRDGTests, ReentrantDeclarationFailsBeforeChangingGraph)
	{
		for (bool InAllocator : {false, true})
		{
			FRDGBuilder Builder;
			FTestRDGAllocator Allocator;

			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute,
				[&](FRHICommandListImmediate&, const FRDGPassResources&) { Builder.Configure({.bEnablePassCulling = true}); });
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			if (InAllocator) Allocator.OnAllocate = [&] { Builder.CreateToken("Late"); };
			EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList(), &Allocator)), "require Building state");
		}
	}

	TEST_F(FRDGTests, PreparationRejectsFailedMissingAndIncompatibleBackings)
	{
		for (int Failure = 0; Failure < 3; ++Failure)
		{
			FRDGCapture Capture;
			int Destructions = 0;
			{
				FRDGBuilder Builder;
				FTestRDGAllocator Allocator;
				Allocator.bFail = Failure == 0;
				Allocator.bOmitResources = Failure == 1;
				if (Failure == 2)
					Allocator.BufferOverride = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
						"Incompatible", 32, 4, EBufferUsageFlags::UnorderedAccess));

				const auto Value = Builder.CreateValue<FTypedValuePayload>("Tracked", "tracked", &Destructions);
				FBufferRHIRef Destination = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
					"Original", 64, 4, EBufferUsageFlags::UnorderedAccess));
				const auto* Original = Destination.GetReference();
				const auto Buffer = Builder.CreateBuffer({.Buffer = Destination->GetDesc()}, "Output");
				Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderReadWrite);
				int Calls = 0;
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute,
					[&](FRHICommandListImmediate&, const FRDGPassResources&) { ++Calls; });
				FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
				FRDGBuilderTestAccessor::UseValue(Builder, Pass, Value, ERDGUse::Write);
				EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), Failure == 0 ? "allocation failed" : "backing");
			}
		}
	}

	TEST_F(FRDGTests, ExceptionsInAllocationAndPassCallbacksAreFatal)
	{
		for (bool InAllocator : {false, true})
		{
			int Destructions = 0;
			{
				FRDGBuilder Builder;
				const auto Value = Builder.CreateValue<FTypedValuePayload>("Tracked", "tracked", &Destructions);
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Throw", ERDGPassType::Compute,
					[](FRHICommandListImmediate&, const FRDGPassResources&) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); throw std::runtime_error("callback"); });
				FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
				FRDGBuilderTestAccessor::UseValue(Builder, Pass, Value, ERDGUse::Write);
				FTestRDGAllocator Allocator;
				if (InAllocator) Allocator.OnAllocate = [] { std::this_thread::sleep_for(std::chrono::milliseconds(2)); throw std::runtime_error("allocator"); };

				EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), InAllocator ? "allocator" : "callback");
			}
			EXPECT_EQ(Destructions, 1);
		}
	}

	TEST_F(FRDGTests, FreshExternalGraphUsesExplicitPreviousFinalAccess)
	{
		auto Texture = MakeGraphTexture("ExternalHandoff");
		FRDGBuilder First;
		const auto FirstTexture = First.RegisterExternalTexture(Texture, "External",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead);
		const auto Write = FRDGBuilderTestAccessor::AddPass(First, "Write", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(First, Write, FirstTexture, WholeColor(),
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store);
		First.Execute(GetCommandList());
		ASSERT_EQ(First.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(First.GetPasses()[0].Barriers.GetTextureTransitions()[0].ExpectedBefore, ERHIAccess::GraphicsShaderRead);
		const auto Before = First.Capture();
		const auto CommandCount = GetCommandList().GetNumRecordedCommands();
		EXPECT_DEATH(First.Execute(GetCommandList()), "Building state");
		EXPECT_EQ(GetCommandList().GetNumRecordedCommands(), CommandCount);
		FRDGBuilder Second;
		const auto SecondTexture = Second.RegisterExternalTexture(Texture, "External",
			ERHIAccess::TransferRead, ERHIAccess::GraphicsShaderRead);
		const auto Read = FRDGBuilderTestAccessor::AddPass(Second, "Read", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseTexture(Second, Read, SecondTexture, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead);
		Second.Execute(GetCommandList());
		ASSERT_EQ(Second.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Second.GetPasses()[0].Barriers.GetTextureTransitions()[0].ExpectedBefore, ERHIAccess::TransferRead);
		EXPECT_EQ(Second.GetPasses()[0].Barriers.GetTextureTransitions()[0].RequiredAfter, ERHIAccess::GraphicsShaderRead);
	}

	TEST_F(FRDGTests, GraphParameterMetadataPreservesStableCompleteLayout)
	{
		const auto* Metadata =
			FGraphParameterLayoutFixture::GetRDGParametersMetadata();
		ASSERT_NE(Metadata, nullptr);
		EXPECT_STREQ(Metadata->StructName, "FGraphParameterLayoutFixture");
		EXPECT_EQ(Metadata->StructSize, sizeof(FGraphParameterLayoutFixture));
		EXPECT_EQ(Metadata->StructAlignment, 64u);
		ASSERT_EQ(Metadata->Members.size(), 6u);
		EXPECT_STREQ(Metadata->Members[0].Name, "Input");
		EXPECT_STREQ(Metadata->Members[1].Name, "Buffers");
		EXPECT_STREQ(Metadata->Members[2].Name, "Color");
		EXPECT_STREQ(Metadata->Members[3].Name, "Depth");
		EXPECT_STREQ(Metadata->Members[4].Name, "Managed");
		EXPECT_STREQ(Metadata->Members[5].Name, "Nested");
		EXPECT_EQ(Metadata->Members[1].ArraySize, 2u);
		EXPECT_EQ(Metadata->Members[1].ElementSize,
			sizeof(FRDGBufferParameter));
		EXPECT_FALSE(Metadata->Members[1].bOptional);
		EXPECT_FALSE(Metadata->Members[2].bOptional);
		EXPECT_EQ(Metadata->Members[2].LoadAction,
			ERHIRenderTargetLoadAction::Clear);
		EXPECT_TRUE(Metadata->Members[2].bPassManagedTransition);
		EXPECT_EQ(Metadata->Members[2].ResultAccess,
			ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Metadata->Members[5].Kind,
			ERDGParameterMemberKind::Nested);
		ASSERT_NE(Metadata->Members[5].NestedParameters, nullptr);
		EXPECT_STREQ(Metadata->Members[5].NestedParameters->Members[0].Name,
			"Completion");
	}

	TEST_F(FRDGTests,
		ComposedGraphMetadataCapturesStableBindingAndExactArrayElements)
	{
		auto TextureA = MakeGraphTexture("ComposedA", 2);
		auto TextureB = MakeGraphTexture("ComposedB", 2);
		FRDGBuilder Builder;
		const auto HandleA = Builder.RegisterExternalTexture(TextureA, "A", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto HandleB = Builder.RegisterExternalTexture(TextureB, "B", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<
			FComposedTextureArrayParameters>();
		Parameters->Textures[0] = FRDGTextureParameter{
			HandleA, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		Parameters->Textures[1] = FRDGTextureParameter{
			HandleB, {ERHITextureAspect::Color, 1, 1, 0, 1}};
		bool bExecuted = false;
		Builder.AddPass("Composed", ERDGPassType::Graphics,
			Parameters,
			[&](FRHICommandListImmediate&,
				const FComposedTextureArrayParameters& Values,
				const FRDGParameterResolver& Resolver) {
				EXPECT_EQ(Resolver.GetShaderParameterLayout(&Values, Values.GetRDGParametersMetadata()).Metadata, Values.GetRDGParametersMetadata());
				EXPECT_EQ(Resolver.GetTexture(Values.Textures[0]), TextureA.GetReference());
				EXPECT_EQ(Resolver.GetTexture(Values.Textures[1]), TextureB.GetReference());
				bExecuted = true;
			});

		Builder.Execute(GetCommandList());
		ASSERT_TRUE(Builder.HasCompiledPlan());
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Uses.size(), 2u);
		EXPECT_EQ(Capture.Uses[0].ParameterPath,
			"FComposedTextureArrayParameters.Textures[0]");
		EXPECT_EQ(Capture.Uses[1].ParameterPath,
			"FComposedTextureArrayParameters.Textures[1]");
		for (const auto& Use : Capture.Uses)
		{
			EXPECT_EQ(Use.ShaderBindingName, "Textures");
			EXPECT_EQ(Use.ShaderBindingType, ERHIBindingType::Texture);
		}
		EXPECT_TRUE(bExecuted);
	}

	TEST_F(FRDGTests,
		ComposedGraphMetadataRejectsAccessWeakeningBeforePassPublication)
	{
		FRDGBuilder Builder;
		EXPECT_DEATH(Builder.AllocParameters<FMalformedComposedAccessParameters>(), "shader declaration incompatible");
	}

	TEST_F(FRDGTests, SelectedShaderInputsRequireDeclaredMembersAndMatchingAccess)
	{
		enum class ESource { Declared, Copied, External, Storage };
		const auto Submit = [&](ESource Source) {
			FRDGBuilder Graph;
			auto Backing = MakeGraphTexture("SelectedMip", 2);
			const auto Texture = Graph.RegisterExternalTexture(Backing, "Input", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Graph.AllocParameters<FComposedTextureArrayParameters>();
			Parameters->Textures[0] = {Texture, {ERHITextureAspect::Color, 1, 1, 0, 1}};
			Graph.AddPass("SelectInput", ERDGPassType::Graphics, Parameters,
				[&](FRHICommandListImmediate& Commands, const FComposedTextureArrayParameters& P, const FRDGParameterResolver&) {
					Commands.SwitchPipeline(ERHIPipeline::Graphics);
					auto Copy = P.Textures[0];
					auto Selected = FPassShaderTexture::FromPass(Source == ESource::Copied ? Copy : P.Textures[0]);
					EXPECT_EQ(Selected.GetExtent().x, std::max(1u, Backing->GetSizeX() >> 1));
					if (Source == ESource::External) Selected = Backing;
					auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
					const std::array Bindings{FShaderParameterBinding{.Name = "Input", .Type = Source == ESource::Storage
						? ERHIBindingType::StorageImage : ERHIBindingType::Texture, .bGraphResource = true}};
					SetPassShaderParametersImpl(Commands, Shader.GetReference(), "Select", EShaderFrequency::Fragment, Bindings,
						std::as_bytes(std::span(&Selected, 1)));
				});
			Graph.Execute(GetCommandList());
		};
		EXPECT_DEATH(Submit(ESource::Copied), "not declared");
		EXPECT_DEATH(Submit(ESource::External), "requires a field declared");
		EXPECT_DEATH(Submit(ESource::Storage), "incompatible shader access");
		Submit(ESource::Declared);
	}

	TEST_F(FRDGTests, ShaderBindingRequiresTheExecutingCommandListAndParameterObject)
	{
		const auto Record = [&](bool bUseOtherList) {
			FRDGBuilder Graph;
			auto Parameters = Graph.AllocParameters<FComposedTextureArrayParameters>();
			Graph.AddPass("CheckShaderBinding", ERDGPassType::Graphics, Parameters,
				[bUseOtherList](FRHICommandListImmediate& Commands, const FComposedTextureArrayParameters& P, const FRDGParameterResolver&) {
					FRHICommandList Other;
					const FRHICommandListBase& List = bUseOtherList ? static_cast<FRHICommandListBase&>(Other) : Commands;
					const auto& Pass = FRDGParameterResolver::ForCommandList(List);
					const auto Copy = P;
					Pass.GetShaderParameterLayout(&Copy, P.GetRDGParametersMetadata());
				});
			Graph.Execute(GetCommandList());
		};
		EXPECT_DEATH(Record(true), "executing pass command list");
		EXPECT_DEATH(Record(false), "copied or foreign parameter object");
	}

	TEST_F(FRDGTests,
		ComposedShaderSubmissionRejectsReflectionArrayExtentBeforeRecording)
	{
		auto TextureA = MakeGraphTexture("BindingExtentA");
		auto TextureB = MakeGraphTexture("BindingExtentB");
		FRDGBuilder Builder;
		const auto HandleA = Builder.RegisterExternalTexture(TextureA, "TextureA", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto HandleB = Builder.RegisterExternalTexture(TextureB, "TextureB", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<
			FComposedTextureArrayParameters>();
		Parameters->Textures[0] = FRDGTextureParameter{
			HandleA, WholeColor()};
		Parameters->Textures[1] = FRDGTextureParameter{
			HandleB, WholeColor()};
		Builder.AddPass("ComposedExtent", ERDGPassType::Graphics,
			Parameters,
			[](FRHICommandListImmediate& Commands,
				const FComposedTextureArrayParameters& Values,
				const FRDGParameterResolver&) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(
					EShaderFrequency::Fragment, FXxHash128{}));
				const std::array Bindings{FShaderParameterBinding{
					.Name = "Textures", .Type = ERHIBindingType::Texture,
					.ArraySize = 1}};
				SetRDGShaderParametersImpl(Commands, Shader.GetReference(),
					"FExtentFixture", EShaderFrequency::Fragment, MakeTestShaderBindings(Bindings),
					Values.GetRDGParametersMetadata(), nullptr, &Values);
			});

		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
			"array extent does not match");
	}

	TEST_F(FRDGTests, ShaderPruningKeepsBindingsAcrossShadersAndPreservesPassUses)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Unused = CreateTestTexture(Builder, "Unused", MakeGraphTexture("Unused"));
		const auto Producer = FRDGBuilderTestAccessor::AddPass(Builder, "UnusedProducer", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Producer, Unused, WholeColor(),
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store);
		const auto Input = Builder.RegisterExternalTexture(MakeGraphTexture("Used"), "Used",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto ArgumentBacking = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create("IndirectArguments", 64, 4, EBufferUsageFlags::DrawIndirect));
		const auto Arguments = Builder.RegisterExternalBuffer(ArgumentBacking, "IndirectArguments",
			ERHIAccess::IndirectArgumentRead, ERHIAccess::IndirectArgumentRead);

		auto Parameters = Builder.AllocParameters<FPrunedPassParameters>();
		Parameters->Nested.Textures.fill({Unused, WholeColor()});
		Parameters->FirstInput = {Input, WholeColor()};
		Parameters->SecondInput = {Input, WholeColor()};
		Parameters->PassInput = {Input, WholeColor()};
		Parameters->Arguments = {Arguments, 0, 64};
		const std::array FirstResources{FShaderParameterBinding{
			.Name = "FirstInput", .Type = ERHIBindingType::Texture, .ArraySize = 1, .bGraphResource = true}};
		const std::array SecondResources{FShaderParameterBinding{
			.Name = "SecondInput", .Type = ERHIBindingType::Texture, .ArraySize = 1, .bGraphResource = true}};
		const FPruningTestShader First(FirstResources), Second(SecondResources);

		ClearUnusedGraphResources(Parameters, {&First, nullptr});
		ASSERT_EQ(Parameters->Nested.Textures[0].Texture, Unused);
		ASSERT_EQ(Parameters->SecondInput.Texture, Input);

		bool bExecuted = false;
		ClearUnusedGraphResources(Parameters, {&First, &Second});
		const auto Consumer = Builder.AddPass("Consume", ERDGPassType::Graphics, Parameters,
			[&](FRHICommandListImmediate&, const FPrunedPassParameters& Frozen, const FRDGParameterResolver&) {
				for (const auto& Element : Frozen.Nested.Textures)
					EXPECT_FALSE(Element.Texture);
				EXPECT_EQ(Frozen.FirstInput.Texture, Input);
				EXPECT_EQ(Frozen.SecondInput.Texture, Input);
				EXPECT_EQ(Frozen.PassInput.Texture, Input);
				EXPECT_EQ(Frozen.Arguments.Buffer, Arguments);
				bExecuted = true;
			});
		Builder.MarkPassRoot(Consumer);
		Builder.Execute(GetCommandList());

		EXPECT_TRUE(bExecuted);
		ASSERT_EQ(Builder.GetCullingDecisions().size(), 2u);
		EXPECT_TRUE(Builder.GetCullingDecisions()[0].bCulled);
		EXPECT_FALSE(Builder.GetCullingDecisions()[1].bCulled);
	}

	TEST_F(FRDGTests, ShaderPruningClearsUnboundComputeResourceBeforeRegistration)
	{
		FRDGBuilder Builder;
		const auto Backing = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create("ComputeInput", 64, 4, EBufferUsageFlags::StructuredBuffer));
		const auto Input = Builder.RegisterExternalBuffer(Backing, "ComputeInput",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Unused = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)},
			"UnusedComputeOutput");

		auto Parameters = Builder.AllocParameters<FComposedComputeBufferParameters>();
		Parameters->InputBuffer = {Input, 0, 64};
		Parameters->OutputBuffer = {Unused, 0, 64};
		const std::array Resources{FShaderParameterBinding{
			.Name = "InputBuffer", .Type = ERHIBindingType::StorageBuffer, .ArraySize = 1, .bGraphResource = true}};
		const FPruningTestShader Shader(Resources);

		bool bExecuted = false;
		ClearUnusedGraphResources(Parameters, {&Shader});
		const auto Pass = Builder.AddPass("Compute", ERDGPassType::Compute, Parameters,
			[&](FRHICommandListImmediate&, const FComposedComputeBufferParameters& Frozen,
				const FRDGParameterResolver&) {
				EXPECT_EQ(Frozen.InputBuffer.Buffer, Input);
				EXPECT_FALSE(Frozen.OutputBuffer.Buffer);
				bExecuted = true;
			});
		Builder.MarkPassRoot(Pass);
		Builder.Execute(GetCommandList());

		EXPECT_TRUE(bExecuted);
	}

	TEST_F(FRDGTests,
		ComposedShaderSubmissionRejectsMissingReflectedResource)
	{
		FRDGBuilder Builder;
		auto Parameters = Builder.AllocParameters<
			FComposedTextureArrayParameters>();
		Builder.AddPass("ComposedOptional", ERDGPassType::Graphics,
			Parameters,
			[](FRHICommandListImmediate& Commands,
				const FComposedTextureArrayParameters& Values,
				const FRDGParameterResolver&) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(
					EShaderFrequency::Fragment, FXxHash128{}));
				const std::array Bindings{FShaderParameterBinding{
					.Name = "Textures", .Type = ERHIBindingType::Texture,
					.ArraySize = 2, .bGraphResource = true}};
				SetRDGShaderParametersImpl(Commands, Shader.GetReference(),
					"FOptionalFixture", EShaderFrequency::Fragment, MakeTestShaderBindings(Bindings),
					Values.GetRDGParametersMetadata(), nullptr, &Values);
			});

		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
			"is unavailable for required shader");
	}

	TEST_F(FRDGTests,
		ComposedShaderSubmissionRejectsMissingGraphAuthorityAndWrongDomain)
	{
		auto MakeResult = [&](bool bWrongDomain) {
			FRDGBuilder Builder;
			auto Parameters = Builder.AllocParameters<
				FComposedTextureArrayParameters>();
			Builder.AddPass("ComposedAuthority", ERDGPassType::Graphics,
				Parameters,
				[bWrongDomain](FRHICommandListImmediate& Commands,
					const FComposedTextureArrayParameters& Values,
					const FRDGParameterResolver&) {
					Commands.SwitchPipeline(ERHIPipeline::Graphics);
					auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(
						bWrongDomain ? EShaderFrequency::Compute
							: EShaderFrequency::Fragment, FXxHash128{}));
					const std::array Bindings{FShaderParameterBinding{
						.Name = "MissingGraph", .Type = ERHIBindingType::Texture,
						.bGraphResource = true}};
					SetRDGShaderParametersImpl(Commands,
						Shader.GetReference(), "FAuthorityFixture",
						bWrongDomain ? EShaderFrequency::Compute
							: EShaderFrequency::Fragment,
						MakeTestShaderBindings(Bindings), Values.GetRDGParametersMetadata(), nullptr, &Values);
				});
			return Builder.Execute(GetCommandList());
		};
		EXPECT_DEATH(static_cast<void>(MakeResult(false)),
			"has no composed graph member");
		EXPECT_DEATH(static_cast<void>(MakeResult(true)),
			DO_CHECK ? "domain is incompatible" : "has no composed graph member");
	}

	TEST_F(FRDGTests,
		ComposedComputeCapturePreservesExactBufferRangesAndWriteAuthority)
	{
		static const auto InputBuffer = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create("ComposedInput", 128, 4,
				EBufferUsageFlags::StructuredBuffer
					| EBufferUsageFlags::UnorderedAccess));
		static const auto OutputBuffer = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create("ComposedOutput", 128, 4,
				EBufferUsageFlags::StructuredBuffer
					| EBufferUsageFlags::UnorderedAccess));
		FRDGBuilder Builder;
		const auto Input = Builder.RegisterExternalBuffer(InputBuffer, "Input", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Output = Builder.RegisterExternalBuffer(OutputBuffer, "Output", ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderReadWrite);
		auto Parameters = Builder.AllocParameters<
			FComposedComputeBufferParameters>();
		Parameters->InputBuffer = {Input, 16, 32};
		Parameters->OutputBuffer = {Output, 32, 64};
		Builder.AddPass("ComposedBuffers", ERDGPassType::Compute,
			Parameters,
			[](FRHICommandListImmediate&,
				const FComposedComputeBufferParameters&,
				const FRDGParameterResolver&) {});
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Uses.size(), 2u);
		EXPECT_EQ(Capture.Uses[0].BufferOffset, 16u);
		EXPECT_EQ(Capture.Uses[0].BufferSize, 32u);
		EXPECT_EQ(Capture.Uses[1].BufferOffset, 32u);
		EXPECT_EQ(Capture.Uses[1].BufferSize, 64u);
	}

	TEST_F(FRDGTests, AllocatesAlignedParametersWithExactRuntimeValues)
	{
		FRDGBuilder Builder;
		auto Parameters = Builder.AllocParameters<FGraphParameterLayoutFixture>();
		ASSERT_TRUE(Parameters.IsValid());
		EXPECT_EQ(reinterpret_cast<uintptr_t>(&Parameters.Get()) % 64u, 0u);

		auto Texture = MakeGraphTexture("ParameterTexture", 2);
		const auto TextureHandle = CreateTestTexture(Builder, "ParameterTexture", Texture);
		const auto TokenHandle = Builder.CreateToken("ParameterToken");
		Parameters->Input = {TextureHandle,
			{ERHITextureAspect::Color, 1, 1, 0, 1}};
		Parameters->Buffers[0] = {};
		Parameters->Color = FRDGColorAttachmentParameter{
			TextureHandle, WholeColor(2)};
		Parameters->Nested.Completion = {TokenHandle};

		EXPECT_EQ(Parameters->Input.Texture, TextureHandle);
		EXPECT_EQ(Parameters->Input.Range.FirstMip, 1u);
		EXPECT_FALSE(Parameters->Buffers[0].Buffer);
		ASSERT_TRUE(Parameters->Color.Texture);
		EXPECT_EQ(Parameters->Color.Range.NumMips, 2u);
		EXPECT_EQ(Parameters->Nested.Completion.Token, TokenHandle);
	}

	TEST_F(FRDGTests, ParameterReferencesSurviveGrowthMovesAndReverseSubmission)
	{
		FRDGBuilder Builder;
		std::vector<TRDGParametersRef<FFirstLifetimeGraphParameters>> Parameters;
		for (size_t Index = 0; Index < 256; ++Index)
			Parameters.push_back(Builder.AllocParameters<FFirstLifetimeGraphParameters>());
		size_t Calls = 0;
		for (size_t Index = Parameters.size(); Index-- > 0;)
		{
			const auto* Address = &Parameters[Index].Get();
			auto Moved = std::move(Parameters[Index]);
			EXPECT_FALSE(Parameters[Index].IsValid());
			TRDGParametersRef<FFirstLifetimeGraphParameters> Assigned;
			Assigned = std::move(Moved);
			EXPECT_FALSE(Moved.IsValid());
			if (Index % 2 == 0)
			{
				EXPECT_TRUE(Builder.AddPass("Typed" + std::to_string(Index), ERDGPassType::Copy,
					Assigned, [&, Address](FRHICommandListImmediate&,
						const FFirstLifetimeGraphParameters& Values,
						const FRDGParameterResolver&) {
						EXPECT_EQ(&Values, Address);
						++Calls;
					}).IsValid());
			}
			else
			{
				EXPECT_TRUE(FRDGBuilderTestAccessor::AddPass(Builder, "Untyped" + std::to_string(Index), ERDGPassType::Copy,
					Assigned, [&](FRHICommandListImmediate&,
						const FRDGPassResources&) { ++Calls; }).IsValid());
			}
			EXPECT_TRUE(Assigned.IsValid());
		}
		Builder.Execute(GetCommandList());
		EXPECT_EQ(Calls, Parameters.size());
	}

	TEST_F(FRDGTests, OwnedRecordingPreservesTypedDependenciesAndReplayOrder)
	{
		std::vector<int> Replay;
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		{
			FRDGBuilder Builder;
			const auto Value = Builder.CreateValue<FTypedValuePayload>("RecordedValue", "recorded-value");
			auto Write = Builder.AllocParameters<FTypedValueWriteParameters>();
			Write->Output = {Value};
			Builder.AddPass("OwnedProducer", ERDGPassType::Copy, Write,
				[&](FRHICommandList& Recorded, const FTypedValueWriteParameters& Parameters, const FRDGParameterResolver& Resolver) {
					EXPECT_NE(&Recorded, &Commands);
					EXPECT_FALSE(Recorded.IsFinished());
					Resolver.WriteValue(Parameters.Output).Value = 73;
					Recorded.EnqueueLambda([&Replay] { Replay.push_back(1); });
				});
			auto Read = Builder.AllocParameters<FTypedValueReadParameters>();
			Read->Input = {Value};
			const auto Consumer = Builder.AddPass("ImmediateConsumer", ERDGPassType::Copy, Read,
				[&](FRHICommandListImmediate& Immediate, const FTypedValueReadParameters& Parameters, const FRDGParameterResolver& Resolver) {
					EXPECT_EQ(&Immediate, &Commands);
					EXPECT_EQ(Resolver.ReadValue(Parameters.Input).Value, 73);
					Immediate.EnqueueLambda([&Replay] { Replay.push_back(2); });
				});
			Builder.MarkPassRoot(Consumer);
			Builder.Execute(Commands);
			EXPECT_TRUE(Replay.empty());
		}
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Replay, (std::vector<int>{1, 2}));
	}

	TEST_F(FRDGTests, ParallelRecordingGroupRunsInlineWithoutScheduler)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		const auto CallerThread = FPlatformLTS::GetCurrentThreadId();
		std::vector<uint32> Recorded;
		FRDGBuilder Builder;
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			Builder.AddPass("Independent", ERDGPassType::Copy,
				Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
				[&, Index](FRHICommandList&, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
					EXPECT_EQ(FPlatformLTS::GetCurrentThreadId(), CallerThread);
					Recorded.push_back(Index);
				});
		}
		Builder.Execute(GetCommandList());
		EXPECT_EQ(Recorded, (std::vector<uint32>{0, 1, 2}));
	}

	TEST_F(FRDGTests, GPUHazardsDoNotSerializeCPURecording)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		FRDGBuilder Builder;
		auto Physical = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Shared",
			64, 4, EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess));
		const auto Buffer = Builder.RegisterExternalBuffer(Physical, "Shared",
			ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderReadWrite);
		std::atomic<uint32> Entered = 0;
		std::vector<uint32> Replay;
		for (uint32 Index = 0; Index != 2; ++Index)
		{
			auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
			Parameters->Buffer = FRDGBufferAccess{Buffer, 0, 64,
				Index == 0 ? ERDGUse::Write : ERDGUse::Read,
				Index == 0 ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::ComputeShaderRead, Index == 0};
			Builder.AddPass(std::format("GPU{}", Index), ERDGPassType::Compute, Parameters,
				[&, Index](FRHICommandList& Commands, const FInstanceAccessParameters&, const FRDGParameterResolver&) {
					Entered.fetch_add(1);
					const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
					while (Entered.load() != 2 && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
					EXPECT_EQ(Entered.load(), 2u);
					Commands.EnqueueLambda([&, Index] { Replay.push_back(Index); });
				});
		}
		Builder.Execute(Executor.GetImmediateCommandList());
		ASSERT_EQ(Builder.GetDependencies().size(), 1u);
		EXPECT_FALSE(Builder.GetDependencies()[0].bRecordingPrerequisite);
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Replay, (std::vector<uint32>{0, 1}));
	}

	TEST_F(FRDGTests, ParallelRecordingRunsIndependentTasksBeforeOrderedTypedConsumer)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		std::vector<int> Replay;
		std::array<uint32, 2> WorkerThreads{};
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		auto AddCulledPass = [&](std::string_view Name) {
			Builder.AddPass(Name, ERDGPassType::Copy,
				Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
				[](FRHICommandList&, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
					ADD_FAILURE() << "Unreachable recording callback ran";
				});
		};
		AddCulledPass("CulledPrefix");
		const auto Value = Builder.CreateValue<FTypedValuePayload>("ParallelValue", "parallel-value");
		auto Write = Builder.AllocParameters<FTypedValueWriteParameters>();
		Write->Output = {Value};
		Builder.AddPass("Producer", ERDGPassType::Copy, Write,
			[&](FRHICommandList& Recorded, const FTypedValueWriteParameters& Parameters, const FRDGParameterResolver& Resolver) {
				WorkerThreads[0] = FPlatformLTS::GetCurrentThreadId();
				Resolver.WriteValue(Parameters.Output).Value = 73;
				Recorded.EnqueueLambda([&Replay] { Replay.push_back(1); });
			});
		AddCulledPass("CulledGap");
		const auto Independent = Builder.AddPass("Independent", ERDGPassType::Copy,
			Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
			[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
				WorkerThreads[1] = FPlatformLTS::GetCurrentThreadId();
				Recorded.EnqueueLambda([&Replay] { Replay.push_back(2); });
			});
		auto Read = Builder.AllocParameters<FTypedValueReadParameters>();
		Read->Input = {Value};
		const auto Consumer = Builder.AddPass("Consumer", ERDGPassType::Copy, Read,
			[&](FRHICommandList& Recorded, const FTypedValueReadParameters& Parameters, const FRDGParameterResolver& Resolver) {
				EXPECT_EQ(Resolver.ReadValue(Parameters.Input).Value, 73);
				EXPECT_NE(WorkerThreads[1], 0u);
				Recorded.EnqueueLambda([&Replay] { Replay.push_back(3); });
			});
		Builder.AddPassDependency(Independent, Consumer);
		Builder.MarkPassRoot(Consumer);
		Builder.Execute(Commands);
		EXPECT_EQ(Builder.GetStatistics().ScheduledPasses, 3u);
		EXPECT_EQ(Builder.GetStatistics().CulledPasses, 2u);
		for (uint32 Worker : WorkerThreads) EXPECT_NE(Worker, 0u);
		EXPECT_TRUE(Replay.empty());
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Replay, (std::vector<int>{1, 2, 3}));
	}

	TEST_F(FRDGTests, ParallelRecordingDispatchesPrefixBeforeBlockedLaterRecorder)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		FSplitBarrierTestRHI TestRHI(true);
		struct FScopedRHI
		{
			FDynamicRHI* Previous = GDynamicRHI;
			explicit FScopedRHI(FDynamicRHI& Current) { GDynamicRHI = &Current; }
			~FScopedRHI() { GDynamicRHI = Previous; }
		} ScopedRHI(TestRHI);
		class FSubmissionContext final : public FBarrierRecordingContext
		{
		public:
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) -> void override {}
			auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) -> void override {}
		} Backend;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Backend, Thread);
		FThreadEvent PrefixReplayed, LaterStarted, ReleaseLater;
		std::vector<int> Replay;
		FRDGBuilder Builder;
		for (int Index = 0; Index < 2; ++Index)
		{
			const auto Pass = Builder.AddPass(std::to_string(Index), ERDGPassType::Copy,
				Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
				[&, Index](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
					if (Index == 1) { LaterStarted.Trigger(); ReleaseLater.Wait(); }
					Recorded.EnqueueLambda([&, Index] {
						Replay.push_back(Index);
						if (Index == 0) PrefixReplayed.Trigger();
					});
				});
			Builder.MarkPassRoot(Pass);
		}
		std::thread Observer([&] {
			EXPECT_TRUE(LaterStarted.WaitFor(5.0));
			EXPECT_TRUE(PrefixReplayed.WaitFor(5.0));
			ReleaseLater.Trigger();
		});
		Builder.Execute(Executor.GetImmediateCommandList());
		Observer.join();
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		Thread.Stop();
		EXPECT_EQ(Replay, (std::vector<int>{0, 1}));
	}

	TEST_F(FRDGTests, ParallelRecordingRetainsPayloadsAcrossWavesAndGraphDestruction)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		std::array<std::weak_ptr<int>, 19> Owners;
		std::vector<int> Replay;
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		{
			FRDGBuilder Builder;
			for (uint32 Index = 0; Index < Owners.size(); ++Index)
			{
				const auto Pass = Builder.AddPass(std::to_string(Index), ERDGPassType::Copy,
					Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
					[&, Index](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
						auto Payload = std::make_shared<int>(static_cast<int>(Index));
						Owners[Index] = Payload;
						Recorded.EnqueueLambda([Payload, &Replay] { Replay.push_back(*Payload); }, sizeof(int));
					});
				Builder.MarkPassRoot(Pass);
			}
			Builder.Execute(Commands);
		}
		EXPECT_TRUE(Replay.empty());
		for (const auto& Owner : Owners) EXPECT_FALSE(Owner.expired());
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Replay.size(), Owners.size());
		for (uint32 Index = 0; Index < Owners.size(); ++Index)
		{
			EXPECT_EQ(Replay[Index], Index);
			EXPECT_TRUE(Owners[Index].expired());
		}
	}

	TEST_F(FRDGTests, FailedParallelRecordingDrainsOwnersWithholdsExtractionAndPreservesOrderedPrefix)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		for (uint32 FailureIndex : {0u, 7u, 8u, 15u})
		{
			SCOPED_TRACE(FailureIndex);
			std::array<std::weak_ptr<int>, 16> Owners;
			std::atomic<uint32> Recorders = 0;
			std::vector<int> Replay;
			bool bConsumerCalled = false;
			FBarrierRecordingContext Backend;
			FRHICommandListExecutor Executor(Backend);
			auto& Commands = Executor.GetImmediateCommandList();
			auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
				"Unpublished", 8, 8, EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource));
			FTextureRHIRef Extracted;
			{
				FRDGBuilder Builder;
				const auto External = Builder.RegisterExternalTexture(Texture, "Unpublished",
					ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
				Builder.QueueTextureExtraction(External, &Extracted, ERHIAccess::GraphicsShaderRead);
				const auto Prefix = Builder.AddPass("PriorCommands", ERDGPassType::Copy,
					Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
					[&](FRHICommandListImmediate& Immediate, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
						Immediate.EnqueueLambda([&Replay] { Replay.push_back(-1); });
					});
				Builder.MarkPassRoot(Prefix);
				for (uint32 Index = 0; Index < Owners.size(); ++Index)
				{
					const auto Pass = Builder.AddPass(std::to_string(Index), ERDGPassType::Copy,
						Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
						[&, Index](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
							++Recorders;
							auto Payload = std::make_shared<int>(static_cast<int>(Index));
							Owners[Index] = Payload;
							Recorded.EnqueueLambda([Payload, &Replay] { Replay.push_back(*Payload); }, sizeof(int));
							if (Index == FailureIndex) throw std::runtime_error("Injected wave failure");
						});
					Builder.MarkPassRoot(Pass);
				}
				const auto Consumer = Builder.AddPass("UnreachedConsumer", ERDGPassType::Copy,
					Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
					[&](FRHICommandListImmediate&, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
						bConsumerCalled = true;
					});
				Builder.MarkPassRoot(Consumer);
				EXPECT_DEATH(Builder.Execute(Commands), "parallel pass recording");
			}
		}
	}

	TEST_F(FRDGTests, FailedFirstParallelRecordingDiscardsUnpublishedSuffix)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		bool bReplayed = false;
		FRDGBuilder Builder;
		for (int Index = 0; Index < 2; ++Index)
		{
			const auto Pass = Builder.AddPass(std::to_string(Index), ERDGPassType::Copy,
				Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
				[&, Index](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
					Recorded.EnqueueLambda([&bReplayed] { bReplayed = true; });
					if (Index == 0) throw std::runtime_error("Injected parallel failure");
				});
			Builder.MarkPassRoot(Pass);
		}
		EXPECT_DEATH(Builder.Execute(GetCommandList()), "parallel pass recording");
	}

	TEST_F(FRDGTests, FailedOwnedRecordingDiscardsItsUnpublishedCommands)
	{
		std::weak_ptr<int> Retained;
		bool bReplayed = false;
		FRDGBuilder Builder;
		const auto Pass = Builder.AddPass("ThrowingRecorder", ERDGPassType::Copy,
			Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
			[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
				auto Owner = std::make_shared<int>(7);
				Retained = Owner;
				Recorded.EnqueueLambda([Owner, &bReplayed] { bReplayed = true; }, sizeof(int));
				throw std::runtime_error("Injected owned recording failure");
			});
		Builder.MarkPassRoot(Pass);
		EXPECT_DEATH(Builder.Execute(GetCommandList()), "Injected owned recording failure");
	}

	TEST_F(FRDGTests, RejectsMalformedGraphParameterMetadataAtomically)
	{
		FRDGBuilder Builder;
		EXPECT_DEATH(Builder.AllocParameters<FMalformedGraphParameters>(), "FMalformedGraphParameters.Texture");
	}

	TEST_F(FRDGTests, RejectsParameterMetadataThatOmitsAnInteriorMember)
	{
		EXPECT_DEATH(BuildRDGParameterLayout(
			FGappedGraphParameters::GetRDGParametersMetadata(),
			static_cast<uint32>(sizeof(FGappedGraphParameters)),
			static_cast<uint32>(alignof(FGappedGraphParameters))), "member coverage incomplete");
	}

	TEST_F(FRDGTests, RejectsParameterMetadataThatOmitsItsLastMember)
	{
		EXPECT_DEATH(BuildRDGParameterLayout(
			FTruncatedTailGraphParameters::GetRDGParametersMetadata(),
			static_cast<uint32>(sizeof(FTruncatedTailGraphParameters)),
			static_cast<uint32>(alignof(FTruncatedTailGraphParameters))), "member coverage incomplete");
	}

	TEST_F(FRDGTests, AcceptsCoverageOfAnEmptyParameterStructure)
	{
		// A structure that declares no graph uses has no coverage to prove.
		const auto Result = BuildRDGParameterLayout(
			FFirstLifetimeGraphParameters::GetRDGParametersMetadata(),
			static_cast<uint32>(sizeof(FFirstLifetimeGraphParameters)),
			static_cast<uint32>(alignof(FFirstLifetimeGraphParameters)));
		EXPECT_TRUE(Result);
	}

	TEST_F(FRDGTests, OpaqueMembersCompleteCoverageWithoutOwningGraphUses)
	{
		const FRDGParameterLayout* Layout =
			GetRDGParameterLayout<FOpaqueDataGraphParameters>();
		ASSERT_NE(Layout, nullptr);
		// Only the texture contributes a leaf and a flattened element.
		ASSERT_EQ(Layout->Leaves.size(), 1u);
		ASSERT_EQ(Layout->Elements.size(), 1u);
		EXPECT_EQ(Layout->Elements[0].FieldPath,
			"FOpaqueDataGraphParameters.Texture");
		EXPECT_EQ(Layout->TextureElements.size(), 1u);

		FRDGBuilder Builder;
		// An imported texture already has contents, so the declared read needs no
		// producer pass of its own.
		const auto Texture = Builder.RegisterExternalTexture(
			MakeGraphTexture("OpaqueTexture"), "OpaqueTexture",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FOpaqueDataGraphParameters>();
		ASSERT_TRUE(Parameters.IsValid());
		Parameters->Texture = {Texture, WholeColor()};
		Parameters->Count = 7;
		Parameters->Generation = 11;
		const auto Pass = Builder.AddPass("OpaqueDataPass",
			ERDGPassType::Graphics, Parameters,
			[](FRHICommandListImmediate&, const FOpaqueDataGraphParameters&,
				const FRDGParameterResolver&) {});
		ASSERT_TRUE(Pass.IsValid());
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		// One declared read; the CPU-only members must not appear as uses.
		const auto Uses = Builder.Capture().Uses;
		ASSERT_EQ(Uses.size(), 1u);
		EXPECT_EQ(Uses[0].ParameterPath, "FOpaqueDataGraphParameters.Texture");
	}

	TEST_F(FRDGTests, RasterPassRejectsManagedAttachmentAtDeclaration)
	{
		FRDGBuilder Builder;
		const auto Texture = Builder.CreateTexture(
			DescribeGraphTexture(*MakeGraphTexture("ManagedRaster")),
			"ManagedRaster");
		auto Parameters = Builder.AllocParameters<FManagedRasterParameters>();
		Parameters->Color = {Texture, WholeColor()};
		EXPECT_DEATH(Builder.AddRasterPass("ManagedRasterPass",
			Parameters,
			[](FRHICommandListImmediate&, const FManagedRasterParameters&,
				const FRDGParameterResolver&) {}), "raster binding unsupported: ManagedRasterPass");
	}

	TEST_F(FRDGTests, RasterPassRejectsMissingAttachmentAtDeclaration)
	{
		FRDGBuilder Builder;
		const auto Texture = Builder.CreateTexture(
			DescribeGraphTexture(*MakeGraphTexture("RasterInput")), "RasterInput");
		auto Parameters = Builder.AllocParameters<FReadOnlyRasterParameters>();
		Parameters->Input = {Texture, WholeColor()};
		EXPECT_DEATH(Builder.AddRasterPass("AttachmentFreeRasterPass",
			Parameters,
			[](FRHICommandListImmediate&, const FReadOnlyRasterParameters&,
				const FRDGParameterResolver&) {}), "raster binding unsupported");
	}

	TEST_F(FRDGTests, ParameterLayoutsAreSharedFlattenedAndTypeIsolated)
	{
		const FRDGParameterLayout* First =
			GetRDGParameterLayout<FGraphParameterLayoutFixture>();
		const FRDGParameterLayout* Second =
			GetRDGParameterLayout<FGraphParameterLayoutFixture>();
		const FRDGParameterLayout* Other =
			GetRDGParameterLayout<FNestedGraphParameters>();
		ASSERT_NE(First, nullptr);
		EXPECT_EQ(First, Second);
		EXPECT_NE(First, Other);
		EXPECT_EQ(First->Metadata,
			FGraphParameterLayoutFixture::GetRDGParametersMetadata());
		ASSERT_EQ(First->Leaves.size(), 6u);
		ASSERT_EQ(First->Elements.size(), 7u);
		EXPECT_EQ(First->Elements[0].FieldPath,
			"FGraphParameterLayoutFixture.Input");
		EXPECT_EQ(First->Elements[2].FieldPath,
			"FGraphParameterLayoutFixture.Buffers[1]");
		EXPECT_EQ(First->Elements.back().FieldPath,
			"FGraphParameterLayoutFixture.Nested.Completion");
		EXPECT_EQ(First->TextureElements.size(), 2u);
		EXPECT_EQ(First->BufferElements.size(), 2u);
		EXPECT_EQ(First->AttachmentElements.size(), 2u);
		EXPECT_EQ(First->TokenElements.size(), 1u);
		EXPECT_TRUE(First->ValueElements.empty());
		EXPECT_EQ(First->OffsetIndex.size(), First->Elements.size());
		const FRDGParameterLayout* Composed =
			GetRDGParameterLayout<FComposedTextureArrayParameters>();
		ASSERT_NE(Composed, nullptr);
		ASSERT_EQ(Composed->ShaderBindings.size(), 1u);
		EXPECT_EQ(Composed->ShaderBindings[0].Name, "Textures");
		EXPECT_EQ(Composed->Leaves[
			Composed->ShaderBindings[0].LeafIndex].Metadata->ArraySize, 2u);


	}

	TEST_F(FRDGTests, DestroysUncompiledParametersExactlyOnceInReverseOrder)
	{
		std::vector<int> DestructionOrder;
		GParameterDestructionOrder = &DestructionOrder;
		{
			FRDGBuilder Builder;
			auto First = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
			auto Second = Builder.AllocParameters<FSecondLifetimeGraphParameters>();
			ASSERT_TRUE(First.IsValid());
			ASSERT_TRUE(Second.IsValid());
		}
		GParameterDestructionOrder = nullptr;
		EXPECT_EQ(DestructionOrder, (std::vector<int>{2, 1}));
	}

	TEST_F(FRDGTests, KeepsParametersWithBuilderAcrossCompileFailure)
	{
		std::vector<int> DestructionOrder;
		GParameterDestructionOrder = &DestructionOrder;
		{
			FRDGBuilder Builder;
			auto Parameters =
				Builder.AllocParameters<FFirstLifetimeGraphParameters>();
			Builder.Configure({.Budget = {.MaxPasses = 0}});
			FRDGBuilderTestAccessor::AddPass(Builder, "Rejected", ERDGPassType::Graphics);
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_FALSE(Result.has_value());
			EXPECT_TRUE(Parameters.IsValid());
			EXPECT_TRUE(DestructionOrder.empty());
		}
		GParameterDestructionOrder = nullptr;
		EXPECT_EQ(DestructionOrder, (std::vector<int>{1}));
	}

	TEST_F(FRDGTests, KeepsParametersUntilBuilderDestruction)
	{
		std::vector<int> DestructionOrder;
		GParameterDestructionOrder = &DestructionOrder;
		TRDGParametersRef<FFirstLifetimeGraphParameters> Parameters;
		{
			FRDGBuilder Builder;
			Parameters = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
			Builder.Execute(GetCommandList());
			EXPECT_TRUE(Parameters.IsValid());
			EXPECT_TRUE(DestructionOrder.empty());
		}
		EXPECT_FALSE(Parameters.IsValid());
		GParameterDestructionOrder = nullptr;
		EXPECT_EQ(DestructionOrder, (std::vector<int>{1}));
	}

	TEST_F(FRDGTests, KeepsParametersAcrossPreparationFailure)
	{
		std::vector<int> DestructionOrder;
		GParameterDestructionOrder = &DestructionOrder;
		TRDGParametersRef<FFirstLifetimeGraphParameters> Parameters;
		{
			FRDGBuilder Builder;
			Parameters = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
			const auto Texture = Builder.CreateTexture(FRDGTextureDesc{
				.Texture = FRHITextureCreateDesc::Create2D("MissingBacking", 16, 16,
					EPixelFormat::RGBA8_UNORM)}, "MissingBacking");
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "UseMissingBacking", ERDGPassType::Graphics);
			FRDGBuilderTestAccessor::UseColorAttachment(Builder, Pass, Texture, WholeColor(),
				ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store);
			EXPECT_DEATH(Builder.Execute(GetCommandList()), "allocator");
			EXPECT_TRUE(Parameters.IsValid());
			EXPECT_TRUE(DestructionOrder.empty());
		}
		EXPECT_FALSE(Parameters.IsValid());
		GParameterDestructionOrder = nullptr;
		EXPECT_EQ(DestructionOrder, (std::vector<int>{1}));
	}

	TEST_F(FRDGTests, ParameterizedPassMatchesEveryManualUseKind)
	{
		auto BuildCapture = [](bool bParameterized) {
			auto InputTexture = MakeGraphTexture("Input");
			auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
				"Buffer", 256, 4, EBufferUsageFlags::UnorderedAccess
			));
			auto ColorTexture = MakeGraphTexture("Color");
			auto DepthTexture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
								 "Depth", 64, 64, EPixelFormat::D32
			)
								 .SetFlags(ETextureCreateFlags::DepthStencilTargetable));
			auto ManagedColorTexture = MakeGraphTexture("ManagedColor");
			auto ManagedDepthTexture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
								 "ManagedDepth", 64, 64, EPixelFormat::D32
			)
								 .SetFlags(ETextureCreateFlags::DepthStencilTargetable));
			auto ManagedTexture = MakeGraphTexture("ManagedTexture");

			FRDGBuilder Builder;
			const auto Input = Builder.RegisterExternalTexture(InputTexture, "Input", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			const auto BufferHandle = Builder.RegisterExternalBuffer(Buffer, "Buffer", ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderReadWrite);
			const auto Color = CreateTestTexture(Builder, "Color", ColorTexture);
			const auto Depth = CreateTestTexture(Builder, "Depth", DepthTexture);
			const auto ManagedColor = CreateTestTexture(Builder, "ManagedColor", ManagedColorTexture, ERHIAccess::GraphicsShaderRead);
			const auto ManagedDepth = CreateTestTexture(Builder, "ManagedDepth", ManagedDepthTexture, ERHIAccess::GraphicsShaderRead);
			const auto Managed = CreateTestTexture(Builder, "ManagedTexture", ManagedTexture, ERHIAccess::GraphicsShaderRead);
			const auto Completion = Builder.CreateToken("Completion");

			if (bParameterized)
			{
				auto Parameters = Builder.AllocParameters<FAllGraphUseParameters>();
				Parameters->Inputs[0] = FRDGTextureParameter{
					Input, WholeColor()};
				Parameters->Inputs[1] = {};
				Parameters->Buffer = {BufferHandle, 32, 128};
				Parameters->Color = {Color, WholeColor()};
				Parameters->Depth = {Depth,
					{ERHITextureAspect::Depth, 0, 1, 0, 1}};
				Parameters->ManagedColor = {ManagedColor, WholeColor()};
				Parameters->ManagedDepth =
					FRDGDepthStencilAttachmentParameter{ManagedDepth,
						{ERHITextureAspect::Depth, 0, 1, 0, 1}};
				Parameters->ManagedTexture = {Managed, WholeColor()};
				Parameters->Nested.Completion = {Completion};
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "AllUses",
					ERDGPassType::Graphics, Parameters);
				EXPECT_TRUE(Pass.IsValid());
			}
			else
			{
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder,
					"AllUses", ERDGPassType::Graphics);
				FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Input, WholeColor(),
					ERDGUse::Read, ERHIAccess::GraphicsShaderRead);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, BufferHandle, 32, 128,
					ERDGUse::ReadWrite,
					ERHIAccess::GraphicsShaderReadWrite);
				FRDGBuilderTestAccessor::UseColorAttachment(Builder, Pass, Color, WholeColor(),
					ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store);
				FRDGBuilderTestAccessor::UseDepthStencilAttachment(Builder, Pass, Depth,
					{ERHITextureAspect::Depth, 0, 1, 0, 1},
					ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store);
				FRDGBuilderTestAccessor::UseManagedColorAttachment(Builder, Pass, ManagedColor, WholeColor(),
					ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store,
					ERHIAccess::GraphicsShaderRead);
				FRDGBuilderTestAccessor::UseManagedDepthStencilAttachment(Builder, Pass, ManagedDepth,
					{ERHITextureAspect::Depth, 0, 1, 0, 1},
					ERHIRenderTargetLoadAction::Clear,
					ERHIRenderTargetStoreAction::Store,
					ERHIAccess::GraphicsShaderRead);
				FRDGBuilderTestAccessor::UseManagedTexture(Builder, Pass, Managed, WholeColor(),
					ERDGUse::Write,
					ERHIAccess::GraphicsShaderReadWrite,
					ERHIAccess::GraphicsShaderRead, true);
				FRDGBuilderTestAccessor::UseToken(Builder, Pass, Completion, ERDGUse::Write);
			}

			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_TRUE(Result.has_value()) << Result.error();
			return Builder.Capture();
		};

		const auto Manual = BuildCapture(false);
		const auto Parameterized = BuildCapture(true);
		EXPECT_EQ(Parameterized.ExecutionPlan, Manual.ExecutionPlan);
		ASSERT_EQ(Parameterized.Passes.size(), 1u);
		EXPECT_EQ(Parameterized.Passes[0].ParameterStructName,
			"FAllGraphUseParameters");
		EXPECT_TRUE(Manual.Passes[0].ParameterStructName.empty());
		ASSERT_EQ(Parameterized.Parameters.size(), 9u);
		EXPECT_EQ(Parameterized.Parameters[0].FieldPath,
			"FAllGraphUseParameters.Inputs[0]");
		EXPECT_TRUE(Parameterized.Parameters[0].bPresent);
		EXPECT_EQ(Parameterized.Parameters[0].ResourceId,
			Parameterized.Uses[0].ResourceId);
		EXPECT_EQ(Parameterized.Parameters[1].FieldPath,
			"FAllGraphUseParameters.Inputs[1]");
		EXPECT_FALSE(Parameterized.Parameters[1].bPresent);
		EXPECT_EQ(Parameterized.Parameters[1].ResourceId,
			std::numeric_limits<uint32>::max());
		EXPECT_EQ(Parameterized.Parameters.back().Kind,
			ERDGParameterMemberKind::Token);
		ASSERT_EQ(Parameterized.Uses.size(), 8u);
		const std::array ExpectedPaths{
			"FAllGraphUseParameters.Inputs[0]",
			"FAllGraphUseParameters.Buffer",
			"FAllGraphUseParameters.Color",
			"FAllGraphUseParameters.Depth",
			"FAllGraphUseParameters.ManagedColor",
			"FAllGraphUseParameters.ManagedDepth",
			"FAllGraphUseParameters.ManagedTexture",
			"FAllGraphUseParameters.Nested.Completion",
		};
		for (uint32 Index = 0; Index < ExpectedPaths.size(); ++Index)
			EXPECT_EQ(Parameterized.Uses[Index].ParameterPath,
				ExpectedPaths[Index]);
		EXPECT_TRUE(Manual.Uses[0].ParameterPath.empty());
	}

	TEST_F(FRDGTests, ParameterizedPassRejectsExactInvalidFieldPaths)
	{
		auto Texture = MakeGraphTexture("Texture");
		auto ForeignTexture = MakeGraphTexture("ForeignTexture");
		FRDGBuilder ForeignBuilder;
		const auto Foreign = CreateTestTexture(ForeignBuilder, "ForeignTexture", ForeignTexture);

		{
			FRDGBuilder Builder;
			const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
			Parameters->Textures = {{{Local, WholeColor()},
				{Foreign, WholeColor()}}};
			EXPECT_DEATH(FRDGBuilderTestAccessor::AddPass(Builder, "ForeignHandle",
				ERDGPassType::Graphics, Parameters), "resource handle invalid");
		}

		{
			FRDGBuilder Builder;
			const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
			Parameters->Textures = {{{Local,
				{ERHITextureAspect::Color, 1, 1, 0, 1}},
				{Local, WholeColor()}}};
			EXPECT_DEATH(FRDGBuilderTestAccessor::AddPass(Builder, "InvalidRange",
				ERDGPassType::Graphics, Parameters), "texture range invalid");
		}

		{
			auto BuildCompatibleReads = [&] {
				FRDGBuilder Builder;
				const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
				auto Parameters =
					Builder.AllocParameters<FTwoTextureGraphParameters>();
				Parameters->Textures = {{{Local, WholeColor()},
					{Local, {ERHITextureAspect::Color, 0, 1, 0, 1}}}};
				EXPECT_TRUE(FRDGBuilderTestAccessor::AddPass(Builder, "Overlap",
					ERDGPassType::Graphics,
					Parameters).IsValid());
				return FRDGBuilderTestAccessor::Compile(Builder);
			};
			const auto Compatible = BuildCompatibleReads();
			ASSERT_TRUE(Compatible) << Compatible.error();
		}

		{
			FRDGBuilder Builder;
			const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
			Parameters->Textures = {{{Local, WholeColor()},
				{Local, WholeColor()}}};
			EXPECT_RDG_CHECK(FRDGBuilderTestAccessor::AddPass(Builder, "WrongDomain",
				ERDGPassType::Compute, Parameters), "pass access incompatible");
		}
	}

	TEST_F(FRDGTests, ValidatedParameterDeclarationsStillRequireGraphValidation)
	{
		{
			FRDGBuilder Builder;
			auto Parameters = Builder.AllocParameters<FComposedTextureArrayParameters>();
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Cyclic", ERDGPassType::Graphics,
				Parameters);
			ASSERT_TRUE(Pass.IsValid());
			EXPECT_DEATH(Builder.AddPassDependency(Pass, Pass), "dependency not forward");
		}
		{
			FRDGBuilder Builder;
			const auto Texture = CreateTestTexture(Builder, "Missing", MakeGraphTexture("Missing"));
			auto Parameters = Builder.AllocParameters<FComposedTextureArrayParameters>();
			Parameters->Textures[0] = FRDGTextureParameter{Texture, WholeColor()};
			ASSERT_TRUE(FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Graphics,
				Parameters).IsValid());
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_FALSE(Result.has_value());
			EXPECT_TRUE(Result.error().contains("resource producer missing"));
		}
	}

	TEST_F(FRDGTests, ManualTextureDeclarationsRejectInvalidAndParameterizedPasses)
	{
		using FDeclare = void (*)(FRDGBuilder&, FRDGPassHandle, FRDGTextureRef);
		const std::array<FDeclare, 6> Declarations{
			[](FRDGBuilder& Builder, FRDGPassHandle Pass, FRDGTextureRef Texture) {
				FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Texture, WholeColor(),
					ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true);
			},
			[](FRDGBuilder& Builder, FRDGPassHandle Pass, FRDGTextureRef Texture) {
				FRDGBuilderTestAccessor::UseColorAttachment(Builder, Pass, Texture, WholeColor(),
					ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::DontCare);
			},
			[](FRDGBuilder& Builder, FRDGPassHandle Pass, FRDGTextureRef Texture) {
				FRDGBuilderTestAccessor::UseDepthStencilAttachment(Builder, Pass, Texture, WholeColor(),
					ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::DontCare);
			},
			[](FRDGBuilder& Builder, FRDGPassHandle Pass, FRDGTextureRef Texture) {
				FRDGBuilderTestAccessor::UseManagedColorAttachment(Builder, Pass, Texture, WholeColor(),
					ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::DontCare, ERHIAccess::GraphicsShaderRead);
			},
			[](FRDGBuilder& Builder, FRDGPassHandle Pass, FRDGTextureRef Texture) {
				FRDGBuilderTestAccessor::UseManagedDepthStencilAttachment(Builder, Pass, Texture, WholeColor(),
					ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::DontCare, ERHIAccess::GraphicsShaderRead);
			},
			[](FRDGBuilder& Builder, FRDGPassHandle Pass, FRDGTextureRef Texture) {
				FRDGBuilderTestAccessor::UseManagedTexture(Builder, Pass, Texture, WholeColor(),
					ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderRead, true);
			}};
		for (size_t Index = 0; Index < Declarations.size(); ++Index)
			for (const bool bParameterized : {false, true})
			{
				SCOPED_TRACE(Index);
				SCOPED_TRACE(bParameterized);
				FRDGBuilder Builder;
				FRDGPassHandle Pass;
				if (bParameterized)
				{
					auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();
					Parameters->Completion = {Builder.CreateToken("Completion")};
					Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Parameterized",
						ERDGPassType::Graphics, Parameters);
					ASSERT_TRUE(Pass.IsValid());
				}
				if (!bParameterized)
					EXPECT_DEATH(Declarations[Index](Builder, Pass, {}), "pass handle invalid");
#if DO_CHECK
				else
					EXPECT_DEATH(Declarations[Index](Builder, Pass, {}), "manual use on parameterized pass");
#endif
			}
	}

	TEST_F(FRDGTests, ParameterizedPassBorrowsParametersAndChecksAuthority)
	{
		{
			FRDGBuilder Builder;
			const auto Token = Builder.CreateToken("Token");
			auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();
			Parameters->Completion = {Token};
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Parameterized",
				ERDGPassType::Graphics, Parameters);
			ASSERT_TRUE(Pass.IsValid());
			EXPECT_RDG_CHECK(FRDGBuilderTestAccessor::UseToken(Builder, Pass, Token, ERDGUse::Write), "manual use on parameterized pass");
		}

		{
			FRDGBuilder Builder;
			const auto Token = Builder.CreateToken("Token");
			auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();
			Parameters->Completion = {Token};
			EXPECT_TRUE(FRDGBuilderTestAccessor::AddPass(Builder, "First", ERDGPassType::Graphics,
				Parameters).IsValid());
			EXPECT_TRUE(Parameters.IsValid());
			EXPECT_RDG_CHECK((void)Parameters.Get(), "read-only");
			EXPECT_TRUE(FRDGBuilderTestAccessor::AddPass(Builder, "Second", ERDGPassType::Graphics,
				Parameters).IsValid());
		}

		{
			FRDGBuilder Owner;
			auto Parameters = Owner.AllocParameters<FNestedGraphParameters>();
			FRDGBuilder Other;
			// The foreign index is in range and has the same layout locally.
			auto Local = Other.AllocParameters<FNestedGraphParameters>();
			EXPECT_DEATH(FRDGBuilderTestAccessor::AddPass(Other, "ForeignAllocation",
				ERDGPassType::Graphics, Parameters), "parameter allocation invalid");
		}
	}

	TEST_F(FRDGTests, InvalidPassAndDispatchHintFailAtDeclaration)
	{
		auto Texture = MakeGraphTexture("Texture");
		FRDGBuilder Builder;
		const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
		Parameters->Textures = {{{Local,
			{ERHITextureAspect::Color, 4, 1, 0, 1}}, {Local, WholeColor()}}};
		EXPECT_DEATH(Builder.AddPass("Invalid", ERDGPassType::Graphics, Parameters,
			[](FRHICommandListImmediate&, const FTwoTextureGraphParameters&, const FRDGParameterResolver&) {}),
			"texture range invalid");
		EXPECT_DEATH(Builder.AddDispatchHint({}), "pass handle invalid");
	}

	TEST_F(FRDGTests, ParameterTraversalPreservesEveryArrayElement)
	{
		FRDGBuilder Builder;
		auto Parameters = Builder.AllocParameters<FLargeTokenGraphParameters>();
		for (uint32 Index = 0; Index < Parameters->Tokens.size(); ++Index)
			Parameters->Tokens[Index] = {
				Builder.CreateToken("Token." + std::to_string(Index))};
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "LargeParameters",
			ERDGPassType::Graphics, Parameters);
		ASSERT_TRUE(Pass.IsValid());
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		EXPECT_EQ(Builder.Capture().Uses.size(), 128u);
		EXPECT_EQ(Builder.Capture().Uses.back().ParameterPath,
			"FLargeTokenGraphParameters.Tokens[127]");
	}

	TEST_F(FRDGTests, ParameterResolverResolvesDeclaredGraphicsResources)
	{
		auto InputTexture = MakeGraphTexture("Input");
		auto ColorTexture = MakeGraphTexture("Color");
		auto DepthTexture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
							 "Depth", 64, 64, EPixelFormat::D32
		)
							 .SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		auto ManagedTexture = MakeGraphTexture("ManagedTexture");
		FRDGBuilder Builder;
		const auto Input = Builder.RegisterExternalTexture(InputTexture, "Input", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Color = CreateTestTexture(Builder, "Color", ColorTexture, ERHIAccess::GraphicsShaderRead);
		const auto Depth = Builder.RegisterExternalTexture(DepthTexture, "Depth", ERHIAccess::DepthStencilReadWrite, ERHIAccess::DepthStencilReadWrite);
		const auto Managed = CreateTestTexture(Builder, "Managed", ManagedTexture, ERHIAccess::GraphicsShaderRead);
		const auto Completion = Builder.CreateToken("Completion");
		auto Parameters = Builder.AllocParameters<FGraphParameterLayoutFixture>();
		Parameters->Input = {Input, WholeColor()};
		Parameters->Buffers[0] = {};
		Parameters->Buffers[1] = {};
		Parameters->Color = {Color, WholeColor()};
		Parameters->Depth = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
		Parameters->Managed = {Managed, WholeColor()};
		Parameters->Nested.Completion = {Completion};
		uint32 CallbackCount = 0;
		Builder.AddPass("ResolveGraphics", ERDGPassType::Graphics,
			Parameters,
			[&](FRHICommandListImmediate&,
				const FGraphParameterLayoutFixture& Values,
				const FRDGParameterResolver& Resolver) {
				static_assert(std::is_const_v<std::remove_reference_t<decltype(Values)>>);
				EXPECT_EQ(Resolver.GetTexture(Values.Input), InputTexture.GetReference());
				EXPECT_EQ(Resolver.GetBuffer(Values.Buffers[0]), nullptr);
				const auto ColorView = Resolver.GetColorAttachment(Values.Color);
				EXPECT_EQ(ColorView.Texture, ColorTexture.GetReference());
				EXPECT_EQ(ColorView.LoadAction, ERHIRenderTargetLoadAction::Clear);
				EXPECT_TRUE(ColorView.bPassManagedTransition);
				const auto DepthView = Resolver.GetDepthStencilAttachment(Values.Depth);
				EXPECT_EQ(DepthView.Texture, DepthTexture.GetReference());
				EXPECT_EQ(Resolver.GetTexture(Values.Managed), ManagedTexture.GetReference());
				++CallbackCount;
			});

		FTestRDGAllocator Allocator;
		Allocator.TextureOverrides.emplace(1, ColorTexture);
		Allocator.TextureOverrides.emplace(3, ManagedTexture);

		Builder.Execute(GetCommandList(), &Allocator);
		ASSERT_TRUE(Builder.HasCompiledPlan());

		EXPECT_EQ(CallbackCount, 1u);
	}

	TEST_F(FRDGTests, ParameterResolverSkipsEmptyResource)
	{
		auto Texture = MakeGraphTexture("Optional", 2);
		FRDGBuilder Builder;
		const auto Handle = Builder.RegisterExternalTexture(Texture, "Optional",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters =
			Builder.AllocParameters<FComposedTextureArrayParameters>();
		Parameters->Textures[0] = FRDGTextureParameter{Handle,
			{ERHITextureAspect::Color, 0, 1, 0, 1}};
		Builder.AddPass("NullableResource", ERDGPassType::Graphics,
			Parameters,
			[&](FRHICommandListImmediate&,
				const FComposedTextureArrayParameters& Values,
				const FRDGParameterResolver& Resolver) {
				EXPECT_EQ(Resolver.GetTexture(Values.Textures[0]),
					Texture.GetReference());
				EXPECT_EQ(Resolver.GetTexture(Values.Textures[1]), nullptr);
			});

		Builder.Execute(GetCommandList());
		ASSERT_TRUE(Builder.HasCompiledPlan());

	}

	TEST_F(FRDGTests, ParameterResolverSupportsComputeAndCopyDomains)
	{
		auto ComputeTexture = MakeGraphTexture("Compute");
		auto CopyTexture = MakeGraphTexture("Copy");
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Buffer", 64, 4, EBufferUsageFlags::UnorderedAccess
		));
		FRDGBuilder Builder;
		const auto ComputeTextureHandle = Builder.RegisterExternalTexture(ComputeTexture, "Compute", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto CopyTextureHandle = Builder.RegisterExternalTexture(CopyTexture, "Copy", ERHIAccess::TransferRead, ERHIAccess::TransferRead);
		const auto BufferHandle = Builder.RegisterExternalBuffer(Buffer, "Buffer", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		auto ComputeParameters = Builder.AllocParameters<FComputeResolutionParameters>();
		ComputeParameters->Texture = {ComputeTextureHandle, WholeColor()};
		ComputeParameters->Buffer = {BufferHandle, 0, 64};
		uint32 CallbackCount = 0;
		Builder.AddPass("ResolveCompute", ERDGPassType::Compute, ComputeParameters, [&](FRHICommandListImmediate&, const FComputeResolutionParameters& Values, const FRDGParameterResolver& Resolver) {
			EXPECT_EQ(Resolver.GetTexture(Values.Texture), ComputeTexture.GetReference());
			EXPECT_EQ(Resolver.GetBuffer(Values.Buffer), Buffer.GetReference());
			++CallbackCount;
		});
		auto CopyParameters = Builder.AllocParameters<FCopyResolutionParameters>();
		CopyParameters->Texture = {CopyTextureHandle, WholeColor()};
		Builder.AddPass("ResolveCopy", ERDGPassType::Copy, CopyParameters, [&](FRHICommandListImmediate&, const FCopyResolutionParameters& Values, const FRDGParameterResolver& Resolver) {
			EXPECT_EQ(Resolver.GetTexture(Values.Texture), CopyTexture.GetReference());
			++CallbackCount;
		});

		Builder.Execute(GetCommandList());
		ASSERT_TRUE(Builder.HasCompiledPlan());

		EXPECT_EQ(CallbackCount, 2u);
	}

	TEST_F(FRDGTests, ParameterResolverRejectsRawWrongKindAndWrongPassAccess)
	{
		static_assert(!CTextureResolverArgument<FRDGTextureRef>);
		static_assert(!CTextureResolverArgument<FRDGBufferParameter>);
		auto FirstTexture = MakeGraphTexture("First", 2);
		auto SecondTexture = MakeGraphTexture("Second", 2);
		FRDGBuilder Builder;
		const auto First = Builder.RegisterExternalTexture(FirstTexture, "First", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Second = Builder.RegisterExternalTexture(SecondTexture, "Second", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto FirstParameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
		FirstParameters->Textures = {{{First,
			{ERHITextureAspect::Color, 0, 1, 0, 1}}, {First,
			{ERHITextureAspect::Color, 1, 1, 0, 1}}}};
		auto SecondParameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
		SecondParameters->Textures = {{{Second,
			{ERHITextureAspect::Color, 0, 1, 0, 1}}, {Second,
			{ERHITextureAspect::Color, 1, 1, 0, 1}}}};
		const auto* WrongPassMember = &SecondParameters->Textures[0];
		Builder.AddPass("FirstPass", ERDGPassType::Graphics,
			FirstParameters,
			[WrongPassMember](FRHICommandListImmediate&,
				const FTwoTextureGraphParameters&,
				const FRDGParameterResolver& Resolver) {
				Resolver.GetTexture(*WrongPassMember);
			});
		FRDGBuilderTestAccessor::AddPass(Builder, "SecondPass", ERDGPassType::Graphics,
			SecondParameters);

		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
			"pass 'FirstPass'.*requested capability 'texture'");
	}

	TEST_F(FRDGTests, ParameterResolverRejectsCopiedAndForeignOptionalMembers)
	{
		auto Texture = MakeGraphTexture("Declared", 2);
		FRDGBuilder Builder;
		const auto Handle = Builder.RegisterExternalTexture(Texture, "Declared", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
		Parameters->Textures = {{{Handle,
			{ERHITextureAspect::Color, 0, 1, 0, 1}}, {Handle,
			{ERHITextureAspect::Color, 1, 1, 0, 1}}}};
		const FRDGTextureParameter Copied = Parameters->Textures[0];
		const FRDGTextureParameter ForeignOptional;
		Builder.AddPass("Copied", ERDGPassType::Graphics,
			Parameters,
			[&](FRHICommandListImmediate&, const FTwoTextureGraphParameters&,
				const FRDGParameterResolver& Resolver) {
				if (Copied.Texture) Resolver.GetTexture(Copied);
				else Resolver.GetTexture(ForeignOptional);
			});

		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
			"not declared by the executing pass parameters");

		// Only a declared nullable field can resolve an empty handle.
		FRDGBuilder OptionalBuilder;
		const auto OptionalHandle = OptionalBuilder.RegisterExternalTexture(Texture, "Declared", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto OptionalParameters =
			OptionalBuilder.AllocParameters<FTwoTextureGraphParameters>();
		OptionalParameters->Textures = {{{OptionalHandle,
			{ERHITextureAspect::Color, 0, 1, 0, 1}}, {OptionalHandle,
			{ERHITextureAspect::Color, 1, 1, 0, 1}}}};
		OptionalBuilder.AddPass("ForeignOptional", ERDGPassType::Graphics,
			OptionalParameters,
			[&](FRHICommandListImmediate&, const FTwoTextureGraphParameters&,
				const FRDGParameterResolver& Resolver) {
				Resolver.GetTexture(ForeignOptional);
			});

		EXPECT_DEATH(static_cast<void>(OptionalBuilder.Execute(
			GetCommandList())),
			"not declared by the executing pass parameters");
	}

	TEST_F(FRDGTests, ParameterizedCallbacksStayAtomicWhenCulledOrUnavailable)
	{
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true});
			const auto Token = Builder.CreateToken("CulledToken");
			auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();
			Parameters->Completion = {Token};
			bool bExecuted = false;
			Builder.AddPass("Culled", ERDGPassType::Graphics,
				Parameters,
				[&](FRHICommandListImmediate&, const FNestedGraphParameters&,
					const FRDGParameterResolver&) { bExecuted = true; });

			Builder.Execute(GetCommandList());
			ASSERT_TRUE(Builder.HasCompiledPlan());
			const auto Capture = Builder.Capture();
			EXPECT_TRUE(Capture.Passes.empty());
			ASSERT_EQ(Capture.Parameters.size(), 1u);
			EXPECT_EQ(Capture.Parameters[0].PassDeclarationIndex, 0u);
			EXPECT_EQ(Capture.Parameters[0].FieldPath,
				"FNestedGraphParameters.Completion");

			EXPECT_FALSE(bExecuted);
		}
		{
			FRDGBuilder Builder;
			const auto Buffer = Builder.CreateBuffer(
				FRDGBufferDesc{.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "Unavailable");
			auto Parameters = Builder.AllocParameters<FUnavailableBufferParameters>();
			Parameters->Buffer = {Buffer, 0, 64};
			Builder.AddPass("Unavailable", ERDGPassType::Compute,
				Parameters,
				[&](FRHICommandListImmediate&, const FUnavailableBufferParameters&,
					const FRDGParameterResolver&) { throw std::runtime_error("unexpected recording"); });

			FTestRDGAllocator Allocator;
			Allocator.bOmitResources = true;

			EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "backing");
		}
	}

	TEST_F(FRDGTests, LogicalBarrierBatchesResolveBackingsWithoutMutatingPlan)
	{
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		const auto BufferA = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"A", 64, 4, EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy));
		const auto BufferB = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"B", 128, 4, EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy));
		const auto TextureA = MakeGraphTexture("A", 2);
		const auto TextureB = MakeGraphTexture("B");
		std::vector<FRDGBarrierBatch> Plan;
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true});
			const auto A = CreateTestBuffer(Builder, "A", BufferA, ERHIAccess::TransferRead);
			const auto TA = CreateTestTexture(Builder, "TA", TextureA, ERHIAccess::TransferRead);
			const auto Unused = CreateTestBuffer(Builder, "Unused", BufferA);
			const auto B = CreateTestBuffer(Builder, "B", BufferB, ERHIAccess::TransferRead);
			const auto TB = CreateTestTexture(Builder, "TB", TextureB, ERHIAccess::TransferRead);
			const auto Culled = FRDGBuilderTestAccessor::AddPass(Builder, "Culled", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Culled, Unused, 0, 64,
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Write, B, 0, 128,
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			FRDGBuilderTestAccessor::UseTexture(Builder, Write, TB, WholeColor(),
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Write, A, 0, 64,
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			FRDGBuilderTestAccessor::UseTexture(Builder, Write, TA, WholeColor(2),
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Copy);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Read, B, 32, 32,
				ERDGUse::Read, ERHIAccess::TransferRead);
			FRDGBuilderTestAccessor::UseTexture(Builder, Read, TA,
				{ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::TransferRead);
			Builder.MarkPassRoot(Write, "barrier fixture");
			Builder.MarkPassRoot(Read, "barrier fixture");
			const auto Empty = FRDGBuilderTestAccessor::AddPass(Builder, "Empty", ERDGPassType::Copy);
			Builder.MarkPassRoot(Empty, "empty batch fixture");
			FTestRDGAllocator Allocator;
			Allocator.BufferOverrides = {{0, BufferA}, {3, BufferB}};
			Allocator.TextureOverrides = {{1, TextureA}, {4, TextureB}};
			Allocator.OnAllocate = [&] {
				if (!Plan.empty()) return;
				for (const auto& Pass : Builder.GetPasses()) Plan.push_back(Pass.Barriers);
				Plan.push_back(Builder.GetFinalBarriers());
			};

			Builder.Execute(Commands, &Allocator);

			EXPECT_EQ(Allocator.AllocationCount, 4u);
			ASSERT_EQ(Builder.GetPasses().size(), 3u);
			ASSERT_EQ(Plan.size(), 4u);
			for (size_t Index = 0; Index < Plan.size(); ++Index)
			{
				const auto& After = Index < Builder.GetPasses().size()
					? Builder.GetPasses()[Index].Barriers : Builder.GetFinalBarriers();
				EXPECT_TRUE(std::ranges::equal(Plan[Index].GetBufferTransitions(), After.GetBufferTransitions()));
				EXPECT_TRUE(std::ranges::equal(Plan[Index].GetTextureTransitions(), After.GetTextureTransitions()));
			}
			ExpectCapturedBarriersMatchPlan(Builder);
		}
		// Replay only after the builder and its reusable RHI batch scratch have died.
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Backend.BufferBatches.size(), 3u);
		ASSERT_EQ(Backend.TextureBatches.size(), 3u);
		size_t BufferBatch = 0;
		size_t TextureBatch = 0;
		for (const auto& Batch : Plan)
		{
			if (!Batch.GetBufferTransitions().empty())
			{
				const auto& Recorded = Backend.BufferBatches[BufferBatch++];
				ASSERT_EQ(Recorded.size(), Batch.GetBufferTransitions().size());
				for (size_t Index = 0; Index < Recorded.size(); ++Index)
				{
					const auto& Logical = Batch.GetBufferTransitions()[Index];
					ASSERT_TRUE(Logical.ResourceId == 0 || Logical.ResourceId == 3);
					EXPECT_EQ(Recorded[Index], (FRHIBufferTransition{
						Logical.ResourceId == 0 ? BufferA.GetReference() : BufferB.GetReference(),
						Logical.Offset, Logical.Size, Logical.ExpectedBefore,
						Logical.RequiredAfter, Logical.bDiscardContents}));
				}
			}
			if (!Batch.GetTextureTransitions().empty())
			{
				const auto& Recorded = Backend.TextureBatches[TextureBatch++];
				ASSERT_EQ(Recorded.size(), Batch.GetTextureTransitions().size());
				for (size_t Index = 0; Index < Recorded.size(); ++Index)
				{
					const auto& Logical = Batch.GetTextureTransitions()[Index];
					ASSERT_TRUE(Logical.ResourceId == 1 || Logical.ResourceId == 4);
					EXPECT_EQ(Recorded[Index], (FRHITextureTransition{
						Logical.ResourceId == 1 ? TextureA.GetReference() : TextureB.GetReference(),
						Logical.Range, Logical.ExpectedBefore,
						Logical.RequiredAfter, Logical.bDiscardContents}));
				}
			}
		}
	}

	TEST_F(FRDGTests, SplitBarrierPlanPairsProducerAndConsumerAndPreservesFullFallback)
	{
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		FSplitBarrierTestRHI TestRHI;
		struct FScopedRHI final
		{
			FDynamicRHI* Previous = GDynamicRHI;
			explicit FScopedRHI(FDynamicRHI& Current) { GDynamicRHI = &Current; }
			~FScopedRHI() { GDynamicRHI = Previous; }
		} ScopedRHI(TestRHI);

		auto Physical = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Split", 64, 4, EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy));
		FRDGBuilder Builder;
		const auto Buffer = Builder.RegisterExternalBuffer(Physical, "Split",
			ERHIAccess::TransferRead, ERHIAccess::TransferRead);
		const auto Producer = FRDGBuilderTestAccessor::AddPass(Builder, "Producer", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Producer, Buffer, 0, 64,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		// Keep this split-barrier oracle across a bounded submission boundary.
		for (uint32 Index = 0; Index < 7; ++Index)
			FRDGBuilderTestAccessor::AddPass(Builder, "Independent" + std::to_string(Index), ERDGPassType::Graphics);
		const auto Consumer = FRDGBuilderTestAccessor::AddPass(Builder, "Consumer", ERDGPassType::Copy);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Consumer, Buffer, 0, 64,
			ERDGUse::Read, ERHIAccess::TransferRead);
		Builder.MarkPassRoot(Producer, "split producer");
		Builder.MarkPassRoot(Consumer, "split consumer");

		Builder.Execute(Executor.GetImmediateCommandList());

		const auto& Plan = Builder.GetExecutionPlan();
		ASSERT_EQ(Plan.SplitBarriers.size(), 1u);
		EXPECT_EQ(Plan.SplitBarriers[0].Producer.Index, 0u);
		EXPECT_EQ(Plan.SplitBarriers[0].Consumer.Index, 1u);
		ASSERT_EQ(Plan.SplitBarriers[0].HandoffIndices.size(), 1u);
		EXPECT_LT(Plan.SplitBarriers[0].HandoffIndices[0], Plan.Handoffs.size());

		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Backend.BarrierOperations, (std::vector<std::string>{
			"FullBuffer", "BeginSplit", "EndSplit", "FullBuffer"}));
		ASSERT_EQ(Backend.BufferBatches.size(), 2u);
		EXPECT_EQ(Backend.BufferBatches.back()[0].ExpectedBefore, ERHIAccess::ComputeShaderReadWrite);
		EXPECT_EQ(Backend.BufferBatches.back()[0].RequiredAfter, ERHIAccess::TransferRead);
	}

	TEST_F(FRDGTests, IndirectArgumentParametersCreateExactComputeToGraphicsDependency)
	{
		FRDGBuilder Builder;
		const auto Arguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess
				| EBufferUsageFlags::DrawIndirect)}, "IndirectArguments");
		auto Write = Builder.AllocParameters<FComposedComputeBufferParameters>();
		Write->OutputBuffer = {Arguments, 0, 64};
		FRDGBuilderTestAccessor::AddPass(Builder,
			"WriteArguments", ERDGPassType::Compute, Write);
		auto Parameters = Builder.AllocParameters<FIndirectArgumentParameters>();
		Parameters->Arguments = {Arguments, 16,
			sizeof(FRHIDrawIndexedIndirectArguments)};
		const auto Consumer = FRDGBuilderTestAccessor::AddPass(Builder,
			"DrawIndirect", ERDGPassType::Graphics, Parameters);
		Builder.MarkPassRoot(Consumer, "indirect draw");

		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetDependencies().size(), 1u);
		EXPECT_EQ(Builder.GetDependencies()[0].BeforePass, 0u);
		EXPECT_EQ(Builder.GetDependencies()[0].AfterPass, 1u);
		const auto Transitions =
			Builder.GetPasses()[1].Barriers.GetBufferTransitions();
		ASSERT_EQ(Transitions.size(), 1u);
		const auto& Transition = Transitions[0];
		EXPECT_EQ(Transition.Offset, 16u);
		EXPECT_EQ(Transition.Size,
			sizeof(FRHIDrawIndexedIndirectArguments));
		EXPECT_EQ(Transition.ExpectedBefore,
			ERHIAccess::ComputeShaderReadWrite);
		EXPECT_EQ(Transition.RequiredAfter,
			ERHIAccess::IndirectArgumentRead);
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Parameters.size(), 3u);
		const auto& Absent = Capture.Parameters[0];
		EXPECT_FALSE(Absent.bPresent);
		EXPECT_EQ(Absent.ShaderBindingName, "InputBuffer");
		EXPECT_EQ(Absent.ShaderBindingType, ERHIBindingType::StorageBuffer);
		const auto& Output = Capture.Parameters[1];
		const auto& Draw = Capture.Parameters[2];
		EXPECT_EQ(Output.ResourceId, Draw.ResourceId);
		EXPECT_EQ(Output.ShaderBindingName, "OutputBuffer");
		EXPECT_EQ(Output.ShaderBindingType, ERHIBindingType::StorageBuffer);
		EXPECT_EQ(Output.BufferOffset, 0u);
		EXPECT_EQ(Output.BufferSize, 64u);
		EXPECT_FALSE(Draw.ShaderBindingType.has_value());
		EXPECT_TRUE(Draw.ShaderBindingName.empty());
		EXPECT_EQ(Draw.Access, ERHIAccess::IndirectArgumentRead);
		EXPECT_EQ(Draw.BufferOffset, 16u);
		EXPECT_EQ(Draw.BufferSize, sizeof(FRHIDrawIndexedIndirectArguments));
		// The partial consumer splits the producer's tracking range into cells.
		for (const auto* Field : {&Output, &Draw})
		{
			auto Uses = Capture.Uses | std::views::filter([&](const auto& Use) {
				return Use.PassDeclarationIndex == Field->PassDeclarationIndex;
			});
			ASSERT_NE(Uses.begin(), Uses.end());
			for (const auto& Use : Uses)
			{
				EXPECT_EQ(Use.ParameterPath, Field->FieldPath);
				EXPECT_EQ(Use.ResourceId, Field->ResourceId);
				EXPECT_EQ(Use.ShaderBindingType, Field->ShaderBindingType);
				EXPECT_EQ(Use.ShaderBindingName, Field->ShaderBindingName);
				EXPECT_EQ(Use.Access, Field->Access);
				EXPECT_EQ(Use.BufferOffset, Field->BufferOffset);
				EXPECT_EQ(Use.BufferSize, Field->BufferSize);
			}
		}
	}

	TEST_F(FRDGTests, ExecutesComputeWrittenIndirectDrawAndDispatchChains)
	{
		FIndirectRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		FSplitBarrierTestRHI TestRHI;
		struct FScopedRHI final
		{
			FDynamicRHI* Previous = GDynamicRHI;
			explicit FScopedRHI(FDynamicRHI& Current) { GDynamicRHI = &Current; }
			~FScopedRHI() { GDynamicRHI = Previous; }
		} ScopedRHI(TestRHI);
		FTestRDGAllocator Allocator;
		auto ComputePipeline = MakeRefCount<FRHIComputePipelineState>();
		auto GraphicsPipeline = MakeRefCount<FRHIGraphicsPipelineState>();

		FRDGBuilder Builder;
		const auto DrawArguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess
				| EBufferUsageFlags::DrawIndirect)}, "DrawArguments");
		const auto DispatchArguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess
				| EBufferUsageFlags::DrawIndirect)}, "DispatchArguments");

		auto DrawWrite = Builder.AllocParameters<FComputeBufferWriteParameters>();
		DrawWrite->Output = {DrawArguments, 0, 64};
		(void)Builder.AddPass("WriteDrawArguments", ERDGPassType::Compute,
			DrawWrite, [ComputePipeline](FRHICommandListImmediate& Commands,
				const FComputeBufferWriteParameters&, const FRDGParameterResolver&) {
				Commands.SwitchPipeline(ERHIPipeline::Compute);
				Commands.SetComputePipelineState(*ComputePipeline);
				Commands.Dispatch(1, 1, 1);
			});
		auto Draw = Builder.AllocParameters<FIndirectArgumentParameters>();
		Draw->Arguments = {DrawArguments, 16,
			sizeof(FRHIDrawIndexedIndirectArguments)};
		const auto DrawPass = Builder.AddPass("DrawIndexedIndirect",
			ERDGPassType::Graphics, Draw,
			[GraphicsPipeline](FRHICommandListImmediate& Commands,
				const FIndirectArgumentParameters& Parameters,
				const FRDGParameterResolver& Resolver) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.SetGraphicsPipelineState(*GraphicsPipeline);
				Commands.BeginRenderPass(FRHIRenderPassInfo{}, "RDGIndirectDraw");
				Commands.DrawIndexedIndirect(
					Resolver.GetBuffer(Parameters.Arguments),
					Parameters.Arguments.Offset);
				Commands.EndRenderPass();
			});

		auto DispatchWrite = Builder.AllocParameters<FComputeBufferWriteParameters>();
		DispatchWrite->Output = {DispatchArguments, 0, 64};
		(void)Builder.AddPass("WriteDispatchArguments", ERDGPassType::Compute,
			DispatchWrite, [ComputePipeline](FRHICommandListImmediate& Commands,
				const FComputeBufferWriteParameters&, const FRDGParameterResolver&) {
				Commands.SwitchPipeline(ERHIPipeline::Compute);
				Commands.SetComputePipelineState(*ComputePipeline);
				Commands.Dispatch(1, 1, 1);
			});
		auto Dispatch = Builder.AllocParameters<FIndirectArgumentParameters>();
		Dispatch->Arguments = {DispatchArguments, 4,
			sizeof(FRHIDispatchIndirectArguments)};
		const auto DispatchPass = Builder.AddPass("DispatchIndirect",
			ERDGPassType::Compute, Dispatch,
			[ComputePipeline](FRHICommandListImmediate& Commands,
				const FIndirectArgumentParameters& Parameters,
				const FRDGParameterResolver& Resolver) {
				Commands.SwitchPipeline(ERHIPipeline::Compute);
				Commands.SetComputePipelineState(*ComputePipeline);
				Commands.DispatchIndirect(
					Resolver.GetBuffer(Parameters.Arguments),
					Parameters.Arguments.Offset);
			});
		Builder.MarkPassRoot(DrawPass, "synthetic indirect draw");
		Builder.MarkPassRoot(DispatchPass, "synthetic indirect dispatch");

		Allocator.OnAllocate = [&] {
			if (Allocator.AllocationCount) return;
			const auto Capture = Builder.Capture();
			ASSERT_EQ(Capture.Resources.size(), 2u);
			EXPECT_EQ(Capture.Resources.front().AllocationDisposition, "pending");
			EXPECT_EQ(Capture.Resources.front().PhysicalAllocationId, 0u);
			EXPECT_EQ(Builder.GetRecordedDrawCount(1), 0u);
		};
		Builder.Execute(
			Executor.GetImmediateCommandList(), &Allocator);

		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Resources.size(), 2u);
		EXPECT_EQ(Capture.Resources.front().AllocationDisposition, "allocated");
		EXPECT_NE(Capture.Resources.front().PhysicalAllocationId, 0u);
		EXPECT_EQ(Builder.GetRecordedDrawCount(0), 0u);
		EXPECT_EQ(Builder.GetRecordedDrawCount(1), 1u);
		EXPECT_EQ(Builder.GetRecordedDrawCount(3), 0u);
		Executor.Submit({}, ERHISubmitFlags::None);
		ASSERT_EQ(Backend.IndirectOperations.size(), 2u);
		EXPECT_EQ(Backend.IndirectOperations[0].second, 16u);
		EXPECT_EQ(Backend.IndirectOperations[1].second, 4u);
		EXPECT_NE(Backend.IndirectOperations[0].first, nullptr);
		EXPECT_NE(Backend.IndirectOperations[1].first, nullptr);
		EXPECT_EQ(std::ranges::count(Backend.Operations, "Dispatch"), 2u);
		EXPECT_EQ(std::ranges::count(Backend.Operations,
			"DrawIndexedIndirect"), 1u);
		EXPECT_EQ(std::ranges::count(Backend.Operations,
			"DispatchIndirect"), 1u);
	}

	TEST_F(FRDGTests, CompilesStableHazardOrderAndExactTextureTransitions)
	{
		auto Texture = MakeGraphTexture("SceneColor");
		FRDGBuilder Builder;
		const auto SceneColor = CreateTestTexture(Builder, "SceneColor", Texture, ERHIAccess::GraphicsShaderRead);
		const auto Independent = FRDGBuilderTestAccessor::AddPass(Builder,
			"Independent", ERDGPassType::Copy);
		const auto Produce = FRDGBuilderTestAccessor::AddPass(Builder,
			"Produce", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Produce, SceneColor, WholeColor(),
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store);
		const auto Consume = FRDGBuilderTestAccessor::AddPass(Builder,
			"Consume", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Consume, SceneColor, WholeColor(),
			ERDGUse::Read, ERHIAccess::ComputeShaderRead);

		FTestRDGAllocator Allocator;
		Allocator.TextureOverrides.emplace(0, Texture);

		Builder.Execute(GetCommandList(), &Allocator);

		ExpectCapturedBarriersMatchPlan(Builder);

		ASSERT_EQ(Builder.GetPasses().size(), 3u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Independent");
		EXPECT_EQ(Builder.GetPasses()[1].Name, "Produce");
		EXPECT_EQ(Builder.GetPasses()[2].Name, "Consume");
		ASSERT_EQ(Builder.GetDependencies().size(), 1u);
		EXPECT_EQ(Builder.GetDependencies()[0],
			(FRDGDependency{1, 2, "SceneColor",
				ERDGDependencyKind::Value}));
		ASSERT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions()[0], (FRDGTextureTransition{0, WholeColor(), ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite, true}));
		ASSERT_EQ(Builder.GetPasses()[2].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetPasses()[2].Barriers.GetTextureTransitions()[0], (FRDGTextureTransition{0, WholeColor(), ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::ComputeShaderRead}));
		ASSERT_EQ(Builder.GetFinalBarriers().GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetFinalBarriers().GetTextureTransitions()[0], (FRDGTextureTransition{0, WholeColor(), ERHIAccess::ComputeShaderRead, ERHIAccess::GraphicsShaderRead}));
	}

	TEST_F(FRDGTests, CompilesBufferRawWarAndWawDependencies)
	{
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Work", 64, 4, EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy
		));
		FRDGBuilder Builder;
		const auto Work = CreateTestBuffer(Builder, "Work", Buffer);
		const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Write, Work, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Copy);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Read, Work, 0, 64, ERDGUse::Read,
			ERHIAccess::TransferRead);
		const auto Rewrite = FRDGBuilderTestAccessor::AddPass(Builder, "Rewrite", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Rewrite, Work, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);

		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetDependencies().size(), 2u);
		EXPECT_EQ(Builder.GetDependencies()[0].Kind,
			ERDGDependencyKind::Value);
		EXPECT_EQ(Builder.GetDependencies()[1].Kind,
			ERDGDependencyKind::Execution);
		EXPECT_EQ(Builder.GetPasses()[0].Barriers.GetBufferTransitions()[0].ExpectedBefore,
			ERHIAccess::Discard);
		EXPECT_EQ(Builder.GetPasses()[1].Barriers.GetBufferTransitions()[0].ExpectedBefore,
			ERHIAccess::ComputeShaderReadWrite);
		EXPECT_EQ(Builder.GetPasses()[2].Barriers.GetBufferTransitions()[0].ExpectedBefore,
			ERHIAccess::TransferRead);
		EXPECT_TRUE(Builder.GetPasses()[2].Barriers.GetBufferTransitions()[0].bDiscardContents);
	}

	TEST_F(FRDGTests, SameStateWritesSynchronizeWholeBuffersAndExactTextureSubresources)
	{
		for (const ERDGUse NextUse : {ERDGUse::Write, ERDGUse::ReadWrite})
		{
			SCOPED_TRACE(static_cast<uint32>(NextUse));
			FRDGBuilder Builder;
			const auto Buffer = Builder.CreateBuffer({.Buffer =
				FRHIBufferCreateDesc::Create("Work", 64, 4,
					EBufferUsageFlags::UnorderedAccess)}, "Work");
			const auto Texture = CreateTestTexture(Builder, "Image",
				MakeGraphTexture("Image", 2));
			const FRHITextureSubresourceRange Mip{ERHITextureAspect::Color, 1, 1, 0, 1};
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Write, Buffer, 0, 64, ERDGUse::Write,
				ERHIAccess::ComputeShaderReadWrite, true);
			FRDGBuilderTestAccessor::UseTexture(Builder, Write, Texture, WholeColor(2), ERDGUse::Write,
				ERHIAccess::ComputeShaderReadWrite, true);
			const auto Consume = FRDGBuilderTestAccessor::AddPass(Builder, "Consume", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Consume, Buffer, 16, 16, NextUse,
				ERHIAccess::ComputeShaderReadWrite);
			FRDGBuilderTestAccessor::UseTexture(Builder, Consume, Texture, Mip, NextUse,
				ERHIAccess::ComputeShaderReadWrite);
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			ExpectCapturedBarriersMatchPlan(Builder);
			const auto& Pass = Builder.GetPasses()[1];
			ASSERT_EQ(Pass.Barriers.GetBufferTransitions().size(), 1u);
			EXPECT_EQ(Pass.Barriers.GetBufferTransitions()[0], (FRDGBufferTransition{
				0, 0, 64, ERHIAccess::ComputeShaderReadWrite,
				ERHIAccess::ComputeShaderReadWrite}));
			ASSERT_EQ(Pass.Barriers.GetTextureTransitions().size(), 1u);
			EXPECT_EQ(Pass.Barriers.GetTextureTransitions()[0], (FRDGTextureTransition{
				1, Mip, ERHIAccess::ComputeShaderReadWrite,
				ERHIAccess::ComputeShaderReadWrite}));
			const auto Capture = Builder.Capture();
			EXPECT_EQ(Capture.Statistics.BufferTransitions, 2u);
			EXPECT_EQ(Capture.Statistics.TextureTransitions, 2u);
			EXPECT_EQ(Capture.Statistics.TextureTransitionSubresources, 3u);
		}
	}

	TEST_F(FRDGTests, SameStateReadsDoNotAddBufferOrTextureBarriers)
	{
		FRDGBuilder Builder;
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Read", 64, 4, EBufferUsageFlags::UnorderedAccess));
		const auto Input = Builder.RegisterExternalBuffer(Buffer, "Read",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Read"),
			"ReadTexture", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		for (const char* Name : {"ReadA", "ReadB"})
		{
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, Name, ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Input, 0, 64, ERDGUse::Read,
				ERHIAccess::ComputeShaderRead);
			FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Texture, WholeColor(), ERDGUse::Read,
				ERHIAccess::ComputeShaderRead);
		}
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		for (const auto& Pass : Builder.GetPasses())
		{
			EXPECT_TRUE(Pass.Barriers.GetBufferTransitions().empty());
			EXPECT_TRUE(Pass.Barriers.GetTextureTransitions().empty());
		}
		EXPECT_TRUE(Builder.Capture().Transitions.empty());
	}

	TEST_F(FRDGTests, ManagedReadCaptureDoesNotInventEntryBarrier)
	{
		FRDGBuilder Builder;
		const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("ManagedRead"),
			"ManagedRead", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "ManagedRead", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseManagedTexture(Builder, Pass, Texture, WholeColor(),
			ERDGUse::Read, ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead);
		// The internal transition must not consume the one-barrier budget needed at exit.
		Builder.Configure({.Budget = {.MaxTextureTransitions = 1}});
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		EXPECT_FALSE(FRDGBuilderTestAccessor::HasDiagnostics(Builder));
		EXPECT_TRUE(Builder.GetPasses()[0].Barriers.GetTextureTransitions().empty());
		ASSERT_EQ(Builder.GetFinalBarriers().GetTextureTransitions().size(), 1u);
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Transitions.size(), 2u);
		EXPECT_EQ(Capture.Transitions[0].Kind, ERDGTransitionKind::PassManaged);
		EXPECT_EQ(Capture.Transitions[0].Before, ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Capture.Transitions[0].After, ERHIAccess::TransferRead);
		EXPECT_EQ(Capture.Transitions[1].Kind, ERDGTransitionKind::RHIBarrier);
		EXPECT_TRUE(Capture.Transitions[1].bFinal);
		EXPECT_EQ(Capture.Transitions[1].Before, ERHIAccess::TransferRead);
		EXPECT_EQ(Capture.Statistics.TextureTransitions, 1u);
		ExpectCapturedBarriersMatchPlan(Builder);
		EXPECT_EQ(Builder.Capture().Transitions.size(), Capture.Transitions.size());
	}

	TEST_F(FRDGTests, ManagedAttachmentLoadSynchronizesSameStateWrites)
	{
		FRDGBuilder Builder;
		const auto Texture = CreateTestTexture(Builder, "Color", MakeGraphTexture("Color"));
		const auto Clear = FRDGBuilderTestAccessor::AddPass(Builder, "Clear", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseManagedColorAttachment(Builder, Clear, Texture, WholeColor(),
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store,
			ERHIAccess::ColorAttachmentReadWrite);
		const auto Load = FRDGBuilderTestAccessor::AddPass(Builder, "Load", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseManagedColorAttachment(Builder, Load, Texture, WholeColor(),
			ERHIRenderTargetLoadAction::Load, ERHIRenderTargetStoreAction::Store,
			ERHIAccess::ColorAttachmentReadWrite);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_TRUE(Builder.GetPasses()[0].Barriers.GetTextureTransitions()[0].bDiscardContents);
		const auto& Transitions = Builder.GetPasses()[1].Barriers.GetTextureTransitions();
		ASSERT_EQ(Transitions.size(), 1u);
		EXPECT_EQ(Transitions[0], (FRDGTextureTransition{0, WholeColor(),
			ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::ColorAttachmentReadWrite}));
	}

	TEST_F(FRDGTests, GraphReferencesSurviveDeclarationGrowth)
	{
		const auto CheckReference = []<typename Handle>(Handle Registered) {
			static_assert(std::is_convertible_v<Handle, bool> == std::is_pointer_v<Handle>);
			EXPECT_FALSE(static_cast<bool>(Handle{}));
			EXPECT_TRUE(static_cast<bool>(Registered));
		};
		FRDGBuilder Graph;
		const auto Texture = CreateTestTexture(Graph, "Texture", MakeGraphTexture("Texture"));
		const FRDGBufferDesc BufferDesc{.Buffer = FRHIBufferDesc{64, 4, EBufferUsageFlags::UnorderedAccess}};
		const auto SRV = Graph.CreateSRV(Texture, WholeColor());
		const auto UAV = Graph.CreateUAV(Texture, WholeColor());
		const auto Buffer = Graph.CreateBuffer(BufferDesc, "Buffer");
		const auto BufferRead = Graph.CreateSRV(Buffer, 4, 12);
		const auto BufferWrite = Graph.CreateUAV(Buffer, 16, 48);
		for (uint32 Index = 0; Index < 64; ++Index)
		{
			const auto Other = CreateTestTexture(Graph, "Other", MakeGraphTexture("Other"));
			Graph.CreateSRV(Other, WholeColor());
			Graph.CreateUAV(Other, WholeColor());
			Graph.CreateBuffer(BufferDesc, "OtherBuffer");
		}
		EXPECT_EQ(SRV->Texture, Texture);
		EXPECT_EQ(UAV->Texture, Texture);
		EXPECT_EQ(SRV->Range, WholeColor());
		EXPECT_EQ(Buffer->Desc.Size, BufferDesc.Buffer.Size);
		EXPECT_EQ(BufferRead->Buffer, Buffer);
		EXPECT_EQ(BufferRead->Offset, 4u);
		EXPECT_EQ(BufferRead->Size, 12u);
		EXPECT_EQ(BufferWrite->Offset, 16u);
		EXPECT_EQ(BufferWrite->Size, 48u);
		EXPECT_DEATH(Graph.CreateUAV(Buffer, 16, 49), "buffer view range invalid");
		FRDGBuilder OtherGraph;
		EXPECT_DEATH(OtherGraph.CreateSRV(Buffer, 0, 4), "resource from this graph");
		CheckReference(Texture);
		CheckReference(SRV);
		CheckReference(UAV);
		CheckReference(Buffer);
		CheckReference(FRDGBuilderTestAccessor::AddPass(Graph, "Pass", ERDGPassType::Compute));
		CheckReference(Graph.CreateToken("Token"));
		CheckReference(Graph.CreateValue<int>("Value", "test-value"));
	}

	TEST_F(FRDGTests, RejectsMissingProducerForeignHandleAndInvalidOrder)
	{
		auto Texture = MakeGraphTexture("Missing");
		FRDGBuilder MissingProducer;
		const auto Logical = CreateTestTexture(MissingProducer, "Missing", Texture);
		const auto Read = FRDGBuilderTestAccessor::AddPass(MissingProducer, "Read", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseTexture(MissingProducer, Read, Logical, WholeColor(),
			ERDGUse::Read, ERHIAccess::GraphicsShaderRead);
		auto Missing = FRDGBuilderTestAccessor::Compile(MissingProducer);
		EXPECT_FALSE(Missing.has_value());
		EXPECT_TRUE(Missing.error().contains("resource producer missing"));

		FRDGBuilder ForeignOwner;
		const auto Foreign = CreateTestTexture(ForeignOwner, "Foreign", Texture);
		FRDGBuilder ForeignUse;
		const auto Pass = FRDGBuilderTestAccessor::AddPass(ForeignUse, "Use", ERDGPassType::Graphics);
		EXPECT_DEATH(FRDGBuilderTestAccessor::UseTexture(ForeignUse, Pass, Foreign, WholeColor(), ERDGUse::Read,
			ERHIAccess::GraphicsShaderRead), "resource handle invalid");

		FRDGBuilder Cyclic;
		const auto A = FRDGBuilderTestAccessor::AddPass(Cyclic, "A", ERDGPassType::Compute);
		const auto B = FRDGBuilderTestAccessor::AddPass(Cyclic, "B", ERDGPassType::Compute);
		Cyclic.AddPassDependency(A, B);
		EXPECT_DEATH(Cyclic.AddPassDependency(B, A), "dependency not forward");

		FRDGBuilder SelfDependent;
		const auto Self = FRDGBuilderTestAccessor::AddPass(SelfDependent,
			"Self", ERDGPassType::Compute);
		EXPECT_DEATH(SelfDependent.AddPassDependency(Self, Self), "dependency not forward");
	}

	TEST_F(FRDGTests, ResourceUseSlicesPreserveInterleavedUsesAndEmptyResources)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		Builder.CreateToken("UnusedFirst");
		const auto A = Builder.CreateToken("A");
		Builder.CreateToken("UnusedMiddle");
		const auto B = Builder.CreateToken("B");
		Builder.CreateToken("UnusedLast");
		const auto First = FRDGBuilderTestAccessor::AddPass(Builder, "First", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseToken(Builder, First, B, ERDGUse::Write);
		FRDGBuilderTestAccessor::UseToken(Builder, First, A, ERDGUse::Write);
		FRDGBuilderTestAccessor::AddPass(Builder, "Empty", ERDGPassType::Compute);
		const auto Last = FRDGBuilderTestAccessor::AddPass(Builder, "Last", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseToken(Builder, Last, A, ERDGUse::Read);
		FRDGBuilderTestAccessor::UseToken(Builder, Last, B, ERDGUse::Read);
		Builder.MarkPassRoot(Last);
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder).has_value());
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Passes.size(), 2u);
		EXPECT_EQ(Capture.Passes[0].DeclarationIndex, 0u);
		EXPECT_EQ(Capture.Passes[1].DeclarationIndex, 2u);
		ASSERT_EQ(Capture.Dependencies.size(), 1u);
		EXPECT_EQ(Capture.Dependencies[0].Cause, "A");
		ASSERT_EQ(Capture.ResourceLifetimes.size(), 5u);
		for (uint32 Index = 0; Index < 5; ++Index)
			EXPECT_EQ(Capture.ResourceLifetimes[Index].bCulled, Index % 2 == 0);
		ASSERT_EQ(Capture.Uses.size(), 4u);
		const uint32 ExpectedResources[] = {3, 1, 1, 3};
		for (size_t Index = 0; Index < Capture.Uses.size(); ++Index)
		{
			EXPECT_EQ(Capture.Uses[Index].ResourceId, ExpectedResources[Index]);
			EXPECT_EQ(Capture.Uses[Index].Version, 1u);
		}
	}

	TEST_F(FRDGTests, DeclarationOrderRetainsSharedAncestorsAndFinalizedValueEdges)
	{
		for (bool bCull : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = bCull});
			const auto Texture = CreateTestTexture(Builder, "Texture", MakeGraphTexture("Texture"));
			const auto Token = Builder.CreateToken("Value");
			const auto First = FRDGBuilderTestAccessor::AddPass(Builder, "First", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseTexture(Builder, First, Texture, WholeColor(), ERDGUse::Write,
				ERHIAccess::ComputeShaderReadWrite, true);
			FRDGBuilderTestAccessor::UseToken(Builder, First, Token, ERDGUse::Write);
			FRDGBuilderTestAccessor::AddPass(Builder, "Unused", ERDGPassType::Compute);
			const auto Second = FRDGBuilderTestAccessor::AddPass(Builder, "Second", ERDGPassType::Compute);
			// The texture inserts an Execution edge; the token then upgrades it to Value.
			FRDGBuilderTestAccessor::UseTexture(Builder, Second, Texture, WholeColor(), ERDGUse::Write,
				ERHIAccess::ComputeShaderReadWrite, true);
			FRDGBuilderTestAccessor::UseToken(Builder, Second, Token, ERDGUse::Read);
			const auto Left = FRDGBuilderTestAccessor::AddPass(Builder, "Left", ERDGPassType::Compute);
			const auto Right = FRDGBuilderTestAccessor::AddPass(Builder, "Right", ERDGPassType::Compute);
			Builder.AddPassDependency(Left, Right);
			Builder.AddPassDependency(Second, Left);
			Builder.AddPassDependency(Second, Right);
			Builder.MarkPassRoot(Left);
			Builder.MarkPassRoot(Right);
			ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder).has_value());
			ASSERT_EQ(Builder.GetPasses().size(), bCull ? 4u : 5u);
			uint32 Position = 0;
			for (uint32 Index = 0; Index < 5; ++Index)
				if (!bCull || Index != 1)
					EXPECT_EQ(Builder.GetPasses()[Position++].DeclarationIndex, Index);
			const auto Edges = Builder.GetDependencies();
			ASSERT_EQ(Edges.size(), 4u);
			const auto Upgraded = std::ranges::find_if(Edges, [](const FRDGDependency& Edge) {
				return Edge.BeforePass == 0 && Edge.AfterPass == 2;
			});
			ASSERT_NE(Upgraded, Edges.end());
			EXPECT_EQ(Upgraded->Kind, ERDGDependencyKind::Value);
			EXPECT_EQ(Upgraded->Cause, "Value");
		}
	}

	TEST_F(FRDGTests, ReadWriteRetentionPreservesItsInputValue)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
		const auto Producer = FRDGBuilderTestAccessor::AddPass(Builder, "Producer", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Producer, Buffer, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		const auto Update = FRDGBuilderTestAccessor::AddPass(Builder, "Update", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Update, Buffer, 0, 64, ERDGUse::ReadWrite,
			ERHIAccess::ComputeShaderReadWrite);
		Builder.MarkPassRoot(Update);
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder).has_value());
		ASSERT_EQ(Builder.GetPasses().size(), 2u);
		ASSERT_EQ(Builder.GetDependencies().size(), 1u);
		EXPECT_EQ(Builder.GetDependencies()[0].Kind, ERDGDependencyKind::Value);
	}

	TEST_F(FRDGTests, ExplicitDependencyCannotRepairReadBeforeProducer)
	{
		FRDGBuilder Builder;
		const auto Token = Builder.CreateToken("Token");
		const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Compute);
		const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseToken(Builder, Read, Token, ERDGUse::Read);
		FRDGBuilderTestAccessor::UseToken(Builder, Write, Token, ERDGUse::Write);
		Builder.AddPassDependency(Read, Write);
		EXPECT_TRUE(FRDGBuilderTestAccessor::Compile(Builder).error().contains("resource producer missing"));
		EXPECT_TRUE(Builder.GetPasses().empty());
	}

	TEST_F(FRDGTests, DeclarationOrderScalesAcrossIndependentPassesAndSparseChains)
	{
		for (bool bCull : {false, true})
			for (bool bChain : {false, true})
				for (uint32 Count : {0u, 128u, 1024u, 8192u})
					for (bool bRoot : {false, true})
					{
						FRDGBuilder Builder;
						Builder.Configure({.bEnablePassCulling = bCull});
						FRDGPassHandle Previous;
						for (uint32 Index = 0; Index < Count; ++Index)
						{
							const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Pass" + std::to_string(Index), ERDGPassType::Compute);
							if (bChain && Index != 0) Builder.AddPassDependency(Previous, Pass);
							Previous = Pass;
						}
						if (bRoot && Count != 0) Builder.MarkPassRoot(Previous);
						const auto Start = std::chrono::steady_clock::now();
						const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
						const double Milliseconds = std::chrono::duration<double, std::milli>(
							std::chrono::steady_clock::now() - Start).count();
						ASSERT_TRUE(Result.has_value()) << Result.error();
						const uint32 Expected = !bCull ? Count : !bRoot || Count == 0 ? 0 : bChain ? Count : 1;
						ASSERT_EQ(Builder.GetPasses().size(), Expected);
						for (uint32 Index = 0; Index < Expected; ++Index)
							EXPECT_EQ(Builder.GetPasses()[Index].DeclarationIndex,
								bCull && !bChain ? Count - 1 : Index);
						std::printf("RDG scale passes=%u chain=%d cull=%d root=%d compile-ms=%.3f\n",
							Count, bChain, bCull, bRoot, Milliseconds);
					}
	}

	TEST_F(FRDGTests, ValidatesDependencyHandlesBeforeCulling)
	{
		for (bool bInvalidConsumer : {false, true})
			for (bool bForeign : {false, true})
			{
				FRDGBuilder Owner;
				const auto Foreign = FRDGBuilderTestAccessor::AddPass(Owner, "Foreign", ERDGPassType::Compute);
				FRDGBuilder Builder;
				Builder.Configure({.bEnablePassCulling = true});
				const auto Local = FRDGBuilderTestAccessor::AddPass(Builder, "Local", ERDGPassType::Compute);
				const auto Invalid = bForeign ? Foreign : FRDGPassHandle{};
				EXPECT_DEATH(Builder.AddPassDependency(bInvalidConsumer ? Local : Invalid,
					bInvalidConsumer ? Invalid : Local), bInvalidConsumer ? "consumer handle invalid" : "producer handle invalid");
			}
		for (bool bSelf : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true});
			const auto First = FRDGBuilderTestAccessor::AddPass(Builder, "First", ERDGPassType::Compute);
			const auto Second = FRDGBuilderTestAccessor::AddPass(Builder, "Second", ERDGPassType::Compute);
			EXPECT_DEATH(Builder.AddPassDependency(bSelf ? First : Second, First), "dependency not forward");
		}
	}

	TEST_F(FRDGTests, RejectsTextureAspectsOutsideResourceFormat)
	{
		auto Texture = MakeGraphTexture("ColorOnly");
		FRDGBuilder Builder;
		const auto Resource = CreateTestTexture(Builder, "ColorOnly", Texture);
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "InvalidAspects",
			ERDGPassType::Compute);
		EXPECT_DEATH(FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Resource,
			{ERHITextureAspect::Color | ERHITextureAspect::Depth, 0, 1, 0, 1},
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true), "texture range invalid");
	}

	TEST_F(FRDGTests, NormalizesDisjointAndPartiallyOverlappingSubresources)
	{
		auto Texture = MakeGraphTexture("MipChain", 4);
		FRDGBuilder Builder;
		const auto Chain = CreateTestTexture(Builder, "MipChain", Texture);
		const auto Mip0 = FRDGBuilderTestAccessor::AddPass(Builder, "Mip0", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Mip0, Chain, {ERHITextureAspect::Color, 0, 1, 0, 1},
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		const auto Mip1 = FRDGBuilderTestAccessor::AddPass(Builder, "Mip1", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Mip1, Chain, {ERHITextureAspect::Color, 1, 1, 0, 1},
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		auto Disjoint = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Disjoint.has_value()) << Disjoint.error();
		EXPECT_TRUE(Builder.GetDependencies().empty());

		FRDGBuilder Partial;
		const auto PartialChain = CreateTestTexture(Partial, "MipChain", Texture);
		const auto Whole = FRDGBuilderTestAccessor::AddPass(Partial, "Whole", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Partial, Whole, PartialChain, WholeColor(4),
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		const auto OneMip = FRDGBuilderTestAccessor::AddPass(Partial, "OneMip", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Partial, OneMip, PartialChain,
			{ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read,
			ERHIAccess::ComputeShaderRead);
		auto Overlap = FRDGBuilderTestAccessor::Compile(Partial);
		ASSERT_TRUE(Overlap.has_value()) << Overlap.error();
		ASSERT_EQ(Partial.GetDependencies().size(), 1u);
		EXPECT_EQ(Partial.GetDependencies()[0].Kind,
			ERDGDependencyKind::Value);
		EXPECT_EQ(Partial.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Partial.GetPasses()[1].Barriers.GetTextureTransitions().size(), 1u);
	}

	TEST_F(FRDGTests, CoalescesTextureLayersAndMipsWithoutChangingCapturedSubresources)
	{
		for (const bool bAsync : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnableAsyncCompute = bAsync, .Budget = {.RegressionMaxTextureTransitions = 2}});
			auto Desc = DescribeGraphTexture(*MakeGraphTexture("Array", 5));
			Desc.Texture.ArraySize = 6;
			const auto Texture = Builder.CreateTexture(Desc, "Array");
			const FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 5, 0, 6};
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
			Builder.SetPassAsyncComputeEligible(Write);
			FRDGBuilderTestAccessor::UseTexture(Builder, Write, Texture, Whole,
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Graphics);
			FRDGBuilderTestAccessor::UseTexture(Builder, Read, Texture, Whole,
				ERDGUse::Read, ERHIAccess::GraphicsShaderRead);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			EXPECT_EQ(Builder.GetStatistics().TextureTransitions, 2u);
			EXPECT_EQ(Builder.GetStatistics().TextureTransitionSubresources, 60u);
			EXPECT_FALSE(Builder.GetStatistics().bTextureTransitionRegressionBudgetExceeded);
			for (const auto& Pass : Builder.GetPasses())
			{
				ASSERT_EQ(Pass.Barriers.GetTextureTransitions().size(), 1u);
				EXPECT_EQ(Pass.Barriers.GetTextureTransitions()[0].Range, Whole);
			}
			ExpectCapturedBarriersMatchPlan(Builder);
		}
	}

	TEST_F(FRDGTests, CoalescesPerPassTextureBarriersAcrossResourcesAndSubresources)
	{
		for (const uint32 Mips : {1u, 3u})
		{
			FRDGBuilder Builder;
			const auto A = CreateTestTexture(Builder, "A", MakeGraphTexture("A", Mips));
			const auto B = CreateTestTexture(Builder, "B", MakeGraphTexture("B", Mips));
			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
				EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource)}, "Buffer");
			for (uint32 Index = 0; Index < 3; ++Index)
			{
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder,
					std::to_string(Index), ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseTexture(Builder, Pass, A, WholeColor(Mips),
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64,
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
				FRDGBuilderTestAccessor::UseTexture(Builder, Pass, B, WholeColor(Mips),
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			}
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			for (const auto& Pass : Builder.GetPasses())
			{
				ASSERT_EQ(Pass.Barriers.GetTextureTransitions().size(), 2u);
				ASSERT_EQ(Pass.Barriers.GetBufferTransitions().size(), 1u);
				EXPECT_EQ(Pass.Barriers.GetTextureTransitions()[0].Range, WholeColor(Mips));
				EXPECT_EQ(Pass.Barriers.GetTextureTransitions()[1].Range, WholeColor(Mips));
			}
			ASSERT_EQ(Builder.GetExecutionPlan().Handoffs.size(), 9u);
			ExpectCapturedBarriersMatchPlan(Builder);
		}
	}

	TEST_F(FRDGTests, CoalescingPreservesProducerAndQueueBoundaries)
	{
		for (const bool bAsync : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnableAsyncCompute = bAsync});
			auto Desc = DescribeGraphTexture(*MakeGraphTexture("Array", 2));
			Desc.Texture.ArraySize = 2;
			const auto Texture = Builder.CreateTexture(Desc, "Array");
			for (uint32 Layer = 0; Layer < 2; ++Layer)
			{
				const auto Write = FRDGBuilderTestAccessor::AddPass(Builder,
					"Write" + std::to_string(Layer), ERDGPassType::Compute);
				if (Layer == 1) Builder.SetPassAsyncComputeEligible(Write);
				FRDGBuilderTestAccessor::UseTexture(Builder, Write, Texture,
					{ERHITextureAspect::Color, 0, 2, Layer, 1},
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			}
			const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Graphics);
			FRDGBuilderTestAccessor::UseTexture(Builder, Read, Texture,
				{ERHITextureAspect::Color, 0, 2, 0, 2}, ERDGUse::Read, ERHIAccess::GraphicsShaderRead);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			const auto& Plan = Builder.GetExecutionPlan();
			for (const auto& Handoff : Plan.Handoffs)
			{
				if (Handoff.ConsumerPass != 2) continue;
				const auto& Range = Builder.GetPasses()[2].Barriers.GetTextureTransitions()[Handoff.TransitionIndex].Range;
				EXPECT_EQ(Range.NumArrayLayers, 1u);
				if (bAsync || Range.FirstArrayLayer == 0)
					EXPECT_TRUE(std::ranges::equal(Handoff.GetProducers(), (std::vector<FRDGSubmissionId>{{Range.FirstArrayLayer}})));
				else EXPECT_TRUE(Handoff.GetProducers().empty());
				EXPECT_EQ(Handoff.SourceQueue, bAsync && Range.FirstArrayLayer == 1
					? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics);
			}
			ExpectCapturedBarriersMatchPlan(Builder);
		}
	}

	TEST_F(FRDGTests, DiscardedAttachmentStoreCannotBecomeAProducer)
	{
		auto Texture = MakeGraphTexture("Discarded");
		FRDGBuilder Builder;
		const auto Target = CreateTestTexture(Builder, "Discarded", Texture);
		const auto Clear = FRDGBuilderTestAccessor::AddPass(Builder, "Clear", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Clear, Target, WholeColor(),
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::DontCare);
		const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseTexture(Builder, Read, Target, WholeColor(), ERDGUse::Read,
			ERHIAccess::GraphicsShaderRead);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		EXPECT_FALSE(Result.has_value());
		EXPECT_TRUE(Result.error().contains("resource producer missing"));
	}

	TEST_F(FRDGTests, PreservesExternalInitialAndFinalStates)
	{
		auto Texture = MakeGraphTexture("Imported");
		FRDGBuilder Builder;
		const auto External = Builder.RegisterExternalTexture(Texture, "External", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Compute = FRDGBuilderTestAccessor::AddPass(Builder, "Compute", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Compute, External, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetPasses()[0].Barriers.GetTextureTransitions()[0].ExpectedBefore,
			ERHIAccess::GraphicsShaderRead);
		ASSERT_EQ(Builder.GetFinalBarriers().GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetFinalBarriers().GetTextureTransitions()[0].RequiredAfter,
			ERHIAccess::GraphicsShaderRead);
	}

	TEST_F(FRDGTests, RejectsAttachmentLoadWithoutPriorContents)
	{
		auto Texture = MakeGraphTexture("Load");
		FRDGBuilder Builder;
		const auto Target = CreateTestTexture(Builder, "Load", Texture);
		const auto Load = FRDGBuilderTestAccessor::AddPass(Builder, "Load", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Load, Target, WholeColor(),
			ERHIRenderTargetLoadAction::Load,
			ERHIRenderTargetStoreAction::Store);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		EXPECT_FALSE(Result.has_value());
		EXPECT_TRUE(Result.error().contains("resource producer missing"));
	}

	TEST_F(FRDGTests, DependenciesAreDeterministic)
	{
		auto CompileFixture = [] {
			FRDGBuilder Builder;
			PopulateRDGSyntheticCompileGraph(Builder);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_TRUE(Result.has_value()) << Result.error();
			return Builder.Capture();
		};
		auto First = CompileFixture();
		auto Second = CompileFixture();
		EXPECT_EQ(First.Dependencies.size(), 127u);
	}

	TEST_F(FRDGTests, SubmissionPlanCompactsCulledPassesAndSurvivesRecording)
	{
		FRDGBuilder Builder;
		FRDGExecutionPlan DuringRecording;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Value = Builder.CreateToken("Output");
		FRDGBuilderTestAccessor::AddPass(Builder, "Culled", ERDGPassType::Graphics);
		const auto Producer = FRDGBuilderTestAccessor::AddPass(Builder, "Producer", ERDGPassType::Compute,
			[&](FRHICommandListImmediate&, const FRDGPassResources&) {
				DuringRecording = Builder.GetExecutionPlan();
			});
		FRDGBuilderTestAccessor::UseToken(Builder, Producer, Value, ERDGUse::Write);
		const auto Consumer = FRDGBuilderTestAccessor::AddPass(Builder, "Consumer", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseToken(Builder, Consumer, Value, ERDGUse::Read);
		Builder.MarkPassRoot(Consumer, "external-effect");
		Builder.Execute(GetCommandList());
		const auto Before = Builder.Capture();
		ASSERT_EQ(Before.ExecutionPlan.Batches.size(), 3u);
		EXPECT_EQ(Before.Passes[0].DeclarationIndex, 1u);
		EXPECT_EQ(Before.ExecutionPlan.Batches[0].FirstPass, 0u);
		EXPECT_EQ(Before.ExecutionPlan.Batches[0].NumPasses, 1u);
		EXPECT_EQ(Before.ExecutionPlan.Batches[1].FirstPass, 1u);
		EXPECT_EQ(Before.ExecutionPlan.Batches[2].Type, ERDGSubmissionBatchType::Epilogue);
		EXPECT_EQ(Before.ExecutionPlan.Batches[2].NumPasses, 0u);
		for (const auto& Batch : Before.ExecutionPlan.Batches)
			EXPECT_EQ(Batch.Queue, ERDGQueueAssignment::Graphics);
		for (const auto& Dependency : Before.ExecutionPlan.Dependencies)
		{
			EXPECT_LT(Dependency.Before.Index, Dependency.After.Index);
			EXPECT_FALSE(Dependency.Cause.empty());
		}
		EXPECT_EQ(DuringRecording, Before.ExecutionPlan);
		EXPECT_EQ(Before.ExecutionPlan, Builder.GetExecutionPlan());
		EXPECT_EQ(Before.ExecutionPlan, Builder.Capture().ExecutionPlan);
	}

	TEST_F(FRDGTests, AsyncPolicySeparatesEligibilityFromQueueOrderAndJoinsTerminalPrefixes)
	{
		for (bool bEnabled : {false, true})
		{
			FRDGExecutionPlan Previous;
			for (int Run = 0; Run < 2; ++Run)
			{
				FRDGBuilder Builder;
				Builder.Configure({.bEnablePassCulling = true, .bEnableAsyncCompute = bEnabled});
				const auto Dead = FRDGBuilderTestAccessor::AddPass(Builder, "Dead", ERDGPassType::Compute);
				Builder.SetPassAsyncComputeEligible(Dead);
				const auto G0 = FRDGBuilderTestAccessor::AddPass(Builder, "G0", ERDGPassType::Graphics);
				const auto C0 = FRDGBuilderTestAccessor::AddPass(Builder, "C0", ERDGPassType::Compute);
				const auto G1 = FRDGBuilderTestAccessor::AddPass(Builder, "IneligibleCompute", ERDGPassType::Compute);
				const auto C1 = FRDGBuilderTestAccessor::AddPass(Builder, "C1", ERDGPassType::Compute);
				for (auto Pass : {G0, C0, G1, C1}) Builder.MarkPassRoot(Pass);
				Builder.SetPassAsyncComputeEligible(C0);
				Builder.SetPassAsyncComputeEligible(C1);
				Builder.AddPassDependency(G0, C0);
				ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder).has_value());
				const auto& Plan = Builder.GetExecutionPlan();
				ASSERT_EQ(Plan.Batches.size(), bEnabled ? 5u : 3u);
				EXPECT_EQ(Plan.Batches[0].Queue, ERDGQueueAssignment::Graphics);
				auto HasEdge = [&](uint32 Before, uint32 After) {
					return std::ranges::any_of(Plan.Dependencies, [&](const auto& Edge) {
						return Edge.Before.Index == Before && Edge.After.Index == After;
					});
				};
				EXPECT_TRUE(HasEdge(0, 1));
				if (bEnabled)
				{
					EXPECT_EQ(Plan.Batches[2].Queue, ERDGQueueAssignment::Graphics);
					for (size_t Index : {1u, 3u})
						EXPECT_EQ(Plan.Batches[Index].Queue, ERDGQueueAssignment::AsyncCompute);
					EXPECT_TRUE(HasEdge(3, 4));
					EXPECT_TRUE(HasEdge(0, 2));
					EXPECT_TRUE(HasEdge(1, 3));
					EXPECT_TRUE(HasEdge(2, 4));
					EXPECT_FALSE(HasEdge(1, 2));
					EXPECT_FALSE(HasEdge(2, 3));
				}
				if (Run != 0) EXPECT_EQ(Plan, Previous);
				Previous = Plan;
			}
		}
	}

	TEST_F(FRDGTests, PassQueueInfoMatchesRecordedSubmissionsByHandle)
	{
		FSplitBarrierTestRHI RHI(true, true);
		struct FRestoreRHI
		{
			FDynamicRHI* Previous;
			~FRestoreRHI() { GDynamicRHI = Previous; }
		} Restore{std::exchange(GDynamicRHI, &RHI)};
		class FContext final : public FBarrierRecordingContext
		{
		public:
			std::vector<FRHIQueueId> Submissions;
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void override { Submissions.push_back(Desc.Queue); }
			auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) -> void override {}
		};
		for (bool bNeedsSerialAllocator : {false, true})
		{
			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FTestRDGAllocator Allocator;
			FRDGBuilder Graph, Other;
			Graph.Configure({.bEnablePassCulling = true, .bEnableAsyncCompute = true});
			const auto Foreign = FRDGBuilderTestAccessor::AddPass(Other, "Same", ERDGPassType::Compute);
			const auto Culled = FRDGBuilderTestAccessor::AddPass(Graph, "Same", ERDGPassType::Compute);
			const auto Graphics = FRDGBuilderTestAccessor::AddPass(Graph, "Same", ERDGPassType::Compute);
			const auto Compute = FRDGBuilderTestAccessor::AddPass(Graph, "Same", ERDGPassType::Compute);
			Graph.MarkPassRoot(Graphics);
			Graph.MarkPassRoot(Compute);
			Graph.SetPassAsyncComputeEligible(Compute);
			if (bNeedsSerialAllocator)
			{
				const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)}, "Temporary");
				FRDGBuilderTestAccessor::UseBuffer(Graph, Graphics, Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			}
			EXPECT_FALSE(Graph.GetPassQueueInfo(Compute));
			Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
			EXPECT_FALSE(Graph.GetPassQueueInfo({}));
			EXPECT_FALSE(Graph.GetPassQueueInfo(Foreign));
			EXPECT_FALSE(Graph.GetPassQueueInfo(Culled));
			const auto G = Graph.GetPassQueueInfo(Graphics);
			const auto C = Graph.GetPassQueueInfo(Compute);
			ASSERT_TRUE(G && C);
			EXPECT_EQ(G->Scheduled, ERDGQueueAssignment::Graphics);
			EXPECT_EQ(C->Scheduled, ERDGQueueAssignment::AsyncCompute);
			EXPECT_FALSE(G->bUsesIndependentCompute);
			EXPECT_EQ(C->bUsesIndependentCompute, !bNeedsSerialAllocator);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			ASSERT_EQ(Backend.Submissions.size(), 3u);
			EXPECT_EQ(G->PhysicalQueue, Backend.Submissions[0]);
			EXPECT_EQ(C->PhysicalQueue, Backend.Submissions[1]);
			EXPECT_EQ(Backend.Submissions[1], bNeedsSerialAllocator ? RHI.RHIGetQueueCapabilities().Graphics : RHI.RHIGetQueueCapabilities().Compute);
		}
	}

	TEST_F(FRDGTests, ResourceHandoffRetainsLatestReaderOnEveryLogicalQueue)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnableAsyncCompute = true});
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource)}, "Shared");
		for (uint32 Index = 0; Index < 5; ++Index)
		{
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, std::to_string(Index), ERDGPassType::Compute);
			if (Index == 2) Builder.SetPassAsyncComputeEligible(Pass);
			const bool bWrite = Index == 0 || Index == 4;
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64,
				bWrite ? ERDGUse::Write : ERDGUse::Read,
				bWrite ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::ComputeShaderRead, bWrite);
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto& Plan = Builder.GetExecutionPlan();
		const auto Handoff = std::ranges::find_if(Plan.Handoffs, [](const auto& Item) { return Item.ConsumerPass == 4; });
		ASSERT_NE(Handoff, Plan.Handoffs.end());
		EXPECT_TRUE(std::ranges::equal(Handoff->GetProducers(), (std::vector<FRDGSubmissionId>{{3}, {2}})));
		EXPECT_TRUE(std::ranges::any_of(Plan.Dependencies, [](const auto& Edge) {
			return Edge.Before.Index == 2 && Edge.After.Index == 4 && Edge.Cause == "resource-handoff";
		}));
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, EqualAccessQueueHandoffsIncludeInitialAndFinalGraphicsOwnership)
	{
		for (bool bEnabled : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnableAsyncCompute = bEnabled});
			const auto Physical = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
				"Input", 64, 4, EBufferUsageFlags::ShaderResource));
			const auto Buffer = Builder.RegisterExternalBuffer(Physical, "Input",
				ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Compute);
			Builder.SetPassAsyncComputeEligible(Pass);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64,
				ERDGUse::Read, ERHIAccess::ComputeShaderRead);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			const auto& Plan = Builder.GetExecutionPlan();
			ASSERT_EQ(Plan.Handoffs.size(), bEnabled ? 2u : 0u);
			ASSERT_EQ(Plan.Batches.size(), 2u);
			EXPECT_TRUE(Plan.Batches.front().Predecessors.empty());
			EXPECT_EQ(Plan.Batches.back().Predecessors, (std::vector<FRDGSubmissionId>{{0}}));
			EXPECT_EQ(Plan.Batches.front().bWaitForInitialTransfer, bEnabled);
			EXPECT_FALSE(Plan.Batches.back().bWaitForInitialTransfer);
			if (!bEnabled)
			{
				EXPECT_TRUE(Plan.InitialTransferHandoffIndices.empty());
				EXPECT_TRUE(Plan.Batches.front().TransferHandoffIndices.empty());
				EXPECT_TRUE(Plan.Batches.front().SplitBarrierIndices.empty());
			}
			if (bEnabled)
			{
				EXPECT_EQ(Plan.InitialTransferHandoffIndices, (std::vector<uint32>{0}));
				EXPECT_EQ(Plan.Batches.front().TransferHandoffIndices, (std::vector<uint32>{1}));
				ASSERT_EQ(Plan.Batches.front().SplitBarrierIndices, (std::vector<uint32>{0}));
				ASSERT_EQ(Plan.SplitBarriers.size(), 1u);
				EXPECT_EQ(Plan.SplitBarriers.front().HandoffIndices, (std::vector<uint32>{1}));
				EXPECT_EQ(Plan.Handoffs[0].SourceQueue, ERDGQueueAssignment::Graphics);
				EXPECT_TRUE(Plan.Handoffs[0].GetProducers().empty());
				EXPECT_EQ(Plan.Handoffs[1].SourceQueue, ERDGQueueAssignment::AsyncCompute);
				EXPECT_TRUE(std::ranges::equal(Plan.Handoffs[1].GetProducers(), (std::vector<FRDGSubmissionId>{{0}})));
				EXPECT_EQ(Plan.Batches[Plan.Handoffs[1].Consumer.Index].Type, ERDGSubmissionBatchType::Epilogue);
				const auto Capture = Builder.Capture();
				ASSERT_EQ(Capture.Transitions.size(), 2u);
				for (const auto& Transition : Capture.Transitions)
				{
					EXPECT_EQ(Transition.Before, Transition.After);
					EXPECT_NE(Transition.SourceQueue, Transition.DestinationQueue);
				}
			}
			ExpectCapturedBarriersMatchPlan(Builder);
		}
	}

	TEST_F(FRDGTests, SubmissionBatchingBoundsGroupsAndPreservesCallbackOrder)
	{
		FRDGBuilder Builder;
		std::vector<uint32> Recorded;
		for (uint32 Index = 0; Index < 9; ++Index)
			FRDGBuilderTestAccessor::AddPass(Builder, std::to_string(Index), ERDGPassType::Graphics,
				[&, Index](FRHICommandListImmediate&, const FRDGPassResources&) { Recorded.push_back(Index); });
		Builder.Execute(GetCommandList());
		const auto& Plan = Builder.GetExecutionPlan();
		ASSERT_EQ(Plan.Batches.size(), 3u);
		EXPECT_EQ(Plan.Batches[0].NumPasses, 1u);
		EXPECT_EQ(Plan.Batches[1].FirstPass, 1u);
		EXPECT_EQ(Plan.Batches[1].NumPasses, 8u);
		EXPECT_EQ(Plan.Batches[2].Type, ERDGSubmissionBatchType::Epilogue);
		EXPECT_EQ(Recorded, (std::vector<uint32>{0, 1, 2, 3, 4, 5, 6, 7, 8}));
	}

	TEST_F(FRDGTests, SubmissionBatchingPreservesCrossQueueForkAndLateJoin)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnableAsyncCompute = true});
		std::array<FRDGPassHandle, 6> Passes;
		for (uint32 Index = 0; Index < Passes.size(); ++Index)
			Passes[Index] = FRDGBuilderTestAccessor::AddPass(Builder, std::to_string(Index),
				Index == 2 ? ERDGPassType::Compute : ERDGPassType::Graphics);
		Builder.SetPassAsyncComputeEligible(Passes[2]);
		Builder.AddPassDependency(Passes[0], Passes[2]);
		Builder.AddPassDependency(Passes[2], Passes[4]);
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
		const auto& Plan = Builder.GetExecutionPlan();
		ASSERT_EQ(Plan.Batches.size(), 6u);
		for (uint32 Index = 0; Index < 4; ++Index)
		{
			EXPECT_EQ(Plan.Batches[Index].FirstPass, Index);
			EXPECT_EQ(Plan.Batches[Index].NumPasses, 1u);
		}
		EXPECT_EQ(Plan.Batches[4].NumPasses, 2u);
		const auto HasEdge = [&](uint32 Before, uint32 After) {
			return std::ranges::any_of(Plan.Dependencies, [&](const auto& Edge) {
				return Edge.Before.Index == Before && Edge.After.Index == After;
			});
		};
		EXPECT_TRUE(HasEdge(0, 2));
		EXPECT_TRUE(HasEdge(2, 4));
		EXPECT_TRUE(HasEdge(2, 5));
		EXPECT_FALSE(HasEdge(1, 2));
		EXPECT_FALSE(HasEdge(2, 3));
	}

	TEST_F(FRDGTests, GroupedPassBarriersKeepConsumerLocationsAndAvoidSelfWaits)
	{
		FRDGBuilder Builder;
		FRDGBuilderTestAccessor::AddPass(Builder, "EarlyDispatch", ERDGPassType::Graphics);
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource)}, "Grouped");
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, std::to_string(Index), ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64,
				Index == 1 ? ERDGUse::Read : ERDGUse::Write,
				Index == 1 ? ERHIAccess::ComputeShaderRead : ERHIAccess::ComputeShaderReadWrite, Index == 0);
		}
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
		const auto& Plan = Builder.GetExecutionPlan();
		ASSERT_EQ(Plan.Batches.size(), 3u);
		EXPECT_EQ(Plan.Batches[1].NumPasses, 3u);
		for (const auto& Handoff : Plan.Handoffs)
		{
			ASSERT_EQ(Handoff.Consumer.Index, 1u);
			EXPECT_TRUE(Handoff.GetProducers().empty());
			EXPECT_GE(Handoff.ConsumerPass, 1u);
			EXPECT_LT(Handoff.ConsumerPass, 4u);
		}
		EXPECT_TRUE(Plan.SplitBarriers.empty());
		for (const auto& Edge : Plan.Dependencies) EXPECT_LT(Edge.Before.Index, Edge.After.Index);
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, AsyncEligibilityRejectsForeignAndNonComputePasses)
	{
		for (bool bForeign : {false, true})
		{
			FRDGBuilder Builder, Other;
			const auto Pass = FRDGBuilderTestAccessor::AddPass(bForeign ? Other : Builder,
				"Invalid", bForeign ? ERDGPassType::Compute : ERDGPassType::Graphics);
			EXPECT_DEATH(Builder.SetPassAsyncComputeEligible(Pass), "async pass invalid");
		}
	}

	TEST_F(FRDGTests, EmptyGraphHasNoSyntheticSubmission)
	{
		FRDGBuilder Builder;
		Builder.Execute(GetCommandList());
		EXPECT_TRUE(Builder.GetExecutionPlan().Batches.empty());
		EXPECT_TRUE(Builder.GetExecutionPlan().Dependencies.empty());
		EXPECT_TRUE(Builder.GetExecutionPlan().Handoffs.empty());
	}

	TEST_F(FRDGTests, ExternalWritesRootEachProducerWhileUnusedReadersAreCulled)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Physical = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Imported", 64, 4, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::UnorderedAccess));
		const auto Buffer = Builder.RegisterExternalBuffer(Physical, "Imported",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Output"), "Output",
			ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "ReadOnly", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Read, Buffer, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		for (auto Name : {"Write", "Overwrite"})
		{
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, Name, ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Write, Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		}
		const auto Output = FRDGBuilderTestAccessor::AddPass(Builder, "Output", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Output, Texture, WholeColor(),
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store);
		const auto Overlay = FRDGBuilderTestAccessor::AddPass(Builder, "Overlay", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Overlay, Texture, WholeColor(),
			ERHIRenderTargetLoadAction::Load, ERHIRenderTargetStoreAction::Store);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result) << Result.error();
		const auto Decisions = Builder.GetCullingDecisions();
		ASSERT_EQ(Decisions.size(), 5u);
		EXPECT_TRUE(Decisions.front().bCulled);
		for (const auto& Decision : Decisions.subspan(1))
		{
			EXPECT_FALSE(Decision.bCulled) << Decision.Name;
			EXPECT_EQ(Decision.Reason, "external write") << Decision.Name;
		}
	}

	TEST_F(FRDGTests, CullsUnreachableBranchesAndReportsExactLifetimes)
	{
		auto RetainedBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Retained", 64, 4, EBufferUsageFlags::UnorderedAccess
		));
		auto CulledBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Culled", 64, 4, EBufferUsageFlags::UnorderedAccess
		));
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Retained = CreateTestBuffer(Builder, "Retained", RetainedBuffer);
		const auto Culled = CreateTestBuffer(Builder, "Culled", CulledBuffer);
		const auto Produce = FRDGBuilderTestAccessor::AddPass(Builder, "Produce", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Produce, Retained, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		const auto Consume = FRDGBuilderTestAccessor::AddPass(Builder, "Present", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Consume, Retained, 0, 64, ERDGUse::Read,
			ERHIAccess::ComputeShaderRead);
		Builder.MarkPassRoot(Consume, "present");
		const auto Unused = FRDGBuilderTestAccessor::AddPass(Builder, "Unused", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Unused, Culled, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);

		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 2u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Produce");
		EXPECT_EQ(Builder.GetPasses()[1].Name, "Present");
		ASSERT_EQ(Builder.GetResourceLifetimes().size(), 2u);
		EXPECT_EQ(Builder.GetResourceLifetimes()[0].FirstPass, 0u);
		EXPECT_EQ(Builder.GetResourceLifetimes()[0].LastPass, 1u);
		EXPECT_FALSE(Builder.GetResourceLifetimes()[0].bCulled);
		EXPECT_TRUE(Builder.GetResourceLifetimes()[1].bCulled);
		ASSERT_EQ(Builder.GetCullingDecisions().size(), 3u);
		EXPECT_FALSE(Builder.GetCullingDecisions()[0].bCulled);
		EXPECT_EQ(Builder.GetCullingDecisions()[0].Reason, "value dependency");
		EXPECT_EQ(Builder.GetCullingDecisions()[1].Reason, "present");
		EXPECT_TRUE(Builder.GetCullingDecisions()[2].bCulled);
	}

	TEST_F(FRDGTests, TextureViewHandlesTrackDependenciesByParentMip)
	{
		struct FWriteParameters
		{
			FRDGTextureUAVRef Output = nullptr;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{
					MakeRDGComputeTextureUAVMetadata<FWriteParameters, decltype(Output)>(
						"Output", offsetof(FWriteParameters, Output), ERDGUse::Write, true)};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FWriteParameters>(
					"FWriteParameters", Members);
				return &Metadata;
			}
		};
		struct FReadParameters
		{
			FRDGTextureSRVRef Input = nullptr;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{
					MakeRDGComputeTextureSRVMetadata<FReadParameters, decltype(Input)>(
						"Input", offsetof(FReadParameters, Input))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FReadParameters>(
					"FReadParameters", Members);
				return &Metadata;
			}
		};

		FRDGBuilder Graph;
		const auto Physical = MakeGraphTexture("ViewParent", 2);
		const auto Texture = Graph.CreateTexture(DescribeGraphTexture(*Physical), "ViewParent");
		const auto Mip0 = WholeColor();
		auto Mip1 = Mip0;
		Mip1.FirstMip = 1;
		const auto WriteMip0 = Graph.CreateUAV(Texture, Mip0);
		const auto WriteMip1 = Graph.CreateUAV(Texture, Mip1);
		const auto ReadMip0 = Graph.CreateSRV(Texture, Mip0);
		ASSERT_TRUE(WriteMip0);
		ASSERT_TRUE(WriteMip1);
		ASSERT_TRUE(ReadMip0);
		EXPECT_NE(WriteMip0, WriteMip1);

		const auto NoGPUCommands = [](FRHICommandListImmediate&, const auto&, const FRDGParameterResolver&) {};
		auto AddWrite = [&](std::string_view Name, FRDGTextureUAVRef Output) {
			auto Parameters = Graph.AllocParameters<FWriteParameters>();
			Parameters->Output = Output;
			return Graph.AddPass(Name, ERDGPassType::Compute, Parameters, NoGPUCommands);
		};
		ASSERT_TRUE(AddWrite("WriteMip0", WriteMip0).IsValid());
		ASSERT_TRUE(AddWrite("WriteMip1", WriteMip1).IsValid());
		auto Reader = Graph.AllocParameters<FReadParameters>();
		Reader->Input = ReadMip0;
		ASSERT_TRUE(Graph.AddPass("ReadMip0", ERDGPassType::Compute,
			Reader, NoGPUCommands).IsValid());

		const auto Compiled = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_TRUE(Compiled) << Compiled.error();
		ASSERT_EQ(Graph.GetPasses().size(), 3u);
		ASSERT_EQ(Graph.GetResourceLifetimes().size(), 1u);
		const auto Dependencies = Graph.GetDependencies();
		ASSERT_EQ(Dependencies.size(), 1u);
		EXPECT_EQ(Graph.GetPasses()[Dependencies[0].BeforePass].Name, "WriteMip0");
		EXPECT_EQ(Graph.GetPasses()[Dependencies[0].AfterPass].Name, "ReadMip0");
		EXPECT_EQ(Dependencies[0].Kind, ERDGDependencyKind::Value);
		const auto Transitions = Graph.GetPasses()[Dependencies[0].AfterPass].Barriers.GetTextureTransitions();
		ASSERT_EQ(Transitions.size(), 1u);
		EXPECT_EQ(Transitions[0].Range, Mip0);
		EXPECT_EQ(Transitions[0].ExpectedBefore, ERHIAccess::ComputeShaderReadWrite);
		EXPECT_EQ(Transitions[0].RequiredAfter, ERHIAccess::ComputeShaderRead);
	}

	TEST_F(FRDGTests, TextureViewsArePreparedOnlyForRetainedPassesAndScopedToEachRecorder)
	{
		struct FInputs
		{
			std::array<FRDGTextureSRVRef, 2> Views{};
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{
					MakeRDGComputeTextureSRVMetadata<FInputs, decltype(Views)>("Views", offsetof(FInputs, Views))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FInputs>("FInputs", Members);
				return &Metadata;
			}
		};

		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		FRDGBuilder Graph;
		Graph.Configure({.bEnablePassCulling = true});
		const auto Input = Graph.RegisterExternalTexture(MakeGraphTexture("Mips", 2), "Mips",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Depth = Graph.RegisterExternalTexture(MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D("Depth", 64, 64, EPixelFormat::D32)
				.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource)),
			"Depth", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Shared = Graph.CreateSRV(Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1});
		const std::array PerPass{Graph.CreateSRV(Input, WholeColor()),
			Graph.CreateSRV(Input, {ERHITextureAspect::Color, 1, 1, 0, 1})};
		const auto Dead = Graph.CreateSRV(Input, WholeColor(2));
		auto Unused = Graph.AllocParameters<FInputs>();
		Unused->Views[0] = Dead;
		Graph.AddPass("Unused", ERDGPassType::Compute, Unused, [](FRHICommandList&, const FInputs&, const FRDGParameterResolver&) {
			ADD_FAILURE() << "Culled pass recorded";
		});
		std::array<FRHITextureView*, 2> SharedViews{};
		std::array<bool, 2> DetachedRecorders{};
		for (uint32 I = 0; I < 2; ++I)
		{
			auto Inputs = Graph.AllocParameters<FInputs>();
			Inputs->Views = {Shared, PerPass[I]};
			auto Pass = Graph.AddPass(I == 0 ? "First" : "Second", ERDGPassType::Compute, Inputs,
				[&, I](FRHICommandList& Commands, const FInputs& P, const FRDGParameterResolver&) {
					DetachedRecorders[I] = &Commands != &Executor.GetImmediateCommandList();
					SharedViews[I] = P.Views[0]->GetRHI();
					ASSERT_TRUE(SharedViews[I]);
					EXPECT_EQ(SharedViews[I]->GetDesc().Range.Aspects, ERHITextureAspect::Depth);
					auto* View = P.Views[1]->GetRHI();
					ASSERT_TRUE(View);
					EXPECT_EQ(View->GetDesc().Range, PerPass[I]->Range);
					EXPECT_EQ(View->GetDesc().Usage, ERHITextureViewUsage::Sampled);
					EXPECT_FALSE(PerPass[1 - I]->GetRHI());
					EXPECT_FALSE(Dead->GetRHI());
				});
			Graph.MarkPassRoot(Pass);
		}
		EXPECT_FALSE(Shared->GetRHI());
		Graph.Execute(Executor.GetImmediateCommandList());
		EXPECT_TRUE(DetachedRecorders[0]);
		EXPECT_TRUE(DetachedRecorders[1]);
		EXPECT_EQ(SharedViews[0], SharedViews[1]);
		EXPECT_FALSE(Shared->GetRHI());
		EXPECT_EQ(Graph.Capture().AllocationStatistics.TextureViewsPrepared, 3u);
		EXPECT_EQ(Graph.GetStatistics().CulledPasses, 1u);
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
	}

	TEST_F(FRDGTests, AcceptsStructuredExternalBuffersBeforeRecording)
	{
		FRHICommandList Commands;
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("ExternalStorage", 16, 4, EBufferUsageFlags::StructuredBuffer));
		ASSERT_TRUE(Buffer);
		FRDGBuilder Builder;
		Builder.RegisterExternalBuffer(Buffer, "ExternalStorage", ERHIAccess::ComputeShaderRead,
			ERHIAccess::ComputeShaderRead);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result) << Result.error();
		EXPECT_EQ(Commands.GetNumRecordedCommands(), 0u);
	}

	TEST_F(FRDGTests, CanonicalizesEquivalentExternalIdentity)
	{
		auto Texture = MakeGraphTexture("Shared");
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"SharedBuffer", 64, 4, EBufferUsageFlags::UnorderedAccess
		));
		FRDGBuilder Builder;
		const auto FirstTexture = Builder.RegisterExternalTexture(Texture, "First", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto SecondTexture = Builder.RegisterExternalTexture(Texture, "Second", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		EXPECT_FALSE(Builder.FindExternalBuffer(Buffer));
		EXPECT_FALSE(Builder.FindExternalBuffer(nullptr));
		const auto FirstBuffer = Builder.RegisterExternalBuffer(Buffer, "FirstBuffer", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		EXPECT_EQ(Builder.FindExternalBuffer(Buffer), FirstBuffer);
		const auto SecondBuffer = Builder.RegisterExternalBuffer(Buffer, "SecondBuffer", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		EXPECT_EQ(FirstTexture, SecondTexture);
		EXPECT_EQ(FirstBuffer, SecondBuffer);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Resources.size(), 2u);
		EXPECT_EQ(Capture.Resources[0].Name, "First");
		EXPECT_EQ(Capture.Resources[1].Name, "FirstBuffer");

		FRDGBuilder OtherBuilder;
		EXPECT_FALSE(OtherBuilder.FindExternalBuffer(Buffer));
		const auto Other = OtherBuilder.RegisterExternalTexture(Texture, "Other", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		EXPECT_NE(FirstTexture, Other);
	}

	TEST_F(FRDGTests, RejectsConflictingExternalIdentityAndDomainMismatch)
	{
		auto Texture = MakeGraphTexture("Shared");
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"SharedBuffer", 64, 4, EBufferUsageFlags::UnorderedAccess
		));
		FRDGBuilder Duplicate;
		Duplicate.RegisterExternalTexture(Texture, "First", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		EXPECT_DEATH(Duplicate.RegisterExternalTexture(Texture, "Second", ERHIAccess::ComputeShaderRead, ERHIAccess::GraphicsShaderRead), "external contract conflict: First and Second");

		FRDGBuilder BufferConflict;
		BufferConflict.RegisterExternalBuffer(Buffer, "CanonicalBuffer", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		EXPECT_DEATH(BufferConflict.RegisterExternalBuffer(Buffer, "ConflictingBuffer", ERHIAccess::ComputeShaderRead, ERHIAccess::TransferRead), "external contract conflict: CanonicalBuffer and ConflictingBuffer");

		FRDGBuilder NullExternal;
		EXPECT_DEATH(NullExternal.RegisterExternalTexture({}, "Null", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead), "physical resource missing");

		FRDGBuilder Domain;
		const auto External = Domain.RegisterExternalTexture(Texture, "Shared", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Copy = FRDGBuilderTestAccessor::AddPass(Domain, "Copy", ERDGPassType::Copy);
		EXPECT_RDG_CHECK(FRDGBuilderTestAccessor::UseTexture(Domain, Copy, External, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead), "pass access incompatible");
	}

	TEST_F(FRDGTests, DiscardAndDontCareStorePreserveRetainedTextureAccess)
	{
		auto Texture = MakeGraphTexture("DiscardSync");
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Target = Builder.RegisterExternalTexture(Texture, "DiscardSync",
			ERHIAccess::ComputeShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Read, Target, WholeColor(), ERDGUse::Read,
			ERHIAccess::ComputeShaderRead);
		Builder.MarkPassRoot(Read, "read effect");
		const auto Clear = FRDGBuilderTestAccessor::AddPass(Builder, "Clear", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Clear, Target, WholeColor(),
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::DontCare);
		Builder.MarkPassRoot(Clear, "write effect");
		const auto Rewrite = FRDGBuilderTestAccessor::AddPass(Builder, "Rewrite", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Rewrite, Target, WholeColor(), ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		Builder.MarkPassRoot(Rewrite, "replacement");
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 3u);
		const auto& ClearTransitions = Builder.GetPasses()[1].Barriers.GetTextureTransitions();
		ASSERT_EQ(ClearTransitions.size(), 1u);
		EXPECT_EQ(ClearTransitions[0].ExpectedBefore, ERHIAccess::ComputeShaderRead);
		EXPECT_TRUE(ClearTransitions[0].bDiscardContents);
		const auto& RewriteTransitions = Builder.GetPasses()[2].Barriers.GetTextureTransitions();
		ASSERT_EQ(RewriteTransitions.size(), 1u);
		EXPECT_EQ(RewriteTransitions[0].ExpectedBefore, ERHIAccess::ColorAttachmentReadWrite);
		EXPECT_TRUE(RewriteTransitions[0].bDiscardContents);
	}

	TEST_F(FRDGTests, DiscardValueCullingDoesNotRetainOverwrittenProducer)
	{
		auto Texture = MakeGraphTexture("Versioned");
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Resource = CreateTestTexture(Builder, "Versioned", Texture);
		const auto Old = FRDGBuilderTestAccessor::AddPass(Builder, "Old", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Old, Resource, WholeColor(), ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		const auto Replacement = FRDGBuilderTestAccessor::AddPass(Builder, "Replacement",
			ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Replacement, Resource, WholeColor(),
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		const auto Consume = FRDGBuilderTestAccessor::AddPass(Builder, "Consume", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Consume, Resource, WholeColor(), ERDGUse::Read,
			ERHIAccess::ComputeShaderRead);
		Builder.MarkPassRoot(Consume, "output");
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 2u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Replacement");
		EXPECT_TRUE(Builder.GetCullingDecisions()[0].bCulled);
	}

	TEST_F(FRDGTests, RetainedLogicalResourcesPublishExactPreparationCapture)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		FRDGBufferDesc Desc{
			.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)};
		const auto Retained = Builder.CreateBuffer(Desc, "Retained");
		const auto Culled = Builder.CreateBuffer(Desc, "Culled");
		const auto Produce = FRDGBuilderTestAccessor::AddPass(Builder, "Produce", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Produce, Retained, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		Builder.MarkPassRoot(Produce, "effect");
		const auto Unused = FRDGBuilderTestAccessor::AddPass(Builder, "Unused", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Unused, Culled, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Resources.size(), 2u);
		EXPECT_EQ(Capture.Resources[0].Preparation, "requested");
		EXPECT_EQ(Capture.Resources[1].Preparation, "culled");
		ASSERT_EQ(Capture.Uses.size(), 1u);
		EXPECT_EQ(Capture.Uses[0].Version, 1u);
	}

	TEST_F(FRDGTests, PassResourceViewRejectsUndeclaredLookup)
	{
		auto DeclaredTexture = MakeGraphTexture("Declared");
		auto HiddenTexture = MakeGraphTexture("Hidden");
		FRDGBuilder Builder;
		const auto Declared = Builder.RegisterExternalTexture(DeclaredTexture, "Declared", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Hidden = Builder.RegisterExternalTexture(HiddenTexture, "Hidden", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Pass", ERDGPassType::Graphics,
			[=](FRHICommandListImmediate&, const FRDGPassResources& Resources) {
				Resources.GetTexture(Hidden);
			});
		FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Declared, WholeColor(), ERDGUse::Read,
			ERHIAccess::GraphicsShaderRead);

		EXPECT_RDG_CHECK(static_cast<void>(Builder.Execute(GetCommandList())),
			"undeclared texture");
	}

	TEST_F(FRDGTests, ManagedAttachmentExitStateDrivesFollowingTransition)
	{
		auto Texture = MakeGraphTexture("Managed");
		FRDGBuilder Builder;
		const auto Target = CreateTestTexture(Builder, "Managed", Texture);
		const auto Render = FRDGBuilderTestAccessor::AddPass(Builder, "Render", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseManagedColorAttachment(Builder, Render, Target, WholeColor(),
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store,
			ERHIAccess::GraphicsShaderRead);
		const auto Consume = FRDGBuilderTestAccessor::AddPass(Builder, "Consume", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Consume, Target, WholeColor(), ERDGUse::Read,
			ERHIAccess::ComputeShaderRead);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ExpectCapturedBarriersMatchPlan(Builder);
		ASSERT_EQ(Builder.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_TRUE(Builder.GetPasses()[0].Barriers.GetTextureTransitions()[0].bDiscardContents);
		ASSERT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions()[0].ExpectedBefore,
			ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Builder.Capture().Transitions.size(), 3u);
	}

	TEST_F(FRDGTests, RDGAllocationIsDescriptorDrivenAndExtractionIsTransactional)
	{
		FTextureRHIRef FirstExtraction;
		FTextureRHIRef SecondExtraction;
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const FRDGTextureDesc Desc{
			.Texture = FRHITextureCreateDesc::Create2D(
				"DiagnosticOnly", 16, 16, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::ShaderResource)};
		const auto First = Builder.CreateTexture(Desc, "Renamed.First");
		const auto Second = Builder.CreateTexture(Desc, "Renamed.Second");
		const auto FirstPass = FRDGBuilderTestAccessor::AddPass(Builder,
			"First", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, FirstPass, First, WholeColor(),
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store);
		const auto SecondPass = FRDGBuilderTestAccessor::AddPass(Builder,
			"Second", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, SecondPass, Second, WholeColor(),
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store);
		Builder.QueueTextureExtraction(First, &FirstExtraction,
			ERHIAccess::GraphicsShaderRead);
		Builder.QueueTextureExtraction(Second, &SecondExtraction,
			ERHIAccess::GraphicsShaderRead);

		FTestRDGAllocator Allocator;

		EXPECT_FALSE(FirstExtraction);
		EXPECT_FALSE(SecondExtraction);
		Builder.Execute(GetCommandList(), &Allocator);
		ASSERT_TRUE(Builder.HasCompiledPlan());
		ASSERT_EQ(Builder.GetPasses().size(), 3u);

		EXPECT_EQ(Allocator.AllocationCount, 2u);
		ASSERT_TRUE(FirstExtraction);
		ASSERT_TRUE(SecondExtraction);
		EXPECT_NE(FirstExtraction.GetReference(), SecondExtraction.GetReference());
		const auto Capture = Builder.Capture();
		EXPECT_EQ(Capture.Resources[0].AllocationDisposition, "allocated");
		EXPECT_NE(Capture.Resources[0].PhysicalAllocationId, 0u);
		EXPECT_NE(Capture.Resources[0].PhysicalAllocationId,
			Capture.Resources[1].PhysicalAllocationId);
	}

	TEST_F(FRDGTests, AllocationRequestsDistinguishExportsFromTransientResources)
	{
		FTextureRHIRef ExportedTexture;
		FBufferRHIRef ExportedBuffer;
		FRDGBuilder Builder;
		const auto Texture = Builder.CreateTexture(
			FRDGTextureDesc{.Texture = FRHITextureCreateDesc::Create2D(
				"Export", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable)}, "Export");
		const FRDGBufferDesc BufferDesc{.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)};
		const auto Buffer = Builder.CreateBuffer(BufferDesc, "ExportBuffer");
		const auto Transient = Builder.CreateBuffer(BufferDesc, "Transient");
		const auto Graphics = FRDGBuilderTestAccessor::AddPass(Builder, "Graphics", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Graphics, Texture, WholeColor(),
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store);
		const auto Compute = FRDGBuilderTestAccessor::AddPass(Builder, "Compute", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Compute, Buffer, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Compute, Transient, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		Builder.QueueTextureExtraction(Texture, &ExportedTexture,
			ERHIAccess::ColorAttachmentReadWrite);
		Builder.QueueBufferExtraction(Buffer, &ExportedBuffer,
			ERHIAccess::ComputeShaderReadWrite);

		FTestRDGAllocator Allocator;

		Builder.Execute(GetCommandList(), &Allocator);

		ASSERT_EQ(Allocator.LastRequests.size(), 3u);
		EXPECT_TRUE(Allocator.LastRequests[0].bExtracted);
		EXPECT_TRUE(Allocator.LastRequests[1].bExtracted);
		EXPECT_FALSE(Allocator.LastRequests[2].bExtracted);
		EXPECT_TRUE(ExportedTexture);
		EXPECT_TRUE(ExportedBuffer);
	}

	TEST_F(FRDGTests, TransientsAreAcquiredAndReleasedAroundTheirUsers)
	{
		FRDGBuilder Builder;
		FTestRDGAllocator Allocator;
		std::vector<std::string> Events;
		Allocator.OnAllocate = [&] { Events.push_back("acquire"); };
		Allocator.OnRelease = [&](uint32 Id) { Events.push_back(std::format("release{}", Id)); };
		const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)};
		const auto A = Builder.CreateBuffer(Desc, "A");
		const auto B = Builder.CreateBuffer(Desc, "B");
		const auto C = Builder.CreateBuffer(Desc, "C");
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Compute", ERDGPassType::Compute,
				[&, Index](FRHICommandListImmediate&, const FRDGPassResources&) {
					Events.push_back(std::format("pass{}", Index));
				});
			const auto Output = Index == 0 ? A : Index == 1 ? B : C;
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Output, 0, 64,
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			if (Index == 1) FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, A, 0, 64,
				ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		}
		Builder.Execute(GetCommandList(), &Allocator);
		EXPECT_EQ(Events, (std::vector<std::string>{"acquire", "pass0", "acquire", "pass1",
			"release0", "release1", "acquire", "pass2", "release2"}));
	}

	TEST_F(FRDGTests, PhysicalAllocationFailureTerminatesBeforeConsumingPass)
	{
		auto Original = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D(
				"Original", 4, 4, EPixelFormat::RGBA8_UNORM));
		FTextureRHIRef Destination = Original;
		FRDGBuilder Builder;
		const auto Texture = Builder.CreateTexture(
			FRDGTextureDesc{.Texture =
				FRHITextureCreateDesc::Create2D(
					"Logical", 16, 16, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable)},
			"Logical");
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Graphics,
			[&](FRHICommandListImmediate&, const FRDGPassResources&) {
				throw std::runtime_error("unexpected recording");
			});
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Pass, Texture, WholeColor(),
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store);
		Builder.QueueTextureExtraction(Texture, &Destination,
			ERHIAccess::GraphicsShaderRead);

		FTestRDGAllocator Allocator;
		Allocator.bFail = true;

		EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "allocation failed");
	}

	TEST_F(FRDGTests, ExternalRegistrationRetainsPhysicalResource)
	{
		auto Texture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D(
				"External", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource));
		const int32 InitialReferences = Texture.GetRefCount();
		{
			FRDGBuilder Builder;
			const auto External = Builder.RegisterExternalTexture(Texture,
				"External", ERHIAccess::GraphicsShaderRead,
				ERHIAccess::GraphicsShaderRead);
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Graphics);
			FRDGBuilderTestAccessor::UseTexture(Builder, Pass, External, WholeColor(), ERDGUse::Read,
				ERHIAccess::GraphicsShaderRead);

			Builder.Execute(GetCommandList());
			ASSERT_TRUE(Builder.HasCompiledPlan());
			EXPECT_GT(Texture.GetRefCount(), InitialReferences);

		}
		EXPECT_EQ(Texture.GetRefCount(), InitialReferences);
	}

	TEST_F(FRDGTests, ExternalAndAllocatedCapturesPublishHonestIdentity)
	{
		auto ExternalTexture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D(
				"External", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource));
		auto AllocatedTexture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D(
				"Allocated", 8, 8, EPixelFormat::RGBA8_UNORM
			)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource)
		);
		FRDGBuilder Builder;
		const auto External = Builder.RegisterExternalTexture(ExternalTexture,
			"External", ERHIAccess::GraphicsShaderRead,
			ERHIAccess::GraphicsShaderRead);
		const auto Allocated = CreateTestTexture(Builder, "Allocated", AllocatedTexture, ERHIAccess::GraphicsShaderRead);
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseTexture(Builder, Pass, External, WholeColor(), ERDGUse::Read,
			ERHIAccess::GraphicsShaderRead);
		FRDGBuilderTestAccessor::UseColorAttachment(Builder, Pass, Allocated, WholeColor(), ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store);

		FTestRDGAllocator Allocator;
		Allocator.TextureOverrides.emplace(1, AllocatedTexture);

		Builder.Execute(GetCommandList(), &Allocator);

		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Resources.size(), 2u);
		EXPECT_EQ(Capture.Resources[0].AllocationDisposition, "external");
		EXPECT_EQ(Capture.Resources[0].PhysicalAllocationId, 0u);
		EXPECT_EQ(Capture.Resources[1].AllocationDisposition, "allocated");
		EXPECT_NE(Capture.Resources[1].PhysicalAllocationId, 0u);

		const auto ExecutedCapture = Builder.Capture();
		EXPECT_EQ(ExecutedCapture.Resources[1].AllocationDisposition, "allocated");
		EXPECT_NE(ExecutedCapture.Resources[1].PhysicalAllocationId, 0u);
	}

	TEST_F(FRDGTests, ExtractionRequiresCompleteStoredTextureContents)
	{
		for (bool Cull : {false, true})
			for (uint32 Mode = 0; Mode < 3; ++Mode)
			{
				FRDGBuilder Builder;
				Builder.Configure({.bEnablePassCulling = Cull});
				FTextureRHIRef Destination = MakeRefCount<FRHITexture>(
					FRHITextureCreateDesc::Create2D("Previous", 8, 8, EPixelFormat::RGBA8_UNORM));
				const auto* Previous = Destination.GetReference();
				const auto Texture = Builder.CreateTexture(FRDGTextureDesc{
					.Texture = FRHITextureCreateDesc::Create2D(
						"Output", 8, 8, EPixelFormat::RGBA8_UNORM)
						.SetNumMips(2).SetFlags(ETextureCreateFlags::RenderTargetable)},
					"Output");
				Builder.QueueTextureExtraction(Texture, &Destination,
					ERHIAccess::GraphicsShaderRead);
				if (Mode != 0)
				{
					const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Graphics);
					FRDGBuilderTestAccessor::UseColorAttachment(Builder, Pass, Texture, WholeColor(Mode == 1 ? 1 : 2),
						ERHIRenderTargetLoadAction::Clear,
						Mode == 1 ? ERHIRenderTargetStoreAction::Store
							: ERHIRenderTargetStoreAction::DontCare);
				}
				const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
				EXPECT_FALSE(Result.has_value());
				EXPECT_TRUE(Result.error().contains("RDG.Export"));
				EXPECT_TRUE(Result.error().contains("resource producer missing"));
				EXPECT_EQ(Destination.GetReference(), Previous);
			}
	}

	TEST_F(FRDGTests, ExportDeclarationSurvivesCompilationAndLateFailurePublishesNothing)
	{
		for (bool bFail : {false, true})
		{
			FRDGCapture Capture;
			{
				FRDGBuilder Builder;
				if (bFail) Builder.Configure({.Budget = {.MaxBufferTransitions = 1}});
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "Output");
				const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "RDG.Export", ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Write, Buffer, 0, 64, ERDGUse::Write,
					ERHIAccess::ComputeShaderReadWrite, true);
				FRDGBuilderTestAccessor::AddPass(Builder, "RDG.Export.Output", ERDGPassType::Compute);
				FBufferRHIRef Destination;
				Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
				EXPECT_FALSE(Builder.Capture().bCompiled);
				const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
				EXPECT_EQ(Result.has_value(), !bFail) << (Result ? "success" : Result.error());
				EXPECT_EQ(Builder.HasCompiledPlan(), !bFail);
				EXPECT_FALSE(Destination);
				if (bFail)
					EXPECT_FALSE(Result);
				Capture = Builder.Capture();
			}
			EXPECT_EQ(Capture.bCompiled, !bFail);
			if (bFail)
			{
				EXPECT_TRUE(Capture.Passes.empty());
				EXPECT_TRUE(Capture.Dependencies.empty());
				EXPECT_TRUE(Capture.Transitions.empty());
				EXPECT_TRUE(Capture.CullingDecisions.empty());
			}
			else
			{
				ASSERT_EQ(Capture.Passes.size(), 3u);
				EXPECT_EQ(Capture.Passes.back().Name, "RDG.Export");
				EXPECT_EQ(Capture.Uses.size(), 2u);
				EXPECT_EQ(Capture.Transitions.size(), 2u);
			}
		}
	}

	TEST_F(FRDGTests, BufferExtractionRequiresCompleteByteCoverage)
	{
		for (bool Cull : {false, true})
			for (uint64 WrittenSize : {0u, 32u, 64u})
			{
				FRDGBuilder Builder;
				Builder.Configure({.bEnablePassCulling = Cull});
				FBufferRHIRef Destination;
				const auto Buffer = Builder.CreateBuffer(FRDGBufferDesc{
					.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)},
					"Output");
				Builder.QueueBufferExtraction(Buffer, &Destination,
					ERHIAccess::ComputeShaderReadWrite);
				if (WrittenSize != 0)
				{
					const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
					FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, WrittenSize, ERDGUse::Write,
						ERHIAccess::ComputeShaderReadWrite, true);
				}

				FTestRDGAllocator Allocator;

				if (WrittenSize == 64)
				{
					Builder.Execute(GetCommandList(), &Allocator);
					EXPECT_EQ(Builder.GetPasses().back().Name, "RDG.Export");
					EXPECT_EQ(Builder.GetResourceLifetimes()[0].LastPass, 1u);
					EXPECT_EQ(Builder.GetDependencies().size(), 1u);
					EXPECT_TRUE(Destination);
				}
				else
					EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "buffer producer");
			}
	}

	TEST_F(FRDGTests, BufferCoverageJoinsPartialWritesAndRejectsGapsAtExport)
	{
		for (const bool bCull : {false, true})
			for (const bool bCloseGap : {false, true})
			{
				FRDGBuilder Builder;
				Builder.Configure({.bEnablePassCulling = bCull});
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "PartialOutput");
				// Initialize out of order, then optionally bridge the middle gap.
				const std::array<std::pair<uint64, uint64>, 3> Ranges{{{32, 32}, {0, 16}, {16, 16}}};
				for (uint32 Index = 0; Index < (bCloseGap ? 3u : 2u); ++Index)
				{
					const auto Write = FRDGBuilderTestAccessor::AddPass(Builder,
						"Write" + std::to_string(Index), ERDGPassType::Compute);
					FRDGBuilderTestAccessor::UseBuffer(Builder, Write, Buffer, Ranges[Index].first, Ranges[Index].second,
						ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
				}
				FBufferRHIRef Destination;
				Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
				const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
				EXPECT_EQ(Result.has_value(), bCloseGap) << (Result ? "success" : Result.error());
				if (bCloseGap) EXPECT_EQ(Builder.GetPasses().size(), 4u);
				else
				{
					EXPECT_TRUE(Result.error().contains("buffer producer missing"));
					EXPECT_TRUE(Result.error().contains("PartialOutput"));
				}
			}
	}

	TEST_F(FRDGTests, BufferReadsValidateTheirByteRangesBeforeSamePassWrites)
	{
		for (const bool bInitialize : {false, true})
			for (const uint64 ReadOffset : {0u, 8u, 16u})
			{
				FRDGBuilder Builder;
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "PartialInput");
				if (bInitialize)
				{
					const auto Initialize = FRDGBuilderTestAccessor::AddPass(Builder, "Initialize", ERDGPassType::Compute);
					FRDGBuilderTestAccessor::UseBuffer(Builder, Initialize, Buffer, 0, 16,
						ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
				}
				const auto Mixed = FRDGBuilderTestAccessor::AddPass(Builder, "Mixed", ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Mixed, Buffer, 32, 32,
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Mixed, Buffer, ReadOffset, 16,
					ERDGUse::Read, ERHIAccess::ComputeShaderRead);
				const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
				EXPECT_EQ(Result.has_value(), bInitialize && ReadOffset == 0) << (Result ? "success" : Result.error());
				if (!Result.has_value()) EXPECT_TRUE(Result.error().contains("buffer producer missing"));
			}
	}

	TEST_F(FRDGTests, SamePassDiscardWritesCanInitializeDisjointBufferRanges)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "Output");
		const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Write, Buffer, 0, 32,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Write, Buffer, 32, 32,
			ERDGUse::ReadWrite, ERHIAccess::ComputeShaderReadWrite, true);
		FBufferRHIRef Destination;
		Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		EXPECT_EQ(Builder.GetPasses().size(), 2u);
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, FullBufferDiscardCullsOverwrittenProducerButPreservesExecutionOrder)
	{
		for (const bool bRootFirst : {false, true})
			for (const uint64 WrittenSize : {32u, 64u})
			{
				FRDGBuilder Builder;
				Builder.Configure({.bEnablePassCulling = true});
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
				const auto First = FRDGBuilderTestAccessor::AddPass(Builder, "First", ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseBuffer(Builder, First, Buffer, 0, 64,
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
				if (bRootFirst) Builder.MarkPassRoot(First);
				const auto Overwrite = FRDGBuilderTestAccessor::AddPass(Builder, "Overwrite", ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Overwrite, Buffer, 0, WrittenSize,
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
				FBufferRHIRef Destination;
				Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
				const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
				ASSERT_TRUE(Result.has_value()) << Result.error();
				const bool bRetainFirst = bRootFirst || WrittenSize != 64;
				EXPECT_EQ(Builder.GetPasses().size(), bRetainFirst ? 3u : 2u);
				EXPECT_EQ(Builder.GetPasses()[0].Name, bRetainFirst ? "First" : "Overwrite");
				if (bRetainFirst)
				{
					ASSERT_FALSE(Builder.GetDependencies().empty());
					EXPECT_EQ(Builder.GetDependencies()[0].Kind, WrittenSize == 64
						? ERDGDependencyKind::Execution : ERDGDependencyKind::Value);
				}
				ExpectCapturedBarriersMatchPlan(Builder);
			}
	}

	TEST_F(FRDGTests, BufferExtractionConservativelyRetainsEarlierPartialProducers)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		Builder.CreateToken("UnusedBeforeExport");
		FBufferRHIRef Destination;
		const auto Buffer = Builder.CreateBuffer(FRDGBufferDesc{
			.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)}, "Output");
		Builder.CreateToken("UnusedAfterExport");
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, Index == 2 ? 32 : 0, Index == 0 ? 64 : 32,
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		}
		Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 4u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Write0");
		EXPECT_EQ(Builder.GetPasses()[1].Name, "Write1");
		EXPECT_EQ(Builder.GetResourceLifetimes()[1].LastPass, 3u);
		EXPECT_EQ(Builder.GetDependencies().size(), 3u);
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Uses.size(), 4u);
		for (const auto& Use : Capture.Uses) EXPECT_EQ(Use.ResourceId, 1u);
		EXPECT_EQ(Capture.Uses.back().PassDeclarationIndex, 3u);
	}

	TEST_F(FRDGTests, ExtractionRejectsInvalidFinalAccess)
	{
		for (const auto Access : {ERHIAccess::None, ERHIAccess::Discard,
			ERHIAccess::Tracked, ERHIAccess::Present, static_cast<ERHIAccess>(1u << 29)})
		{
			FRDGBuilder Builder;
			FBufferRHIRef Destination;
			const auto Buffer = Builder.CreateBuffer(FRDGBufferDesc{
				.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)}, "Output");
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64, ERDGUse::Write,
				ERHIAccess::ComputeShaderReadWrite, true);
			EXPECT_DEATH(Builder.QueueBufferExtraction(Buffer, &Destination, Access), "invalid");
			EXPECT_FALSE(Destination);
		}
	}

	TEST_F(FRDGTests, ExtractionRejectsDiscardedExternalContents)
	{
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"External", 8, 8, EPixelFormat::RGBA8_UNORM));
		FTextureRHIRef Destination;
		FRDGBuilder Builder;
		const auto Handle = Builder.RegisterExternalTexture(Texture, "External",
			ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		Builder.QueueTextureExtraction(Handle, &Destination, ERHIAccess::GraphicsShaderRead);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		EXPECT_FALSE(Result.has_value());
		EXPECT_TRUE(Result.error().contains("resource producer missing"));
	}

	TEST_F(FRDGTests, ExternalTextureAndBufferPublishTogetherAtTheRecordingBoundary)
	{
		const FTextureRHIRef Texture = MakeGraphTexture("Boundary.Texture");
		const FBufferRHIRef Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Boundary.Buffer", 64, 4, EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DrawIndirect));
		const FTextureRHIRef PreviousTexture = MakeGraphTexture("Previous");
		const FBufferRHIRef PreviousBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Previous", 64, 4, EBufferUsageFlags::DrawIndirect));
		for (bool Execute : {false, true})
		{
			FTextureRHIRef OutTexture = PreviousTexture;
			FBufferRHIRef OutBuffer = PreviousBuffer;
			bool ObservedDuringRecording = false;
			{
				FRDGBuilder Graph;
				const auto T = Graph.RegisterExternalTexture(Texture, "Boundary.Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
				const auto B = Graph.RegisterExternalBuffer(Buffer, "Boundary.Buffer", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
				Graph.QueueTextureExtraction(T, &OutTexture, ERHIAccess::ComputeShaderRead);
				Graph.QueueBufferExtraction(B, &OutBuffer, ERHIAccess::IndirectArgumentRead);
				EXPECT_EQ(Graph.RegisterExternalTexture(Texture, "TextureAlias", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead), T);
				EXPECT_EQ(Graph.RegisterExternalBuffer(Buffer, "BufferAlias", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead), B);
				EXPECT_EQ(OutTexture, PreviousTexture);
				EXPECT_EQ(OutBuffer, PreviousBuffer);
				const auto Observe = Graph.AddPass("Observe", ERDGPassType::Graphics,
					Graph.AllocParameters<FFirstLifetimeGraphParameters>(),
					[&](FRHICommandListImmediate&, const FFirstLifetimeGraphParameters&, const FRDGParameterResolver&) {
						ObservedDuringRecording = true;
						EXPECT_EQ(OutTexture, PreviousTexture);
						EXPECT_EQ(OutBuffer, PreviousBuffer);
					});
				Graph.MarkPassRoot(Observe);
				if (Execute)
				{
					Graph.Execute(GetCommandList());
					const auto& Export = Graph.GetPasses().back();
					ASSERT_EQ(Export.Barriers.GetTextureTransitions().size(), 1u);
					EXPECT_EQ(Export.Barriers.GetTextureTransitions()[0].Range, WholeColor());
					EXPECT_EQ(Export.Barriers.GetTextureTransitions()[0].RequiredAfter, ERHIAccess::ComputeShaderRead);
					ASSERT_EQ(Export.Barriers.GetBufferTransitions().size(), 1u);
					const auto& Transition = Export.Barriers.GetBufferTransitions()[0];
					EXPECT_EQ(Transition.RequiredAfter, ERHIAccess::IndirectArgumentRead);
					EXPECT_EQ(Transition.Offset, 0u);
					EXPECT_EQ(Transition.Size, 64u);
					EXPECT_EQ(OutTexture, Texture);
					EXPECT_EQ(OutBuffer, Buffer);
				}
				else
				{
					ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Graph).has_value());
					EXPECT_EQ(OutTexture, PreviousTexture);
					EXPECT_EQ(OutBuffer, PreviousBuffer);
				}
			}
			EXPECT_EQ(ObservedDuringRecording, Execute);
			EXPECT_EQ(OutTexture, Execute ? Texture : PreviousTexture);
			EXPECT_EQ(OutBuffer, Execute ? Buffer : PreviousBuffer);
		}
	}

	TEST_F(FRDGTests, ReleaseFailureWithholdsExternalTextureAndAllocatedBuffer)
	{
		const FTextureRHIRef Texture = MakeGraphTexture("External");
		const FTextureRHIRef PreviousTexture = MakeGraphTexture("PreviouslyPublished");
		const FBufferRHIRef PreviousBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"PreviouslyPublished", 64, 4, EBufferUsageFlags::SourceCopy));
		FTextureRHIRef OutTexture = PreviousTexture;
		FBufferRHIRef OutBuffer = PreviousBuffer;
		FRDGBuilder Graph;
		const auto T = Graph.RegisterExternalTexture(Texture, "External", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto B = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::SourceCopy)}, "Output");
		Graph.QueueBufferUploadOwned(B, 0, FByteBuffer(64));
		Graph.QueueTextureExtraction(T, &OutTexture, ERHIAccess::ComputeShaderRead);
		Graph.QueueBufferExtraction(B, &OutBuffer, ERHIAccess::TransferRead);
		FTestRDGAllocator Allocator;
		Allocator.OnRelease = [&](uint32) {
			if (OutTexture != PreviousTexture || OutBuffer != PreviousBuffer) throw std::runtime_error("early publication");
			throw std::runtime_error("release failed before publication");
		};
		EXPECT_DEATH(Graph.Execute(GetCommandList(), &Allocator), "release failed before publication");
	}

	TEST_F(FRDGTests, ExternalExtractionRoundTripPublishesAfterExecution)
	{
		auto Texture = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D(
				"External", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource));
		FTextureRHIRef Extracted;
		FRDGBuilder Builder;
		const auto External = Builder.RegisterExternalTexture(Texture,
			"External", ERHIAccess::GraphicsShaderRead,
			ERHIAccess::GraphicsShaderRead);
		Builder.QueueTextureExtraction(External, &Extracted,
			ERHIAccess::ComputeShaderRead);

		EXPECT_FALSE(Extracted);
		Builder.Execute(GetCommandList());

		ASSERT_EQ(Builder.GetPasses().size(), 1u);
		const auto& Export = Builder.GetPasses()[0];
		ASSERT_EQ(Export.Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Export.Barriers.GetTextureTransitions()[0].RequiredAfter, ERHIAccess::ComputeShaderRead);
		EXPECT_FALSE(Builder.GetResourceLifetimes()[0].bCulled);

		EXPECT_EQ(Extracted.GetReference(), Texture.GetReference());
	}

	TEST_F(FRDGTests, AsyncExtractionReturnsOwnershipBeforeIndependentGraphImport)
	{
		FBufferRHIRef Extracted;
		FRDGBuilder Producer;
		Producer.Configure({.bEnableAsyncCompute = true});
		const auto Output = Producer.CreateBuffer(
			FRDGBufferDesc{.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "CrossGraph.Output");
		const auto Write = FRDGBuilderTestAccessor::AddPass(Producer,
			"CrossGraph.Write", ERDGPassType::Compute);
		Producer.SetPassAsyncComputeEligible(Write);
		FRDGBuilderTestAccessor::UseBuffer(Producer, Write, Output, 0, 64,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		Producer.QueueBufferExtraction(Output, &Extracted,
			ERHIAccess::GraphicsShaderRead);
		FTestRDGAllocator ProducerAllocator;
		Producer.Execute(GetCommandList(), &ProducerAllocator);
		ASSERT_TRUE(Extracted);
		const auto& ProducerPlan = Producer.GetExecutionPlan();
		ASSERT_FALSE(ProducerPlan.Handoffs.empty());
		const auto& ProducerReturn = ProducerPlan.Handoffs.back();
		EXPECT_EQ(ProducerReturn.SourceQueue, ERDGQueueAssignment::AsyncCompute);
		EXPECT_EQ(ProducerPlan.Batches[ProducerReturn.Consumer.Index].Queue,
			ERDGQueueAssignment::Graphics);

		FRDGBuilder Consumer;
		Consumer.Configure({.bEnableAsyncCompute = true});
		const auto Imported = Consumer.RegisterExternalBuffer(Extracted,
			"CrossGraph.Input", ERHIAccess::GraphicsShaderRead,
			ERHIAccess::GraphicsShaderRead);
		const auto Read = FRDGBuilderTestAccessor::AddPass(Consumer,
			"CrossGraph.Read", ERDGPassType::Compute);
		Consumer.SetPassAsyncComputeEligible(Read);
		FRDGBuilderTestAccessor::UseBuffer(Consumer, Read, Imported, 0, 64,
			ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		Consumer.Execute(GetCommandList());
		const auto& ConsumerPlan = Consumer.GetExecutionPlan();
		ASSERT_EQ(ConsumerPlan.Handoffs.size(), 2u);
		EXPECT_EQ(ConsumerPlan.Handoffs.front().SourceQueue,
			ERDGQueueAssignment::Graphics);
		EXPECT_TRUE(ConsumerPlan.Handoffs.front().GetProducers().empty());
		EXPECT_EQ(ConsumerPlan.Batches[
			ConsumerPlan.Handoffs.front().Consumer.Index].Queue,
			ERDGQueueAssignment::AsyncCompute);
		EXPECT_EQ(ConsumerPlan.Handoffs.back().SourceQueue,
			ERDGQueueAssignment::AsyncCompute);
		EXPECT_EQ(ConsumerPlan.Batches[
			ConsumerPlan.Handoffs.back().Consumer.Index].Queue,
			ERDGQueueAssignment::Graphics);
	}

	TEST_F(FRDGTests, DuplicateExtractionFailsWithoutPublishing)
	{
		FTextureRHIRef First;
		FTextureRHIRef Second;
		FRDGBuilder Builder;
		const auto Texture = Builder.CreateTexture(
			FRDGTextureDesc{.Texture =
				FRHITextureCreateDesc::Create2D(
					"Logical", 8, 8, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable)},
			"Logical");
		Builder.QueueTextureExtraction(Texture, &First,
			ERHIAccess::GraphicsShaderRead);
		EXPECT_DEATH(Builder.QueueTextureExtraction(Texture, &Second,
			ERHIAccess::GraphicsShaderRead), "texture extraction duplicate");
		const auto Other = Builder.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
			"Other", 8, 8, EPixelFormat::RGBA8_UNORM)}, "Other");
		EXPECT_RDG_CHECK(Builder.QueueTextureExtraction(Other, &First, ERHIAccess::GraphicsShaderRead),
			"extraction destination reused");
	}

	TEST_F(FRDGTests, BufferExtractionPublishesCountedAllocation)
	{
		FBufferRHIRef Extracted;
		FRDGBuilder Builder;
		const auto Buffer = Builder.CreateBuffer(
			FRDGBufferDesc{.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "LogicalBuffer");
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64, ERDGUse::Write,
			ERHIAccess::ComputeShaderReadWrite, true);
		Builder.QueueBufferExtraction(Buffer, &Extracted,
			ERHIAccess::ComputeShaderRead);

		FTestRDGAllocator Allocator;

		Builder.Execute(GetCommandList(), &Allocator);
		ASSERT_TRUE(Builder.HasCompiledPlan());

		EXPECT_TRUE(Extracted);
		EXPECT_EQ(Extracted->GetDesc().Size, 64u);
	}

	TEST_F(FRDGTests, RejectsBackingWithIncompatibleUsageFlags)
	{
		auto TextureBacking = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
			"TextureBacking", 16, 16, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource));
		FRDGBuilder TextureBuilder;
		const auto Texture = TextureBuilder.CreateTexture(FRDGTextureDesc{
				.Texture = FRHITextureCreateDesc::Create2D(
					"LogicalTexture", 16, 16, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable)}, "LogicalTexture");
		const auto TexturePass = FRDGBuilderTestAccessor::AddPass(TextureBuilder,
			"TextureWrite", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(TextureBuilder, TexturePass, Texture, WholeColor(),
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store);

		FTestRDGAllocator TextureAllocator;
		TextureAllocator.TextureOverride = TextureBacking;

		EXPECT_DEATH(TextureBuilder.Execute(GetCommandList(), &TextureAllocator), "backing");

		auto BufferBacking = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"BufferBacking", 64, 4, EBufferUsageFlags::StructuredBuffer));
		FRDGBuilder BufferBuilder;
		const auto Buffer = BufferBuilder.CreateBuffer(FRDGBufferDesc{
				.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "LogicalBuffer");
		const auto BufferPass = FRDGBuilderTestAccessor::AddPass(BufferBuilder,
			"BufferWrite", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(BufferBuilder, BufferPass, Buffer, 0, 64,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);

		FTestRDGAllocator BufferAllocator;
		BufferAllocator.BufferOverride = BufferBacking;

		EXPECT_DEATH(BufferBuilder.Execute(GetCommandList(), &BufferAllocator), "backing");
	}

	TEST_F(FRDGTests, AcceptsBackingWithSupersetUsageFlags)
	{
		static const auto TextureBacking = MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D(
			"TextureBacking", 16, 16, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource));
		FRDGBuilder TextureBuilder;
		const auto Texture = TextureBuilder.CreateTexture(FRDGTextureDesc{
				.Texture = FRHITextureCreateDesc::Create2D(
					"LogicalTexture", 16, 16, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable)}, "LogicalTexture");
		const auto TexturePass = FRDGBuilderTestAccessor::AddPass(TextureBuilder,
			"TextureWrite", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseColorAttachment(TextureBuilder, TexturePass, Texture, WholeColor(),
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store);

		FTestRDGAllocator TextureAllocator;
		TextureAllocator.TextureOverride = TextureBacking;

		TextureBuilder.Execute(GetCommandList(), &TextureAllocator);
		ASSERT_TRUE(TextureBuilder.HasCompiledPlan());

		static const auto BufferBacking = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create(
			"BufferBacking", 64, 4, EBufferUsageFlags::UnorderedAccess
				| EBufferUsageFlags::StructuredBuffer));
		FRDGBuilder BufferBuilder;
		const auto Buffer = BufferBuilder.CreateBuffer(FRDGBufferDesc{
				.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "LogicalBuffer");
		const auto BufferPass = FRDGBuilderTestAccessor::AddPass(BufferBuilder,
			"BufferWrite", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(BufferBuilder, BufferPass, Buffer, 0, 64,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);

		FTestRDGAllocator BufferAllocator;
		BufferAllocator.BufferOverride = BufferBacking;

		BufferBuilder.Execute(GetCommandList(), &BufferAllocator);
		ASSERT_TRUE(BufferBuilder.HasCompiledPlan());

	}

	TEST_F(FRDGTests, ExplicitEffectRootSurvivesWithoutResourceOutputs)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Timestamp = FRDGBuilderTestAccessor::AddPass(Builder,
			"Timestamp", ERDGPassType::Graphics);
		Builder.MarkPassRoot(Timestamp, "timestamp");
		FRDGBuilderTestAccessor::AddPass(Builder, "Unused", ERDGPassType::Graphics);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 1u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Timestamp");
	}

	TEST_F(FRDGTests, LogicalTokensDriveDependenciesAndLifetimesWithoutRHIState)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Prepared = Builder.CreateToken("Prepared");
		const auto Output = Builder.CreateToken("Output");
		const auto Prepare = FRDGBuilderTestAccessor::AddPass(Builder, "Prepare", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseToken(Builder, Prepare, Prepared, ERDGUse::Write);
		const auto Render = FRDGBuilderTestAccessor::AddPass(Builder, "Render", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseToken(Builder, Render, Prepared, ERDGUse::Read);
		FRDGBuilderTestAccessor::UseToken(Builder, Render, Output, ERDGUse::Write);
		Builder.MarkPassRoot(Render, "present");
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 2u);
		ASSERT_EQ(Builder.GetDependencies().size(), 1u);
		EXPECT_EQ(Builder.GetDependencies()[0].Cause, "Prepared");
		EXPECT_TRUE(Builder.GetPasses()[0].Barriers.GetBufferTransitions().empty());
		EXPECT_TRUE(Builder.GetPasses()[0].Barriers.GetTextureTransitions().empty());
		EXPECT_EQ(Builder.GetResourceLifetimes()[0].FirstPass, 0u);
		EXPECT_EQ(Builder.GetResourceLifetimes()[0].LastPass, 1u);
	}

	TEST_F(FRDGTests, GBufferManualDeclarationOracleFreezesCompletePassShape)
	{
		std::array<FTextureRHIRef, 4> ColorTextures{
			MakeGraphTexture("Scene.GBuffer.Material"),
			MakeGraphTexture("Scene.GBuffer.Normals"),
			MakeGraphTexture("Scene.GBuffer.Surface"),
			MakeGraphTexture("Scene.GBuffer.Emissive"),
		};
		auto DepthTexture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
							 "Scene.Depth", 64, 64, EPixelFormat::D32
		)
							 .SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource));
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		std::array<FRDGTextureRef, 4> Colors{};
		const std::array Names{"Scene.GBuffer.Material", "Scene.GBuffer.Normals",
			"Scene.GBuffer.Surface", "Scene.GBuffer.Emissive"};
		for (uint32 Index = 0; Index < Colors.size(); ++Index)
			Colors[Index] = CreateTestTexture(Builder, Names[Index], ColorTextures[Index], ERHIAccess::GraphicsShaderRead);
		const auto Depth = CreateTestTexture(Builder, "Scene.Depth", DepthTexture, ERHIAccess::GraphicsShaderRead);
		const auto Completion = Builder.CreateToken("Scene.GBuffer.Result");
		uint32 CallbackCount = 0;
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Scene.GBuffer",
			ERDGPassType::Graphics,
			[&](FRHICommandListImmediate&,
				const FRDGPassResources& Resources) {
				for (const auto Color : Colors)
					EXPECT_NE(Resources.GetTexture(Color), nullptr);
				EXPECT_EQ(Resources.GetTexture(Depth), DepthTexture.GetReference());
				++CallbackCount;
			});
		FRDGBuilderTestAccessor::UseToken(Builder, Pass, Completion, ERDGUse::Write);
		for (const auto Color : Colors)
			FRDGBuilderTestAccessor::UseManagedColorAttachment(Builder, Pass, Color, WholeColor(),
				ERHIRenderTargetLoadAction::Clear,
				ERHIRenderTargetStoreAction::Store,
				ERHIAccess::GraphicsShaderRead);
		FRDGBuilderTestAccessor::UseManagedDepthStencilAttachment(Builder, Pass, Depth,
			{ERHITextureAspect::Depth, 0, 1, 0, 1},
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store,
			ERHIAccess::GraphicsShaderRead);
		Builder.MarkPassRoot(Pass, "gbuffer-pilot");

		FTestRDGAllocator Allocator;
		for (uint32 Index = 0; Index < ColorTextures.size(); ++Index)
			Allocator.TextureOverrides.emplace(Index, ColorTextures[Index]);
		Allocator.TextureOverrides.emplace(4, DepthTexture);

		Builder.Execute(GetCommandList(), &Allocator);
		ASSERT_TRUE(Builder.HasCompiledPlan());
		const FRDGCapture Capture = Builder.Capture();
		ASSERT_EQ(Capture.Passes.size(), 1u);
		EXPECT_EQ(Capture.Passes[0].Name, "Scene.GBuffer");
		EXPECT_EQ(Capture.Passes[0].Type, ERDGPassType::Graphics);
		EXPECT_EQ(Capture.Statistics.DeclaredPasses, 1u);
		EXPECT_EQ(Capture.Statistics.ScheduledPasses, 1u);
		EXPECT_EQ(Capture.Statistics.Dependencies, 0u);
		EXPECT_EQ(Capture.Statistics.TextureTransitions, 5u);
		ASSERT_EQ(Capture.Uses.size(), 6u);
		EXPECT_EQ(Capture.Uses[0].ResourceId, 5u);
		EXPECT_EQ(Capture.Uses[0].Use, ERDGUse::Write);
		EXPECT_EQ(Capture.Uses[0].Access, ERHIAccess::None);
		EXPECT_TRUE(Capture.Uses[0].bDiscard);
		for (uint32 Index = 0; Index < Colors.size(); ++Index)
		{
			const auto& Use = Capture.Uses[Index + 1];
			EXPECT_EQ(Use.ResourceId, Index);
			EXPECT_EQ(Use.Use, ERDGUse::ReadWrite);
			EXPECT_EQ(Use.Access, ERHIAccess::ColorAttachmentReadWrite);
			EXPECT_TRUE(Use.bDiscard);
			EXPECT_TRUE(Use.bStore);
		}
		EXPECT_EQ(Capture.Uses[5].ResourceId, 4u);
		EXPECT_EQ(Capture.Uses[5].Access, ERHIAccess::DepthStencilReadWrite);
		EXPECT_EQ(Capture.Uses[5].TextureRange.Aspects,
			ERHITextureAspect::Depth);
		ASSERT_EQ(Capture.Transitions.size(), 10u);
		for (uint32 Index = 0; Index < 5; ++Index)
		{
			const auto& Entry = Capture.Transitions[Index * 2];
			const auto& Exit = Capture.Transitions[Index * 2 + 1];
			const ERHIAccess AttachmentAccess = Index < 4
				? ERHIAccess::ColorAttachmentReadWrite
				: ERHIAccess::DepthStencilReadWrite;
			EXPECT_EQ(Entry.Kind, ERDGTransitionKind::RHIBarrier);
			EXPECT_EQ(Exit.Kind, ERDGTransitionKind::PassManaged);
			EXPECT_EQ(Entry.ResourceId, Index);
			EXPECT_EQ(Entry.PassIndex, 0u);
			EXPECT_EQ(Entry.Before, ERHIAccess::Discard);
			EXPECT_EQ(Entry.After, AttachmentAccess);
			EXPECT_FALSE(Entry.bFinal);
			EXPECT_EQ(Exit.ResourceId, Index);
			EXPECT_EQ(Exit.Before, AttachmentAccess);
			EXPECT_EQ(Exit.After, ERHIAccess::GraphicsShaderRead);
			EXPECT_FALSE(Exit.bFinal);
		}
		ASSERT_EQ(Capture.ResourceLifetimes.size(), 6u);
		for (const auto& Lifetime : Capture.ResourceLifetimes)
		{
			EXPECT_EQ(Lifetime.FirstPass, 0u);
			EXPECT_EQ(Lifetime.LastPass, 0u);
			EXPECT_FALSE(Lifetime.bCulled);
		}
		ASSERT_EQ(Capture.CullingDecisions.size(), 1u);
		EXPECT_EQ(Capture.CullingDecisions[0].Reason, "gbuffer-pilot");
		EXPECT_EQ(CallbackCount, 1u);
	}

	TEST_F(FRDGTests, GBufferMissingBackingTerminatesBeforeRecording)
	{
		FRDGBuilder Builder;
		const auto Material = Builder.CreateTexture(FRDGTextureDesc{
				.Texture = FRHITextureCreateDesc::Create2D("Scene.GBuffer.Material",
					64, 64, EPixelFormat::RGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable
						| ETextureCreateFlags::ShaderResource)},
			"Scene.GBuffer.Material",
			ERHIAccess::GraphicsShaderRead);
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Scene.GBuffer",
			ERDGPassType::Graphics,
			[&](FRHICommandListImmediate&,
				const FRDGPassResources&) { throw std::runtime_error("unexpected recording"); });
		FRDGBuilderTestAccessor::UseManagedColorAttachment(Builder, Pass, Material, WholeColor(),
			ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store,
			ERHIAccess::GraphicsShaderRead);

		FTestRDGAllocator Allocator;
		Allocator.bOmitResources = true;

		EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "backing");
	}

	namespace
	{
		auto ExpectLimit(const std::expected<void, std::string>& Result, std::string_view Dimension,
			uint64 Actual, uint64 Limit) -> void
		{
			ASSERT_FALSE(Result.has_value());
			EXPECT_EQ(Result.error(), std::format("structural limit: {} actual={} limit={}", Dimension, Actual, Limit));
		}
	}

	TEST_F(FRDGTests, ExecuteRequiresValidDeclarationsAndAnAllocatorForTransientResources)
	{
		FRDGBuilder InvalidGraph;
		EXPECT_RDG_CHECK(FRDGBuilderTestAccessor::AddPass(InvalidGraph, "", ERDGPassType::Compute), "pass name empty");

		FRDGBuilder NoAllocator;
		const auto Buffer = NoAllocator.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "NeedsAllocator");
		const auto Write = FRDGBuilderTestAccessor::AddPass(NoAllocator, "Write", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(NoAllocator, Write, Buffer, 0, 64,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		EXPECT_DEATH(NoAllocator.Execute(GetCommandList()), "allocator");
	}

	TEST_F(FRDGTests, EnforcesStructuralBudgetsBeforeCompilation)
	{
		auto Compile = [](FRDGBudget Budget) {
			FRDGBuilder Builder;
			Builder.Configure({.Budget = Budget});
			auto Desc = DescribeGraphTexture(*MakeGraphTexture("Sparse", 4));
			Desc.Texture.ArraySize = 4;
			const auto Texture = Builder.CreateTexture(Desc, "Sparse");
			// The layout includes all sixteen subresources, even with sparse uses.
			for (uint32 Index = 0; Index < 4; ++Index)
			{
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Texture, {ERHITextureAspect::Color, Index, 1, Index, 1},
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			}
			return FRDGBuilderTestAccessor::Compile(Builder);
		};
		ExpectLimit(Compile({.MaxPasses = 3}), "passes", 4, 3);
		ExpectLimit(Compile({.MaxResources = 0}), "resources", 1, 0);
		ExpectLimit(Compile({.MaxUses = 3}), "uses", 4, 3);
		// One tracked state per referenced subresource, including unused ones.
		ExpectLimit(Compile({.MaxSubresources = 3}), "subresources", 4, 3);
		EXPECT_TRUE(Compile({.MaxSubresources = 16}).has_value());
	}

	TEST_F(FRDGTests, BufferTrackingKeepsExactByteRangesWithResourceWideState)
	{
		for (uint32 Count : {32u, 256u})
		{
			FRDGBuilder Builder;
			// Separate byte coverage per partial write, one resource-wide state.
			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferCreateDesc::Create(
				"Sparse", Count * 16, 4, EBufferUsageFlags::UnorderedAccess)}, "Sparse");
			for (uint32 Index = Count; Index-- > 0;)
			{
				const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Write, Buffer, Index * 16, 8, ERDGUse::Write,
					ERHIAccess::ComputeShaderReadWrite, true);
				const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read" + std::to_string(Index), ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseBuffer(Builder, Read, Buffer, Index * 16, 8, ERDGUse::Read, ERHIAccess::ComputeShaderRead);
			}
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			const auto Capture = Builder.Capture();
			// Per write/read pair: one value edge for the read, plus one write-after-
			// write edge for the next partial write. No same-queue WAR edge exists.
			EXPECT_EQ(Capture.Dependencies.size(), 2 * Count - 1);
			ASSERT_EQ(Capture.Uses.size(), 2u * Count);
			EXPECT_EQ(Capture.Transitions.size(), 2u * Count);
			for (uint32 Index = 0; Index < Capture.Uses.size(); ++Index)
			{
				EXPECT_EQ(Capture.Uses[Index].BufferOffset, (Count - 1 - Index / 2) * 16u);
				EXPECT_EQ(Capture.Uses[Index].BufferSize, 8u);
				EXPECT_EQ(Capture.Uses[Index].Version, Index / 2 + 1);
			}
		}
	}

	TEST_F(FRDGTests, TextureUseIndexKeepsDepthAndStencilStatesSeparate)
	{
		FRDGBuilder Builder;
		const auto Texture = CreateTestTexture(Builder, "DepthStencil",
			MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("DepthStencil", 64, 64,
				EPixelFormat::D24S8).SetFlags(ETextureCreateFlags::DepthStencilTargetable
					| ETextureCreateFlags::ShaderResource)));
		const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "WriteBoth", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseTexture(Builder, Write, Texture,
			{ERHITextureAspect::Depth | ERHITextureAspect::Stencil, 0, 1, 0, 1},
			ERDGUse::Write, ERHIAccess::DepthStencilReadWrite, true);
		const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "ReadStencil", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseTexture(Builder, Read, Texture, {ERHITextureAspect::Stencil, 0, 1, 0, 1},
			ERDGUse::Read, ERHIAccess::GraphicsShaderRead);
		const auto Overwrite = FRDGBuilderTestAccessor::AddPass(Builder, "OverwriteDepth", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::UseTexture(Builder, Overwrite, Texture, {ERHITextureAspect::Depth, 0, 1, 0, 1},
			ERDGUse::Write, ERHIAccess::DepthStencilReadWrite, true);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		EXPECT_EQ(Capture.Dependencies.size(), 2u);
		ASSERT_EQ(Capture.Uses.size(), 4u);
		const std::array Aspects{ERHITextureAspect::Depth, ERHITextureAspect::Stencil,
			ERHITextureAspect::Stencil, ERHITextureAspect::Depth};
		for (size_t Index = 0; Index < Aspects.size(); ++Index)
		{
			EXPECT_EQ(Capture.Uses[Index].TextureRange.Aspects, Aspects[Index]);
			EXPECT_EQ(Capture.Uses[Index].Version, Index == 3 ? 2u : 1u);
		}
		ASSERT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions()[0].Range.Aspects, ERHITextureAspect::Stencil);
	}

	TEST_F(FRDGTests, SparseLayerAndMipUsesMaterializePerSubresource)
	{
		FRDGBuilder Builder;
		constexpr uint32 Layers = 64;
		constexpr uint32 Mips = 4;
		// The layout includes unused layers; uses address subresources directly.
		auto Desc = DescribeGraphTexture(*MakeGraphTexture("SparseLayers", Mips));
		Desc.Texture.ArraySize = Layers * 2;
		const auto Texture = Builder.CreateTexture(Desc, "SparseLayers");
		for (uint32 Layer = Layers; Layer-- > 0;)
		{
			for (uint32 Mip = 0; Mip < Mips; ++Mip)
			{
				const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write" + std::to_string(Layer) + "."
					+ std::to_string(Mip), ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseTexture(Builder, Write, Texture, {ERHITextureAspect::Color, Mip, 1, Layer * 2, 1},
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			}
			const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read" + std::to_string(Layer), ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseTexture(Builder, Read, Texture, {ERHITextureAspect::Color, 0, Mips, Layer * 2, 1},
				ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		EXPECT_EQ(Capture.Dependencies.size(), Layers * Mips);
		ASSERT_EQ(Capture.Uses.size(), 2u * Layers * Mips);
		EXPECT_EQ(Capture.Transitions.size(), 2u * Layers * Mips);
		for (uint32 Index = 0; Index < Capture.Uses.size(); ++Index)
		{
			const auto& Use = Capture.Uses[Index];
			EXPECT_EQ(Use.TextureRange.FirstMip, Index % Mips);
			EXPECT_EQ(Use.TextureRange.NumMips, 1u);
			EXPECT_EQ(Use.TextureRange.FirstArrayLayer, (Layers - 1 - Index / (2 * Mips)) * 2);
			EXPECT_EQ(Use.TextureRange.NumArrayLayers, 1u);
			EXPECT_EQ(Use.Version, 1u);
		}
	}

	TEST_F(FRDGTests, MultiResourceInterleavedUsesKeepPerResourceIndices)
	{
		FRDGBuilder Builder;
		// Range comparisons scale with each resource's subresources, not all 64 resources.
		auto Desc = DescribeGraphTexture(*MakeGraphTexture("Grid", 4));
		Desc.Texture.ArraySize = 4;
		for (uint32 Resource = 0; Resource < 64; ++Resource)
		{
			const auto Name = std::to_string(Resource);
			const auto Texture = Builder.CreateTexture(Desc, "Grid" + Name);
			for (uint32 Mip = 0; Mip < 4; ++Mip)
			{
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Mip" + Name + "." + std::to_string(Mip), ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Texture, {ERHITextureAspect::Color, Mip, 1, 0, 4},
					ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
			}
			const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read" + Name, ERDGPassType::Compute);
			for (uint32 Layer = 0; Layer < 4; ++Layer)
				FRDGBuilderTestAccessor::UseTexture(Builder, Read, Texture, {ERHITextureAspect::Color, 0, 4, Layer, 1},
					ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		EXPECT_EQ(Capture.Dependencies.size(), 64u * 4);
		EXPECT_EQ(Capture.Uses.size(), 64u * 32);
		EXPECT_EQ(Capture.Transitions.size(), 64u * 32);
		for (const auto& Use : Capture.Uses)
		{
			EXPECT_EQ(Use.TextureRange.NumMips, 1u);
			EXPECT_EQ(Use.TextureRange.NumArrayLayers, 1u);
			EXPECT_EQ(Use.Version, 1u);
		}
	}

	TEST_F(FRDGTests, RejectsDependenciesBeforeCullingAndTransitionsBeforeLaterUses)
	{
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true, .Budget = {.MaxDependencies = 0}});
			const auto Token = Builder.CreateToken("Token");
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
			const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseToken(Builder, Write, Token, ERDGUse::Write);
			FRDGBuilderTestAccessor::UseToken(Builder, Read, Token, ERDGUse::Read);
			EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Builder));
		}
		for (bool bTexture : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.Budget = {.MaxBufferTransitions = 0, .MaxTextureTransitions = 0}});
			const auto First = FRDGBuilderTestAccessor::AddPass(Builder, "First", ERDGPassType::Compute);
			const auto Second = FRDGBuilderTestAccessor::AddPass(Builder, "Second", ERDGPassType::Compute);
			if (bTexture)
			{
				const auto Texture = CreateTestTexture(Builder, "Texture", MakeGraphTexture("Texture"));
				for (const auto Pass : {First, Second})
					FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Texture, WholeColor(), ERDGUse::Write,
						ERHIAccess::ComputeShaderReadWrite, true);
			}
			else
			{
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferCreateDesc::Create(
					"Buffer", 64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
				for (const auto Pass : {First, Second})
					FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, 0, 64, ERDGUse::Write,
						ERHIAccess::ComputeShaderReadWrite, true);
			}
			// The first published transition already exceeds the declared budget.
			EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Builder));
		}
	}

	TEST_F(FRDGTests, CountsExportUsesAndDeduplicatesDependenciesAtTheLimit)
	{
		for (const auto Budget : {FRDGBudget{.MaxPasses = 1}, FRDGBudget{.MaxUses = 1}})
		{
			FRDGBuilder Builder;
			Builder.Configure({.Budget = Budget});
			const auto Texture = CreateTestTexture(Builder, "Export", MakeGraphTexture("Export"));
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseTexture(Builder, Write, Texture, WholeColor(), ERDGUse::Write,
				ERHIAccess::ComputeShaderReadWrite, true);
			FTextureRHIRef Destination;
			Builder.QueueTextureExtraction(Texture, &Destination, ERHIAccess::ComputeShaderRead);
			EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Builder));
		}
		FRDGBuilder Builder;
		Builder.Configure({.Budget = {.MaxDependencies = 1}});
		const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
		const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Compute);
		Builder.AddPassDependency(Write, Read);
		Builder.AddPassDependency(Write, Read);
		for (uint32 Index = 0; Index < 8; ++Index)
		{
			const auto Token = Builder.CreateToken("Token" + std::to_string(Index));
			FRDGBuilderTestAccessor::UseToken(Builder, Write, Token, ERDGUse::Write);
			FRDGBuilderTestAccessor::UseToken(Builder, Read, Token, ERDGUse::Read);
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		EXPECT_EQ(Builder.GetDependencies().size(), 1u);
	}

	TEST_F(FRDGTests, ConfigureReplacesGraphPoliciesBeforeCompilation)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true, .bEnableAsyncCompute = true, .Budget = {.MaxPasses = 0}});
		const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Compute", ERDGPassType::Compute);
		Builder.SetPassAsyncComputeEligible(Pass);
		Builder.Configure({});
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
		ASSERT_EQ(Builder.GetPasses().size(), 1u);
		EXPECT_EQ(Builder.GetExecutionPlan().Batches.front().Queue, ERDGQueueAssignment::Graphics);
		EXPECT_EQ(Builder.GetBudget().MaxPasses, FRDGBudget{}.MaxPasses);
	}

	TEST_F(FRDGTests, ReportsStructuralRegressionBudgetsWithoutRejectingGraph)
	{
		FRDGBuilder Builder;
		Builder.Configure({.Budget = {
			.MaxPasses = 8,
			.RegressionMaxPasses = 1,
		}});
		FRDGBuilderTestAccessor::AddPass(Builder, "First", ERDGPassType::Graphics);
		FRDGBuilderTestAccessor::AddPass(Builder, "Second", ERDGPassType::Graphics);
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const FRDGStatistics Statistics = Builder.GetStatistics();
		EXPECT_TRUE(Statistics.bPassRegressionBudgetExceeded);
		EXPECT_TRUE(Statistics.IsStructuralRegressionBudgetExceeded());
		EXPECT_EQ(Builder.Capture().Budget.RegressionMaxPasses, 1u);
	}

	TEST_F(FRDGTests, DetailedDiagnosticsAreLazyAndAllocationRefreshesExistingCapture)
	{
		for (bool bInspectDuringAllocation : {false, true})
		{
			FRDGBuilder Builder;
			const auto Texture = CreateTestTexture(Builder, "Lazy", MakeGraphTexture("Lazy"));
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Texture, WholeColor(), ERDGUse::Write,
				ERHIAccess::ComputeShaderReadWrite, true);
			FTestRDGAllocator Allocator;
			FRDGCapture Before;
			Allocator.OnAllocate = [&] {
				EXPECT_FALSE(FRDGBuilderTestAccessor::HasDiagnostics(Builder));
				EXPECT_EQ(Builder.GetStatistics().DeclaredPasses, 1u);
				EXPECT_EQ(Builder.GetResourceLifetimes().size(), 1u);
				EXPECT_FALSE(FRDGBuilderTestAccessor::HasDiagnostics(Builder));
				if (bInspectDuringAllocation) Before = Builder.Capture();
			};

			Builder.Execute(GetCommandList(), &Allocator);

			EXPECT_EQ(FRDGBuilderTestAccessor::HasDiagnostics(Builder), bInspectDuringAllocation);
			const auto Capture = Builder.Capture();
			ASSERT_EQ(Capture.Resources.size(), 1u);
			EXPECT_EQ(Capture.Resources[0].AllocationDisposition, "allocated");
			EXPECT_NE(Capture.Resources[0].PhysicalAllocationId, 0u);
			if (bInspectDuringAllocation)
			{
				ASSERT_EQ(Before.Resources.size(), 1u);
				EXPECT_EQ(Before.Resources[0].AllocationDisposition, "pending");
				EXPECT_EQ(Before.Resources[0].PhysicalAllocationId, 0u);
			}
		}
	}

	TEST_F(FRDGTests, LazyParameterCaptureUsesFrozenDeclarationsAndOwnsItsData)
	{
		FRDGCapture Capture;
		{
			FRDGBuilder Builder;
			// Inspecting an uncompiled graph must not leave an empty cache after compilation.
			EXPECT_FALSE(Builder.Capture().bCompiled);
			const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Frozen", 2),
				"Frozen", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FComposedTextureArrayParameters>();
			Parameters->Textures[1] = FRDGTextureParameter{Texture, {ERHITextureAspect::Color, 1, 1, 0, 1}};
			auto* Payload = &Parameters.Get();
			FRDGBuilderTestAccessor::AddPass(Builder, "Read", ERDGPassType::Graphics, Parameters);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			EXPECT_FALSE(FRDGBuilderTestAccessor::HasDiagnostics(Builder));
			// Mutating the payload after submission cannot change the declared capabilities.
			Payload->Textures[0] = Payload->Textures[1];
			Payload->Textures[1] = {};
			Capture = Builder.Capture();
			EXPECT_TRUE(FRDGBuilderTestAccessor::HasDiagnostics(Builder));
		}
		ASSERT_EQ(Capture.Parameters.size(), 2u);
		EXPECT_FALSE(Capture.Parameters[0].bPresent);
		EXPECT_EQ(Capture.Parameters[0].ResourceId, std::numeric_limits<uint32>::max());
		EXPECT_TRUE(Capture.Parameters[1].bPresent);
		EXPECT_EQ(Capture.Parameters[1].TextureRange.FirstMip, 1u);
		EXPECT_EQ(Capture.Parameters[1].FieldPath, "FComposedTextureArrayParameters.Textures[1]");
		ASSERT_EQ(Capture.Uses.size(), 1u);
		EXPECT_EQ(Capture.Uses[0].TextureRange.FirstMip, 1u);
	}

	TEST_F(FRDGTests, FixedTextureSubresourcesMatchIndependentCoverageOracle)
	{
		const std::array<FRHITextureSubresourceRange, 6> Ranges{{
			{ERHITextureAspect::Color, 0, 2, 0, 2},
			{ERHITextureAspect::Color, 3, 3, 3, 3},
			{ERHITextureAspect::Color, 1, 3, 1, 3},
			{ERHITextureAspect::Color, 0, 1, 5, 1},
			{ERHITextureAspect::Color, 3, 1, 0, 6},
			{ERHITextureAspect::Color, 0, 6, 2, 1}}};
		FRDGBuilder Builder;
		auto Desc = DescribeGraphTexture(*MakeGraphTexture("Sweep", 6));
		Desc.Texture.ArraySize = 6;
		const auto Texture = Builder.CreateTexture(Desc, "Sweep");
		for (uint32 Index = 0; Index < Ranges.size(); ++Index)
		{
			const auto& Range = Ranges[Index];
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseTexture(Builder, Pass, Texture, Range, ERDGUse::Write,
				ERHIAccess::ComputeShaderReadWrite, true);
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		std::array<std::array<uint32, 6>, 6> Versions{};
		size_t ExpectedIndex = 0;
		// Check every subresource against declaration coverage, without using layout helpers.
		for (uint32 PassIndex = 0; PassIndex < Ranges.size(); ++PassIndex)
			for (uint32 Mip = 0; Mip < 6; ++Mip)
				for (uint32 Layer = 0; Layer < 6; ++Layer)
				{
					const auto& Range = Ranges[PassIndex];
					if (Mip < Range.FirstMip || (Mip + 1) > Range.FirstMip + Range.NumMips
						|| Layer < Range.FirstArrayLayer
						|| (Layer + 1) > Range.FirstArrayLayer + Range.NumArrayLayers) continue;
					ASSERT_LT(ExpectedIndex, Capture.Uses.size());
					ASSERT_LT(ExpectedIndex, Capture.Transitions.size());
					const auto& Use = Capture.Uses[ExpectedIndex];
					const auto& Transition = Capture.Transitions[ExpectedIndex++];
					auto& Version = Versions[Mip][Layer];
					EXPECT_EQ(Transition.Before, Version == 0 ? ERHIAccess::Discard : ERHIAccess::ComputeShaderReadWrite);
					EXPECT_EQ(Transition.After, ERHIAccess::ComputeShaderReadWrite);
					EXPECT_EQ(Transition.PassIndex, PassIndex);
					EXPECT_TRUE(Transition.bDiscardContents);
					EXPECT_EQ(Use.PassDeclarationIndex, PassIndex);
					EXPECT_EQ(Use.Version, ++Version);
					for (const auto& Actual : {Use.TextureRange, Transition.TextureRange})
					{
						EXPECT_EQ(Actual.FirstMip, Mip);
						EXPECT_EQ(Actual.NumMips, 1u);
						EXPECT_EQ(Actual.FirstArrayLayer, Layer);
						EXPECT_EQ(Actual.NumArrayLayers, 1u);
					}
				}
		EXPECT_EQ(Capture.Uses.size(), ExpectedIndex);
		EXPECT_EQ(Capture.Transitions.size(), ExpectedIndex);
	}

	TEST_F(FRDGTests, BufferTrackingPreservesDeclaredRangesWithResourceVersions)
	{
		FRDGBuilder Builder;
		Builder.CreateToken("UnusedBefore");
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
		Builder.CreateToken("UnusedAfter");
		const std::array<std::pair<uint64, uint64>, 3> Ranges{{{0, 16}, {32, 16}, {8, 32}}};
		for (uint32 Index = 0; Index < Ranges.size(); ++Index)
		{
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Pass, Buffer, Ranges[Index].first, Ranges[Index].second,
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Uses.size(), Ranges.size());
		ASSERT_EQ(Capture.Transitions.size(), Ranges.size());
		for (size_t Index = 0; Index < Ranges.size(); ++Index)
		{
			EXPECT_EQ(Capture.Uses[Index].ResourceId, 1u);
			EXPECT_EQ(Capture.Uses[Index].BufferOffset, Ranges[Index].first);
			EXPECT_EQ(Capture.Uses[Index].BufferSize, Ranges[Index].second);
			EXPECT_EQ(Capture.Uses[Index].Version, Index + 1);
			EXPECT_EQ(Capture.Transitions[Index].BufferOffset, 0u);
			EXPECT_EQ(Capture.Transitions[Index].BufferSize, 64u);
			EXPECT_FALSE(Capture.Transitions[Index].bDiscardContents);
		}
	}

	TEST_F(FRDGTests, CombinesSamePassBufferAccessWithoutLosingBindingRanges)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
		const auto Initialize = FRDGBuilderTestAccessor::AddPass(Builder, "Initialize", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Initialize, Buffer, 0, 64,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		const auto Mixed = FRDGBuilderTestAccessor::AddPass(Builder, "Mixed", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Mixed, Buffer, 0, 16,
			ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Mixed, Buffer, 16, 16,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Mixed, Buffer, 32, 16,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		Builder.MarkPassRoot(Mixed);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 2u);
		ASSERT_EQ(Builder.GetDependencies().size(), 1u);
		EXPECT_EQ(Builder.GetDependencies()[0].Kind, ERDGDependencyKind::Value);
		const auto& Barriers = Builder.GetPasses()[1].Barriers.GetBufferTransitions();
		ASSERT_EQ(Barriers.size(), 1u);
		EXPECT_EQ(Barriers[0].RequiredAfter,
			ERHIAccess::ComputeShaderRead | ERHIAccess::ComputeShaderReadWrite);
		EXPECT_EQ(Barriers[0].Offset, 0u);
		EXPECT_EQ(Barriers[0].Size, 64u);
		EXPECT_FALSE(Barriers[0].bDiscardContents);
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Uses.size(), 4u);
		for (uint32 Index = 1; Index < 4; ++Index)
		{
			EXPECT_EQ(Capture.Uses[Index].BufferOffset, (Index - 1) * 16u);
			EXPECT_EQ(Capture.Uses[Index].BufferSize, 16u);
			EXPECT_EQ(Capture.Uses[Index].Version, 2u);
		}
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, InterleavedBufferDeclarationsKeepRangesAcrossPasses)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto A = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "A");
		const auto Token = Builder.CreateToken("Token");
		const auto B = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "B");
		const auto Initialize = FRDGBuilderTestAccessor::AddPass(Builder, "Initialize", ERDGPassType::Compute);
		for (const auto Buffer : {A, B})
			FRDGBuilderTestAccessor::UseBuffer(Builder, Initialize, Buffer, 0, 64,
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		FRDGBuilderTestAccessor::AddPass(Builder, "Culled", ERDGPassType::Compute);
		const auto Mixed = FRDGBuilderTestAccessor::AddPass(Builder, "Mixed", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Mixed, B, 0, 16,
			ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		FRDGBuilderTestAccessor::UseToken(Builder, Mixed, Token, ERDGUse::Write);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Mixed, A, 32, 16,
			ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Mixed, B, 16, 16,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		FRDGBuilderTestAccessor::UseBuffer(Builder, Mixed, A, 48, 16,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
		Builder.MarkPassRoot(Mixed);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 2u);
		ASSERT_EQ(Builder.GetPasses()[1].Barriers.GetBufferTransitions().size(), 2u);
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Uses.size(), 7u);
		// First occurrence orders combined uses; each buffer keeps its own binding order.
		const std::array<uint32, 5> ResourceIds{2, 2, 1, 0, 0};
		const std::array<uint64, 5> Offsets{0, 16, 0, 32, 48};
		for (size_t Index = 0; Index < ResourceIds.size(); ++Index)
		{
			const auto& Use = Capture.Uses[Index + 2];
			EXPECT_EQ(Use.ResourceId, ResourceIds[Index]);
			EXPECT_EQ(Use.BufferOffset, Offsets[Index]);
			EXPECT_EQ(Use.Version, ResourceIds[Index] == 1 ? 1u : 2u);
			if (ResourceIds[Index] != 1) EXPECT_EQ(Use.BufferSize, 16u);
		}
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, FixedTextureLayoutFinalizesOnlyRetainedUsedSubresources)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Imported", 4),
			"Imported", ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead);
		const auto Used = FRDGBuilderTestAccessor::AddPass(Builder, "Used", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Used, Texture,
			{ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		Builder.MarkPassRoot(Used);
		const auto Culled = FRDGBuilderTestAccessor::AddPass(Builder, "Culled", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseTexture(Builder, Culled, Texture,
			{ERHITextureAspect::Color, 3, 1, 0, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetFinalBarriers().GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetFinalBarriers().GetTextureTransitions()[0].Range.FirstMip, 1u);
		ASSERT_EQ(Builder.GetExecutionPlan().Handoffs.size(), 2u);
		EXPECT_TRUE(Builder.GetExecutionPlan().Handoffs[0].GetProducers().empty());
		EXPECT_TRUE(std::ranges::equal(Builder.GetExecutionPlan().Handoffs[1].GetProducers(), (std::vector<FRDGSubmissionId>{{0}})));
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, InvalidViewsFailDuringDeclaration)
	{
		FRDGBuilder Graph;
		const auto Texture = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
			"Source", 16, 16, EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ShaderResource)}, "Source");
		EXPECT_DEATH(Graph.CreateSRV({}, WholeColor()), "resource handle invalid");
		EXPECT_DEATH(Graph.CreateUAV(Texture, WholeColor()), "required access invalid");
		auto Range = WholeColor();
		Range.NumMips = 2;
		EXPECT_DEATH(Graph.CreateSRV(Texture, Range), "texture range invalid");
	}

	TEST_F(FRDGTests, DuplicateLabelsPreserveResourcePassAndValueTypeIdentity)
	{
		FRDGBuilder Graph;
		const auto First = Graph.CreateValue<int>("Result", "number", 11);
		const auto Second = Graph.CreateValue<float>("Result", "number", 2.5f);
		const auto Third = Graph.CreateValue<int>("Result", "", 37);
		const auto A = FRDGBuilderTestAccessor::AddPass(Graph, "Write", ERDGPassType::Compute);
		const auto B = FRDGBuilderTestAccessor::AddPass(Graph, "Write", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseValue(Graph, A, First, ERDGUse::Write);
		FRDGBuilderTestAccessor::UseValue(Graph, B, Second, ERDGUse::Write);
		FRDGBuilderTestAccessor::UseValue(Graph, B, Third, ERDGUse::Write);
		Graph.AddPassDependency(A, B);
		Graph.MarkPassRoot(B);
		Graph.Execute(GetCommandList());
		EXPECT_EQ(Graph.ReadValueAfterExecute(First), 11);
		EXPECT_EQ(Graph.ReadValueAfterExecute(Second), 2.5f);
		EXPECT_EQ(Graph.ReadValueAfterExecute(Third), 37);
		const auto Wrong = std::bit_cast<TRDGValueHandle<int>>(Second);
		EXPECT_DEATH((void)Graph.ReadValueAfterExecute(Wrong), "wrongly typed value handle");
	}

	TEST_F(FRDGTests, ReaderFanoutOrdersOnlyTheNewestReaderAndProducer)
	{
		FRDGBuilder Builder;
		const auto Token = Builder.CreateToken("Fanout");
		const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseToken(Builder, Write, Token, ERDGUse::Write);
		for (uint32 Index = 0; Index < 128; ++Index)
		{
			const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read" + std::to_string(Index), ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseToken(Builder, Read, Token, ERDGUse::Read);
		}
		const auto Overwrite = FRDGBuilderTestAccessor::AddPass(Builder, "Overwrite", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseToken(Builder, Overwrite, Token, ERDGUse::Write);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		EXPECT_FALSE(FRDGBuilderTestAccessor::HasDiagnostics(Builder));
		const auto Dependencies = Builder.GetDependencies();
		// One value edge per reader, plus one write-after-write edge from the
		// producer. Readers on the same queue need no individual WAR edge: their
		// order relative to the write already follows the submission sequence.
		EXPECT_EQ(Dependencies.size(), 129u);
		for (uint32 Index = 1; Index <= 128; ++Index)
		{
			EXPECT_TRUE(std::ranges::any_of(Dependencies, [&](const auto& Edge) {
				return Edge.BeforePass == 0 && Edge.AfterPass == Index && Edge.Kind == ERDGDependencyKind::Value;
			}));
			EXPECT_FALSE(std::ranges::any_of(Dependencies, [&](const auto& Edge) {
				return Edge.BeforePass == Index && Edge.AfterPass == 129;
			})) << Index;
		}
		EXPECT_TRUE(std::ranges::any_of(Dependencies, [&](const auto& Edge) {
			return Edge.BeforePass == 0 && Edge.AfterPass == 129
				&& Edge.Kind == ERDGDependencyKind::Execution;
		}));
	}

	TEST_F(FRDGTests, CaptureOwnsPointerFreeDiagnosticsBeyondGraphLifetime)
	{
		FRDGCapture Capture;
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true});
			const auto Value = Builder.CreateValue<FTypedValuePayload>(
				"Value", "scene-result");
			auto Write = Builder.AllocParameters<FTypedValueWriteParameters>();
			Write->Output = {Value};
			FRDGBuilderTestAccessor::AddPass(Builder, "Produce", ERDGPassType::Compute,
				Write);
			auto Read = Builder.AllocParameters<FTypedValueReadParameters>();
			Read->Input = {Value};
			const auto Consume = FRDGBuilderTestAccessor::AddPass(Builder, "Consume",
				ERDGPassType::Graphics, Read);
			Builder.MarkPassRoot(Consume, "present");
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			Capture = Builder.Capture();
		}
		ASSERT_EQ(Capture.Passes.size(), 2u);
		EXPECT_EQ(Capture.Passes[0].Name, "Produce");
		EXPECT_EQ(Capture.Statistics.DeclaredPasses, 2u);
		EXPECT_EQ(Capture.Statistics.ScheduledPasses, 2u);
		EXPECT_EQ(Capture.Statistics.Dependencies, 1u);
		EXPECT_EQ(Capture.Dependencies[0].Cause, "Value");
		ASSERT_EQ(Capture.Parameters.size(), 2u);
		EXPECT_EQ(Capture.Parameters[0].FieldPath,
			"FTypedValueWriteParameters.Output");
		EXPECT_EQ(Capture.Parameters[0].Kind,
			ERDGParameterMemberKind::ValueWrite);
		EXPECT_EQ(Capture.Parameters[1].FieldPath,
			"FTypedValueReadParameters.Input");
	}

	TEST_F(FRDGTests, TypedValuesReuseTokenDependencyAndCullingSemantics)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Value = Builder.CreateValue<FTypedValuePayload>(
			"Scene.Result", "scene-result");
		bool bProduced = false;
		bool bConsumed = false;
		const auto Produce = FRDGBuilderTestAccessor::AddPass(Builder, "Produce",
			ERDGPassType::Compute,
			[Value, &bProduced](FRHICommandListImmediate&,
				const FRDGPassResources& Resources) {
				auto& Payload = Resources.WriteValue(Value);
				EXPECT_EQ(reinterpret_cast<uintptr_t>(&Payload) % alignof(
					FTypedValuePayload), 0u);
				Payload.Value = 41;
				bProduced = true;
			});
		FRDGBuilderTestAccessor::UseValue(Builder, Produce, Value, ERDGUse::Write);
		const auto Consume = FRDGBuilderTestAccessor::AddPass(Builder, "Consume",
			ERDGPassType::Graphics,
			[Value, &bConsumed](FRHICommandListImmediate&,
				const FRDGPassResources& Resources) {
				EXPECT_EQ(Resources.ReadValue(Value).Value, 41);
				bConsumed = true;
			});
		FRDGBuilderTestAccessor::UseValue(Builder, Consume, Value, ERDGUse::Read);
		Builder.MarkPassRoot(Consume, "publish");

		Builder.Execute(GetCommandList());
		ASSERT_TRUE(Builder.HasCompiledPlan());
		ASSERT_EQ(Builder.GetDependencies().size(), 1u);
		EXPECT_EQ(Builder.GetDependencies()[0].Kind,
			ERDGDependencyKind::Value);
		EXPECT_EQ(Builder.GetDependencies()[0].Cause, "Scene.Result");
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Resources.size(), 1u);
		EXPECT_EQ(Capture.Resources[0].ValueType, "scene-result");
		EXPECT_EQ(Capture.Uses.size(), 2u);

		EXPECT_TRUE(bProduced);
		EXPECT_TRUE(bConsumed);
	}

	TEST_F(FRDGTests, ParameterizedTypedValuesExposeExactCapabilities)
	{
		FRDGBuilder Builder;
		const auto Value = Builder.CreateValue<FTypedValuePayload>(
			"Scene.ParameterResult", "scene-result");
		auto Write = Builder.AllocParameters<FTypedValueWriteParameters>();
		Write->Output = {Value};
		Builder.AddPass("Write", ERDGPassType::Compute,
			Write, [](FRHICommandListImmediate&,
				const FTypedValueWriteParameters& Parameters,
				const FRDGParameterResolver& Resolver) {
				Resolver.WriteValue(Parameters.Output).Value = 73;
			});
		auto Read = Builder.AllocParameters<FTypedValueReadParameters>();
		Read->Input = {Value};
		const auto ReadPass = Builder.AddPass("Read",
			ERDGPassType::Graphics, Read,
			[](FRHICommandListImmediate&,
				const FTypedValueReadParameters& Parameters,
				const FRDGParameterResolver& Resolver) {
				EXPECT_EQ(Resolver.ReadValue(Parameters.Input).Value, 73);
			});
		Builder.MarkPassRoot(ReadPass, "publish");

		Builder.Execute(GetCommandList());
		ASSERT_TRUE(Builder.HasCompiledPlan());
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Uses.size(), 2u);
		ASSERT_EQ(Capture.Parameters.size(), 2u);
		EXPECT_EQ(Capture.Parameters[0].Kind,
			ERDGParameterMemberKind::ValueWrite);
		EXPECT_EQ(Capture.Parameters[0].ResourceId, Capture.Uses[0].ResourceId);
		EXPECT_EQ(Capture.Parameters[1].Kind,
			ERDGParameterMemberKind::ValueRead);
		EXPECT_EQ(Capture.Uses[0].ParameterPath,
			"FTypedValueWriteParameters.Output");
		EXPECT_EQ(Capture.Uses[1].ParameterPath,
			"FTypedValueReadParameters.Input");

	}

	TEST_F(FRDGTests, CompletedValuesAreReadOnlyAndKeepBuilderOwnedStorage)
	{
		FRDGBuilder Builder;
		const auto Value = Builder.CreateValue<FTypedValuePayload>("Result", "result");
		const FTypedValuePayload* Recorded = nullptr;
		auto Parameters = Builder.AllocParameters<FTypedValueWriteParameters>();
		Parameters->Output = {Value};
		const auto Producer = Builder.AddPass("Produce", ERDGPassType::Compute,
			Parameters, [&Recorded](FRHICommandListImmediate&,
				const FTypedValueWriteParameters& Pass, const FRDGParameterResolver& Resolver) {
				auto& Output = Resolver.WriteValue(Pass.Output);
				Output.Value = 73;
				Recorded = &Output;
			});
		Builder.MarkPassRoot(Producer);
		Builder.Execute(GetCommandList());
		const auto& ReadOnlyBuilder = Builder;
		static_assert(std::is_same_v<decltype(ReadOnlyBuilder.ReadValueAfterExecute(Value)), const FTypedValuePayload&>);
		EXPECT_EQ(&ReadOnlyBuilder.ReadValueAfterExecute(Value), Recorded);
		EXPECT_EQ(ReadOnlyBuilder.ReadValueAfterExecute(Value).Value, 73);
		FRDGBuilder Other;
		const auto Foreign = Other.CreateValue<FTypedValuePayload>("Foreign", "result");
		EXPECT_DEATH(static_cast<void>(Builder.ReadValueAfterExecute(Foreign)), "invalid typed value handle");
		EXPECT_DEATH(static_cast<void>(Builder.ReadValueAfterExecute(TRDGValueHandle<int>{})), "invalid typed value handle");
		const auto Wrong = std::bit_cast<TRDGValueHandle<float>>(Value);
		EXPECT_DEATH(static_cast<void>(Builder.ReadValueAfterExecute(Wrong)), "wrongly typed value handle");
	}

	TEST_F(FRDGTests, CompletedValueReadRejectsBuildingRecordingAndCulledProducer)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Value = Builder.CreateValue<int>("Culled", "int", 19);
		const auto Producer = FRDGBuilderTestAccessor::AddPass(Builder, "CulledProducer", ERDGPassType::Compute);
		FRDGBuilderTestAccessor::UseValue(Builder, Producer, Value, ERDGUse::Write);
		EXPECT_DEATH(static_cast<void>(Builder.ReadValueAfterExecute(Value)), "requires successful execution");
		const auto Root = FRDGBuilderTestAccessor::AddPass(Builder, "Root", ERDGPassType::Compute,
			[&Builder, Value](FRHICommandListImmediate&, const FRDGPassResources&) {
				EXPECT_DEATH(static_cast<void>(Builder.ReadValueAfterExecute(Value)), "requires successful execution");
			});
		Builder.MarkPassRoot(Root);
		Builder.Execute(GetCommandList());
		EXPECT_EQ(Builder.GetPasses().size(), 1u);
#if DO_CHECK
		EXPECT_DEATH(static_cast<void>(Builder.ReadValueAfterExecute(Value)), "requires an executed producer");
#else
		EXPECT_EQ(Builder.ReadValueAfterExecute(Value), 19);
#endif
	}

	TEST_F(FRDGTests, ValuesRequireCompletedRecordingAndCallbackExceptionsAreFatal)
	{
		FRDGBuilder Invalid;
		const auto Unwritten = Invalid.CreateValue<int>("Unwritten", "int", 0);
		ASSERT_FALSE(FRDGBuilderTestAccessor::Compile(Invalid));
		EXPECT_DEATH(static_cast<void>(Invalid.ReadValueAfterExecute(Unwritten)), "requires successful execution");

		FRDGBuilder Builder;
		const auto Value = Builder.CreateValue<int>("Partial", "int", 0);
		const auto Producer = FRDGBuilderTestAccessor::AddPass(Builder, "Produce", ERDGPassType::Compute,
			[Value](FRHICommandListImmediate&, const FRDGPassResources& Resources) {
				Resources.WriteValue(Value) = 42;
			});
		FRDGBuilderTestAccessor::UseValue(Builder, Producer, Value, ERDGUse::Write);
		const auto Failure = FRDGBuilderTestAccessor::AddPass(Builder, "Fail", ERDGPassType::Compute,
			[](FRHICommandListImmediate&, const FRDGPassResources&) { throw std::runtime_error("late failure"); });
		Builder.AddPassDependency(Producer, Failure);
		Builder.MarkPassRoot(Failure);
		EXPECT_DEATH(Builder.Execute(GetCommandList()), "late failure");
	}

	TEST_F(FRDGTests, TypedValuesRejectInvalidWriterAndTypeContracts)
	{
		{
			FRDGBuilder Builder;
			const auto Value = Builder.CreateValue<int>(
				"MissingWriter", "signed-int", 0);
			const auto Read = FRDGBuilderTestAccessor::AddPass(Builder, "Read",
				ERDGPassType::Graphics);
			FRDGBuilderTestAccessor::UseValue(Builder, Read, Value, ERDGUse::Read);
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_FALSE(Result.has_value());
			EXPECT_TRUE(Result.error().contains("value writer count"));
		}
		{
			FRDGBuilder Builder;
			const auto Value = Builder.CreateValue<int>(
				"DuplicateWriter", "signed-int", 0);
			for (const char* Name : {"First", "Second"})
			{
				const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, Name,
					ERDGPassType::Compute);
				FRDGBuilderTestAccessor::UseValue(Builder, Pass, Value, ERDGUse::Write);
			}
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_FALSE(Result.has_value());
			EXPECT_TRUE(Result.error().contains("value writer count"));
		}
		{
			FRDGBuilder Builder;
			const auto Value = Builder.CreateValue<int>(
				"WrongType", "signed-int", 0);
			const auto Wrong = std::bit_cast<TRDGValueHandle<float>>(Value);
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Write",
				ERDGPassType::Compute);
			EXPECT_DEATH(FRDGBuilderTestAccessor::UseValue(Builder, Pass, Wrong, ERDGUse::Write), "value handle invalid");
		}
	}

	TEST_F(FRDGTests, TypedValueStorageRemainsOwnedAndDestroysExactlyOnce)
	{
		int BuilderDestructions = 0;
		{
			FRDGBuilder Builder;
			Builder.CreateValue<FTypedValuePayload>("BuilderOwned", "tracked",
				&BuilderDestructions);
		}
		EXPECT_EQ(BuilderDestructions, 1);

		int CompileFailureDestructions = 0;
		{
			FRDGBuilder Builder;
			Builder.CreateValue<FTypedValuePayload>("CompileFailure", "tracked",
				&CompileFailureDestructions);
			EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Builder).has_value());
			EXPECT_EQ(CompileFailureDestructions, 0);
		}
		EXPECT_EQ(CompileFailureDestructions, 1);

		int GraphDestructions = 0;
		{
			FRDGBuilder Builder;
			const auto Value = Builder.CreateValue<FTypedValuePayload>(
				"GraphOwned", "tracked",
				&GraphDestructions);
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write",
				ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseValue(Builder, Write, Value, ERDGUse::Write);
			Builder.Execute(GetCommandList());

			EXPECT_EQ(GraphDestructions, 0);
		}
		EXPECT_EQ(GraphDestructions, 1);

		int CulledDestructions = 0;
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true});
			const auto Value = Builder.CreateValue<FTypedValuePayload>(
				"Culled", "tracked", &CulledDestructions);
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "CulledWrite",
				ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseValue(Builder, Write, Value, ERDGUse::Write);
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			EXPECT_TRUE(Builder.GetPasses().empty());
			EXPECT_EQ(CulledDestructions, 0);
		}
		EXPECT_EQ(CulledDestructions, 1);

		int AllocationFailureDestructions = 0;
		{
			FRDGBuilder Builder;
			const auto Value = Builder.CreateValue<FTypedValuePayload>(
				"AllocationFailure", "tracked",
				&AllocationFailureDestructions);
			const auto Buffer = Builder.CreateBuffer(FRDGBufferDesc{
				.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)},
				"AllocationFailure.Buffer");
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write",
				ERDGPassType::Compute);
			FRDGBuilderTestAccessor::UseValue(Builder, Write, Value, ERDGUse::Write);
			FRDGBuilderTestAccessor::UseBuffer(Builder, Write, Buffer, 0, 64, ERDGUse::Write,
				ERHIAccess::ComputeShaderReadWrite, true);
			Builder.MarkPassRoot(Write, "publish");

			FTestRDGAllocator Allocator;
			Allocator.bFail = true;

			EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "allocation failed");
			EXPECT_EQ(AllocationFailureDestructions, 0);
		}
		EXPECT_EQ(AllocationFailureDestructions, 1);
	}

	TEST_F(FRDGTests, TypedValueResolutionRejectsWrongDirectionAndCopies)
	{
		{
			FRDGBuilder Builder;
			const auto Value = Builder.CreateValue<int>(
				"WrongDirection", "signed-int", 0);
			const auto Write = FRDGBuilderTestAccessor::AddPass(Builder, "Write",
				ERDGPassType::Compute,
				[Value](FRHICommandListImmediate&,
					const FRDGPassResources& Resources) {
					(void)Resources.ReadValue(Value);
				});
			FRDGBuilderTestAccessor::UseValue(Builder, Write, Value, ERDGUse::Write);
			Builder.MarkPassRoot(Write, "publish");

			EXPECT_RDG_CHECK(static_cast<void>(Builder.Execute(GetCommandList())),
				"wrong-direction capability");
		}
		{
			FRDGBuilder Builder;
			const auto Value = Builder.CreateValue<FTypedValuePayload>(
				"CopiedParameter", "scene-result");
			auto Parameters =
				Builder.AllocParameters<FTypedValueWriteParameters>();
			Parameters->Output = {Value};
			const auto Write = Builder.AddPass("Write",
				ERDGPassType::Compute, Parameters,
				[](FRHICommandListImmediate&,
					const FTypedValueWriteParameters& Submitted,
					const FRDGParameterResolver& Resolver) {
					auto Copy = Submitted.Output;
					(void)Resolver.WriteValue(Copy);
				});
			Builder.MarkPassRoot(Write, "publish");

			EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
				"not declared by the executing pass parameters");
		}
	}

	TEST_F(FRDGTests, PrecompileFallbackSelectionCapturesOnlyChosenImport)
	{
		for (const bool bCandidateReady : {false, true})
		{
			auto Candidate = MakeGraphTexture("Candidate");
			auto Fallback = MakeGraphTexture("Fallback");
			FTextureRHIRef Selected = bCandidateReady ? Candidate : Fallback;
			FRDGBuilder Builder;
			const auto Input = Builder.RegisterExternalTexture(Selected, "Selected.Environment", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<
				FComposedTextureArrayParameters>();
			Parameters->Textures[0] = FRDGTextureParameter{
				Input, WholeColor()};
			Parameters->Textures[1] = {};
			const auto Pass = FRDGBuilderTestAccessor::AddPass(Builder, "Consume",
				ERDGPassType::Graphics, Parameters);
			Builder.MarkPassRoot(Pass, "publish");
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			const auto Capture = Builder.Capture();
			ASSERT_EQ(Capture.Resources.size(), 1u);
			EXPECT_EQ(Capture.Resources[0].Name, "Selected.Environment");
			EXPECT_EQ(Capture.Uses.size(), 1u);
			ASSERT_EQ(Capture.Parameters.size(), 2u);
			EXPECT_TRUE(Capture.Parameters[0].bPresent);
			EXPECT_EQ(Capture.Parameters[0].ResourceId, 0u);
			EXPECT_EQ(Capture.Parameters[0].ShaderBindingName, "Textures");
			EXPECT_FALSE(Capture.Parameters[1].bPresent);
		}
	}
} // namespace Durin
