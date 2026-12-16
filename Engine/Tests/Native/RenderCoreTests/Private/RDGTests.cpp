#include "NativeTaskScheduler.h"
#include "RDGParameterTestSupport.h"
#include "RHIResources.h"
#include "RHITransition.h"
#include "RHIQueueTransfer.h"
#include "Templates/GuardValue.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Pipe.h"
#include "RDGCompileTestSupport.h"
#include "../../RDGTestAccess.h"
#include "../../RDGTestParameters.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGBufferTransfer.h"
#include "RDG/RDGTextureTransfer.h"
#include "RHIGPUReadback.h"
#include "RDG/RDGParameterStruct.h"

#include "RHICommandList.h"
#include "RHIDrawCounter.h"
#include "RHIContext.h"
#include "Shader/Shader.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Threading/ThreadEvent.h"

#include <gtest/gtest.h>
#include "RHIThread.h"

// Exercise optional authoring diagnostics without submitting invalid work to the GPU.
#if DO_CHECK
#define EXPECT_RDG_CHECK(statement, message) EXPECT_DEATH(statement, message)
#else
#define EXPECT_RDG_CHECK(statement, message) EXPECT_NO_FATAL_FAILURE(statement)
#endif

namespace Durin::RDGTest
{
	template<typename Owner, typename Member>
	constexpr auto WordBufferMetadata(const char* Name, uint32 Offset, ERDGUse Use)
	{
		return MakeRDGResourceParameterMemberMetadata<Owner, Member, FRDGBufferParameter>(
			Name, Offset, ERDGParameterMemberKind::Buffer, ERDGResourceKind::Buffer,
			ERDGParameterRangeKind::BufferBytes, Use,
			Use == ERDGUse::Read ? ERHIAccess::ComputeShaderRead : ERHIAccess::ComputeShaderReadWrite, Use != ERDGUse::Read);
	}

	template<typename Owner, typename Member>
	constexpr auto ManagedReadMetadata(const char* Name, uint32 Offset)
	{
		return MakeRDGResourceParameterMemberMetadata<Owner, Member, FRDGManagedTextureParameter>(
			Name, Offset, ERDGParameterMemberKind::ManagedTexture, ERDGResourceKind::Texture,
			ERDGParameterRangeKind::TextureSubresource, ERDGUse::Read, ERHIAccess::GraphicsShaderRead,
			false, ERHIRenderTargetLoadAction::Load, ERHIRenderTargetStoreAction::Store, true, ERHIAccess::TransferRead);
	}

	BEGIN_RDG_PARAMETERS(FBufferPair)
		RDG_PARAMETER_FIELD(Buffer1, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Buffer2, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FBufferPair)

	BEGIN_RDG_PARAMETERS(FWordBufferWrite)
		RDG_PARAMETER_FIELD(Output, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Write)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FWordBufferWrite)

	BEGIN_RDG_PARAMETERS(FInterleavedWrites)
		RDG_PARAMETER_FIELD(Buffer1, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Texture1, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
		RDG_PARAMETER_FIELD(Buffer2, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Texture2, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FInterleavedWrites)

	BEGIN_RDG_PARAMETERS(FTypedStateWrites)
		RDG_PARAMETER_FIELD(Writes, (FInterleavedWrites), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(Ready, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Write)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FTypedStateWrites)

	BEGIN_RDG_PARAMETERS(FManagedRead)
		RDG_PARAMETER_FIELD(Texture, (FRDGManagedTextureParameter), ManagedReadMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FManagedRead)


	BEGIN_RDG_PARAMETERS(FWritePair)
		RDG_PARAMETER_FIELD(Output1, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Write)
		RDG_PARAMETER_FIELD(Output2, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Write)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FWritePair)

	BEGIN_RDG_PARAMETERS(FReadPair)
		RDG_PARAMETER_FIELD(Input1, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Read)
		RDG_PARAMETER_FIELD(Input2, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Read)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FReadPair)

	BEGIN_RDG_PARAMETERS(FTextureAndSignal)
		RDG_PARAMETER_FIELD(Texture, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
		RDG_PARAMETER_FIELD(Output, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Write)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FTextureAndSignal)

	BEGIN_RDG_PARAMETERS(FTextureAndWait)
		RDG_PARAMETER_FIELD(Texture, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
		RDG_PARAMETER_FIELD(Input, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Read)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FTextureAndWait)

	BEGIN_RDG_PARAMETERS(FWordBufferRead)
		RDG_PARAMETER_FIELD(Input, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Read)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FWordBufferRead)

	BEGIN_RDG_PARAMETERS(FMixedResources)
		RDG_PARAMETER_FIELD(Texture1, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
		RDG_PARAMETER_FIELD(Buffer, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Texture2, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FMixedResources)

	BEGIN_RDG_PARAMETERS(FDiscardColor)
		RDG_PARAMETER_FIELD(Color, (FRDGColorAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::DontCare)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FDiscardColor)

	BEGIN_RDG_PARAMETERS(FLoadColor)
		RDG_PARAMETER_FIELD(Color, (FRDGColorAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Load, ERHIRenderTargetStoreAction::Store)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FLoadColor)

	BEGIN_RDG_PARAMETERS(FTextureAndTarget)
		RDG_PARAMETER_FIELD(Texture, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
		RDG_PARAMETER_FIELD(Color, (FRDGColorAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FTextureAndTarget)

	BEGIN_RDG_PARAMETERS(FBufferRanges)
		RDG_PARAMETER_FIELD(Buffer1, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Buffer2, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Buffer3, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FBufferRanges)

	BEGIN_RDG_PARAMETERS(FInterleavedBuffers)
		RDG_PARAMETER_FIELD(Buffer1, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Output, (FRDGBufferParameter), WordBufferMetadata, ERDGUse::Write)
		RDG_PARAMETER_FIELD(Buffer2, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Buffer3, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Buffer4, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FInterleavedBuffers)

	BEGIN_RDG_PARAMETERS(FGBuffer)
		RDG_PARAMETER_FIELD(Colors, (std::array<FRDGColorAttachmentParameter, 4>), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store)
		RDG_PARAMETER_FIELD(Depth, (FRDGDepthStencilAttachmentParameter), MakeRDGAttachmentMetadata,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FGBuffer)

	BEGIN_RDG_PARAMETERS(FLayerReads)
		RDG_PARAMETER_FIELD(Textures, (std::array<FRDGTextureAccess, 4>), MakeRDGTextureAccessMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FLayerReads)

	BEGIN_RDG_PARAMETERS(FWordBufferInputs)
		RDG_PARAMETER_FIELD(Buffers, (std::array<FRDGBufferParameter, 8>), WordBufferMetadata, ERDGUse::Read)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FWordBufferInputs)

	BEGIN_RDG_PARAMETERS(FWordBufferOutputs)
		RDG_PARAMETER_FIELD(Buffers, (std::array<FRDGBufferParameter, 8>), WordBufferMetadata, ERDGUse::Write)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FWordBufferOutputs)
}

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
		static_assert(!CPublicRawPass<FRDGBuilder>);

		template<class Callback>
		concept CGraphPassCallback = requires(FRDGBuilder& Graph,
			const TRDGParametersRef<FInstanceAccessParameters>& Parameters, Callback Record) {
			Graph.AddPass("Pass", ERDGPassType::Graphics, Parameters, Record);
		};
		template<class Callback>
		concept CRasterPassCallback = requires(FRDGBuilder& Graph,
			const TRDGParametersRef<FInstanceAccessParameters>& Parameters, Callback Record) {
			Graph.AddRasterPass("Raster", Parameters, Record);
		};
		using FRecordWithParameters = void(*)(FRHICommandListImmediate&, const FInstanceAccessParameters&);
		struct FRecordWithContext
		{
			void operator()(FRHICommandListImmediate&, const FInstanceAccessParameters&, const auto&) const;
		};
		static_assert(CGraphPassCallback<FRecordWithParameters> && CRasterPassCallback<FRecordWithParameters>);
		static_assert(!CGraphPassCallback<FRecordWithContext> && !CRasterPassCallback<FRecordWithContext>);

		auto PresentFields(const FRDGCapture& Capture) -> std::vector<FRDGParameterCapture>
		{
			return Capture.Parameters | std::views::filter(&FRDGParameterCapture::bPresent)
				| std::ranges::to<std::vector>();
		}

		auto SubmissionForPass(const FRDGExecutionPlan& Plan, uint32 ScheduledIndex) -> FRDGSubmissionId
		{
			for (const auto& Batch : Plan.Batches)
				if (ScheduledIndex >= Batch.FirstPass && ScheduledIndex - Batch.FirstPass < Batch.NumPasses)
					return Batch.Id;
			ADD_FAILURE() << "No submission for scheduled pass " << ScheduledIndex;
			return {UINT32_MAX};
		}

		auto HasSubmissionEdge(const FRDGExecutionPlan& Plan, FRDGSubmissionId Before, FRDGSubmissionId After) -> bool
		{
			return std::ranges::any_of(Plan.Dependencies, [&](const auto& Edge) {
				return Edge.Before == Before && Edge.After == After;
			});
		}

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
				size_t BufferIndex = 0;
				size_t TextureIndex = 0;
				for (const auto& Event : Capture.Transitions)
				{
					if (Event.bFinal != bFinal
						|| (!bFinal && Event.PassIndex != PassIndex)) continue;
					ASSERT_LT(Event.ResourceId, Capture.Resources.size());
					if (Capture.Resources[Event.ResourceId].Kind == ERDGResourceKind::Texture)
					{
						ASSERT_LT(TextureIndex, Textures.size());
						const auto& Barrier = Textures[TextureIndex++];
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
				EXPECT_EQ(TextureIndex, Textures.size());
			}
		}

		// Captures backend payloads after RDG scratch storage and graph storage expire.
		class FBarrierRecordingContext : public IRHICommandContext, public IRHICommandSubmission
		{
		public:
			std::vector<std::string> BarrierOperations;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override
			{ ADD_FAILURE() << "Unexpected render pass"; }
			auto RHIBindVertexBuffer(uint32, FRHIBuffer*, uint32) -> void override
			{ ADD_FAILURE() << "Unexpected vertex buffer binding"; }
			std::vector<std::vector<FRHITransitionInfo>> BufferBatches;
			std::vector<std::vector<FRHITransitionInfo>> TextureBatches;
			auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
			{ ADD_FAILURE() << "Unexpected backend operation: RHIBeginFrame"; }
			auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override { return {}; }
			auto RHIGetCommandSubmission() -> IRHICommandSubmission& override { return *this; }
			auto Submit(std::unique_ptr<IRHIPlatformCommandBatch>) -> void override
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
			// This fixture records barriers without executing a validating backend.
			void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) override
			{
				for (const auto& Info : Infos) PublishTrackedAccess(Info);
			}
			void RHITransition(std::span<const FRHITransitionInfo> Infos) override
			{
				std::vector<FRHITransitionInfo> Buffers, Textures;
				for (const auto& Info : Infos) (Info.Buffer ? Buffers : Textures).push_back(Info);
				if (!Buffers.empty())
				{
					BarrierOperations.emplace_back("FullBuffer");
					BufferBatches.emplace_back(std::move(Buffers));
				}
				if (!Textures.empty())
				{
					BarrierOperations.emplace_back("FullTexture");
					TextureBatches.emplace_back(std::move(Textures));
				}
			}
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

		class FSplitBarrierTestRHI : public FDynamicRHI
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
			auto RHIDraw(const FRHIDrawArguments&) -> void override
			{ Operations.emplace_back("Draw"); }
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

		class FTestRDGAllocator final : public FRDGResourceAllocator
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
			FRDGBufferParameter Completion;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*;
		};

		auto FNestedGraphParameters::GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*
		{
			static const std::array Members{
				MakeRDGResourceParameterMemberMetadata<
					FNestedGraphParameters, decltype(Completion),
					FRDGBufferParameter>("Completion",
						offsetof(FNestedGraphParameters, Completion),
						ERDGParameterMemberKind::Buffer,
						ERDGResourceKind::Buffer,
						ERDGParameterRangeKind::BufferBytes,
						ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true),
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
			FRenderTargetBindingSlots RenderTargets;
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
						ERDGParameterMemberKind::ColorAttachment,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::ReadWrite,
						ERHIAccess::ColorAttachmentReadWrite, true,
						ERHIRenderTargetLoadAction::Clear,
						ERHIRenderTargetStoreAction::Store),
				MakeRDGNestedFieldMetadata<FGraphParameterLayoutFixture, decltype(RenderTargets)>(
					"RenderTargets", offsetof(FGraphParameterLayoutFixture, RenderTargets)),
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
			FRenderTargetBindingSlots RenderTargets;
			FRDGColorAttachmentParameter ColorTarget;
			FRDGDepthStencilAttachmentParameter DepthTarget;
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
				MakeRDGNestedFieldMetadata<FAllGraphUseParameters, decltype(RenderTargets)>(
					"RenderTargets", offsetof(FAllGraphUseParameters, RenderTargets)),
				MakeRDGResourceParameterMemberMetadata<
					FAllGraphUseParameters, decltype(ColorTarget),
					FRDGColorAttachmentParameter>("ColorTarget",
						offsetof(FAllGraphUseParameters, ColorTarget),
						ERDGParameterMemberKind::ColorAttachment,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::ReadWrite,
						ERHIAccess::ColorAttachmentReadWrite, false,
						ERHIRenderTargetLoadAction::Clear,
						ERHIRenderTargetStoreAction::Store),
				MakeRDGResourceParameterMemberMetadata<
					FAllGraphUseParameters, decltype(DepthTarget),
					FRDGDepthStencilAttachmentParameter>("DepthTarget",
						offsetof(FAllGraphUseParameters, DepthTarget),
						ERDGParameterMemberKind::DepthStencilAttachment,
						ERDGResourceKind::Texture,
						ERDGParameterRangeKind::TextureSubresource,
						ERDGUse::ReadWrite,
						ERHIAccess::DepthStencilReadWrite, false,
						ERHIRenderTargetLoadAction::Clear,
						ERHIRenderTargetStoreAction::Store),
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
				: FShader({.Reflection = {}, .ParameterMap = {}, .Bindings = MakeTestShaderBindings(Resources)})
			{}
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
			TRDGTextureAccess<ERHIAccess::TransferRead> Texture;

			static auto GetRDGParametersMetadata()
				-> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGTextureAccessMetadata<FCopyResolutionParameters, decltype(Texture)>(
						"Texture", offsetof(FCopyResolutionParameters, Texture)),
				};
				static const auto Metadata = MakeInlineRDGParametersMetadata<
					FCopyResolutionParameters>("FCopyResolutionParameters", Members);
				return &Metadata;
			}
		};

	} // namespace

	class FRDGSetupTests : public FRDGTests
	{
	protected:
		void SetUp() override
		{
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			ASSERT_TRUE(InitializeTaskScheduler(2));
		}
		void TearDown() override { ShutdownTaskScheduler(); }
	};

	TEST_F(FRDGTests, SetupWithoutSchedulerCompletesInlineAndCannotAuthor)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		FRDGBuilder Graph;
		int Value = 0;
		auto Done = Graph.AddSetupTask([&Value, Input = std::make_unique<int>(21)] { Value = *Input; });
		EXPECT_FALSE(Done.IsValid());
		EXPECT_TRUE(Done.IsCompleted());
		Graph.AddSetupTask([&] { Value *= 2; }, Tasks::Prerequisites(Done));
		EXPECT_EQ(Value, 42);
		EXPECT_DEATH(Graph.AddSetupTask([&] { Graph.Configure({}); }), "setup tasks cannot modify");
		EXPECT_DEATH(Graph.AddSetupTask([&] { Graph.Blackboard.GetOrCreate<int>(); }), "setup tasks cannot modify");
		Graph.Execute(GetCommandList());
		EXPECT_DEATH(Graph.AddSetupTask([] {}), "Building state");
	}

	TEST_F(FRDGSetupTests, PrerequisitesOverlapAuthoringAndFeedInlineWork)
	{
		Tasks::FPipe Pipe;
		Tasks::FTaskEvent Gate("RDG.Test.Input");
		FRDGBuilder Graph;
		int Value = 0;
		auto First = Graph.AddSetupTask([&] { Value = 20; }, Tasks::Prerequisites(Gate));
		auto Second = Graph.AddSetupTask([&] {
			EXPECT_TRUE(Pipe.IsInContext());
			Value += 1;
		}, &Pipe, Tasks::Prerequisites(First, Tasks::FTask{}), Tasks::ETaskPriority::High);
		EXPECT_TRUE(First.IsValid());
		EXPECT_FALSE(Second.IsCompleted());
		auto* Independent = Graph.AllocObject<int>(2);
		Gate.Trigger();
		const auto Owner = FPlatformLTS::GetCurrentThreadId();
		auto Done = Graph.AddSetupTask([&] {
			EXPECT_EQ(FPlatformLTS::GetCurrentThreadId(), Owner);
			EXPECT_TRUE(Second.IsCompleted());
			Value *= *Independent;
		}, Tasks::Prerequisites(Second), Tasks::ETaskPriority::Normal, false);
		EXPECT_FALSE(Done.IsValid());
		EXPECT_EQ(Value, 42);
	}

	TEST_F(FRDGTests, WorkerSetupCannotMutateDeclarations)
	{
		EXPECT_DEATH({
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			require(InitializeTaskScheduler(2));
			FRDGBuilder Graph;
			Graph.AddSetupTask([&] { Graph.AllocObject<int>(); }).Wait();
			ShutdownTaskScheduler();
		}, "setup tasks cannot modify");
	}

	TEST_F(FRDGSetupTests, InlineFailureUnwindsWithOutstandingSetup)
	{
		Tasks::FTask Pending;
		auto Build = [&] {
			FRDGBuilder Graph;
			auto* Input = Graph.AllocObject<int>(21);
			Tasks::FTaskEvent Gate("RDG.Test.Abort");
			Pending = Graph.AddSetupTask([Input] { EXPECT_EQ(*Input, 21); }, Tasks::Prerequisites(Gate));
			Graph.AddSetupTask([&] {
				EXPECT_FALSE(Pending.IsCompleted());
				Gate.Trigger();
				throw std::runtime_error("setup aborted");
			}, false);
		};
		EXPECT_THROW(Build(), std::runtime_error);
		EXPECT_TRUE(Pending.IsCompleted());
	}

	TEST_F(FRDGSetupTests, CompileWaitsOnlyForCompileInputs)
	{
		FThreadEvent Started, Release;
		FRDGBuilder Graph;
		auto Late = Graph.AddSetupTask([&] {
			Started.Trigger();
			EXPECT_TRUE(Release.WaitFor(10.0));
		}, true, ERDGSetupTaskWaitPoint::Execute);
		EXPECT_TRUE(Started.WaitFor(5.0));
		int Value = 0;
		auto Early = Graph.AddSetupTask([&] { Value = 1; });
		EXPECT_TRUE(FRDGBuilderTestAccessor::Compile(Graph));
		EXPECT_TRUE(Early.IsCompleted());
		EXPECT_EQ(Value, 1);
		EXPECT_FALSE(Late.IsCompleted());
		Release.Trigger();
	}

	TEST_F(FRDGSetupTests, ExecutionConsumesSetupBeforeRecording)
	{
		FRDGBuilder Graph;
		auto* Value = Graph.AllocObject<int>(0);
		auto Early = Graph.AddSetupTask([Value] { *Value = 41; });
		auto Late = Graph.AddSetupTask([Value] { ++*Value; }, Tasks::Prerequisites(Early),
			Tasks::ETaskPriority::Normal, true, ERDGSetupTaskWaitPoint::Execute);
		bool bRecorded = false;
		RDGTest::AddPass(Graph, "ReadSetup", ERDGPassType::Copy, RDGTest::FEmpty{}, [&](FRHICommandListImmediate&) {
			EXPECT_TRUE(Late.IsCompleted());
			EXPECT_EQ(*Value, 42);
			bRecorded = true;
		});
		Graph.Execute(GetCommandList());
		EXPECT_TRUE(bRecorded);
	}

	TEST_F(FRDGSetupTests, DispatchedRasterRetainsTransientUntilReaderOrEpilogue)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			uint32 Passes = 0;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override { ++Passes; }
			auto RHIEndRenderPass() -> void override {}
		};
		for (bool bReadEarly : {false, true})
		{
			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Graph;
			FTestRDGAllocator Allocator;
			Tasks::FTaskEvent Gate("RDG.Test.DelayRaster");
			Tasks::FTask Recording;
			uint32 Publications = 0, Releases = 0;
			auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Delayed", 16, 16,
				EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
			// Consume one batch and start another of identical size inside the next callback.
			if (bReadEarly)
			{
				auto Prior = Graph.AllocParameters<FRenderTargetBindingSlots>();
				Prior->Output[0] = {Graph.RegisterExternalTexture(Physical, "Prior", ERHIAccess::Discard,
					ERHIAccess::ColorAttachmentReadWrite), WholeColor(), ERHIRenderTargetLoadAction::Clear};
				Graph.AddParallelRasterPass("Prior", Prior,
					[](FRHICommandListImmediate& Commands, const FRenderTargetBindingSlots&, FRHIParallelRenderPassRef Info) {
						FRHICommandList::FChildren Children;
						auto& Child = Children.emplace_back(std::make_unique<FRHISubCommandList>(Info));
						FRDGBuilder::LaunchParallelRecording("RDG.Test.Prior", Commands, *Child,
							[](FRHISubCommandList& List) { List.FinishRecording(); }, {});
						Commands.InsertParallelRenderPass(Info, std::move(Children));
					}, {});
			}
			const auto Target = CreateTestTexture(Graph, "Delayed", Physical);
			auto Params = Graph.AllocParameters<FRenderTargetBindingSlots>();
			Params->Output[0] = {Target, WholeColor(), ERHIRenderTargetLoadAction::Clear};
			const auto Pass = Graph.AddParallelRasterPass("Delayed", Params,
				[&](FRHICommandListImmediate& Commands, const FRenderTargetBindingSlots& Values, FRHIParallelRenderPassRef Info) {
					if (bReadEarly) Graph.WaitForDispatchPasses();
					FRHICommandList::FChildren Children;
					auto& Child = Children.emplace_back(std::make_unique<FRHISubCommandList>(Info));
					Recording = FRDGBuilder::LaunchParallelRecording("RDG.Test.Child", Commands, *Child,
						[&](FRHISubCommandList& List) {
							EXPECT_EQ(Values.Output[0].Texture->GetRHI(), Allocator.CreatedTextures.front().GetReference());
							List.FinishRecording();
						}, Tasks::Prerequisites(Gate));
					Commands.InsertParallelRenderPass(Info, std::move(Children));
					FRDGBuilder::AddDispatchCompletion(Commands, [&] {
						EXPECT_TRUE(Recording.IsCompleted());
						++Publications;
					});
				}, {});
			Graph.MarkPassRoot(Pass, "Delayed raster");
			if (bReadEarly)
			{
				auto More = Graph.AllocParameters<FRenderTargetBindingSlots>();
				More->Output[0] = {Target, WholeColor(), ERHIRenderTargetLoadAction::Load};
				auto Last = Graph.AddRasterPass("LaterUse", More, [](FRHICommandListImmediate&) {});
				Graph.MarkPassRoot(Last, "Later logical last use");
			}
			Allocator.OnRelease = [&](uint32) {
				EXPECT_TRUE(Recording.IsCompleted());
				++Releases;
			};
			RDGTest::AddPass(Graph, "Next", ERDGPassType::Copy, RDGTest::FEmpty{}, [&](FRHICommandListImmediate&) {
				EXPECT_TRUE(Recording.IsValid());
				EXPECT_FALSE(Recording.IsCompleted());
				EXPECT_EQ(Releases, 0u);
				EXPECT_EQ(Publications, 0u);
				Gate.Trigger();
				if (bReadEarly)
				{
					Graph.WaitForDispatchPasses();
					EXPECT_EQ(Publications, 1u);
				}
			});
			Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
			EXPECT_EQ(Publications, 1u);
			EXPECT_EQ(Releases, 1u);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Backend.Passes, bReadEarly ? 3u : 1u);
		}
	}

	TEST_F(FRDGSetupTests, FailedDispatchDrainsReadersAndDiscardsUnpublishedObservations)
	{
		FRDGBuilder Graph;
		FTestRDGAllocator Allocator;
		Tasks::FTask Recording;
		bool bPublished = false;
		auto Params = Graph.AllocParameters<FRenderTargetBindingSlots>();
		auto Target = CreateTestTexture(Graph, "Failed", MakeGraphTexture("Failed"));
		Params->Output[0] = {Target, WholeColor(), ERHIRenderTargetLoadAction::Clear};
		const auto Pass = Graph.AddParallelRasterPass("Failed", Params,
			[&](FRHICommandListImmediate& Commands, const FRenderTargetBindingSlots&, FRHIParallelRenderPassRef Info) {
				FRHICommandList::FChildren Children;
				auto& Child = Children.emplace_back(std::make_unique<FRHISubCommandList>(Info));
				Recording = FRDGBuilder::LaunchParallelRecording("RDG.Test.Failure", Commands, *Child,
					[Target](FRHISubCommandList& List) {
						require(Target->GetRHI());
						List.FinishRecording();
					}, {});
				Commands.InsertParallelRenderPass(Info, std::move(Children));
				FRDGBuilder::AddDispatchCompletion(Commands, [&] { bPublished = true; });
				throw std::runtime_error("Injected dispatch failure");
			}, {});
		Graph.MarkPassRoot(Pass, "Fail after handoff");
		Allocator.OnRelease = [&](uint32) {
			if (Recording.IsCompleted() && !bPublished) std::fputs("drained before release\n", stderr);
		};
		EXPECT_DEATH(Graph.Execute(GetCommandList(), &Allocator), "drained before release");
	}

	TEST_F(FRDGSetupTests, AbandonAndFailedCompileDrainBeforeGraphStorage)
	{
		for (bool bFailCompile : {false, true})
		{
			Tasks::FTask Done;
			std::weak_ptr<int> Borrowed;
			{
				FRDGBuilder Graph;
				Graph.Configure({.Budget = {.MaxPasses = 0}});
				RDGTest::AddPass(Graph, "ExceedsBudget", ERDGPassType::Copy, RDGTest::FEmpty{});
				auto& Input = Graph.Blackboard.GetOrCreate<std::shared_ptr<int>>();
				Input = std::make_shared<int>(42);
				Borrowed = Input;
				Done = Graph.AddSetupTask([Borrowed] {
					auto Pin = Borrowed.lock();
					ASSERT_TRUE(Pin);
					EXPECT_EQ(*Pin, 42);
				}, true, ERDGSetupTaskWaitPoint::Execute);
				if (bFailCompile)
				{
					EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Graph));
					EXPECT_TRUE(Done.IsCompleted());
				}
			}
			EXPECT_TRUE(Done.IsCompleted());
			EXPECT_TRUE(Borrowed.expired());
		}
	}

	TEST_F(FRDGTests, OwnedRasterProloguesStayWithTheirPassRegardlessOfDependencies)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		class FContext final : public FBarrierRecordingContext
		{
		public:
			uint32 Transitions = 0;
			std::vector<uint32> AtBegin;
			auto RHITransition(std::span<const FRHITransitionInfo> Entries) -> void override
			{
				Transitions += static_cast<uint32>(Entries.size());
				FBarrierRecordingContext::RHITransition(Entries);
			}
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override { AtBegin.push_back(Transitions); }
			auto RHIEndRenderPass() -> void override {}
		};
		struct FCase
		{
			uint8 FirstCost, SecondCost;
			bool bDependency, bDispatch, bShared;
		};
		for (const auto Case : {FCase{1, 1, false, false, true}, FCase{2, 2, true, false, true},
			FCase{2, 3, false, false, false}, FCase{0, 1, false, false, false},
			FCase{1, 0, false, false, false}, FCase{1, 1, true, true, false}})
		{
			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Builder;
			std::array<uintptr_t, 2> Lists{};
			auto Add = [&](const char* Name, uint32 Index, uint8 Cost) {
				auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(Name, 16, 16,
					EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
				auto Target = Builder.RegisterExternalTexture(Physical, Name, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
				auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
				Parameters->Output[0] = FRDGColorAttachmentBinding{Target, WholeColor(),
					ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
				return Builder.AddRasterPass(Name, Parameters, [&Lists, Index](FRHICommandList& Commands) {
					Lists[Index] = reinterpret_cast<uintptr_t>(&Commands);
					EXPECT_TRUE(Commands.IsInsideRenderPass());
				}, {.Workload = Cost});
			};
			const auto First = Add("First", 0, Case.FirstCost);
			const auto Second = Add("Second", 1, Case.SecondCost);
			if (Case.bDispatch) Builder.AddDispatchHint(First);
			if (Case.bDependency) Builder.AddPassDependency(First, Second);
			Builder.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Lists[0] == Lists[1], Case.bShared);
			EXPECT_EQ(Backend.AtBegin, (std::vector<uint32>{1u, 2u}));
		}
	}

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
			auto RHITransition(std::span<const FRHITransitionInfo> Transitions) -> void override
			{ EXPECT_FALSE(bInside); FBarrierRecordingContext::RHITransition(Transitions); }
		};
		for (uint32 Scenario = 0; Scenario != 8; ++Scenario)
		{
			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Builder;
			Builder.BeginCapture();
			auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Raster", 16, 16,
				EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
			const auto Texture = Builder.RegisterExternalTexture(Physical, "Raster", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
			for (uint32 Index = 0; Index != 2; ++Index)
			{
				auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
				Parameters->Output[0] = FRDGColorAttachmentBinding{Texture, WholeColor(),
					Index == 0 || Scenario == 1 || Scenario == 3 ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load,
					Scenario == 3 && Index == 0 ? ERHIRenderTargetStoreAction::DontCare : ERHIRenderTargetStoreAction::Store};
				FRDGRasterPassOptions Options;
				Options.bAllowMerge = Scenario != 2;
				const auto Name = std::format("Raster{}", Index);
				// Clear then load would otherwise merge. Exercise owned/owned and both mixed orders.
				if (Scenario == 7 && Index == 1)
				{
					const auto* Submitted = &Parameters.Get();
					Builder.AddParallelRasterPass(Name, Parameters,
						[Submitted](FRHICommandListImmediate& Commands, const FRenderTargetBindingSlots& Values,
							FRHIParallelRenderPassRef CompletePass) {
							EXPECT_EQ(&Values, Submitted);
							EXPECT_FALSE(Commands.IsInsideRenderPass());
							ASSERT_TRUE(CompletePass);
							Commands.BeginRenderPass(CompletePass->Info, CompletePass->Name);
							Commands.EndRenderPass();
						}, Options);
				}
				else if (Scenario == 4 || (Scenario == 5 && Index == 0) || (Scenario == 6 && Index == 1))
					Builder.AddRasterPass(Name, Parameters, [](FRHICommandList& Commands) {
						EXPECT_TRUE(Commands.IsInsideRenderPass());
					}, Options);
				else
					Builder.AddRasterPass(Name, Parameters, [](FRHICommandListImmediate& Commands) {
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

	TEST_F(FRDGTests, RasterGroupBindsExplicitSlotsRegardlessOfAssignmentOrder)
	{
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
		auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
		Parameters->Output[1] = {Layers, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::DontCare};
		Parameters->DepthStencil = {DepthHandle, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		Parameters->Output[0] = {Layers, {ERHITextureAspect::Color, 0, 1, 1, 1}, ERHIRenderTargetLoadAction::Clear};
		Builder.AddRasterPass("Raster", Parameters,
			[](FRHICommandListImmediate&, const FRenderTargetBindingSlots&) {});
		Builder.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Backend.Begins, 1u);
	}

	BEGIN_RDG_PARAMETERS(FRasterMergeParameters)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FRasterMergeParameters)

	TEST_F(FRDGTests, RasterMergeComparesNativeSlotsAcrossParameterLayouts)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			std::vector<FRHITextureSubresourceRange> Colors;
			std::vector<ERHIAccess> DepthAccesses;
			uint32 Ends = 0;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo& Info, FName) -> void override
			{
				ASSERT_EQ(Info.RenderTargetLayout.NumColorRenderTargets, 1u);
				ASSERT_TRUE(Info.ColorRenderTargetViews[0]);
				Colors.push_back(Info.ColorRenderTargetViews[0]->GetDesc().Range);
				if (Info.RenderTargetLayout.bHasDepthStencil)
				{
					ASSERT_TRUE(Info.DepthStencilRenderTargetView);
					DepthAccesses.push_back(Info.RenderTargetLayout.DepthStencilAccess);
				}
			}
			auto RHIEndRenderPass() -> void override { ++Ends; }
		};
		enum class EChange { None, Mip, Slice, DepthAccess };
		for (auto Change : {EChange::None, EChange::Mip, EChange::Slice, EChange::DepthAccess})
		{
			SCOPED_TRACE(static_cast<int>(Change));
			FContext Context;
			FRHICommandListExecutor Executor(Context);
			FRDGBuilder Graph;
			Graph.BeginCapture();
			auto Color = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Color")
				.SetExtent(16, 16).SetNumMips(2).SetArraySize(2).SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable));
			auto First = Graph.AllocParameters<FRasterMergeParameters>();
			auto Next = Graph.AllocParameters<FRenderTargetBindingSlots>();
			const auto Colors = Graph.RegisterExternalTexture(Color, "Color", ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::ColorAttachmentReadWrite);
			First->RenderTargets[0] = {Colors, WholeColor(), ERHIRenderTargetLoadAction::Clear};
			Next->Output[0] = {Colors, {ERHITextureAspect::Color, Change == EChange::Mip ? 1u : 0u, 1,
				Change == EChange::Slice ? 1u : 0u, 1}, ERHIRenderTargetLoadAction::Load};
			// Use color alone for the mip change so each native pass has matching attachment extents.
			if (Change != EChange::Mip)
			{
				auto Depth = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Depth", 16, 16, EPixelFormat::D32)
					.SetFlags(ETextureCreateFlags::DepthStencilTargetable));
				auto DepthRef = Graph.RegisterExternalTexture(Depth, "Depth", ERHIAccess::DepthStencilReadWrite, ERHIAccess::DepthStencilReadWrite);
				First->RenderTargets.DepthStencil = {DepthRef, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
				Next->DepthStencil = First->RenderTargets.DepthStencil;
				Next->DepthStencil.LoadAction = ERHIRenderTargetLoadAction::Load;
				if (Change == EChange::DepthAccess) Next->DepthStencil.Access = ERHIAccess::DepthStencilRead;
			}
			const auto ExpectedRange = Next->Output[0].Range;
			const auto ExpectedDepthAccess = Next->DepthStencil.Access;
			Graph.AddRasterPass("First", First, [](FRHICommandListImmediate&) {});
			Graph.AddRasterPass("Next", Next, [](FRHICommandListImmediate&) {});
			Graph.Execute(Executor.GetImmediateCommandList());
			ASSERT_EQ(Graph.GetPasses().size(), 2u);
			ASSERT_EQ(Graph.GetExecutionPlan().Batches.front().NumPasses, 2u);
			const bool bSeparate = Change != EChange::None;
			EXPECT_EQ(Graph.GetPasses()[0].bRasterEnd, bSeparate);
			EXPECT_EQ(Graph.GetPasses()[1].bRasterBegin, bSeparate);
			ExpectCapturedBarriersMatchPlan(Graph);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			ASSERT_EQ(Context.Colors.size(), bSeparate ? 2u : 1u);
			EXPECT_EQ(Context.Ends, Context.Colors.size());
			EXPECT_EQ(Context.Colors.front(), WholeColor());
			EXPECT_EQ(Context.Colors.back(), ExpectedRange);
			if (Change == EChange::Mip) EXPECT_TRUE(Context.DepthAccesses.empty());
			else
			{
				ASSERT_EQ(Context.DepthAccesses.size(), Context.Colors.size());
				EXPECT_EQ(Context.DepthAccesses.front(), ERHIAccess::DepthStencilReadWrite);
				EXPECT_EQ(Context.DepthAccesses.back(), ExpectedDepthAccess);
			}
		}
	}

	TEST_F(FRDGTests, RenderTargetSlotsRejectAHoleBeforeAnActiveShaderOutput)
	{
		FRDGBuilder Graph;
		auto Targets = Graph.AllocParameters<FRenderTargetBindingSlots>();
		Targets->Output[1] = {CreateTestTexture(Graph, "Color", MakeGraphTexture("Color")),
			WholeColor(), ERHIRenderTargetLoadAction::Clear};
		EXPECT_DEATH(Graph.AddRasterPass("MissingSlotZero", Targets, [](FRHICommandListImmediate&) {}),
			"contiguous color slots");
	}

	TEST_F(FRDGTests, RenderTargetSlotsBindMaximumColorViewsAndPreserveReadOnlyDepth)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			uint32 Begins = 0;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo& Info, FName) -> void override
			{
				++Begins;
				const auto& Layout = Info.RenderTargetLayout;
				ASSERT_EQ(Layout.NumColorRenderTargets, MaxSimultaneousRenderTargets);
				for (uint32 Slot = 0; Slot < MaxSimultaneousRenderTargets; ++Slot)
				{
					ASSERT_TRUE(Info.ColorRenderTargetViews[Slot]);
					EXPECT_EQ(Info.ColorRenderTargetViews[Slot]->GetDesc().Range.FirstArrayLayer, MaxSimultaneousRenderTargets - 1u - Slot);
				}
				ASSERT_TRUE(Info.DepthStencilRenderTargetView);
				EXPECT_EQ(Layout.DepthStencilAccess, ERHIAccess::DepthStencilRead);
				EXPECT_EQ(Layout.DepthStencilAttachment.LoadAction, ERHIRenderTargetLoadAction::Load);
			}
			auto RHIEndRenderPass() -> void override {}
		} Backend;
		FRHICommandListExecutor Executor(Backend);
		FRDGBuilder Builder;
		Builder.BeginCapture();
		auto Color = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("ColorSlots")
			.SetExtent(16, 16).SetArraySize(MaxSimultaneousRenderTargets).SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
		auto Depth = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Depth", 16, 16, EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		const auto Colors = Builder.RegisterExternalTexture(Color, "ColorSlots", ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite);
		auto Targets = Builder.AllocParameters<FRenderTargetBindingSlots>();
		for (uint32 Slot = 0; Slot < MaxSimultaneousRenderTargets; ++Slot)
			Targets->Output[Slot] = {Colors, {ERHITextureAspect::Color, 0, 1, MaxSimultaneousRenderTargets - 1u - Slot, 1}, ERHIRenderTargetLoadAction::Clear};
		Targets->DepthStencil = { .Texture = Builder.RegisterExternalTexture(Depth, "Depth", ERHIAccess::DepthStencilReadWrite, ERHIAccess::DepthStencilRead),
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}, .Access = ERHIAccess::DepthStencilRead };
		Builder.AddRasterPass("ReadDepth", Targets, [](FRHICommandListImmediate&) {});
		Builder.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Backend.Begins, 1u);
		const auto Capture = Builder.Capture();
		EXPECT_EQ(std::ranges::count_if(Capture.Parameters, [](const auto& Use) {
			return Use.Access == ERHIAccess::DepthStencilRead && Use.Use == ERDGUse::Read && !Use.bDiscard;
		}), 1);
		EXPECT_FALSE(NormalizeRDGAttachment(ERHIAccess::DepthStencilRead,
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store));
	}

	TEST_F(FRDGTests, FirstSampleTransitionReplaysBeforeTheMergedGroupOrAfterItsWriter)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			FRHITexture* Sampled = nullptr;
			std::vector<std::string> Events;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override { Events.emplace_back("begin"); }
			auto RHIEndRenderPass() -> void override { Events.emplace_back("end"); }
			auto RHITransition(std::span<const FRHITransitionInfo> Transitions) -> void override
			{
				for (const auto& Transition : Transitions)
					if (Transition.Texture == Sampled && Transition.RequiredAfter == ERHIAccess::GraphicsShaderRead)
						Events.emplace_back("sample barrier");
			}
		};
		struct FParameters
		{
			FRenderTargetBindingSlots RenderTargets;
			FRDGTextureAccess Image;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGNestedFieldMetadata<FParameters, decltype(RenderTargets)>("RenderTargets", offsetof(FParameters, RenderTargets)),
					MakeRDGTextureAccessMetadata<FParameters, decltype(Image)>("Image", offsetof(FParameters, Image))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FParameters>("RasterSample", Members);
				return &Metadata;
			}
		};
		for (bool bHasWriter : {false, true})
		{
			FContext Context;
			FRHICommandListExecutor Executor(Context);
			FRDGBuilder Graph;
			Graph.BeginCapture();
			auto Output = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Output", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable));
			auto Input = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Input", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::Storage | ETextureCreateFlags::ShaderResource));
			Context.Sampled = Input;
			const auto Color = Graph.RegisterExternalTexture(Output, "Color", ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite);
			const auto Sampled = Graph.RegisterExternalTexture(Input, "Sampled", ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderRead);
			for (uint32 Index = 0; Index < 3; ++Index)
			{
				auto Pass = Graph.AllocParameters<FParameters>();
				Pass->RenderTargets[0] = {Color, WholeColor(), Index ? ERHIRenderTargetLoadAction::Load : ERHIRenderTargetLoadAction::Clear};
				if (Index == 1 && bHasWriter)
					Pass->Image = {Sampled, WholeColor(), ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true};
				if (Index == 2) Pass->Image = {Sampled, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
				Graph.AddRasterPass(std::format("Draw{}", Index), Pass, [](FRHICommandListImmediate&) {});
			}
			Graph.Execute(Executor.GetImmediateCommandList());
			ExpectCapturedBarriersMatchPlan(Graph);
			EXPECT_TRUE(std::ranges::is_sorted(Graph.Capture().Transitions, {}, &FRDGTransition::PassIndex));
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const std::vector<std::string> Expected = bHasWriter
				? std::vector<std::string>{"begin", "end", "begin", "end", "sample barrier", "begin", "end"}
				: std::vector<std::string>{"sample barrier", "begin", "end"};
			EXPECT_EQ(Context.Events, Expected);
		}
	}

	struct FRasterBufferDrawParameters
	{
		FRenderTargetBindingSlots RenderTargets;
		FRDGBufferAccess Input;
		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
		{
			static const std::array Members{
				MakeRDGNestedFieldMetadata<FRasterBufferDrawParameters, decltype(RenderTargets)>("RenderTargets", offsetof(FRasterBufferDrawParameters, RenderTargets)),
				MakeRDGBufferAccessMetadata<FRasterBufferDrawParameters, decltype(Input)>("Input", offsetof(FRasterBufferDrawParameters, Input))};
			static const auto Metadata = MakeInlineRDGParametersMetadata<FRasterBufferDrawParameters>("RasterWithInput", Members);
			return &Metadata;
		}
	};

	TEST_F(FRDGTests, MiddleRasterPassWritingNonAttachmentBufferIsIsolatedWithoutALaterReader)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			uint32 Begins = 0, Ends = 0;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override { ++Begins; }
			auto RHIEndRenderPass() -> void override { ++Ends; }
		};
		for (bool bWrite : {false, true})
		{
			SCOPED_TRACE(bWrite);
			FContext Context;
			FRHICommandListExecutor Executor(Context);
			FRDGBuilder Graph;
			Graph.BeginCapture();
			const auto Output = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Output", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable));
			const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("A", 64, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource));
			const auto Color = Graph.RegisterExternalTexture(Output, "Output", ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite);
			const auto A = Graph.RegisterExternalBuffer(Buffer, "A", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			for (uint32 Index = 0; Index < 3; ++Index)
			{
				auto P = Graph.AllocParameters<FRasterBufferDrawParameters>();
				P->RenderTargets[0] = {Color, WholeColor(), Index == 0 ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
				if (Index == 1)
					P->Input = {A, 0, 64, bWrite ? ERDGUse::Write : ERDGUse::Read,
						bWrite ? ERHIAccess::GraphicsShaderReadWrite : ERHIAccess::GraphicsShaderRead};
				Graph.AddRasterPass(std::format("Draw{}", Index), P, [](FRHICommandListImmediate&) {});
			}
			Graph.Execute(Executor.GetImmediateCommandList());
			const auto Passes = Graph.GetPasses();
			ASSERT_EQ(Passes.size(), 3u);
			ASSERT_EQ(Graph.GetExecutionPlan().Batches.front().NumPasses, 3u);
			for (uint32 Index = 0; Index < 3; ++Index)
			{
				EXPECT_EQ(Passes[Index].bRasterBegin, bWrite || Index == 0);
				EXPECT_EQ(Passes[Index].bRasterEnd, bWrite || Index == 2);
			}
			ExpectCapturedBarriersMatchPlan(Graph);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Context.Begins, bWrite ? 3u : 1u);
			EXPECT_EQ(Context.Ends, Context.Begins);
		}
	}

	TEST_F(FRDGTests, RasterBufferReadReplaysWholeBufferBarrierAfterDisjointOrOverlappingWrite)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			std::vector<std::string> Events;
			auto RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) -> void override { Events.emplace_back("begin"); }
			auto RHIEndRenderPass() -> void override { Events.emplace_back("end"); }
			auto RHITransition(std::span<const FRHITransitionInfo> Transitions) -> void override
			{
				for (const auto& T : Transitions)
					if (T.Buffer && T.RequiredAfter == ERHIAccess::GraphicsShaderRead)
						Events.push_back(std::format("read {}+{}", T.Offset, T.Size));
			}
		};
		for (bool bOverlap : {false, true})
		{
			SCOPED_TRACE(bOverlap);
			FContext Context;
			FRHICommandListExecutor Executor(Context);
			FRDGBuilder Graph;
			Graph.BeginCapture();
			const auto Target = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Color", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable));
			const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Words", 1280, 4, EBufferUsageFlags::DestinationCopy |
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource));
			const auto Color = Graph.RegisterExternalTexture(Target, "Color", ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite);
			const auto Words = Graph.RegisterExternalBuffer(Buffer, "Words", ERHIAccess::TransferWrite, ERHIAccess::TransferWrite);
			for (bool bStore : {true, false})
			{
				auto P = Graph.AllocParameters<FRasterBufferDrawParameters>();
				P->RenderTargets[0] = {Color, WholeColor(), bStore ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
				P->Input = {Words, bStore ? 256u : (bOverlap ? 512u : 768u), 512, bStore ? ERDGUse::ReadWrite : ERDGUse::Read,
					bStore ? ERHIAccess::GraphicsShaderReadWrite : ERHIAccess::GraphicsShaderRead};
				Graph.AddRasterPass(bStore ? "Store" : "Read", P, [](FRHICommandListImmediate&) {});
			}
			Graph.Execute(Executor.GetImmediateCommandList());
			ExpectCapturedBarriersMatchPlan(Graph);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			const std::vector<std::string> Expected{"begin", "end", "read 0+1280", "begin", "end"};
			EXPECT_EQ(Context.Events, Expected);
		}
	}

	TEST_F(FRDGTests, MergedRasterUsesOnePrologueAndReleasesMiddlePassInputAtGroupEnd)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Input = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource)}, "Input");
		const auto Color = CreateTestTexture(Builder, "Color", MakeGraphTexture("Color"));
		RDGTest::AddPass(Builder, "Produce", ERDGPassType::Compute,
			RDGTest::FBuffer{{Input, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			auto Parameters = Builder.AllocParameters<FRasterBufferDrawParameters>();
			Parameters->RenderTargets[0] = {Color, WholeColor(), Index == 0
				? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
			if (Index == 1) Parameters->Input = {Input, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
			Builder.AddRasterPass("Raster", Parameters,
				[](FRHICommandListImmediate&, const FRasterBufferDrawParameters&) {});
		}
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
		ExpectCapturedBarriersMatchPlan(Builder);
		const auto Barriers = Builder.GetPasses()[1].Barriers.GetBufferTransitions();
		ASSERT_EQ(Barriers.size(), 1u);
		EXPECT_EQ(Barriers.front().RequiredAfter, ERHIAccess::GraphicsShaderRead);
		EXPECT_TRUE(Builder.GetPasses()[2].Barriers.GetBufferTransitions().empty());
		EXPECT_TRUE(Builder.GetPasses()[3].Barriers.GetBufferTransitions().empty());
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
			const auto Write = RDGTest::AddPass(Builder, "WriteA", ERDGPassType::Compute,
				RDGTest::FBuffer{{A, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			Builder.SetPassAsyncComputeEligible(Write);
			RDGTest::AddPass(Builder, "GraphicsReadA", ERDGPassType::Graphics,
				RDGTest::FBuffer{{A, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
			const auto AsyncRead = RDGTest::AddPass(Builder, "AsyncReadA", ERDGPassType::Compute,
				RDGTest::FBuffer{{A, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
			Builder.SetPassAsyncComputeEligible(AsyncRead);
			if (Scenario >= 2)
			{
				RDGTest::AddPass(Builder, "GraphicsJoinA", ERDGPassType::Graphics,
					RDGTest::FBuffer{{A, 0, 64, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
			}
			const auto WriteB = RDGTest::AddPass(Builder, "WriteB", ERDGPassType::Compute,
				RDGTest::FBuffer{{B, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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

	TEST_F(FRDGTests, PooledDiscardDoesNotPublishRetiredLifetimes)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) override
			{
				BarrierOperations.emplace_back("Publish");
			}
		} Backend;
		FRHICommandListExecutor Executor(Backend);
		FTestRDGAllocator Allocator;
		const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc{64, 4, EBufferUsageFlags::UnorderedAccess}};
		Allocator.BufferOverride = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Pool", Desc.Buffer));
		FRDGBuilder Graph;
		for (const char* Name : {"First", "Second"})
		{
			const auto Buffer = Graph.CreateBuffer(Desc, Name);
			RDGTest::AddPass(Graph, Name, ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		}
		Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Backend.BarrierOperations, (std::vector<std::string>{"FullBuffer", "FullBuffer"}));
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
				RDGTest::AddPass(Builder, std::format("Write{}", Index), ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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
		Builder.BeginCapture();
		auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Attachment")
			.SetExtent(64, 64).SetArraySize(2).SetNumMips(2).SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
		const auto Handle = Builder.RegisterExternalTexture(Texture, "Attachment",
			ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
		Parameters->Output[0] = FRDGColorAttachmentBinding{Handle, {ERHITextureAspect::Color, 1, 1, 1, 1},
			ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
		uint32 Calls = 0;
		Builder.AddPass("Attachment", ERDGPassType::Graphics, Parameters,
			[&](FRHICommandListImmediate&, const FRenderTargetBindingSlots& Values) {
				const auto Attachment = Values.Output[0].GetAttachmentView();
				EXPECT_EQ(Attachment.LoadAction, ERHIRenderTargetLoadAction::Clear);
				EXPECT_EQ(Attachment.Range.FirstMip, 1u);
				EXPECT_EQ(Attachment.Range.FirstArrayLayer, 1u);
				EXPECT_FALSE(Values.DepthStencil.GetAttachmentView());
				const auto Native = MakeRDGNativeAttachmentBinding(Attachment);
				EXPECT_EQ(Native.View->GetDesc().Range.FirstMip, 1u);
				EXPECT_EQ(Native.View->GetDesc().Range.FirstArrayLayer, 1u);
				FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget = Native.Layout;
				Native.BindColor(Pass, 0);
				EXPECT_EQ(Pass.ColorRenderTargetViews[0], Native.View.GetReference());
				EXPECT_EQ(Native.Access, ERHIAccess::ColorAttachmentReadWrite);
				EXPECT_DEATH({ Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.LoadAction = ERHIRenderTargetLoadAction::Load;
					Native.BindColor(Pass, 0); }, "does not match");
				++Calls;
			});
		Builder.Execute(GetCommandList());

		EXPECT_EQ(Calls, 1u);
		const auto& Capture = Builder.Capture();
		ASSERT_EQ(Capture.Parameters.size(), MaxSimultaneousRenderTargets + 1u);
		EXPECT_EQ(Capture.Parameters[0].LoadAction, ERHIRenderTargetLoadAction::Clear);
		EXPECT_EQ(Capture.Parameters[0].StoreAction, ERHIRenderTargetStoreAction::Store);
		EXPECT_EQ(Capture.Parameters[0].Use, ERDGUse::Write);
		EXPECT_TRUE(Capture.Parameters[0].bDiscard);
		EXPECT_FALSE(Capture.Parameters[0].bPassManagedTransition);
		const auto Final = Builder.GetFinalBarriers().GetTextureTransitions();
		ASSERT_EQ(Final.size(), 3u);
		EXPECT_EQ(Final[0].ExpectedBefore, ERHIAccess::Discard);
		EXPECT_EQ(Final[1].ExpectedBefore, ERHIAccess::Discard);
		EXPECT_EQ(Final[2].ExpectedBefore, ERHIAccess::ColorAttachmentReadWrite);
		EXPECT_EQ(Final[2].Range, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 1, 1, 1, 1}));
		for (const auto& Entry : Final) EXPECT_EQ(Entry.RequiredAfter, ERHIAccess::GraphicsShaderRead);
	}

	TEST_F(FRDGTests, VisualizePassOutputsTracksStoredVersionsWithinViewAndSkipsCapturePasses)
	{
		FRDGBuilder Graph;
		const auto Write = [&](FRDGTextureRef Texture, ERHIRenderTargetStoreAction Store) {
			auto Targets = Graph.AllocParameters<FRenderTargetBindingSlots>();
			Targets->Output[0] = {Texture, {ERHITextureAspect::Color, 1, 1, 0, 1},
				ERHIRenderTargetLoadAction::Clear, Store};
			Graph.AddPass("Write", ERDGPassType::Graphics, Targets, RDGTest::Noop);
		};
		Graph.SetNameScope("View[0]");
		std::vector<uint32> Versions;
		FRDGTextureRef Selected = nullptr;
		Graph.RequestTextureCapture({"AO", {}, true, [&](FRDGBuilder& Builder, const FRDGTextureParameter& Source, uint32 Id) {
			Versions.push_back(Id);
			EXPECT_EQ(Source.Range.FirstMip, 1u);
			Write(CreateTestTexture(Builder, "AO", MakeGraphTexture("Auxiliary", 2)), ERHIRenderTargetStoreAction::Store);
		}});
		Graph.RequestTextureCapture({"AO", 1, false, [&](FRDGBuilder&, const FRDGTextureParameter& Source, uint32 Id) {
			EXPECT_EQ(Id, 1u);
			Selected = Source.Texture;
		}});
		const auto AO = CreateTestTexture(Graph, "AO", MakeGraphTexture("AO", 2));
		EXPECT_TRUE(EnumHasAllFlags(AO->Desc.Flags, ETextureCreateFlags::CPUReadback));
		Write(AO, ERHIRenderTargetStoreAction::DontCare);
		Write(AO, ERHIRenderTargetStoreAction::Store);
		EXPECT_EQ(Selected, nullptr);
		Graph.SetNameScope("View[1]");
		const auto Other = CreateTestTexture(Graph, "AO", MakeGraphTexture("AO", 2));
		EXPECT_FALSE(EnumHasAnyFlags(Other->Desc.Flags, ETextureCreateFlags::CPUReadback));
		Write(Other, ERHIRenderTargetStoreAction::Store);
		Graph.SetNameScope("View[0]");
		Write(AO, ERHIRenderTargetStoreAction::Store);
		EXPECT_EQ(Selected, AO);
		EXPECT_EQ(Versions, (std::vector<uint32>{0, 1}));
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
				auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
				Parameters->Output[0] = FRDGColorAttachmentBinding{Handle, WholeColor(),
					Index == 0 ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load,
					Index == 0 ? Store : ERHIRenderTargetStoreAction::Store};
				const auto Pass = Builder.AddPass(Index == 0 ? "Clear" : "Load", ERDGPassType::Graphics, Parameters, RDGTest::Noop);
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
			auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
			Parameters->Output[0] = FRDGColorAttachmentBinding{Handle, WholeColor(), ERHIRenderTargetLoadAction::Clear};
			if (Case == 0) Parameters->Output[0].Range.NumMips = 2;
			if (Case == 1) Parameters->Output[0].LoadAction = static_cast<ERHIRenderTargetLoadAction>(255);
			if (Case == 2) Parameters->DepthStencil = {Handle, WholeColor(), ERHIRenderTargetLoadAction::Clear,
				ERHIRenderTargetStoreAction::Store, ERHIAccess::ColorAttachmentReadWrite};
			if (Case == 3) Parameters->Output[0].StoreAction = static_cast<ERHIRenderTargetStoreAction>(255);
			EXPECT_DEATH(Builder.AddPass("Dead", ERDGPassType::Graphics, Parameters, RDGTest::Noop), Case == 0 ? "texture range invalid" : "required access invalid");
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
			auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
			Parameters->DepthStencil = FRDGDepthStencilAttachmentBinding{Handle, {Aspect, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Load};
			auto Add = [&] {
				Builder.AddPass("Depth", ERDGPassType::Graphics, Parameters,
					[](FRHICommandListImmediate&, const FRenderTargetBindingSlots& Values) {
						const auto Attachment = Values.DepthStencil.GetAttachmentView();
						EXPECT_EQ(Attachment.Access, ERHIAccess::DepthStencilReadWrite);
						EXPECT_EQ(Attachment.LoadAction, ERHIRenderTargetLoadAction::Load);
						const auto Native = MakeRDGNativeAttachmentBinding(Attachment);
						FRHIRenderPassInfo Pass;
						Pass.RenderTargetLayout.bHasDepthStencil = true;
						Pass.RenderTargetLayout.DepthStencilAttachment = Native.Layout;
						Native.BindDepthStencil(Pass);
						EXPECT_EQ(Pass.DepthStencilRenderTargetView->GetDesc().Range.Aspects, ERHITextureAspect::Depth);
						auto Copy = Values.DepthStencil;
						EXPECT_EQ(Copy.GetAttachmentView().Texture, Attachment.Texture);
						Copy.LoadAction = ERHIRenderTargetLoadAction::Clear;
						EXPECT_DEATH(Copy.GetAttachmentView(), "undeclared attachment");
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
			Graph.BeginCapture();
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
					[](FRHICommandListImmediate&, const FParameters&) {});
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
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 256u);
			EXPECT_EQ(Fields.back().BufferOffset, 1020u);
			EXPECT_EQ(Fields.back().BufferSize, 2048u);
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
		const auto CopiedJoin = Copy.GetRDGLayoutBindings(*Layout);
		ASSERT_TRUE(CopiedJoin);
		EXPECT_EQ(**CopiedJoin, **StableJoin);
		ASSERT_TRUE(Copy.Bind(nullptr, FShaderParameterMap{}));
		const auto Empty = Copy.GetRDGLayoutBindings(*Layout);
		ASSERT_TRUE(Empty); EXPECT_TRUE((*Empty)->empty());
		const auto Original = Bindings.GetRDGLayoutBindings(*Layout);
		ASSERT_TRUE(Original);
		EXPECT_EQ(**Original, **StableJoin);
		EXPECT_EQ(Bindings.GetResources().size(), 1u);
	}

	TEST_F(FRDGTests, ComposedLayoutJoinIsProductLocalAndInvalidatedOnRebind)
	{
		const std::array Resources{FShaderParameterBinding{.Name = "Textures", .Type = ERHIBindingType::Texture, .ArraySize = 2, .bGraphResource = true}};
		auto Bindings = MakeTestShaderBindings(Resources);
		const auto* Layout = GetRDGParameterLayout<FComposedTextureArrayParameters>();
		const auto First = Bindings.GetRDGLayoutBindings(*Layout);
		ASSERT_TRUE(First) << First.error();
		ASSERT_EQ(Layout->ShaderBindings.size(), 1u);
		ASSERT_EQ((*First)->size(), 1u);
		EXPECT_EQ((*First)->front(), Layout->ShaderBindings.front().LeafIndex);
		const auto OtherLayout = BuildRDGParameterLayout(Layout->Metadata, Layout->Metadata->StructSize, Layout->Metadata->StructAlignment);
		ASSERT_TRUE(OtherLayout);
		const auto Other = Bindings.GetRDGLayoutBindings(*OtherLayout);
		ASSERT_TRUE(Other);
		EXPECT_EQ(**First, **Other);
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
			Graph.BeginCapture();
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
					[](FRHICommandListImmediate&, const FNestedInstanceAccessParameters&) {});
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
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 2u);
			EXPECT_EQ(Fields[1].BufferOffset, Offset);
			EXPECT_EQ(Fields[1].BufferSize, Size);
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
			auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Buffer", 256, 4,
				EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy));
			FRDGBuilder Builder;
			Builder.BeginCapture();
			const auto Handle = Builder.RegisterExternalTexture(Texture, "Instance", Access, Access);
			const auto BufferHandle = Builder.RegisterExternalBuffer(Buffer, "Buffer", Access, Access);
			auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
			Parameters->Textures[1] = FRDGTextureAccess{Handle, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, Access};
			Parameters->Buffer = FRDGBufferAccess{BufferHandle, 32, 128, ERDGUse::Read, Access};
			uint32 Calls = 0;
			Builder.AddPass("Instance", Domain, Parameters,
				[&](FRHICommandListImmediate&, const FInstanceAccessParameters& Values) {
					EXPECT_EQ(Values.Textures[0].Texture, nullptr);
					EXPECT_EQ(Values.Textures[1].Texture->GetRHI(), Texture.GetReference());
					EXPECT_EQ(Values.Buffer.Buffer->GetRHI(), Buffer.GetReference());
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

	TEST_F(FRDGTests, SubmittedNestedParametersRejectMutableHandleAccess)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Handle = Builder.RegisterExternalTexture(MakeGraphTexture("Frozen", 2), "Frozen",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		auto Parameters = Builder.AllocParameters<FNestedInstanceAccessParameters>();
		Parameters->Inputs[1].Textures[1] = FRDGTextureAccess{Handle,
			{ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead};
		Builder.AddPass("Frozen", ERDGPassType::Compute, Parameters, RDGTest::Noop);
		EXPECT_DEATH((void)Parameters.Get(), "read-only");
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
			auto Declare = [&] { Builder.AddPass("Dead", ERDGPassType::Graphics, Parameters, RDGTest::Noop); };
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
		EXPECT_RDG_CHECK(Builder.AddPass("Dead", ERDGPassType::Copy, Parameters, RDGTest::Noop), "use access mismatch");
	}

	TEST_F(FRDGTests, InstanceAccessRetainsPriorWriterAcrossDiscard)
	{
		for (const bool bDiscard : {false, true})
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			Builder.Configure({.bEnablePassCulling = true});
			const auto Handle = CreateTestTexture(Builder, "Versioned", MakeGraphTexture("Versioned"));
			for (const auto* Name : {"First", "Second"})
			{
				auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
				const bool bFirst = std::string_view(Name) == "First";
				Parameters->Textures[0] = FRDGTextureAccess{Handle, WholeColor(), ERDGUse::ReadWrite,
					ERHIAccess::ComputeShaderReadWrite, bFirst || bDiscard};
				const auto Pass = Builder.AddPass(Name, ERDGPassType::Compute, Parameters, RDGTest::Noop);
				if (!bFirst) Builder.MarkPassRoot(Pass, "result");
			}
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			ASSERT_EQ(Builder.GetPasses().size(), 2u);
			EXPECT_EQ(Builder.GetPasses().back().Name, "Second");
			EXPECT_EQ(Builder.GetPasses().front().Name, "First");
			const auto Snapshot = Builder.Capture();
			EXPECT_FALSE(Snapshot.CullingDecisions.front().bCulled);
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
			EXPECT_DEATH(Builder.AddPass("Dead", ERDGPassType::Compute, Parameters, RDGTest::Noop), Case == 0 ? "texture range invalid" : Case == 1 ? "resource handle invalid" : "buffer range invalid");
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
			[&](FRHICommandListImmediate& Commands, const FInstanceShaderAccessParameters& Values) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
				const std::array Bindings{FShaderParameterBinding{
					.Name = "Texture", .Type = ERHIBindingType::Texture, .bGraphResource = true},
					FShaderParameterBinding{.Name = "Buffer", .BindingIndex = 1,
						.Type = ERHIBindingType::StorageBuffer, .bGraphResource = true}};
				SetRDGShaderParametersImpl(Commands, Shader.GetReference(), "FInstanceFixture",
					EShaderFrequency::Fragment, MakeTestShaderBindings(Bindings), Values.GetRDGParametersMetadata(), nullptr, &Values);
				EXPECT_GT(Commands.WaitAndGetNumRecordedCommands(), 0u);
				++Calls;
			});
		Builder.Execute(GetCommandList());

		EXPECT_EQ(Calls, 1u);
	}

	TEST_F(FRDGTests, InstanceAccessMatchesStaticDeclarationAndAllowsCopiedResourceReference)
	{
		auto Capture = [](bool bDynamic) {
			FRDGBuilder Builder;
			Builder.BeginCapture();
			const auto Handle = Builder.RegisterExternalTexture(MakeGraphTexture("Input"), "Input",
				ERHIAccess::TransferRead, ERHIAccess::TransferRead);
			if (bDynamic)
			{
				auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
				Parameters->Textures[0] = FRDGTextureAccess{Handle, WholeColor(), ERDGUse::Read, ERHIAccess::TransferRead};
				Builder.AddPass("Read", ERDGPassType::Copy, Parameters, RDGTest::Noop);
			}
			else
			{
				auto Parameters = Builder.AllocParameters<FCopyResolutionParameters>();
				Parameters->Texture = {Handle, WholeColor()};
				Builder.AddPass("Read", ERDGPassType::Copy, Parameters, RDGTest::Noop);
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
			[](FRHICommandListImmediate&, const FInstanceAccessParameters& Values) {
				const auto Copy = Values.Textures[0];
				EXPECT_NE(Copy.Texture->GetRHI(), nullptr);
			});
		Builder.Execute(GetCommandList());
	}

	TEST_F(FRDGTests, PassNamesSurviveTemporaryInputsAndScopeChanges)
	{
		FRDGBuilder Graph;
		auto Inputs = Graph.AllocParameters<RDGTest::FEmpty>();
		auto Record = [](FRHICommandListImmediate&) {};
		Graph.AddPass(RDG_EVENT_NAME("Static"), ERDGPassType::Copy, Inputs, Record);
		std::string Dynamic = "BorrowedName";
		Graph.AddPass(Dynamic, ERDGPassType::Copy, Inputs, Record);
		Dynamic.assign(128, 'x');
		Graph.SetNameScope("View[0]");
		Graph.AddPass(RDG_EVENT_NAME("Static"), ERDGPassType::Copy, Inputs, Record);
		Graph.AddPass(std::format("Dynamic{}", 7), ERDGPassType::Copy, Inputs, Record);
		Graph.SetNameScope({});
		Graph.Execute(GetCommandList());
		const auto Passes = Graph.GetPasses();
		ASSERT_EQ(Passes.size(), 4u);
		EXPECT_EQ(Passes[0].Name, "Static");
		EXPECT_EQ(Passes[1].Name, "BorrowedName");
		EXPECT_EQ(Passes[2].Name, "View[0]/Static");
		EXPECT_EQ(Passes[3].Name, "View[0]/Dynamic7");
	}

	TEST_F(FRDGTests, UnexecutedPassRetainsItsCaptureUntilGraphDestruction)
	{
		std::weak_ptr<int> Token;
		{
			FRDGBuilder Graph;
			auto Inputs = Graph.AllocParameters<RDGTest::FEmpty>();
			auto Owner = std::make_shared<int>();
			Token = Owner;
			Graph.AddPass("Unexecuted", ERDGPassType::Copy, Inputs,
				[KeepAlive = std::move(Owner)](FRHICommandListImmediate&) { ADD_FAILURE(); });
			EXPECT_FALSE(Token.expired());
		}
		EXPECT_TRUE(Token.expired());
	}

	TEST_F(FRDGTests, PassStorageAlignsCapturedValuesWithDynamicNamesAndMixedFields)
	{
		struct alignas(128) FAligned { uint32 Value; };
		FRDGBuilder Graph;
		Graph.BeginCapture();
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::UnorderedAccess)}, "Buffer");
		const auto Texture = CreateTestTexture(Graph, "Texture", MakeGraphTexture("Texture", 2));
		const auto Ready = CreateTestWordBuffer(Graph, "Ready");
		auto Outputs = Graph.AllocParameters<RDGTest::FTypedStateWrites>();
		Outputs->Writes.Buffer1 = {Buffer, 0, 32, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Writes.Buffer2 = {Buffer, 32, 32, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Writes.Texture1 = {Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Writes.Texture2 = {Texture, {ERHITextureAspect::Color, 1, 1, 0, 1},
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Ready = {Ready, 0, 4};
		uint32 Observed = 0;
		Graph.AddPass(std::string("AlignedMixed"), ERDGPassType::Compute, Outputs,
			[Value = FAligned{42}, &Observed](FRHICommandListImmediate&) {
				EXPECT_EQ(reinterpret_cast<uintptr_t>(&Value) % alignof(FAligned), 0u);
				Observed = Value.Value;
			});
		FTestRDGAllocator Allocator;
		Graph.Execute(GetCommandList(), &Allocator);
		EXPECT_EQ(Observed, 42u);
		const auto Capture = Graph.Capture();
		ASSERT_EQ(Capture.Passes.size(), 1u);
		EXPECT_EQ(Capture.Passes[0].Name, "AlignedMixed");
		EXPECT_EQ(Capture.Parameters.size(), 5u);
	}

	TEST_F(FRDGTests, MoveOnlyRecordersKeepTheirSubmittedParametersAcrossPassGrowth)
	{
		FRDGBuilder Graph;
		uint32 ImmediateCalls = 0, OwnedCalls = 0;
		auto Inputs = Graph.AllocParameters<RDGTest::FEmpty>();
		const auto* Submitted = &Inputs.Get();
		Graph.AddPass("Immediate", ERDGPassType::Copy, Inputs,
			[State = std::make_unique<uint32>(1), Submitted, &ImmediateCalls](
				FRHICommandListImmediate&, const RDGTest::FEmpty& Values) mutable {
				EXPECT_EQ(&Values, Submitted);
				ImmediateCalls += *State;
				State.reset();
			});
		Graph.AddPass("Owned", ERDGPassType::Copy, Inputs,
			[State = std::make_unique<uint32>(2), Submitted, &OwnedCalls](
				FRHICommandList&, const RDGTest::FEmpty& Values) {
				EXPECT_EQ(&Values, Submitted);
				OwnedCalls += *State;
			});
		for (uint32 Index = 0; Index < 32; ++Index)
			RDGTest::AddPass(Graph, "Grow", ERDGPassType::Copy, RDGTest::FEmpty{});
		Graph.Execute(GetCommandList());
		EXPECT_EQ(ImmediateCalls, 1u);
		EXPECT_EQ(OwnedCalls, 2u);
	}

	TEST_F(FRDGTests, ExecuteConsumesEmptyAndParameterizedGraphs)
	{
		for (int Shape = 0; Shape < 3; ++Shape)
		{
			int Calls = 0;
			FRDGBuilder Builder;
			Builder.BeginCapture();
			EXPECT_EQ(Builder.GetState(), ERDGBuilderState::Building);
			EXPECT_FALSE(Builder.Capture().bCompiled);
			EXPECT_TRUE(Builder.GetPasses().empty());
			if (Shape == 1)
				RDGTest::AddPass(Builder, "EmptyParameters", ERDGPassType::Copy, RDGTest::FEmpty{},
					[&](FRHICommandListImmediate&) { ++Calls; });
			if (Shape == 2)
			{
				auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();

				const auto* Submitted = &Parameters.Get();
				Builder.AddPass("Parameterized", ERDGPassType::Copy, Parameters,
					[&, Submitted](FRHICommandListImmediate&, const FNestedGraphParameters& Values) { EXPECT_EQ(&Values, Submitted); ++Calls; });
			}
			Builder.Execute(GetCommandList());
			EXPECT_EQ(Builder.GetState(), ERDGBuilderState::Recorded);
			const auto Capture = Builder.Capture();
			EXPECT_DEATH(Builder.Execute(GetCommandList()), "Building state");
			EXPECT_EQ(Calls, Shape == 0 ? 0 : 1);
			EXPECT_EQ(Builder.GetStatistics().ExecuteMicroseconds, Capture.Statistics.ExecuteMicroseconds);
		}
	}


	TEST_F(FRDGTests, ExecutionTimingIsOptInAndIndependentOfCapture)
	{
		for (const bool bMeasure : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.bMeasureTime = bMeasure});
			RDGTest::AddPass(Builder, "TimedPass", ERDGPassType::Compute, RDGTest::FEmpty{},
				[](FRHICommandListImmediate&) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); });
			Builder.Execute(GetCommandList());
			const auto Stats = Builder.GetStatistics();
			EXPECT_FALSE(Builder.IsCaptureEnabled());
			if (bMeasure)
				EXPECT_GE(Stats.ExecuteMicroseconds, 1000u);
			else
			{
				EXPECT_EQ(Stats.CompileMicroseconds, 0u);
				EXPECT_EQ(Stats.ExecuteMicroseconds, 0u);
			}
		}
	}

	TEST_F(FRDGTests, CompileOnlyEvidenceSealsWithoutExecutableOwnership)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		RDGTest::AddPass(Builder, "Diagnostic", ERDGPassType::Copy, RDGTest::FEmpty{});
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
			Builder.BeginCapture();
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
				[](FRHICommandList&, const FInstanceAccessParameters&) {});
			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

			EXPECT_EQ(GetBufferUploadStats().LiveBytes, BeforeBytes + 4);
			const auto Capture = Builder.Capture();
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 2u);
			EXPECT_EQ(Fields[0].TextureRange, Range);
			EXPECT_TRUE(Fields[0].bDiscard);
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, BeforeBytes + 4);
		Executor.Submit(ERHISubmitFlags::None);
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
		Builder.BeginCapture();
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

		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 2u);
		EXPECT_EQ(Context.Uploads[0].Data, FByteBuffer(8, std::byte{7}));
		EXPECT_EQ(Context.Uploads[1].Data, FByteBuffer{std::byte{9}});
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 2u);
		EXPECT_EQ(Fields[1].Use, ERDGUse::ReadWrite);
		EXPECT_FALSE(Fields[1].bDiscard);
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

		Executor.Submit(ERHISubmitFlags::None);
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
		Builder.BeginCapture();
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

		Executor.Submit(ERHISubmitFlags::None);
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
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 2u);
		EXPECT_EQ(Fields[0].BufferOffset, 0u);
		EXPECT_EQ(Fields[0].BufferSize, 4u);
		EXPECT_EQ(Fields[1].BufferOffset, 8u);
		EXPECT_EQ(Fields[1].BufferSize, 2u);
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
		Executor.Submit(ERHISubmitFlags::None);
		Executor.CreateFence().Wait();
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, 0u);
		std::vector<FRHIResource*> Pending;
		FRHIResource::GatherResourcesToDelete(Pending);
		FRHIResource::DeleteResources(Pending);
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, 0u);
	}

	TEST_F(FRDGTests, QueuedUploadsBatchWithinBoundsAndOwnReplayData)
	{
		Testing::FScopedTestTaskScheduler Scheduler;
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

				EXPECT_EQ(Builder.GetStatistics().ScheduledPasses, Cases[Case].size());
				size_t Next = 0;
				for (const auto& Batch : Builder.GetExecutionPlan().Batches)
				{
					if (Batch.Type == ERDGSubmissionBatchType::Epilogue) continue;
					EXPECT_EQ(Batch.Type, ERDGSubmissionBatchType::Upload);
					EXPECT_EQ(Batch.FirstPass, Next);
					ASSERT_GT(Batch.NumPasses, 0u);
					EXPECT_LE(Batch.NumPasses, 64u);
					ASSERT_LE(Next + Batch.NumPasses, Cases[Case].size());
					uint64 Bytes = 0;
					for (uint32 Index = 0; Index < Batch.NumPasses; ++Index)
						Bytes += Cases[Case][Next++];
					if (Batch.NumPasses > 1) EXPECT_LE(Bytes, 16u * 1024 * 1024);
				}
				EXPECT_EQ(Next, Cases[Case].size());
				EXPECT_TRUE(Context.Uploads.empty());
			}
			// Graph source owners are gone before replay, including overlapping updates.
			Executor->Submit(ERHISubmitFlags::None);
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
		const auto Observe = RDGTest::AddPass(Builder, "Observe", ERDGPassType::Copy, RDGTest::FEmpty{},
			[&](FRHICommandListImmediate& Commands) {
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

		EXPECT_EQ(Builder.GetStatistics().CulledPasses, 1u);
		Executor.Submit(ERHISubmitFlags::None);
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
				[&](FRHICommandList& Commands, const FFirstLifetimeGraphParameters&) {
					Commands.EnqueueLambda([&] { Replay.push_back(Context.Uploads.size()); });
				});
		};
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(16, 4, EBufferUsageFlags::DestinationCopy)}, "Upload");
		AddObserver();
		Builder.QueueBufferUploadOwned(Buffer, 0, FByteBuffer(16));
		AddObserver();
		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Replay, (std::vector<size_t>{0, 1}));
		ASSERT_EQ(Context.Uploads.size(), 1u);
	}

	TEST_F(FRDGTests, DispatchHintClosesBatchWithoutRetainingDeadPasses)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Dead = RDGTest::AddPass(Builder, "Dead", ERDGPassType::Copy, RDGTest::FEmpty{});
		const auto First = RDGTest::AddPass(Builder, "First", ERDGPassType::Copy, RDGTest::FEmpty{});
		const auto Feedback = RDGTest::AddPass(Builder, "Feedback", ERDGPassType::Copy, RDGTest::FEmpty{});
		const auto Tail = RDGTest::AddPass(Builder, "Tail", ERDGPassType::Copy, RDGTest::FEmpty{});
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
		Builder.BeginCapture();
		Builder.Configure({.bEnableAsyncCompute = true});
		const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc(16, 4,
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DestinationCopy)};
		const auto A = Builder.CreateBuffer(Desc, "A");
		const auto B = Builder.CreateBuffer(Desc, "B");
		const auto Producer = RDGTest::AddPass(Builder, "ComputeProducer", ERDGPassType::Compute,
			RDGTest::FBufferPair{
				{A, 0, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite},
				{B, 0, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite}});
		Builder.SetPassAsyncComputeEligible(Producer);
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
		Builder.BeginCapture();
		std::array<std::byte, 8> Source{
			std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4},
			std::byte{5}, std::byte{6}, std::byte{7}, std::byte{8}};
		Builder.CreateStructuredBuffer("Elements", 4, Source);
		std::fill(Source.begin(), Source.end(), std::byte{0});
		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

		Executor.Submit(ERHISubmitFlags::None);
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
		auto Parameters = Builder.AllocParameters<RDGTest::FEmpty>();
		const auto Pass = Builder.AddPass("Write", ERDGPassType::Copy, Parameters, RDGTest::Noop);
		Builder.Execute(GetCommandList());
		EXPECT_DEATH(Builder.AddPass("Late", ERDGPassType::Copy, Parameters, RDGTest::Noop), "require Building state");
		EXPECT_DEATH(Builder.AllocParameters<FNestedGraphParameters>(), "require Building state");
		EXPECT_DEATH(Builder.Configure({}), "require Building state");
		EXPECT_DEATH(Builder.AddPassDependency(Pass, Pass), "require Building state");
		EXPECT_DEATH(Builder.MarkPassRoot(Pass), "require Building state");
		EXPECT_DEATH(Builder.QueueBufferExtraction({}, nullptr, ERHIAccess::None), "require Building state");
	}

	TEST_F(FRDGTests, AllocatorAndCallbackReentryCannotExecuteOrAlterEvidence)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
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
			const auto CommandCount = GetCommandList().WaitAndGetNumRecordedCommands();
			EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "Building state");
			EXPECT_EQ(GetCommandList().WaitAndGetNumRecordedCommands(), CommandCount);
			EXPECT_FALSE(Extraction);
			EXPECT_EQ(Calls, 0);
		};
		RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}},
			[&](FRHICommandListImmediate&) {
				++Calls;
				EXPECT_EQ(Builder.GetState(), ERDGBuilderState::Recording);
				EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "Building state");
				EXPECT_FALSE(Extraction);
			});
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
			RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}},
				[&](FRHICommandListImmediate&) { Builder.Configure({.bEnablePassCulling = true}); });
			if (InAllocator) Allocator.OnAllocate = [&] { CreateTestWordBuffer(Builder, "Late"); };
			EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList(), &Allocator)), "require Building state");
		}
	}

	TEST_F(FRDGTests, PreparationRejectsFailedMissingAndIncompatibleBackings)
	{
		for (int Failure = 0; Failure < 3; ++Failure)
		{
			{
				FRDGBuilder Builder;
				FTestRDGAllocator Allocator;
				Allocator.bFail = Failure == 0;
				Allocator.bOmitResources = Failure == 1;
				if (Failure == 2)
					Allocator.BufferOverride = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
						"Incompatible", 32, 4, EBufferUsageFlags::UnorderedAccess));

				FBufferRHIRef Destination = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
					"Original", 64, 4, EBufferUsageFlags::UnorderedAccess));
				const auto* Original = Destination.GetReference();
				const auto Buffer = Builder.CreateBuffer({.Buffer = Destination->GetDesc()}, "Output");
				Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderReadWrite);
				int Calls = 0;
				RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}},
					[&](FRHICommandListImmediate&) { ++Calls; });
				EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), Failure == 0 ? "allocation failed" : "backing");
			}
		}
	}

	TEST_F(FRDGTests, ExceptionsInAllocationAndPassCallbacksAreFatal)
	{
		for (bool InAllocator : {false, true})
		{
			{
				FRDGBuilder Builder;
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
				RDGTest::AddPass(Builder, "Throw", ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}},
					[](FRHICommandListImmediate&) { throw std::runtime_error("callback"); });
				FTestRDGAllocator Allocator;
				if (InAllocator) Allocator.OnAllocate = [] { throw std::runtime_error("allocator"); };

				EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), InAllocator ? "allocator" : "callback");
			}
		}
	}

	TEST_F(FRDGTests, FreshExternalGraphUsesExplicitPreviousFinalAccess)
	{
		auto Texture = MakeGraphTexture("ExternalHandoff");
		FRDGBuilder First;
		First.BeginCapture();
		const auto FirstTexture = First.RegisterExternalTexture(Texture, "External",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead);
		RDGTest::AddPass(First, "Write", ERDGPassType::Graphics,
			RDGTest::FClearColor{{FirstTexture, WholeColor()}});
		First.Execute(GetCommandList());
		ASSERT_EQ(First.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(First.GetPasses()[0].Barriers.GetTextureTransitions()[0].ExpectedBefore, ERHIAccess::GraphicsShaderRead);
		const auto Before = First.Capture();
		const auto CommandCount = GetCommandList().WaitAndGetNumRecordedCommands();
		EXPECT_DEATH(First.Execute(GetCommandList()), "Building state");
		EXPECT_EQ(GetCommandList().WaitAndGetNumRecordedCommands(), CommandCount);
		FRDGBuilder Second;
		const auto SecondTexture = Second.RegisterExternalTexture(Texture, "External",
			ERHIAccess::TransferRead, ERHIAccess::GraphicsShaderRead);
		const auto Read = RDGTest::AddPass(Second, "Read", ERDGPassType::Graphics,
			RDGTest::FTexture{{SecondTexture, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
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
		EXPECT_STREQ(Metadata->Members[3].Name, "RenderTargets");
		EXPECT_STREQ(Metadata->Members[4].Name, "Managed");
		EXPECT_STREQ(Metadata->Members[5].Name, "Nested");
		EXPECT_EQ(Metadata->Members[1].ArraySize, 2u);
		EXPECT_EQ(Metadata->Members[1].ElementSize,
			sizeof(FRDGBufferParameter));
		EXPECT_EQ(Metadata->Members[2].LoadAction,
			ERHIRenderTargetLoadAction::Clear);
		EXPECT_FALSE(Metadata->Members[2].bPassManagedTransition);
		EXPECT_EQ(Metadata->Members[2].ResultAccess, ERHIAccess::None);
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
		Builder.BeginCapture();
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
				const FComposedTextureArrayParameters& Values) {
				EXPECT_EQ(Values.Textures[0].Texture->GetRHI(), TextureA.GetReference());
				EXPECT_EQ(Values.Textures[1].Texture->GetRHI(), TextureB.GetReference());
				bExecuted = true;
			});

		Builder.Execute(GetCommandList());
		ASSERT_TRUE(Builder.HasCompiledPlan());
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 2u);
		EXPECT_EQ(Fields[0].FieldPath,
			"FComposedTextureArrayParameters.Textures[0]");
		EXPECT_EQ(Fields[1].FieldPath,
			"FComposedTextureArrayParameters.Textures[1]");
		for (const auto& Use : Fields)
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

	TEST_F(FRDGTests, ShaderBindingRequiresTheExecutingCommandListAndParameterObject)
	{
		const auto Record = [&](bool bUseOtherList) {
			FRDGBuilder Graph;
			auto Parameters = Graph.AllocParameters<FComposedTextureArrayParameters>();
			const auto* Declared = &Parameters.Get();
			Graph.AddPass("CheckShaderBinding", ERDGPassType::Graphics, Parameters,
				[bUseOtherList, Declared](FRHICommandListImmediate& Commands) {
					FRHICommandList Other;
					FRHIComputeCommandList& List = bUseOtherList ? Other : Commands;
					const auto Copy = *Declared;
					auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Fragment, FXxHash128{}));
					const std::array Bindings{FShaderParameterBinding{
						.Name = "Textures", .Type = ERHIBindingType::Texture, .ArraySize = 2, .bGraphResource = true}};
					SetRDGShaderParametersImpl(List, Shader.GetReference(), "Fixture", EShaderFrequency::Fragment,
						MakeTestShaderBindings(Bindings), Declared->GetRDGParametersMetadata(), nullptr, bUseOtherList ? Declared : &Copy);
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
				const FComposedTextureArrayParameters& Values) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(
					EShaderFrequency::Fragment, FXxHash128{}));
				const std::array Bindings{FShaderParameterBinding{
					.Name = "Textures", .Type = ERHIBindingType::Texture,
					.ArraySize = 1, .bGraphResource = true}};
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
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const auto Unused = CreateTestTexture(Builder, "Unused", MakeGraphTexture("Unused"));
		RDGTest::AddPass(Builder, "UnusedProducer", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Unused, WholeColor()}});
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
		const std::array FirstResources{
			FShaderParameterBinding{.Name = "FirstInput", .Type = ERHIBindingType::Texture, .bGraphResource = true},
			FShaderParameterBinding{.Name = "Textures", .BindingIndex = 1, .Type = ERHIBindingType::Texture, .ArraySize = 2}};
		const std::array SecondResources{FShaderParameterBinding{
			.Name = "SecondInput", .Type = ERHIBindingType::Texture, .ArraySize = 1, .bGraphResource = true}};
		const FPruningTestShader First(FirstResources), Second(SecondResources);

		ClearUnusedGraphResources(Parameters, {&First, nullptr});
		ASSERT_EQ(Parameters->Nested.Textures[0].Texture, Unused);
		ASSERT_EQ(Parameters->SecondInput.Texture, Input);

		bool bExecuted = false;
		ClearUnusedGraphResources(Parameters, {&First, &Second});
		const auto Consumer = Builder.AddPass("Consume", ERDGPassType::Graphics, Parameters,
			[&](FRHICommandListImmediate&, const FPrunedPassParameters& Frozen) {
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
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.CullingDecisions.size(), 2u);
		EXPECT_TRUE(Snapshot.CullingDecisions[0].bCulled);
		EXPECT_FALSE(Snapshot.CullingDecisions[1].bCulled);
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
			[&](FRHICommandListImmediate&, const FComposedComputeBufferParameters& Frozen) {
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
				const FComposedTextureArrayParameters& Values) {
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
					const FComposedTextureArrayParameters& Values) {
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
		Builder.BeginCapture();
		const auto Input = Builder.RegisterExternalBuffer(InputBuffer, "Input", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Output = Builder.RegisterExternalBuffer(OutputBuffer, "Output", ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderReadWrite);
		auto Parameters = Builder.AllocParameters<
			FComposedComputeBufferParameters>();
		Parameters->InputBuffer = {Input, 16, 32};
		Parameters->OutputBuffer = {Output, 32, 64};
		Builder.AddPass("ComposedBuffers", ERDGPassType::Compute,
			Parameters,
			[](FRHICommandListImmediate&,
				const FComposedComputeBufferParameters&) {});
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 2u);
		EXPECT_EQ(Fields[0].BufferOffset, 16u);
		EXPECT_EQ(Fields[0].BufferSize, 32u);
		EXPECT_EQ(Fields[1].BufferOffset, 32u);
		EXPECT_EQ(Fields[1].BufferSize, 64u);
	}

	TEST_F(FRDGTests, AllocatesAlignedParametersWithExactRuntimeValues)
	{
		FRDGBuilder Builder;
		auto Parameters = Builder.AllocParameters<FGraphParameterLayoutFixture>();
		ASSERT_TRUE(Parameters.IsValid());
		EXPECT_EQ(reinterpret_cast<uintptr_t>(&Parameters.Get()) % 64u, 0u);

		auto Texture = MakeGraphTexture("ParameterTexture", 2);
		const auto TextureHandle = CreateTestTexture(Builder, "ParameterTexture", Texture);
		const auto BufferHandle = CreateTestWordBuffer(Builder, "ParameterBuffer");
		Parameters->Input = {TextureHandle,
			{ERHITextureAspect::Color, 1, 1, 0, 1}};
		Parameters->Buffers[0] = {};
		Parameters->Color = FRDGColorAttachmentParameter{
			TextureHandle, WholeColor(2)};
		Parameters->Nested.Completion = {BufferHandle, 0, 4};

		EXPECT_EQ(Parameters->Input.Texture, TextureHandle);
		EXPECT_EQ(Parameters->Input.Range.FirstMip, 1u);
		EXPECT_FALSE(Parameters->Buffers[0].Buffer);
		ASSERT_TRUE(Parameters->Color.Texture);
		EXPECT_EQ(Parameters->Color.Range.NumMips, 2u);
		EXPECT_EQ(Parameters->Nested.Completion.Buffer, BufferHandle);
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
						const FFirstLifetimeGraphParameters& Values) {
						EXPECT_EQ(&Values, Address);
						++Calls;
					}).IsValid());
			}
			else
			{
				EXPECT_TRUE(Builder.AddPass("Untyped" + std::to_string(Index), ERDGPassType::Copy, Assigned, [&](FRHICommandListImmediate&) { ++Calls; }).IsValid());
			}
			EXPECT_TRUE(Assigned.IsValid());
		}
		Builder.Execute(GetCommandList());
		EXPECT_EQ(Calls, Parameters.size());
	}

	TEST_F(FRDGTests, ExplicitDependencyPreservesOwnedToImmediateReplayOrder)
	{
		std::vector<int> Replay;
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		{
			FRDGBuilder Builder;
			auto Write = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
			const auto Producer = Builder.AddPass("OwnedProducer", ERDGPassType::Copy, Write,
				[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
					EXPECT_NE(&Recorded, &Commands);
					EXPECT_FALSE(Recorded.IsFinished());
					Recorded.EnqueueLambda([&Replay] { Replay.push_back(1); });
				});
			auto Read = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
			const auto Consumer = Builder.AddPass("ImmediateConsumer", ERDGPassType::Copy, Read,
				[&](FRHICommandListImmediate& Immediate, const FFirstLifetimeGraphParameters&) {
					EXPECT_EQ(&Immediate, &Commands);
					Immediate.EnqueueLambda([&Replay] { Replay.push_back(2); });
				});
			Builder.AddPassDependency(Producer, Consumer);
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
				[&, Index](FRHICommandList&, const FFirstLifetimeGraphParameters&) {
					EXPECT_EQ(FPlatformLTS::GetCurrentThreadId(), CallerThread);
					Recorded.push_back(Index);
				});
		}
		Builder.Execute(GetCommandList());
		EXPECT_EQ(Recorded, (std::vector<uint32>{0, 1, 2}));
	}

	BEGIN_RDG_PARAMETERS(FCullingBufferParameters)
		RDG_PARAMETER_FIELD(Arguments, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Visibility, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();

	DEFINE_RDG_PARAMETERS(FCullingBufferParameters)

	TEST_F(FRDGTests, GPUHazardsDoNotSerializeCPURecording)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		class FRecordingOrderRHI final : public FSplitBarrierTestRHI
		{
		public:
			FThreadEvent BothRecordersStarted;
			bool bPreparedTransition = false;
			auto RHICreateTransition(FRHITransitionDesc Desc) -> std::shared_ptr<FRHITransition> override
			{
				// The render thread can prepare the first batch's split while both workers record.
				EXPECT_TRUE(BothRecordersStarted.WaitFor(5.0));
				bPreparedTransition = true;
				return FDynamicRHI::RHICreateTransition(std::move(Desc));
			}
		} RHI;
		struct FRestoreRHI
		{
			FDynamicRHI* Previous;
			~FRestoreRHI() { GDynamicRHI = Previous; }
		} Restore{std::exchange(GDynamicRHI, &RHI)};
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		FRDGBuilder Builder;
		Builder.BeginCapture();
		auto ArgumentsRHI = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Arguments",
			64, 4, EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::UnorderedAccess));
		auto VisibilityRHI = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Visibility",
			64, 4, EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess));
		const auto Arguments = Builder.RegisterExternalBuffer(ArgumentsRHI, "Arguments",
			ERHIAccess::ComputeShaderReadWrite, ERHIAccess::IndirectArgumentRead);
		const auto Visibility = Builder.RegisterExternalBuffer(VisibilityRHI, "Visibility",
			ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderRead);
		std::atomic<uint32> Entered = 0;
		std::vector<uint32> Replay;
		for (uint32 Index = 0; Index != 2; ++Index)
		{
			const bool bCull = Index == 0;
			auto Parameters = Builder.AllocParameters<FCullingBufferParameters>();
			Parameters->Arguments = {Arguments, 0, sizeof(FRHIDispatchIndirectArguments),
				bCull ? ERDGUse::Write : ERDGUse::Read,
				bCull ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::IndirectArgumentRead, bCull};
			Parameters->Visibility = {Visibility, 0, 64, bCull ? ERDGUse::Write : ERDGUse::Read,
				bCull ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::ComputeShaderRead, bCull};
			const auto* Declared = &Parameters.Get();
			Builder.AddPass(bCull ? "Cull" : "Consume", ERDGPassType::Compute, Parameters,
				[&, Index, Declared](FRHICommandList& Commands) {
					EXPECT_EQ(Declared->Arguments.Buffer->GetRHI(), ArgumentsRHI.GetReference());
					EXPECT_EQ(Declared->Visibility.Buffer->GetRHI(), VisibilityRHI.GetReference());
					if (Entered.fetch_add(1) == 1) RHI.BothRecordersStarted.Trigger();
					const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
					while (Entered.load() != 2 && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
					EXPECT_EQ(Entered.load(), 2u);
					Commands.EnqueueLambda([&, Index] { Replay.push_back(Index); });
				});
		}
		Builder.Execute(Executor.GetImmediateCommandList());
		EXPECT_TRUE(RHI.bPreparedTransition);
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.Dependencies.size(), 1u);
		EXPECT_TRUE(Snapshot.Dependencies[0].ResourceName.has_value());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Replay, (std::vector<uint32>{0, 1}));
	}

	TEST_F(FRDGTests, ExplicitGraphDependencyAllowsConcurrentRecordingAndOrderedReplay)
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
				[](FRHICommandList&, const FFirstLifetimeGraphParameters&) {
					ADD_FAILURE() << "Unreachable recording callback ran";
				});
		};
		AddCulledPass("CulledPrefix");
		FThreadEvent ConsumerStarted;
		auto Write = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
		const auto Producer = Builder.AddPass("Producer", ERDGPassType::Copy, Write,
			[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
				WorkerThreads[0] = FPlatformLTS::GetCurrentThreadId();
				EXPECT_TRUE(ConsumerStarted.WaitFor(5.0));
				Recorded.EnqueueLambda([&Replay] { Replay.push_back(1); });
			});
		AddCulledPass("CulledGap");
		const auto Independent = Builder.AddPass("Independent", ERDGPassType::Copy,
			Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
			[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
				WorkerThreads[1] = FPlatformLTS::GetCurrentThreadId();
				Recorded.EnqueueLambda([&Replay] { Replay.push_back(2); });
			});
		auto Read = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
		const auto Consumer = Builder.AddPass("Consumer", ERDGPassType::Copy, Read,
			[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
				ConsumerStarted.Trigger();
				Recorded.EnqueueLambda([&Replay] { Replay.push_back(3); });
			});
		Builder.AddPassDependency(Producer, Consumer);
		Builder.MarkPassRoot(Independent);
		Builder.MarkPassRoot(Consumer);
		Builder.Execute(Commands);
		EXPECT_EQ(Builder.GetStatistics().ScheduledPasses, 3u);
		EXPECT_EQ(Builder.GetStatistics().CulledPasses, 2u);
		for (uint32 Worker : WorkerThreads) EXPECT_NE(Worker, 0u);
		EXPECT_TRUE(Replay.empty());
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Replay, (std::vector<int>{1, 2, 3}));
	}

	static auto WithThreadedRDGSubmission(void (*Run)(FRHICommandListExecutor&, FThreadEvent&)) -> void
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
			FThreadEvent Began;
			auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) -> void override { Began.Trigger(); }
			auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) -> void override {}
		} Backend;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FRHICommandListExecutor Executor(Backend, Thread);
		Run(Executor, Backend.Began);
		Thread.Stop();
	}

	TEST_F(FRDGTests, DispatchesOwnedMiddleBatchBeforeRecordingSerialTail)
	{
		WithThreadedRDGSubmission([](FRHICommandListExecutor& Executor, FThreadEvent&) {
			FRDGBuilder Builder;
			FThreadEvent MiddleReplayed;
			std::vector<int> Replay;
			RDGTest::AddPass(Builder, "First", ERDGPassType::Graphics, RDGTest::FEmpty{});
			// Fill the second submission without a dispatch hint. The serial
			// tail must observe its replay while the CPU submission stays open.
			for (int Index = 0; Index < 8; ++Index)
			{
				const auto Pass = Builder.AddPass(std::to_string(Index), ERDGPassType::Copy,
					Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
					[&, Index](FRHICommandList& Recorded) {
						Recorded.EnqueueLambda([&, Index] {
							Replay.push_back(Index);
							if (Index == 7) MiddleReplayed.Trigger();
						});
					});
				Builder.MarkPassRoot(Pass);
			}
			const auto Tail = Builder.AddPass("Tail", ERDGPassType::Copy,
				Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
				[&](FRHICommandListImmediate& Commands) {
					EXPECT_TRUE(MiddleReplayed.WaitFor(5.0));
					EXPECT_EQ(Executor.GetLastSubmittedSerial(), 0u);
					Commands.EnqueueLambda([&] { Replay.push_back(8); });
				});
			Builder.MarkPassRoot(Tail);
			Builder.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Replay, (std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8}));
		});
	}

	TEST_F(FRDGTests, ParallelRecordingDispatchesPrefixBeforeBlockedLaterRecorder)
	{
		WithThreadedRDGSubmission([](FRHICommandListExecutor& Executor, FThreadEvent& Began) {
			FThreadEvent ReleaseFirst, PrefixReplayed, LaterStarted, ReleaseLater;
			std::vector<int> Replay;
			FRDGBuilder Builder;
			for (int Index = 0; Index < 2; ++Index)
			{
				const auto Pass = Builder.AddPass(std::to_string(Index), ERDGPassType::Copy,
					Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
					[&, Index](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
						if (Index == 0) ReleaseFirst.Wait();
						else { LaterStarted.Trigger(); ReleaseLater.Wait(); }
						Recorded.EnqueueLambda([&, Index] {
							Replay.push_back(Index);
							if (Index == 0) PrefixReplayed.Trigger();
						});
					});
				Builder.MarkPassRoot(Pass);
			}
			std::thread Observer([&] {
				EXPECT_TRUE(LaterStarted.WaitFor(5.0));
				// The owner starts the prefix while both recorders are blocked.
				EXPECT_TRUE(Began.WaitFor(5.0));
				EXPECT_EQ(Executor.GetLastSubmittedSerial(), 0u);
				ReleaseFirst.Trigger();
				EXPECT_TRUE(PrefixReplayed.WaitFor(5.0));
				ReleaseLater.Trigger();
			});
			Builder.Execute(Executor.GetImmediateCommandList());
			Observer.join();
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Replay, (std::vector<int>{0, 1}));
		});
	}

	TEST_F(FRDGTests, ParallelRecordingRetainsPayloadsAcrossPassSetsAndGraphDestruction)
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
					[&, Index](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
						auto Payload = std::make_shared<int>(static_cast<int>(Index));
						Owners[Index] = Payload;
						Recorded.EnqueueLambda([Payload, &Replay] { Replay.push_back(*Payload); }, sizeof(int));
					});
				Builder.MarkPassRoot(Pass);
			}
			Builder.Execute(Commands);
			EXPECT_EQ(Builder.GetStatistics().Dependencies, 0u);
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
					[&](FRHICommandListImmediate& Immediate, const FFirstLifetimeGraphParameters&) {
						Immediate.EnqueueLambda([&Replay] { Replay.push_back(-1); });
					});
				Builder.MarkPassRoot(Prefix);
				for (uint32 Index = 0; Index < Owners.size(); ++Index)
				{
					const auto Pass = Builder.AddPass(std::to_string(Index), ERDGPassType::Copy,
						Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
						[&, Index](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
							++Recorders;
							auto Payload = std::make_shared<int>(static_cast<int>(Index));
							Owners[Index] = Payload;
							Recorded.EnqueueLambda([Payload, &Replay] { Replay.push_back(*Payload); }, sizeof(int));
							if (Index == FailureIndex) throw std::runtime_error("Injected pass set failure");
						});
					Builder.MarkPassRoot(Pass);
				}
				const auto Consumer = Builder.AddPass("UnreachedConsumer", ERDGPassType::Copy,
					Builder.AllocParameters<FFirstLifetimeGraphParameters>(),
					[&](FRHICommandListImmediate&, const FFirstLifetimeGraphParameters&) {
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
				[&, Index](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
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
			[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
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
		Builder.BeginCapture();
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
			[](FRHICommandListImmediate&, const FOpaqueDataGraphParameters&) {});
		ASSERT_TRUE(Pass.IsValid());
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		// One declared read; the CPU-only members must not appear as uses.
		const auto Uses = PresentFields(Builder.Capture());
		ASSERT_EQ(Uses.size(), 1u);
		EXPECT_EQ(Uses[0].FieldPath, "FOpaqueDataGraphParameters.Texture");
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
			[](FRHICommandListImmediate&, const FManagedRasterParameters&) {}), "raster binding unsupported: ManagedRasterPass");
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
			[](FRHICommandListImmediate&, const FReadOnlyRasterParameters&) {}), "raster binding unsupported");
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
		ASSERT_EQ(First->Leaves.size(), 7u);
		ASSERT_EQ(First->Elements.size(), 7u + MaxSimultaneousRenderTargets);
		EXPECT_EQ(First->Elements[0].FieldPath,
			"FGraphParameterLayoutFixture.Input");
		EXPECT_EQ(First->Elements[2].FieldPath,
			"FGraphParameterLayoutFixture.Buffers[1]");
		EXPECT_EQ(First->Elements.back().FieldPath,
			"FGraphParameterLayoutFixture.Nested.Completion");
		EXPECT_EQ(First->TextureElements.size(), 2u);
		EXPECT_EQ(First->BufferElements.size(), 3u);
		EXPECT_EQ(First->AttachmentElements.size(), 2u + MaxSimultaneousRenderTargets);
		const FRDGParameterLayout* Composed =
			GetRDGParameterLayout<FComposedTextureArrayParameters>();
		ASSERT_NE(Composed, nullptr);
		ASSERT_EQ(Composed->ShaderBindings.size(), 1u);
		EXPECT_EQ(Composed->ShaderBindings[0].Name, "Textures");
		EXPECT_EQ(Composed->Leaves[
			Composed->ShaderBindings[0].LeafIndex].Metadata->ArraySize, 2u);


	}

	TEST_F(FRDGTests, ParameterViewEnumeratesLayoutOrderAndIndexedCategories)
	{
		FRDGBuilder Graph;
		FGraphParameterLayoutFixture Values{};
		const auto* Layout = GetRDGParameterLayout<FGraphParameterLayoutFixture>();
		const FRDGParameterStruct View(&Values, *Layout, Graph);
		EXPECT_EQ(View.GetContents(), &Values);
		EXPECT_EQ(View.GetMetadata(), FGraphParameterLayoutFixture::GetRDGParametersMetadata());
		EXPECT_EQ(View.GetTextureParameterCount(), 2u);
		EXPECT_EQ(View.GetBufferParameterCount(), 3u);
		EXPECT_TRUE(View.HasRenderTargets());

		size_t Index = 0;
		View.Enumerate([&](const FRDGParameter& Parameter) {
			ASSERT_LT(Index, Layout->Elements.size());
			EXPECT_EQ(&Parameter.Element, &Layout->Elements[Index++]);
			EXPECT_EQ(&Parameter.Member, Layout->Leaves[Parameter.Element.LeafIndex].Metadata);
		});
		EXPECT_EQ(Index, Layout->Elements.size());
		std::vector<const void*> Data;
		auto Gather = [&](const FRDGParameter& Parameter) { Data.push_back(Parameter.Data); };
		View.EnumerateTextures(Gather);
		EXPECT_EQ(Data, (std::vector<const void*>{&Values.Input, &Values.Managed}));
		Data.clear();
		View.EnumerateBuffers(Gather);
		EXPECT_EQ(Data, (std::vector<const void*>{&Values.Buffers[0], &Values.Buffers[1], &Values.Nested.Completion}));
		Data.clear();
		View.EnumerateRenderTargets(Gather);
		ASSERT_EQ(Data.size(), MaxSimultaneousRenderTargets + 2u);
		EXPECT_EQ(Data.front(), &Values.Color);
		for (uint32 Slot = 0; Slot < MaxSimultaneousRenderTargets; ++Slot)
			EXPECT_EQ(Data[Slot + 1], &Values.RenderTargets.Output[Slot]);
		EXPECT_EQ(Data.back(), &Values.RenderTargets.DepthStencil);
	}

	TEST_F(FRDGTests, ShaderUniformBindingPreservesNestedGraphUses)
	{
		struct FUniform
		{
			FRDGTextureParameter Input;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{
					MakeRDGTextureReadMetadata<FUniform, decltype(Input)>("Input", offsetof(FUniform, Input))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FUniform>("FUniform", Members, true);
				return &Metadata;
			}
		};
		struct FPass
		{
			TRDGUniformBufferRef<FUniform> View;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{WithRDGShaderBinding(
					MakeRDGUniformBufferMetadata<FUniform>("View", offsetof(FPass, View)), ERHIBindingType::UniformBufferDynamic)};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FPass>("FPass", Members);
				return &Metadata;
			}
		};

		const auto* Layout = GetRDGParameterLayout<FPass>();
		ASSERT_EQ(Layout->ResourceUniformPaths.size(), 1u);
		ASSERT_EQ(Layout->Elements.size(), 1u);
		EXPECT_EQ(Layout->TextureElements.size(), 1u);
		std::array Resources{FShaderParameterBinding{.Name = "View", .Type = ERHIBindingType::UniformBufferDynamic,
			.ArraySize = 1, .bGraphResource = true}};
		const auto Join = MakeTestShaderBindings(Resources).GetRDGLayoutBindings(*Layout);
		ASSERT_TRUE(Join);
		ASSERT_EQ((*Join)->size(), 1u);
		ASSERT_LT((*Join)->front(), Layout->Leaves.size());
		EXPECT_NE(Layout->Leaves[(*Join)->front()].Metadata->ReadUniform, nullptr);
		Resources[0].Type = ERHIBindingType::StorageBuffer;
		EXPECT_FALSE(MakeTestShaderBindings(Resources).GetRDGLayoutBindings(*Layout));
	}

	TEST_F(FRDGTests, ParameterViewSkipsAbsentUniformsAndChecksGraphOwnership)
	{
		struct FUniform
		{
			FRDGTextureParameter Input;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{
					MakeRDGTextureReadMetadata<FUniform, decltype(Input)>("Input", offsetof(FUniform, Input))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FUniform>("FUniform", Members, true);
				return &Metadata;
			}
		};
		struct FInputs
		{
			std::array<TRDGUniformBufferRef<FUniform>, 2> Uniforms;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGUniformBufferMetadata<FUniform, 2>("Uniforms", offsetof(FInputs, Uniforms))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FInputs>("FInputs", Members);
				return &Metadata;
			}
		};
		FRDGBuilder Graph;
		FInputs Inputs{};
		Inputs.Uniforms[1] = Graph.CreateUniformBuffer(FUniform{});
		const auto* Layout = GetRDGParameterLayout<FInputs>();
		const FRDGParameterStruct View(&Inputs, *Layout, Graph);
		EXPECT_EQ(View.GetUniformBufferParameterCount(), 2u);
		EXPECT_EQ(View.GetTextureParameterCount(), 2u);
		uint32 Uniforms = 0, Textures = 0, Fields = 0;
		View.EnumerateLayout([&](const auto&, const auto&) { ++Fields; });
		View.EnumerateUniformBuffers([&](const void* Data) {
			++Uniforms;
			EXPECT_EQ(Data, Inputs.Uniforms[1].operator->());
		});
		View.EnumerateTextures([&](const FRDGParameter& Parameter) {
			++Textures;
			EXPECT_EQ(Parameter.Data, &Inputs.Uniforms[1]->Input);
		});
		EXPECT_EQ(Fields, 2u);
		EXPECT_EQ(Uniforms, 1u);
		EXPECT_EQ(Textures, 1u);
		FRDGBuilder Other;
		const FRDGParameterStruct Foreign(&Inputs, *Layout, Other);
		EXPECT_DEATH(Foreign.Enumerate([](const FRDGParameter&) {}), "Foreign RDG uniform buffer");
	}

	TEST_F(FRDGTests, GraphArenaPreservesAlignedReferencesAcrossGrowthAndNestedBuilders)
	{
		FRDGBuilder Outer;
		auto First = Outer.AllocParameters<FGraphParameterLayoutFixture>();
		const auto* Address = &First.Get();
		TRDGParametersRef<FGraphParameterLayoutFixture> Nested;
		{
			FRDGBuilder Inner;
			Nested = Inner.AllocParameters<FGraphParameterLayoutFixture>();
			for (uint32 Index = 0; Index < 256; ++Index)
			{
				auto More = Outer.AllocParameters<FGraphParameterLayoutFixture>();
				EXPECT_EQ(reinterpret_cast<uintptr_t>(&More.Get()) % alignof(FGraphParameterLayoutFixture), 0u);
			}
			EXPECT_TRUE(Nested.IsValid());
		}
		EXPECT_FALSE(Nested.IsValid());
		ASSERT_TRUE(First.IsValid());
		EXPECT_EQ(&First.Get(), Address);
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
			RDGTest::AddPass(Builder, "Rejected", ERDGPassType::Graphics, RDGTest::FEmpty{});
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
			RDGTest::AddPass(Builder, "UseMissingBacking", ERDGPassType::Graphics,
				RDGTest::FClearColor{{Texture, WholeColor()}});
			EXPECT_DEATH(Builder.Execute(GetCommandList()), "allocator");
			EXPECT_TRUE(Parameters.IsValid());
			EXPECT_TRUE(DestructionOrder.empty());
		}
		EXPECT_FALSE(Parameters.IsValid());
		GParameterDestructionOrder = nullptr;
		EXPECT_EQ(DestructionOrder, (std::vector<int>{1}));
	}

	TEST_F(FRDGTests, ParameterizedPassCapturesAllResourceKinds)
	{
		auto InputTexture = MakeGraphTexture("Input");
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Buffer", 256, 4, EBufferUsageFlags::UnorderedAccess
		));
		auto ColorTexture = MakeGraphTexture("Color");
		auto DepthTexture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
							 "Depth", 64, 64, EPixelFormat::D32
		)
							 .SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		auto ColorTargetTexture = MakeGraphTexture("ColorTarget");
		auto DepthTargetTexture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
							 "DepthTarget", 64, 64, EPixelFormat::D32
		)
							 .SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		auto ManagedTexture = MakeGraphTexture("ManagedTexture");

		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Input = Builder.RegisterExternalTexture(InputTexture, "Input", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto BufferHandle = Builder.RegisterExternalBuffer(Buffer, "Buffer", ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderReadWrite);
		const auto Color = CreateTestTexture(Builder, "Color", ColorTexture);
		const auto Depth = CreateTestTexture(Builder, "Depth", DepthTexture);
		const auto ColorTarget = CreateTestTexture(Builder, "ColorTarget", ColorTargetTexture, ERHIAccess::GraphicsShaderRead);
		const auto DepthTarget = CreateTestTexture(Builder, "DepthTarget", DepthTargetTexture, ERHIAccess::GraphicsShaderRead);
		const auto Managed = CreateTestTexture(Builder, "ManagedTexture", ManagedTexture, ERHIAccess::GraphicsShaderRead);
		const auto Completion = CreateTestWordBuffer(Builder, "Completion");

		auto Parameters = Builder.AllocParameters<FAllGraphUseParameters>();
		Parameters->Inputs[0] = FRDGTextureParameter{
			Input, WholeColor()};
		Parameters->Inputs[1] = {};
		Parameters->Buffer = {BufferHandle, 32, 128};
		Parameters->RenderTargets[0] = {Color, WholeColor(), ERHIRenderTargetLoadAction::Clear};
		Parameters->RenderTargets.DepthStencil = {Depth,
			{ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		Parameters->ColorTarget = {ColorTarget, WholeColor()};
		Parameters->DepthTarget =
			FRDGDepthStencilAttachmentParameter{DepthTarget,
				{ERHITextureAspect::Depth, 0, 1, 0, 1}};
		Parameters->ManagedTexture = {Managed, WholeColor()};
		Parameters->Nested.Completion = {Completion, 0, 4};
		const auto Pass = Builder.AddPass("AllUses", ERDGPassType::Graphics, Parameters, RDGTest::Noop);
		EXPECT_TRUE(Pass.IsValid());

		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Capture.Passes.size(), 1u);
		ASSERT_EQ(Fields.size(), 8u);
		EXPECT_EQ(Capture.Passes[0].ParameterStructName,
			"FAllGraphUseParameters");
		ASSERT_EQ(Capture.Parameters.size(), 8u + MaxSimultaneousRenderTargets);
		EXPECT_EQ(Capture.Parameters[0].FieldPath,
			"FAllGraphUseParameters.Inputs[0]");
		EXPECT_TRUE(Capture.Parameters[0].bPresent);
		EXPECT_EQ(Capture.Parameters[0].ResourceId,
			Fields[0].ResourceId);
		EXPECT_EQ(Capture.Parameters[1].FieldPath,
			"FAllGraphUseParameters.Inputs[1]");
		EXPECT_FALSE(Capture.Parameters[1].bPresent);
		EXPECT_EQ(Capture.Parameters[1].ResourceId,
			std::numeric_limits<uint32>::max());
		EXPECT_EQ(Capture.Parameters.back().Kind,
			ERDGParameterMemberKind::Buffer);
		const std::array ExpectedPaths{
			"FAllGraphUseParameters.Inputs[0]",
			"FAllGraphUseParameters.Buffer",
			"FAllGraphUseParameters.RenderTargets.Output[0]",
			"FAllGraphUseParameters.RenderTargets.DepthStencil",
			"FAllGraphUseParameters.ColorTarget",
			"FAllGraphUseParameters.DepthTarget",
			"FAllGraphUseParameters.ManagedTexture",
			"FAllGraphUseParameters.Nested.Completion",
		};
		const std::array ExpectedAccess{
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderReadWrite,
			ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::DepthStencilReadWrite,
			ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::DepthStencilReadWrite,
			ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderReadWrite};
		for (uint32 Index = 0; Index < ExpectedPaths.size(); ++Index)
		{
			EXPECT_EQ(Fields[Index].FieldPath, ExpectedPaths[Index]);
			EXPECT_EQ(Fields[Index].Access, ExpectedAccess[Index]);
		}
		EXPECT_EQ(Fields[1].BufferOffset, 32u);
		EXPECT_EQ(Fields[1].BufferSize, 128u);
	}

	TEST_F(FRDGTests, MergedTextureReadsPreserveOverlappingCaptureFields)
	{
		auto Texture = MakeGraphTexture("Shared", 3);
		for (const bool bPartial : {false, true})
		{
			SCOPED_TRACE(bPartial);
			FRDGBuilder Builder;
			Builder.BeginCapture();
			const auto Local = Builder.RegisterExternalTexture(Texture, "Shared",
				ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
			const FRHITextureSubresourceRange First{ERHITextureAspect::Color, 0, 2, 0, 1};
			auto Second = First;
			if (bPartial) Second.FirstMip = 1;
			Parameters->Textures = {{{Local, First}, {Local, Second}}};
			Builder.MarkPassRoot(Builder.AddPass("Reads", ERDGPassType::Graphics, Parameters, RDGTest::Noop));
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result) << Result.error();
			const auto Capture = Builder.Capture();
			ASSERT_EQ(Capture.Parameters.size(), 2u);
			EXPECT_EQ(Capture.Parameters[0].TextureRange, First);
			EXPECT_EQ(Capture.Parameters[1].TextureRange, Second);
			EXPECT_TRUE(Capture.Transitions.empty());
		}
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
			EXPECT_DEATH(Builder.AddPass("ForeignHandle", ERDGPassType::Graphics, Parameters, RDGTest::Noop), "resource handle invalid");
		}

		{
			FRDGBuilder Builder;
			const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
			Parameters->Textures = {{{Local,
				{ERHITextureAspect::Color, 1, 1, 0, 1}},
				{Local, WholeColor()}}};
			EXPECT_DEATH(Builder.AddPass("InvalidRange", ERDGPassType::Graphics, Parameters, RDGTest::Noop), "texture range invalid");
		}

		{
			auto BuildCompatibleReads = [&] {
				FRDGBuilder Builder;
				const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
				auto Parameters =
					Builder.AllocParameters<FTwoTextureGraphParameters>();
				Parameters->Textures = {{{Local, WholeColor()},
					{Local, {ERHITextureAspect::Color, 0, 1, 0, 1}}}};
				EXPECT_TRUE(Builder.AddPass("Overlap", ERDGPassType::Graphics, Parameters, RDGTest::Noop).IsValid());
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
			EXPECT_RDG_CHECK(Builder.AddPass("WrongDomain", ERDGPassType::Compute, Parameters, RDGTest::Noop), "pass access incompatible");
		}
	}

	TEST_F(FRDGTests, ValidatedParameterDeclarationsStillRequireGraphValidation)
	{
		FRDGBuilder Builder;
		const auto Texture = CreateTestTexture(Builder, "Missing", MakeGraphTexture("Missing"));
		auto Parameters = Builder.AllocParameters<FComposedTextureArrayParameters>();
		Parameters->Textures[0] = FRDGTextureParameter{Texture, WholeColor()};
		ASSERT_TRUE(Builder.AddPass("Read", ERDGPassType::Graphics, Parameters, RDGTest::Noop).IsValid());
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_FALSE(Result.has_value());
		EXPECT_TRUE(Result.error().contains("resource producer missing"));
	}

	TEST_F(FRDGTests, ParameterizedPassBorrowsParametersAndChecksAuthority)
	{
		{
			FRDGBuilder Builder;
			const auto Word = CreateTestWordBuffer(Builder, "Word");
			auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();
			Parameters->Completion = {Word, 0, 4};
			EXPECT_TRUE(Builder.AddPass("First", ERDGPassType::Graphics, Parameters, RDGTest::Noop).IsValid());
			EXPECT_TRUE(Parameters.IsValid());
			EXPECT_RDG_CHECK((void)Parameters.Get(), "read-only");
			EXPECT_TRUE(Builder.AddPass("Second", ERDGPassType::Graphics, Parameters, RDGTest::Noop).IsValid());
		}

		{
			FRDGBuilder Owner;
			auto Parameters = Owner.AllocParameters<FNestedGraphParameters>();
			FRDGBuilder Other;
			// The foreign index is in range and has the same layout locally.
			auto Local = Other.AllocParameters<FNestedGraphParameters>();
			EXPECT_DEATH(Other.AddPass("ForeignAllocation", ERDGPassType::Graphics, Parameters, RDGTest::Noop), "parameter allocation invalid");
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
			[](FRHICommandListImmediate&, const FTwoTextureGraphParameters&) {}),
			"texture range invalid");
		EXPECT_DEATH(Builder.AddDispatchHint({}), "pass handle invalid");
	}

	TEST_F(FRDGTests, ParameterTraversalPreservesEveryArrayElement)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		auto Parameters = Builder.AllocParameters<FLargeBufferGraphParameters>();
		for (uint32 Index = 0; Index < Parameters->Buffers.size(); ++Index)
			Parameters->Buffers[Index] = {
				CreateTestWordBuffer(Builder, "Buffer." + std::to_string(Index)), 0, 4};
		const auto Pass = Builder.AddPass("LargeParameters", ERDGPassType::Graphics, Parameters, RDGTest::Noop);
		ASSERT_TRUE(Pass.IsValid());
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		EXPECT_EQ(PresentFields(Builder.Capture()).size(), 128u);
		EXPECT_EQ(PresentFields(Builder.Capture()).back().FieldPath,
			"FLargeBufferGraphParameters.Buffers[127]");
	}

	TEST_F(FRDGTests, GraphResourcesExposeDeclaredGraphicsBackings)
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
		const auto Completion = CreateTestWordBuffer(Builder, "Completion");
		auto Parameters = Builder.AllocParameters<FGraphParameterLayoutFixture>();
		Parameters->Input = {Input, WholeColor()};
		Parameters->Buffers[0] = {};
		Parameters->Buffers[1] = {};
		Parameters->Color = {Color, WholeColor()};
		Parameters->RenderTargets.DepthStencil = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
		Parameters->Managed = {Managed, WholeColor()};
		Parameters->Nested.Completion = {Completion, 0, 4};
		uint32 CallbackCount = 0;
		Builder.AddPass("ResolveGraphics", ERDGPassType::Graphics,
			Parameters,
			[&](FRHICommandListImmediate&,
				const FGraphParameterLayoutFixture& Values) {
				static_assert(std::is_const_v<std::remove_reference_t<decltype(Values)>>);
				EXPECT_EQ(Values.Input.Texture->GetRHI(), InputTexture.GetReference());
				EXPECT_EQ(Values.Buffers[0].Buffer, nullptr);
				EXPECT_EQ(Values.Color.Texture->GetRHI(), ColorTexture.GetReference());
				EXPECT_EQ(Values.RenderTargets.DepthStencil.Texture->GetRHI(), DepthTexture.GetReference());
				EXPECT_EQ(Values.Managed.Texture->GetRHI(), ManagedTexture.GetReference());
				++CallbackCount;
			});

		FTestRDGAllocator Allocator;
		Allocator.TextureOverrides.emplace(1, ColorTexture);
		Allocator.TextureOverrides.emplace(3, ManagedTexture);

		Builder.Execute(GetCommandList(), &Allocator);
		ASSERT_TRUE(Builder.HasCompiledPlan());

		EXPECT_EQ(CallbackCount, 1u);
	}

	TEST_F(FRDGTests, GraphParametersPreserveEmptyResource)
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
				const FComposedTextureArrayParameters& Values) {
				EXPECT_EQ(Values.Textures[0].Texture->GetRHI(),
					Texture.GetReference());
				EXPECT_EQ(Values.Textures[1].Texture, nullptr);
			});

		Builder.Execute(GetCommandList());
		ASSERT_TRUE(Builder.HasCompiledPlan());

	}

	TEST_F(FRDGTests, ParameterResolverSupportsComputeAndCopyDomains)
	{
		auto ComputeTexture = MakeGraphTexture("Compute");
		auto CopyTexture = MakeGraphTexture("Copy", 2);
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
		Builder.AddPass("ResolveCompute", ERDGPassType::Compute, ComputeParameters, [&](FRHICommandListImmediate&, const FComputeResolutionParameters& Values) {
			EXPECT_EQ(Values.Texture.Texture->GetRHI(), ComputeTexture.GetReference());
			EXPECT_EQ(Values.Buffer.Buffer->GetRHI(), Buffer.GetReference());
			++CallbackCount;
		});
		const FRHITextureSubresourceRange CopyRange{ERHITextureAspect::Color, 1, 1, 0, 1};
		AddEnqueueCopyPass(Builder, "ResolveCopy", {CopyTextureHandle, CopyRange},
			[&](FRHICommandListImmediate&, FRHITexture* Source, FRHITextureSubresourceRange Range) {
				EXPECT_EQ(Source, CopyTexture.GetReference());
				EXPECT_EQ(Range, CopyRange);
				++CallbackCount;
			});

		Builder.Execute(GetCommandList());
		ASSERT_TRUE(Builder.HasCompiledPlan());

		EXPECT_EQ(CallbackCount, 2u);
	}

	TEST_F(FRDGTests, GroupedReadbackPreservesSparseAndAliasedSlots)
	{
		FRDGBuilder Graph;
		const auto Texture = MakeGraphTexture("Readback", 2);
		const auto Handle = Graph.RegisterExternalTexture(Texture, "Readback", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const FRHITextureSubresourceRange Mip1{ERHITextureAspect::Color, 1, 1, 0, 1};
		using FSource = TRDGTextureAccess<ERHIAccess::TransferRead>;
		const std::array Sources{FSource{Handle, Mip1}, FSource{}, FSource{Handle, Mip1}, FSource{Handle, WholeColor()}};
		uint32 Calls = 0;
		AddEnqueueCopyPass(Graph, "GroupedReadback", Sources, [&](FRHICommandListImmediate&, const auto& Resolved) {
			++Calls;
			EXPECT_EQ(Resolved[0].Texture, Texture.GetReference());
			EXPECT_EQ(Resolved[0].Range, Mip1);
			EXPECT_EQ(Resolved[1].Texture, nullptr);
			EXPECT_EQ(Resolved[2].Texture, Resolved[0].Texture);
			EXPECT_EQ(Resolved[2].Range, Mip1);
			EXPECT_EQ(Resolved[3].Texture, Texture.GetReference());
			EXPECT_EQ(Resolved[3].Range, WholeColor());
		});
		Graph.Execute(GetCommandList());
		EXPECT_TRUE(Graph.HasCompiledPlan());
		EXPECT_EQ(Calls, 1u);
	}

	TEST_F(FRDGTests, ResourceAccessRejectsTextureDeclaredOnlyByAnotherPass)
	{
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
				const FTwoTextureGraphParameters&) {
				WrongPassMember->Texture->GetRHI();
			});
		Builder.AddPass("SecondPass", ERDGPassType::Graphics, SecondParameters, RDGTest::Noop);

		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
			"FirstPass.*undeclared texture");
	}

	TEST_F(FRDGTests, ParameterizedCallbacksStayAtomicWhenCulledOrUnavailable)
	{
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			Builder.Configure({.bEnablePassCulling = true});
			const auto Word = CreateTestWordBuffer(Builder, "CulledBuffer");
			auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();
			Parameters->Completion = {Word, 0, 4};
			bool bExecuted = false;
			Builder.AddPass("Culled", ERDGPassType::Graphics,
				Parameters,
				[&](FRHICommandListImmediate&, const FNestedGraphParameters&) { bExecuted = true; });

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
				[&](FRHICommandListImmediate&, const FUnavailableBufferParameters&) { throw std::runtime_error("unexpected recording"); });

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
			Builder.BeginCapture();
			Builder.Configure({.bEnablePassCulling = true});
			const auto A = CreateTestBuffer(Builder, "A", BufferA, ERHIAccess::TransferRead);
			const auto TA = CreateTestTexture(Builder, "TA", TextureA, ERHIAccess::TransferRead);
			const auto Unused = CreateTestBuffer(Builder, "Unused", BufferA);
			const auto B = CreateTestBuffer(Builder, "B", BufferB, ERHIAccess::TransferRead);
			const auto TB = CreateTestTexture(Builder, "TB", TextureB, ERHIAccess::TransferRead);
			RDGTest::AddPass(Builder, "Culled", ERDGPassType::Compute,
				RDGTest::FBuffer{{Unused, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			const auto Write = RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
				RDGTest::FInterleavedWrites{
					{B, 0, 128, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
					{TB, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
					{A, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
					{TA, WholeColor(2), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			const auto Read = RDGTest::AddPass(Builder, "Read", ERDGPassType::Copy,
				RDGTest::FBufferTexture{
					{B, 32, 32, ERDGUse::Read, ERHIAccess::TransferRead},
					{TA, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::TransferRead}});
			Builder.MarkPassRoot(Write, "barrier fixture");
			Builder.MarkPassRoot(Read, "barrier fixture");
			const auto Empty = RDGTest::AddPass(Builder, "Empty", ERDGPassType::Copy, RDGTest::FEmpty{});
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
					EXPECT_EQ(Recorded[Index], (FRHITransitionInfo{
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
					EXPECT_EQ(Recorded[Index], (FRHITransitionInfo{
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
		const auto Producer = RDGTest::AddPass(Builder, "Producer", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		// Keep this split-barrier oracle across a bounded submission boundary.
		for (uint32 Index = 0; Index < 7; ++Index)
			RDGTest::AddPass(Builder, "Independent" + std::to_string(Index), ERDGPassType::Graphics, RDGTest::FEmpty{});
		const auto Consumer = RDGTest::AddPass(Builder, "Consumer", ERDGPassType::Copy,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Read, ERHIAccess::TransferRead}});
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

	TEST_F(FRDGTests, IndirectArgumentsKeepExactBindingsWithWholeBufferSynchronization)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Arguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess
				| EBufferUsageFlags::DrawIndirect)}, "IndirectArguments");
		auto Write = Builder.AllocParameters<FComposedComputeBufferParameters>();
		Write->OutputBuffer = {Arguments, 0, 64};
		Builder.AddPass("WriteArguments", ERDGPassType::Compute, Write, RDGTest::Noop);
		auto Parameters = Builder.AllocParameters<FIndirectArgumentParameters>();
		Parameters->Arguments = {Arguments, 16,
			sizeof(FRHIDrawIndexedIndirectArguments)};
		const auto Consumer = Builder.AddPass("DrawIndirect", ERDGPassType::Graphics, Parameters, RDGTest::Noop);
		Builder.MarkPassRoot(Consumer, "indirect draw");

		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.Dependencies.size(), 1u);
		EXPECT_EQ(Snapshot.Dependencies[0].BeforePass, 0u);
		EXPECT_EQ(Snapshot.Dependencies[0].AfterPass, 1u);
		const auto Transitions =
			Builder.GetPasses()[1].Barriers.GetBufferTransitions();
		ASSERT_EQ(Transitions.size(), 1u);
		const auto& Transition = Transitions[0];
		EXPECT_EQ(Transition.Offset, 0u);
		EXPECT_EQ(Transition.Size, 64u);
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
		EXPECT_TRUE(Output.bPresent);
		EXPECT_TRUE(Draw.bPresent);
	}

	TEST_F(FRDGTests, DrawCountersFollowRetainedCallbacksAcrossRecordersAndRepeatedNames)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
		FIndirectRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		FRHIDrawCounter Left, Right;
		FRDGBuilder Graph;
		Graph.Configure({.bEnablePassCulling = true});
		const auto Draw = [](FRHICommandList& Commands) {
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.Draw({.VertexCount = 0, .InstanceCount = 1});
			Commands.Draw({.VertexCount = 3, .InstanceCount = 1});
		};
		const auto Add = [&](FRHIDrawCounter* Counter, auto Record) {
			Graph.SetDrawCounter(Counter);
			return Graph.AddPass("Same", ERDGPassType::Graphics, Graph.AllocParameters<RDGTest::FEmpty>(), Record);
		};
		Graph.MarkPassRoot(Add(&Left, Draw));
		Graph.MarkPassRoot(Add(&Right, Draw));
		Graph.MarkPassRoot(Add(&Left, Draw));
		Add(&Right, Draw);
		Graph.MarkPassRoot(Add(nullptr, [Draw](FRHICommandListImmediate& Commands) { Draw(Commands); }));
		Graph.MarkPassRoot(Add(&Left, [Draw](FRHICommandListImmediate& Commands) { Draw(Commands); }));
		Graph.Execute(Executor.GetImmediateCommandList());
		EXPECT_EQ(Left.GetDrawCount(), 3u);
		EXPECT_EQ(Right.GetDrawCount(), 1u);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(std::ranges::count(Backend.Operations, "Draw"), 5);
	}

	TEST_F(FRDGTests, ExecutesComputeWrittenIndirectDrawAndDispatchChains)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		ASSERT_TRUE(InitializeTaskScheduler(2));
		struct FStopScheduler { ~FStopScheduler() { ShutdownTaskScheduler(); } } StopScheduler;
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
		Builder.BeginCapture();
		FRHIDrawCounter DrawCounter;
		Builder.SetDrawCounter(&DrawCounter);
		const auto DrawArguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess
				| EBufferUsageFlags::DrawIndirect)}, "DrawArguments");
		const auto DispatchArguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess
				| EBufferUsageFlags::DrawIndirect)}, "DispatchArguments");

		auto DrawWrite = Builder.AllocParameters<FComputeBufferWriteParameters>();
		DrawWrite->Output = {DrawArguments, 0, 64};
		(void)Builder.AddPass("WriteDrawArguments", ERDGPassType::Compute,
			DrawWrite, [ComputePipeline](FRHICommandList& Commands,
				const FComputeBufferWriteParameters&) {
				Commands.SetComputePipelineState(*ComputePipeline);
				Commands.Dispatch(1, 1, 1);
			});
		auto Draw = Builder.AllocParameters<FIndirectArgumentParameters>();
		Draw->Arguments = {DrawArguments, 16,
			sizeof(FRHIDrawIndexedIndirectArguments)};
		const auto DrawPass = Builder.AddPass("DrawIndexedIndirect",
			ERDGPassType::Graphics, Draw,
			[GraphicsPipeline](FRHICommandList& Commands,
				const FIndirectArgumentParameters& Parameters) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.SetGraphicsPipelineState(*GraphicsPipeline);
				Commands.BeginRenderPass(FRHIRenderPassInfo{}, "RDGIndirectDraw");
				Commands.DrawIndexedIndirect(
					Parameters.Arguments.Buffer->GetRHI(),
					Parameters.Arguments.Offset);
				Commands.EndRenderPass();
			});

		auto DispatchWrite = Builder.AllocParameters<FComputeBufferWriteParameters>();
		DispatchWrite->Output = {DispatchArguments, 0, 64};
		(void)Builder.AddPass("WriteDispatchArguments", ERDGPassType::Compute,
			DispatchWrite, [ComputePipeline](FRHICommandListImmediate& Commands,
				const FComputeBufferWriteParameters&) {
				Commands.SetComputePipelineState(*ComputePipeline);
				Commands.Dispatch(1, 1, 1);
			});
		auto Dispatch = Builder.AllocParameters<FIndirectArgumentParameters>();
		Dispatch->Arguments = {DispatchArguments, 4,
			sizeof(FRHIDispatchIndirectArguments)};
		const auto DispatchPass = Builder.AddPass("DispatchIndirect",
			ERDGPassType::Compute, Dispatch,
			[ComputePipeline](FRHICommandListImmediate& Commands,
				const FIndirectArgumentParameters& Parameters) {
				Commands.SetComputePipelineState(*ComputePipeline);
				Commands.DispatchIndirect(
					Parameters.Arguments.Buffer->GetRHI(),
					Parameters.Arguments.Offset);
			});
		Builder.MarkPassRoot(DrawPass, "synthetic indirect draw");
		Builder.MarkPassRoot(DispatchPass, "synthetic indirect dispatch");

		std::vector<uint32> Releases;
		Allocator.OnRelease = [&](uint32 Id) {
			EXPECT_EQ(DrawCounter.GetDrawCount(), 1u);
			Releases.push_back(Id);
		};
		Allocator.OnAllocate = [&] {
			if (Allocator.AllocationCount) return;
			const auto Capture = Builder.Capture();
			ASSERT_EQ(Capture.Resources.size(), 2u);
			EXPECT_EQ(Capture.Resources.front().AllocationDisposition, "pending");
			EXPECT_EQ(Capture.Resources.front().PhysicalAllocationId, 0u);
			EXPECT_EQ(DrawCounter.GetDrawCount(), 0u);
		};
		Builder.Execute(
			Executor.GetImmediateCommandList(), &Allocator);

		EXPECT_EQ(Releases, (std::vector<uint32>{0, 1}));
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Resources.size(), 2u);
		EXPECT_EQ(Capture.Resources.front().AllocationDisposition, "allocated");
		EXPECT_NE(Capture.Resources.front().PhysicalAllocationId, 0u);
		EXPECT_EQ(DrawCounter.GetDrawCount(), 1u);
		Executor.Submit(ERHISubmitFlags::None);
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

	TEST_F(FRDGTests, CubeLayoutCountsEachFaceOnce)
	{
		const auto Desc = FRHITextureCreateDesc::CreateCube("Cube")
			.SetExtent(16, 16).SetNumMips(3).SetFormat(EPixelFormat::RGBA8_UNORM);
		const FRDGTextureSubresourceLayout Layout(Desc);
		EXPECT_EQ(Layout, FRDGTextureSubresourceLayout(3, 6, 1));
		EXPECT_EQ(Layout.GetSubresourceCount(), 18u);
		EXPECT_EQ(Layout.GetSubresourceIndex({2, 5, 0}), 17u);
		EXPECT_EQ(Layout.GetSubresource(17), FRDGTextureSubresource(2, 5, 0));
	}

	TEST_F(FRDGTests, EpilogueTransitionsUntouchedLayersAndPublishesOneWholeTexture)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) override
			{
				ASSERT_EQ(Infos.size(), 1u);
				EXPECT_EQ(Infos.front().Pipelines, ERHIPipeline::Graphics);
				EXPECT_EQ(Infos.front().Access, ERHIAccess::TransferRead);
				++Publications;
			}
			uint32 Publications = 0;
		} Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Untouched")
			.SetExtent(16, 16).SetArraySize(2).SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage | ETextureCreateFlags::SourceCopy));
		FRDGBuilder Graph;
		const auto Texture = Graph.RegisterExternalTexture(Physical, "Layers",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead);
		RDGTest::AddPass(Graph, "RewriteFirst", ERDGPassType::Compute,
			RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, 0, 1, 0, 1},
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		Graph.Execute(Commands);
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Backend.Publications, 1u);
		ASSERT_EQ(Backend.TextureBatches.size(), 2u);
		const auto& Final = Backend.TextureBatches.back();
		ASSERT_EQ(Final.size(), 2u);
		EXPECT_EQ(Final[1], (FRHITransitionInfo{Physical.GetReference(),
			{ERHITextureAspect::Color, 0, 1, 1, 1}, ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead}));
	}

	TEST_F(FRDGTests, TrackedLayersResolveOnceThenMergeExactReadsAndExportOnCurrentBacking)
	{
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		constexpr auto Write = ERHIAccess::ComputeShaderReadWrite;
		constexpr auto Graphics = ERHIAccess::GraphicsShaderRead;
		constexpr auto Compute = ERHIAccess::ComputeShaderRead;
		constexpr FRHITextureSubresourceRange Both{ERHITextureAspect::Color, 0, 1, 0, 2};
		auto MakeBacking = [] {
			return MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Tracked")
				.SetExtent(16, 16).SetArraySize(2).SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage | ETextureCreateFlags::SourceCopy));
		};
		const std::array Backings{MakeBacking(), MakeBacking()};
		for (const auto& Physical : Backings)
		{
			FRDGBuilder Graph;
			Backend.RHISetTrackedAccess(std::array{FRHITrackedAccessInfo{Physical.GetReference(), Graphics, ERHIPipeline::Graphics}});
			const auto Texture = Graph.RegisterExternalTexture(Physical, "Tracked", ERHIAccess::Tracked, ERHIAccess::TransferRead);
			RDGTest::AddPass(Graph, "Initialize", ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, Both, ERDGUse::Write, Write, true}});
			RDGTest::AddPass(Graph, "Rewrite", ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, Both, ERDGUse::ReadWrite, Write}});
			RDGTest::AddPass(Graph, "Sample", ERDGPassType::Graphics,
				RDGTest::FTexture{{Texture, Both, ERDGUse::Read, Graphics}});
			RDGTest::AddPass(Graph, "Inspect", ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, Both, ERDGUse::Read, Compute}});
			Graph.Execute(Commands);
		}
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Backend.TextureBatches.size(), 8u);
		size_t Batch = 0;
		for (const auto& Physical : Backings)
		{
			auto* Raw = Physical.GetReference();
			const auto& Initial = Backend.TextureBatches[Batch++];
			ASSERT_EQ(Initial.size(), 1u);
			EXPECT_EQ(Initial.front(), (FRHITransitionInfo{Raw, Both, Graphics, Write, false}));
			for (const auto& Expected : {FRHITransitionInfo{Raw, Both, Write, Write},
				FRHITransitionInfo{Raw, Both, Write, Graphics | Compute},
				FRHITransitionInfo{Raw, Both, Graphics | Compute, ERHIAccess::TransferRead}})
				EXPECT_EQ(Backend.TextureBatches[Batch++], (std::vector<FRHITransitionInfo>{Expected}));
		}
	}

	TEST_F(FRDGTests, MipContiguousStoragePreservesLayerFirstBarrierCompaction)
	{
		FRDGBuilder Graph;
		Graph.BeginCapture();
		const auto Texture = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Planes")
			.SetExtent(16, 16).SetNumMips(3).SetArraySize(3).SetFormat(EPixelFormat::D24S8)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource));
		const auto Handle = Graph.RegisterExternalTexture(Texture, "Planes",
			ERHIAccess::DepthStencilReadWrite, ERHIAccess::DepthStencilReadWrite);
		const auto Layout = Handle->GetSubresourceLayout();
		EXPECT_EQ(Layout, FRDGTextureSubresourceLayout(Handle->Desc));
		EXPECT_EQ(Layout.GetMaxSubresource(), FRDGTextureSubresource(3, 3, 2));
		ASSERT_EQ(Handle->GetSubresourceCount(), 18u);
		uint32 Index = 0;
		for (const auto Aspect : {ERHITextureAspect::Depth, ERHITextureAspect::Stencil})
			for (uint32 Layer = 0; Layer < 3; ++Layer)
				for (uint32 Mip = 0; Mip < 3; ++Mip, ++Index)
				{
					const FRDGTextureSubresource Subresource(Mip, Layer, Aspect == ERHITextureAspect::Stencil ? 1u : 0u);
					EXPECT_EQ(Layout.GetSubresourceIndex(Subresource), Index);
					EXPECT_EQ(Handle->GetSubresourceIndex(Aspect, Mip, Layer), Index);
					EXPECT_EQ(Handle->GetSubresource(Index), Subresource);
					EXPECT_EQ(Handle->GetSubresourceRange(Index), (FRHITextureSubresourceRange{Aspect, Mip, 1, Layer, 1}));
				}

		const FRHITextureSubresourceRange Range{ERHITextureAspect::Stencil, 1, 2, 1, 2};
		std::vector<uint32> StorageOrder;
		ASSERT_TRUE(Handle->EnumerateSubresources(Range, [&](uint32 SubresourceIndex) {
			StorageOrder.push_back(SubresourceIndex);
			return true;
		}));
		EXPECT_EQ(StorageOrder, (std::vector<uint32>{13, 14, 16, 17}));
		RDGTest::AddPass(Graph, "ReadStencil", ERDGPassType::Graphics,
			RDGTest::FTexture{{Handle, Range, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		Graph.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Backend.TextureBatches.size(), 2u);
		constexpr auto DepthWrite = ERHIAccess::DepthStencilReadWrite;
		constexpr auto Sample = ERHIAccess::GraphicsShaderRead;
		EXPECT_EQ(Backend.TextureBatches[0], (std::vector<FRHITransitionInfo>{{Texture.GetReference(), Range, DepthWrite, Sample}}));
		EXPECT_EQ(Backend.TextureBatches[1], (std::vector<FRHITransitionInfo>{{Texture.GetReference(), Range, Sample, DepthWrite}}));
		const auto Capture = Graph.Capture();
		ASSERT_EQ(Capture.Parameters.size(), 1u);
		EXPECT_EQ(Capture.Parameters[0].TextureRange, Range);
		const auto Initial = Graph.GetPasses().front().Barriers.GetTextureTransitions();
		ASSERT_EQ(Initial.size(), 1u);
		EXPECT_EQ(Initial.front().Range, Range);
		const auto Final = Graph.GetFinalBarriers().GetTextureTransitions();
		ASSERT_EQ(Final.size(), 1u);
		EXPECT_EQ(Final.front().Range, Range);
		ExpectCapturedBarriersMatchPlan(Graph);
	}

	TEST_F(FRDGTests, MergesOnlySharedTextureMipsOnTheSameQueue)
	{
		const auto Graphics = ERHIAccess::GraphicsShaderRead;
		const auto Compute = ERHIAccess::ComputeShaderRead;
		auto Texture = MakeGraphTexture("Shared", 2);
		for (bool bAsync : {false, true})
		{
			SCOPED_TRACE(bAsync);
			FRDGBuilder Graph;
			Graph.Configure({.bEnableAsyncCompute = bAsync});
			Graph.BeginCapture();
			const auto Handle = Graph.RegisterExternalTexture(Texture, "Shared", ERHIAccess::TransferWrite, Graphics);
			RDGTest::AddPass(Graph, "ReadBoth", ERDGPassType::Graphics,
				RDGTest::FTexture{{Handle, {ERHITextureAspect::Color, 0, 2, 0, 1}, ERDGUse::Read, Graphics}});
			RDGTest::AddPass(Graph, "Unrelated", ERDGPassType::Copy, RDGTest::FEmpty{});
			const auto Reader = RDGTest::AddPass(Graph, "ReadFirst", ERDGPassType::Compute,
				RDGTest::FTexture{{Handle, WholeColor(), ERDGUse::Read, Compute}});
			Graph.SetPassAsyncComputeEligible(Reader);
			const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
			ASSERT_TRUE(Result) << Result.error();
			const auto Passes = Graph.GetPasses();
			ASSERT_EQ(Passes.size(), 3u);
			const auto First = Passes[0].Barriers.GetTextureTransitions();
			ASSERT_EQ(First.size(), bAsync ? 1u : 2u);
			EXPECT_EQ(First[0].RequiredAfter, bAsync ? Graphics : Graphics | Compute);
			EXPECT_EQ(First.back().RequiredAfter, Graphics);
			EXPECT_EQ(Passes[2].Barriers.GetTextureTransitions().size(), bAsync ? 1u : 0u);
			const auto Capture = Graph.Capture();
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 2u);
			EXPECT_EQ(Fields.front().Access, Graphics);
			EXPECT_EQ(Fields.back().Access, Compute);
			ASSERT_FALSE(Capture.Transitions.empty());
			EXPECT_EQ(Capture.Transitions.front().After, First[0].RequiredAfter);
			// Widening only mip zero splits the first range, offsetting the saved read barrier.
			EXPECT_EQ(Capture.Statistics.TextureTransitions, 3u);
			ASSERT_EQ(Graph.GetFinalBarriers().GetTextureTransitions().size(), 1u);
			EXPECT_EQ(Graph.GetFinalBarriers().GetTextureTransitions()[0].RequiredAfter, Graphics);
		}
	}

	TEST_F(FRDGTests, BufferReadChainsEndAtWritesAndRestartIndependently)
	{
		FRDGBuilder Graph;
		Graph.Configure({.Budget = {.MaxBufferTransitions = 5}});
		Graph.BeginCapture();
		const auto Buffer = Graph.CreateBuffer(FRDGBufferDesc{.Buffer = FRHIBufferDesc{64, 4,
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::VertexBuffer}}, "Buffer");
		const auto Graphics = ERHIAccess::GraphicsShaderRead;
		const auto Compute = ERHIAccess::ComputeShaderRead;
		const auto Vertex = ERHIAccess::VertexBufferRead;
		const auto Write = ERHIAccess::ComputeShaderReadWrite;
		for (const auto Access : {Write, Graphics, Compute, Compute, Write, Write, Vertex, Graphics})
		{
			RDGTest::AddPass(Graph, "Access", Access == Write || Access == Compute ? ERDGPassType::Compute : ERDGPassType::Graphics,
				RDGTest::FBuffer{{Buffer, 0, 64, Access == Write ? ERDGUse::Write : ERDGUse::Read, Access, Access == Write}});
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_TRUE(Result) << Result.error();
		const auto Passes = Graph.GetPasses();
		ASSERT_EQ(Passes.size(), 8u);
		const auto Barriers = [&](uint32 Index) { return Passes[Index].Barriers.GetBufferTransitions(); };
		ASSERT_EQ(Barriers(1).size(), 1u);
		EXPECT_EQ(Barriers(1)[0].RequiredAfter, Graphics | Compute);
		EXPECT_TRUE(Barriers(2).empty());
		EXPECT_TRUE(Barriers(3).empty());
		ASSERT_EQ(Barriers(4).size(), 1u);
		EXPECT_EQ(Barriers(4)[0].ExpectedBefore, Graphics | Compute);
		ASSERT_EQ(Barriers(5).size(), 1u);
		ASSERT_EQ(Barriers(6).size(), 1u);
		EXPECT_EQ(Barriers(6)[0].RequiredAfter, Vertex | Graphics);
		EXPECT_TRUE(Barriers(7).empty());
		const auto Capture = Graph.Capture();
		EXPECT_EQ(Capture.Statistics.BufferTransitions, 5u);
	}

	TEST_F(FRDGTests, CompilesStableHazardOrderAndExactTextureTransitions)
	{
		auto Texture = MakeGraphTexture("SceneColor");
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto SceneColor = CreateTestTexture(Builder, "SceneColor", Texture, ERHIAccess::GraphicsShaderRead);
		RDGTest::AddPass(Builder, "Independent", ERDGPassType::Copy, RDGTest::FEmpty{});
		RDGTest::AddPass(Builder, "Produce", ERDGPassType::Graphics,
			RDGTest::FClearColor{{SceneColor, WholeColor()}});
		RDGTest::AddPass(Builder, "Consume", ERDGPassType::Compute,
			RDGTest::FTexture{{SceneColor, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead}});

		FTestRDGAllocator Allocator;
		Allocator.TextureOverrides.emplace(0, Texture);

		Builder.Execute(GetCommandList(), &Allocator);

		ExpectCapturedBarriersMatchPlan(Builder);

		ASSERT_EQ(Builder.GetPasses().size(), 3u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Independent");
		EXPECT_EQ(Builder.GetPasses()[1].Name, "Produce");
		EXPECT_EQ(Builder.GetPasses()[2].Name, "Consume");
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.Dependencies.size(), 1u);
		EXPECT_EQ(Snapshot.Dependencies[0],
			(FRDGDependency{1, 2, "SceneColor"}));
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
		Builder.BeginCapture();
		const auto Work = CreateTestBuffer(Builder, "Work", Buffer);
		RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
			RDGTest::FBuffer{{Work, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		RDGTest::AddPass(Builder, "Read", ERDGPassType::Copy,
			RDGTest::FBuffer{{Work, 0, 64, ERDGUse::Read, ERHIAccess::TransferRead}});
		RDGTest::AddPass(Builder, "Rewrite", ERDGPassType::Compute,
			RDGTest::FBuffer{{Work, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});

		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.Dependencies.size(), 2u);
		EXPECT_EQ(Snapshot.Dependencies[0], (FRDGDependency{0, 1, "Work"}));
		EXPECT_EQ(Snapshot.Dependencies[1], (FRDGDependency{0, 2, "Work"}));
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
			Builder.BeginCapture();
			const auto Buffer = Builder.CreateBuffer({.Buffer =
				FRHIBufferCreateDesc::Create("Work", 64, 4,
					EBufferUsageFlags::UnorderedAccess)}, "Work");
			const auto Texture = CreateTestTexture(Builder, "Image",
				MakeGraphTexture("Image", 2));
			const FRHITextureSubresourceRange Mip{ERHITextureAspect::Color, 1, 1, 0, 1};
			const auto Write = RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
				RDGTest::FBufferTexture{
					{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
					{Texture, WholeColor(2), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			RDGTest::AddPass(Builder, "Consume", ERDGPassType::Compute,
				RDGTest::FBufferTexture{
					{Buffer, 16, 16, NextUse, ERHIAccess::ComputeShaderReadWrite},
					{Texture, Mip, NextUse, ERHIAccess::ComputeShaderReadWrite}});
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
		Builder.BeginCapture();
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Read", 64, 4, EBufferUsageFlags::UnorderedAccess));
		const auto Input = Builder.RegisterExternalBuffer(Buffer, "Read",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Read"),
			"ReadTexture", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		for (const char* Name : {"ReadA", "ReadB"})
		{
			const auto Pass = RDGTest::AddPass(Builder, Name, ERDGPassType::Compute,
				RDGTest::FBufferTexture{
					{Input, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead},
					{Texture, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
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
		Builder.BeginCapture();
		const auto Physical = MakeGraphTexture("ManagedRead");
		const auto Texture = Builder.RegisterExternalTexture(Physical,
			"ManagedRead", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		RDGTest::AddPass(Builder, "ManagedRead", ERDGPassType::Graphics,
			RDGTest::FManagedRead{{Texture, WholeColor()}});
		// The internal transition must not consume the one-barrier budget needed at exit.
		Builder.Configure({.Budget = {.MaxTextureTransitions = 1}});
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		Builder.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Backend.TextureBatches.size(), 1u);
		EXPECT_EQ(Backend.TextureBatches.front(), (std::vector<FRHITransitionInfo>{
			{Physical.GetReference(), WholeColor(), ERHIAccess::TransferRead, ERHIAccess::GraphicsShaderRead}}));
		EXPECT_TRUE(Builder.IsCaptureEnabled());
		EXPECT_TRUE(Builder.GetPasses()[0].Barriers.GetTextureTransitions().empty());
		ASSERT_EQ(Builder.GetFinalBarriers().GetTextureTransitions().size(), 1u);
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Transitions.size(), 1u);
		EXPECT_TRUE(Capture.Transitions[0].bFinal);
		EXPECT_EQ(Capture.Transitions[0].Before, ERHIAccess::TransferRead);
		ASSERT_EQ(Capture.Parameters.size(), 1u);
		EXPECT_TRUE(Capture.Parameters[0].bPassManagedTransition);
		EXPECT_EQ(Capture.Parameters[0].ResultAccess, ERHIAccess::TransferRead);
		EXPECT_EQ(Capture.Statistics.TextureTransitions, 1u);
		ExpectCapturedBarriersMatchPlan(Builder);
		EXPECT_EQ(Builder.Capture().Transitions.size(), Capture.Transitions.size());
	}

	TEST_F(FRDGTests, AttachmentLoadSynchronizesSameStateWrites)
	{
		FRDGBuilder Builder;
		const auto Texture = CreateTestTexture(Builder, "Color", MakeGraphTexture("Color"));
		RDGTest::AddPass(Builder, "Clear", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Texture, WholeColor()}});
		RDGTest::AddPass(Builder, "Load", ERDGPassType::Graphics,
			RDGTest::FLoadColor{{Texture, WholeColor()}});
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_TRUE(Builder.GetPasses()[0].Barriers.GetTextureTransitions()[0].bDiscardContents);
		const auto& Transitions = Builder.GetPasses()[1].Barriers.GetTextureTransitions();
		ASSERT_EQ(Transitions.size(), 1u);
		EXPECT_EQ(Transitions[0], (FRDGTextureTransition{0, WholeColor(),
			ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::ColorAttachmentReadWrite}));
	}

	TEST_F(FRDGTests, ReorderedPassResourcesGrantDirectAccessAfterAViewOfTheSameTexture)
	{
		struct FInputs
		{
			std::array<FRDGTextureSRVRef, 2> Views{};
			FRDGTextureAccess Direct;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{
					MakeRDGComputeTextureSRVMetadata<FInputs, decltype(Views)>("Views", offsetof(FInputs, Views)),
					MakeRDGTextureAccessMetadata<FInputs, decltype(Direct)>("Direct", offsetof(FInputs, Direct))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FInputs>("ReorderedInputs", Members);
				return &Metadata;
			}
		};
		FRDGBuilder Graph;
		const auto A = Graph.RegisterExternalTexture(MakeGraphTexture("A"), "A",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto B = Graph.RegisterExternalTexture(MakeGraphTexture("B"), "B",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto ViewA = Graph.CreateSRV(A, WholeColor());
		const auto ViewB = Graph.CreateSRV(B, WholeColor());
		uint32 Executed = 0;
		for (bool Reverse : {false, true})
		{
			auto P = Graph.AllocParameters<FInputs>();
			P->Views = Reverse ? std::array{ViewB, ViewA} : std::array{ViewA, ViewB};
			P->Direct = {Reverse ? B : A, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead};
			Graph.MarkPassRoot(Graph.AddPass(Reverse ? "BA" : "AB", ERDGPassType::Compute, P,
				[&Executed](FRHICommandListImmediate&, const FInputs& Inputs) {
					EXPECT_NE(Inputs.Direct.Texture->GetRHI(), nullptr);
					++Executed;
				}));
		}
		Graph.Execute(GetCommandList());
		EXPECT_EQ(Executed, 2u);
	}

	TEST_F(FRDGTests, DeclaringOnlyAViewDoesNotGrantDirectParentAccess)
	{
		struct FInputs
		{
			FRDGTextureSRVRef View = nullptr;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{
					MakeRDGComputeTextureSRVMetadata<FInputs, decltype(View)>("View", offsetof(FInputs, View))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FInputs>("FInputs", Members);
				return &Metadata;
			}
		};
		FRDGBuilder Graph;
		const auto Texture = Graph.RegisterExternalTexture(MakeGraphTexture("Parent"), "Parent",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		auto P = Graph.AllocParameters<FInputs>();
		P->View = Graph.CreateSRV(Texture, WholeColor());
		Graph.AddPass("ViewOnly", ERDGPassType::Compute, P,
			[Texture](FRHICommandListImmediate&, const FInputs&) { Texture->GetRHI(); });
		EXPECT_DEATH(static_cast<void>(Graph.Execute(GetCommandList())), "undeclared texture");
	}

	TEST_F(FRDGTests, ReadbackRejectsAnUndeclaredRangeOfTheSameBuffer)
	{
		auto Native = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Source", 64, 4, EBufferUsageFlags::SourceCopy));
		FRDGBuilder Graph;
		const auto Buffer = Graph.RegisterExternalBuffer(Native, "Source", ERHIAccess::TransferRead, ERHIAccess::TransferRead);
		auto Parameters = Graph.AllocParameters<FRDGBufferReadbackParameters>();
		Parameters->Source = RDGCopySource({Buffer, 16, 8});
		Graph.AddPass("Readback", ERDGPassType::Copy, Parameters,
			[](FRHICommandListImmediate& Commands, const FRDGBufferReadbackParameters& P) {
				auto Source = P.Source;
				Source.Offset += 4;
				FRHIGPUBufferReadback Request;
				EnqueueRDGBufferReadback(Commands, Source, Request);
			});
		EXPECT_DEATH(static_cast<void>(Graph.Execute(GetCommandList())), "exceeds its declared transfer read");
	}

	TEST_F(FRDGTests, GraphReferencesSurviveDeclarationGrowth)
	{
		const auto CheckReference = []<typename Handle>(Handle Registered) {
			EXPECT_FALSE(static_cast<bool>(Handle{}));
			EXPECT_TRUE(static_cast<bool>(Registered));
		};
		FRDGBuilder Graph;
		const auto Texture = CreateTestTexture(Graph, "Texture", MakeGraphTexture("Texture"));
		const FRDGBufferDesc BufferDesc{.Buffer = FRHIBufferDesc{64, 4, EBufferUsageFlags::UnorderedAccess}};
		const auto SRV = Graph.CreateSRV(Texture, WholeColor());
		const auto UAV = Graph.CreateUAV(Texture, WholeColor());
		const auto Buffer = Graph.CreateBuffer(BufferDesc, "Buffer");
		EXPECT_DEATH(Buffer->GetRHI(), "outside pass recording");
		EXPECT_DEATH(Graph.CreateSRV(Buffer, 2, 12), "Invalid RDG storage buffer view");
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
		CheckReference(RDGTest::AddPass(Graph, "Pass", ERDGPassType::Compute, RDGTest::FEmpty{}));

	}

	TEST_F(FRDGTests, ResourceUseSlicesPreserveInterleavedUsesAndEmptyResources)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		CreateTestWordBuffer(Builder, "UnusedFirst");
		const auto A = CreateTestWordBuffer(Builder, "A");
		CreateTestWordBuffer(Builder, "UnusedMiddle");
		const auto B = CreateTestWordBuffer(Builder, "B");
		CreateTestWordBuffer(Builder, "UnusedLast");
		RDGTest::AddPass(Builder, "First", ERDGPassType::Compute,
			RDGTest::FWritePair{
				{B, 0, 4},
				{A, 0, 4}});
		RDGTest::AddPass(Builder, "Empty", ERDGPassType::Compute, RDGTest::FEmpty{});
		const auto Last = RDGTest::AddPass(Builder, "Last", ERDGPassType::Compute,
			RDGTest::FReadPair{
				{A, 0, 4},
				{B, 0, 4}});
		Builder.MarkPassRoot(Last);
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder).has_value());
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Capture.Passes.size(), 2u);
		EXPECT_EQ(Capture.Passes[0].DeclarationIndex, 0u);
		EXPECT_EQ(Capture.Passes[1].DeclarationIndex, 2u);
		ASSERT_EQ(Capture.Dependencies.size(), 1u);
		EXPECT_EQ(Capture.Dependencies[0].ResourceName, "A");
		ASSERT_EQ(Capture.ResourceLifetimes.size(), 5u);
		for (uint32 Index = 0; Index < 5; ++Index)
			EXPECT_EQ(Capture.ResourceLifetimes[Index].IsCulled(), Index % 2 == 0);
		ASSERT_EQ(Fields.size(), 4u);
		const uint32 ExpectedResources[] = {3, 1, 1, 3};
		for (size_t Index = 0; Index < Fields.size(); ++Index)
		{
			EXPECT_EQ(Fields[Index].ResourceId, ExpectedResources[Index]);
		}
	}

	TEST_F(FRDGTests, DeclarationOrderRetainsSharedProducersOnce)
	{
		for (bool bCull : {false, true})
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			Builder.Configure({.bEnablePassCulling = bCull});
			const auto Texture = CreateTestTexture(Builder, "Texture", MakeGraphTexture("Texture"));
			const auto Word = CreateTestWordBuffer(Builder, "Value");
			RDGTest::AddPass(Builder, "First", ERDGPassType::Compute,
				RDGTest::FTextureAndSignal{
					{Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
					{Word, 0, 4}});
			RDGTest::AddPass(Builder, "Unused", ERDGPassType::Compute, RDGTest::FEmpty{});
			const auto Second = RDGTest::AddPass(Builder, "Second", ERDGPassType::Compute,
				RDGTest::FTextureAndWait{
					{Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
					{Word, 0, 4}});
			// Both resources contribute the same producer.
			const auto Left = RDGTest::AddPass(Builder, "Left", ERDGPassType::Compute, RDGTest::FEmpty{});
			const auto Right = RDGTest::AddPass(Builder, "Right", ERDGPassType::Compute, RDGTest::FEmpty{});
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
			const auto Snapshot = Builder.Capture();
			const auto& Edges = Snapshot.Dependencies;
			ASSERT_EQ(Edges.size(), 4u);
			const auto Shared = std::ranges::find_if(Edges, [](const FRDGDependency& Edge) {
				return Edge.BeforePass == 0 && Edge.AfterPass == 2;
			});
			ASSERT_NE(Shared, Edges.end());
			EXPECT_TRUE(Shared->ResourceName.has_value());
		}
	}

	TEST_F(FRDGTests, ExplicitDependencyCannotRepairReadBeforeProducer)
	{
		FRDGBuilder Builder;
		const auto Word = CreateTestWordBuffer(Builder, "Word");
		const auto Read = RDGTest::AddPass(Builder, "Read", ERDGPassType::Compute,
			RDGTest::FWordBufferRead{{Word, 0, 4}});
		const auto Write = RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
			RDGTest::FWordBufferWrite{{Word, 0, 4}});
		Builder.AddPassDependency(Read, Write);
		EXPECT_TRUE(FRDGBuilderTestAccessor::Compile(Builder).error().contains("resource producer missing"));
		EXPECT_TRUE(Builder.GetPasses().empty());
	}

	TEST_F(FRDGTests, DeclarationOrderScalesAcrossIndependentPassesAndSparseChains)
	{
		const auto CheckOrder = [](uint32 Count, bool bCull, bool bChain, bool bRoot, uint32 Expected) {
			SCOPED_TRACE(std::format("passes={} cull={} chain={} root={}", Count, bCull, bChain, bRoot));
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = bCull});
			FRDGPassHandle Previous;
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				const auto Pass = RDGTest::AddPass(Builder, "Pass" + std::to_string(Index), ERDGPassType::Compute, RDGTest::FEmpty{});
				if (bChain && Index != 0) Builder.AddPassDependency(Previous, Pass);
				Previous = Pass;
			}
			if (bRoot) Builder.MarkPassRoot(Previous);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			ASSERT_EQ(Builder.GetPasses().size(), Expected);
			for (uint32 Index = 0; Index < Expected; ++Index)
				EXPECT_EQ(Builder.GetPasses()[Index].DeclarationIndex, bCull && !bChain ? Count - 1 : Index);
		};
		CheckOrder(128, false, false, false, 128);
		CheckOrder(128, true, false, true, 1);
		CheckOrder(128, true, true, false, 0);
		CheckOrder(8192, true, true, true, 8192);
	}

	TEST_F(FRDGTests, ValidatesDependencyHandlesBeforeCulling)
	{
		for (bool bInvalidConsumer : {false, true})
			for (bool bForeign : {false, true})
			{
				FRDGBuilder Owner;
				const auto Foreign = RDGTest::AddPass(Owner, "Foreign", ERDGPassType::Compute, RDGTest::FEmpty{});
				FRDGBuilder Builder;
				Builder.Configure({.bEnablePassCulling = true});
				const auto Local = RDGTest::AddPass(Builder, "Local", ERDGPassType::Compute, RDGTest::FEmpty{});
				const auto Invalid = bForeign ? Foreign : FRDGPassHandle{};
				EXPECT_DEATH(Builder.AddPassDependency(bInvalidConsumer ? Local : Invalid,
					bInvalidConsumer ? Invalid : Local), bInvalidConsumer ? "consumer handle invalid" : "producer handle invalid");
			}
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto First = RDGTest::AddPass(Builder, "First", ERDGPassType::Compute, RDGTest::FEmpty{});
		const auto Second = RDGTest::AddPass(Builder, "Second", ERDGPassType::Compute, RDGTest::FEmpty{});
		Builder.AddPassDependency(First, Second);
		EXPECT_DEATH(Builder.AddPassDependency(First, First), "dependency not forward");
		EXPECT_DEATH(Builder.AddPassDependency(Second, First), "dependency not forward");
	}

	TEST_F(FRDGTests, RejectsTextureAspectsOutsideResourceFormat)
	{
		auto Texture = MakeGraphTexture("ColorOnly");
		FRDGBuilder Builder;
		const auto Resource = CreateTestTexture(Builder, "ColorOnly", Texture);
		EXPECT_DEATH(RDGTest::AddPass(Builder, "InvalidAspects", ERDGPassType::Compute,
			RDGTest::FTexture{{Resource, {ERHITextureAspect::Color | ERHITextureAspect::Depth, 0, 1, 0, 1}, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}), "texture range invalid");
	}

	TEST_F(FRDGTests, NormalizesDisjointAndPartiallyOverlappingSubresources)
	{
		auto Texture = MakeGraphTexture("MipChain", 4);
		FRDGBuilder Builder;
		const auto Chain = CreateTestTexture(Builder, "MipChain", Texture);
		RDGTest::AddPass(Builder, "Mip0", ERDGPassType::Compute,
			RDGTest::FTexture{{Chain, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		RDGTest::AddPass(Builder, "Mip1", ERDGPassType::Compute,
			RDGTest::FTexture{{Chain, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		auto Disjoint = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Disjoint.has_value()) << Disjoint.error();
		EXPECT_EQ(Builder.GetStatistics().Dependencies, 0u);

		FRDGBuilder Partial;
		const auto PartialChain = CreateTestTexture(Partial, "MipChain", Texture);
		RDGTest::AddPass(Partial, "Whole", ERDGPassType::Compute,
			RDGTest::FTexture{{PartialChain, WholeColor(4), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		RDGTest::AddPass(Partial, "OneMip", ERDGPassType::Compute,
			RDGTest::FTexture{{PartialChain, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		auto Overlap = FRDGBuilderTestAccessor::Compile(Partial);
		ASSERT_TRUE(Overlap.has_value()) << Overlap.error();
		ASSERT_EQ(Partial.GetStatistics().Dependencies, 1u);

		EXPECT_EQ(Partial.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Partial.GetPasses()[1].Barriers.GetTextureTransitions().size(), 1u);
	}

	TEST_F(FRDGTests, CoalescesTextureLayersAndMipsWithoutChangingCapturedSubresources)
	{
		for (const bool bAsync : {false, true})
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			Builder.Configure({.bEnableAsyncCompute = bAsync});
			auto Desc = DescribeGraphTexture(*MakeGraphTexture("Array", 5));
			Desc.Texture.ArraySize = 6;
			const auto Texture = Builder.CreateTexture(Desc, "Array");
			const FRHITextureSubresourceRange Whole{ERHITextureAspect::Color, 0, 5, 0, 6};
			const auto Write = RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, Whole, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			Builder.SetPassAsyncComputeEligible(Write);
			const auto Read = RDGTest::AddPass(Builder, "Read", ERDGPassType::Graphics,
				RDGTest::FTexture{{Texture, Whole, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			EXPECT_EQ(Builder.GetStatistics().TextureTransitions, 2u);
			EXPECT_EQ(Builder.GetStatistics().TextureTransitionSubresources, 60u);
			for (const auto& Pass : Builder.GetPasses())
			{
				ASSERT_EQ(Pass.Barriers.GetTextureTransitions().size(), 1u);
				EXPECT_EQ(Pass.Barriers.GetTextureTransitions()[0].Range, Whole);
			}
			ExpectCapturedBarriersMatchPlan(Builder);
		}
	}

	TEST_F(FRDGTests, LateIndirectReadSharesWholeBufferStateAndKeepsFieldRanges)
	{
		FRDGBuilder Graph;
		Graph.BeginCapture();
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::UnorderedAccess)}, "Arguments");
		RDGTest::AddPass(Graph, "Produce", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		RDGTest::AddPass(Graph, "Inspect", ERDGPassType::Compute, RDGTest::FBufferPair{
			{Buffer, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead},
			{Buffer, 16, 16, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		RDGTest::AddPass(Graph, "Dispatch", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 32, 16, ERDGUse::Read, ERHIAccess::IndirectArgumentRead}});

		const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Graph.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Capture.Parameters.size(), 4u);
		ASSERT_EQ(Fields.size(), 4u);
		EXPECT_EQ(Fields[1].BufferSize, 64u);
		EXPECT_EQ(Fields[2].BufferOffset, 16u);
		EXPECT_EQ(Fields[2].BufferSize, 16u);
		EXPECT_EQ(Fields.back().Access, ERHIAccess::IndirectArgumentRead);
		const auto Inspect = Graph.GetPasses()[1].Barriers.GetBufferTransitions();
		ASSERT_EQ(Inspect.size(), 1u);
		EXPECT_EQ(Inspect[0].Offset, 0u);
		EXPECT_EQ(Inspect[0].Size, 64u);
		EXPECT_EQ(Inspect[0].RequiredAfter, ERHIAccess::ComputeShaderRead | ERHIAccess::IndirectArgumentRead);
		EXPECT_TRUE(Graph.GetPasses()[2].Barriers.GetBufferTransitions().empty());
		ExpectCapturedBarriersMatchPlan(Graph);
	}

	TEST_F(FRDGTests, MixedBufferReadsMergeIntoOneWholeBufferState)
	{
		FRDGBuilder Graph;
		Graph.BeginCapture();
		Graph.Configure({.Budget = {.MaxSubresources = 1}});
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::UnorderedAccess)}, "Arguments");
		RDGTest::AddPass(Graph, "Produce", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		constexpr auto Shader = ERHIAccess::ComputeShaderRead;
		constexpr auto Indirect = ERHIAccess::IndirectArgumentRead;
		RDGTest::AddPass(Graph, "Inspect", ERDGPassType::Compute, RDGTest::FBufferRanges{
			{Buffer, 32, 16, ERDGUse::Read, Shader},
			{Buffer, 0, 16, ERDGUse::Read, Shader},
			{Buffer, 8, 48, ERDGUse::Read, Indirect}});
		const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Barriers = Graph.GetPasses()[1].Barriers.GetBufferTransitions();
		ASSERT_EQ(Barriers.size(), 1u);
		EXPECT_EQ(Barriers[0].Offset, 0u);
		EXPECT_EQ(Barriers[0].Size, 64u);
		EXPECT_EQ(Barriers[0].RequiredAfter, Shader | Indirect);
		const auto Capture = Graph.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 4u);
		EXPECT_EQ(Fields[3].BufferOffset, 8u);
		EXPECT_EQ(Fields[3].BufferSize, 48u);
		ExpectCapturedBarriersMatchPlan(Graph);
	}

	TEST_F(FRDGTests, TypedPassStatesKeepDisjointRangesAndBufferLifetimesIndependent)
	{
		FRDGBuilder Graph;
		Graph.BeginCapture();
		Graph.Configure({.bEnablePassCulling = true, .bEnableTransientAliasing = true});
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::UnorderedAccess)}, "Buffer");
		const auto Texture = CreateTestTexture(Graph, "Texture", MakeGraphTexture("Texture", 2));
		const auto Ready = CreateTestWordBuffer(Graph, "Ready");
		auto Outputs = Graph.AllocParameters<RDGTest::FTypedStateWrites>();
		Outputs->Writes.Buffer1 = {Buffer, 32, 32, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Writes.Texture1 = {Texture, {ERHITextureAspect::Color, 1, 1, 0, 1},
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Writes.Buffer2 = {Buffer, 0, 32, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Writes.Texture2 = {Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Ready = {Ready, 0, 4};
		Graph.AddPass("Produce", ERDGPassType::Compute, Outputs, [](FRHICommandListImmediate&) {});
		Graph.MarkPassRoot(RDGTest::AddPass(Graph, "Wait", ERDGPassType::Compute, RDGTest::FWordBufferRead{{Ready, 0, 4}}));

		const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Graph.Capture();
		ASSERT_EQ(Capture.Passes.size(), 2u);
		ASSERT_EQ(Capture.ResourceLifetimes.size(), 3u);
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			EXPECT_FALSE(Capture.ResourceLifetimes[Index].IsCulled());
			EXPECT_EQ(Capture.ResourceLifetimes[Index].FirstPass, 0u);
			EXPECT_EQ(Capture.ResourceLifetimes[Index].LastPass, Index == 2 ? 1u : 0u);
		}
		ExpectCapturedBarriersMatchPlan(Graph);
	}

	TEST_F(FRDGTests, CoalescesPerPassTextureBarriersAcrossResourcesAndSubresources)
	{
		for (const uint32 Mips : {1u, 3u})
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			const auto A = CreateTestTexture(Builder, "A", MakeGraphTexture("A", Mips));
			const auto B = CreateTestTexture(Builder, "B", MakeGraphTexture("B", Mips));
			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
				EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource)}, "Buffer");
			for (uint32 Index = 0; Index < 3; ++Index)
			{
				const auto Pass = RDGTest::AddPass(Builder, std::to_string(Index), ERDGPassType::Compute,
					RDGTest::FMixedResources{
						{A, WholeColor(Mips), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
						{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
						{B, WholeColor(Mips), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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
			Builder.BeginCapture();
			Builder.Configure({.bEnableAsyncCompute = bAsync});
			auto Desc = DescribeGraphTexture(*MakeGraphTexture("Array", 2));
			Desc.Texture.ArraySize = 2;
			const auto Texture = Builder.CreateTexture(Desc, "Array");
			for (uint32 Layer = 0; Layer < 2; ++Layer)
			{
				const auto Write = RDGTest::AddPass(Builder, "Write" + std::to_string(Layer), ERDGPassType::Compute,
					RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, 0, 2, Layer, 1}, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				if (Layer == 1) Builder.SetPassAsyncComputeEligible(Write);
			}
			const auto Read = RDGTest::AddPass(Builder, "Read", ERDGPassType::Graphics,
				RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, 0, 2, 0, 2}, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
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
		for (const bool bAsyncRead : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnableAsyncCompute = true});
			const auto Target = CreateTestTexture(Builder, "Discarded", Texture);
			RDGTest::AddPass(Builder, "Clear", ERDGPassType::Graphics,
				RDGTest::FDiscardColor{{Target, WholeColor()}});
			const auto Read = RDGTest::AddPass(Builder, "Read", ERDGPassType::Compute,
				RDGTest::FTexture{{Target, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
			if (bAsyncRead) Builder.SetPassAsyncComputeEligible(Read);
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_FALSE(Result.has_value());
			EXPECT_TRUE(Result.error().contains("resource producer missing"));
		}
	}

	TEST_F(FRDGTests, AsyncOverwriteAfterDiscardedStoreOrdersOnlyRetainedWrites)
	{
		for (const bool bKeepAttachment : {false, true})
		{
			SCOPED_TRACE(bKeepAttachment);
			FRDGBuilder Graph;
			Graph.Configure({.bEnablePassCulling = true, .bEnableAsyncCompute = true});
			const auto Texture = CreateTestTexture(Graph, "Discarded", MakeGraphTexture("Discarded"));
			const auto Attachment = RDGTest::AddPass(Graph, "DiscardStore", ERDGPassType::Graphics,
				RDGTest::FDiscardColor{{Texture, WholeColor()}});
			if (bKeepAttachment) Graph.MarkPassRoot(Attachment);
			const auto Overwrite = RDGTest::AddPass(Graph, "Overwrite", ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			Graph.SetPassAsyncComputeEligible(Overwrite);
			Graph.MarkPassRoot(Overwrite);
			const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			const auto Passes = Graph.GetPasses();
			ASSERT_EQ(Passes.size(), bKeepAttachment ? 2u : 1u);
			EXPECT_EQ(Passes.back().Name, "Overwrite");
			const auto& Plan = Graph.GetExecutionPlan();
			ASSERT_GE(Plan.Batches.size(), Passes.size());
			const auto& Consumer = Plan.Batches[bKeepAttachment ? 1 : 0];
			EXPECT_EQ(Consumer.Queue, ERDGQueueAssignment::AsyncCompute);
			if (bKeepAttachment)
			{
				EXPECT_EQ(Passes.front().Name, "DiscardStore");
				const auto& Producer = Plan.Batches.front();
				EXPECT_EQ(Producer.Queue, ERDGQueueAssignment::Graphics);
				EXPECT_TRUE(std::ranges::contains(Consumer.Predecessors, Producer.Id));
				EXPECT_TRUE(std::ranges::any_of(Plan.Handoffs, [&](const auto& Handoff) {
					return Handoff.Consumer == Consumer.Id && Handoff.bTexture
						&& Handoff.SourceQueue == Producer.Queue
						&& std::ranges::contains(Handoff.GetProducers(), Producer.Id);
				}));
			}
		}
	}

	TEST_F(FRDGTests, PreservesExternalInitialAndFinalStates)
	{
		auto Texture = MakeGraphTexture("Imported");
		FRDGBuilder Builder;
		const auto External = Builder.RegisterExternalTexture(Texture, "External", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Compute = RDGTest::AddPass(Builder, "Compute", ERDGPassType::Compute,
			RDGTest::FTexture{{External, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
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
		RDGTest::AddPass(Builder, "Load", ERDGPassType::Graphics,
			RDGTest::FLoadColor{{Target, WholeColor()}});
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		EXPECT_FALSE(Result.has_value());
		EXPECT_TRUE(Result.error().contains("resource producer missing"));
	}

	TEST_F(FRDGTests, DependenciesAreDeterministic)
	{
		auto CompileFixture = [] {
			FRDGBuilder Builder;
			Builder.BeginCapture();
			PopulateRDGSyntheticCompileGraph(Builder);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			EXPECT_TRUE(Result.has_value()) << Result.error();
			return Builder.Capture();
		};
		const auto First = CompileFixture();
		const auto Second = CompileFixture();
		ASSERT_TRUE(First.bCompiled && Second.bCompiled);
		EXPECT_EQ(First.Dependencies, Second.Dependencies);
		ASSERT_EQ(First.Dependencies.size(), 127u);
		for (uint32 Index = 0; Index < First.Dependencies.size(); ++Index)
			EXPECT_EQ(First.Dependencies[Index], (FRDGDependency{Index, Index + 1, "Fixture"}));
	}

	TEST_F(FRDGTests, SubmissionPlanCompactsCulledPassesAndSurvivesRecording)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		FRDGExecutionPlan DuringRecording;
		Builder.Configure({.bEnablePassCulling = true});

		RDGTest::AddPass(Builder, "Culled", ERDGPassType::Graphics, RDGTest::FEmpty{});
		const auto Producer = RDGTest::AddPass(Builder, "Producer", ERDGPassType::Compute,
			RDGTest::FEmpty{},
			[&](FRHICommandListImmediate&) {
				DuringRecording = Builder.GetExecutionPlan();
			});
		const auto Consumer = RDGTest::AddPass(Builder, "Consumer", ERDGPassType::Graphics,
			RDGTest::FEmpty{});
		Builder.AddPassDependency(Producer, Consumer);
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
			EXPECT_EQ(Dependency.Cause, ERDGSubmissionDependencyCause::QueueOrder);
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
				const auto Dead = RDGTest::AddPass(Builder, "Dead", ERDGPassType::Compute, RDGTest::FEmpty{});
				Builder.SetPassAsyncComputeEligible(Dead);
				const auto G0 = RDGTest::AddPass(Builder, "G0", ERDGPassType::Graphics, RDGTest::FEmpty{});
				const auto C0 = RDGTest::AddPass(Builder, "C0", ERDGPassType::Compute, RDGTest::FEmpty{});
				const auto G1 = RDGTest::AddPass(Builder, "IneligibleCompute", ERDGPassType::Compute, RDGTest::FEmpty{});
				const auto C1 = RDGTest::AddPass(Builder, "C1", ERDGPassType::Compute, RDGTest::FEmpty{});
				for (auto Pass : {G0, C0, G1, C1}) Builder.MarkPassRoot(Pass);
				Builder.SetPassAsyncComputeEligible(C0);
				Builder.SetPassAsyncComputeEligible(C1);
				Builder.AddPassDependency(G0, C0);
				ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder).has_value());
				const auto& Plan = Builder.GetExecutionPlan();
				ASSERT_FALSE(Plan.Batches.empty());
				const auto& End = Plan.Batches.back();
				ASSERT_EQ(End.Type, ERDGSubmissionBatchType::Epilogue);
				const auto Graphics0 = SubmissionForPass(Plan, 0);
				const auto Compute0 = SubmissionForPass(Plan, 1);
				const auto Graphics1 = SubmissionForPass(Plan, 2);
				const auto Compute1 = SubmissionForPass(Plan, 3);
				const auto ComputeQueue = bEnabled ? ERDGQueueAssignment::AsyncCompute : ERDGQueueAssignment::Graphics;
				EXPECT_EQ(Plan.Batches.at(Graphics0.Index).Queue, ERDGQueueAssignment::Graphics);
				EXPECT_EQ(Plan.Batches.at(Graphics1.Index).Queue, ERDGQueueAssignment::Graphics);
				EXPECT_EQ(Plan.Batches.at(Compute0.Index).Queue, ComputeQueue);
				EXPECT_EQ(Plan.Batches.at(Compute1.Index).Queue, ComputeQueue);
				EXPECT_TRUE(HasSubmissionEdge(Plan, Graphics0, Compute0));
				EXPECT_TRUE(HasSubmissionEdge(Plan, Compute1, End.Id));
				if (bEnabled)
				{
					EXPECT_TRUE(HasSubmissionEdge(Plan, Graphics0, Graphics1));
					EXPECT_TRUE(HasSubmissionEdge(Plan, Compute0, Compute1));
					EXPECT_TRUE(HasSubmissionEdge(Plan, Graphics1, End.Id));
					EXPECT_FALSE(HasSubmissionEdge(Plan, Compute0, Graphics1));
					EXPECT_FALSE(HasSubmissionEdge(Plan, Graphics1, Compute1));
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
			const auto Foreign = RDGTest::AddPass(Other, "Same", ERDGPassType::Compute, RDGTest::FEmpty{});
			const auto Culled = RDGTest::AddPass(Graph, "Same", ERDGPassType::Compute, RDGTest::FEmpty{});
			RDGTest::FBuffer GraphicsInputs{};
			if (bNeedsSerialAllocator)
			{
				const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)}, "Temporary");
				GraphicsInputs.Buffer = {Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
			}
			const auto Graphics = RDGTest::AddPass(Graph, "Same", ERDGPassType::Compute, GraphicsInputs);
			auto Params = Graph.AllocParameters<RDGTest::FEmpty>();
			const auto Compute = Graph.AddPass("Same", ERDGPassType::Compute, Params,
				[bNeedsSerialAllocator](FRHICommandListImmediate& Commands) {
					EXPECT_EQ(Commands.GetPipeline(), bNeedsSerialAllocator ? ERHIPipeline::Graphics : ERHIPipeline::AsyncCompute);
				});
			Graph.MarkPassRoot(Graphics);
			Graph.MarkPassRoot(Compute);
			Graph.SetPassAsyncComputeEligible(Compute);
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
		Builder.BeginCapture();
		Builder.Configure({.bEnableAsyncCompute = true});
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource)}, "Shared");
		for (uint32 Index = 0; Index < 5; ++Index)
		{
			const bool bWrite = Index == 0 || Index == 4;
			const auto Pass = RDGTest::AddPass(Builder, std::to_string(Index), ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, 64, bWrite ? ERDGUse::Write : ERDGUse::Read, bWrite ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::ComputeShaderRead, bWrite}});
			if (Index == 2) Builder.SetPassAsyncComputeEligible(Pass);
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto& Plan = Builder.GetExecutionPlan();
		const auto Handoff = std::ranges::find_if(Plan.Handoffs, [](const auto& Item) { return Item.ConsumerPass == 4; });
		ASSERT_NE(Handoff, Plan.Handoffs.end());
		EXPECT_TRUE(std::ranges::equal(Handoff->GetProducers(), (std::vector<FRDGSubmissionId>{{3}, {2}})));
		EXPECT_TRUE(std::ranges::any_of(Plan.Dependencies, [](const auto& Edge) {
			return Edge.Before.Index == 2 && Edge.After.Index == 4 && Edge.Cause == ERDGSubmissionDependencyCause::ResourceHandoff;
		}));
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, PhysicalQueueSelectionLowersEachResolvedHandoffOnce)
	{
		struct FTransfer final : FRHIQueueTransfer
		{
			explicit FTransfer(const FRHIQueueTransferDesc& Desc) : FRHIQueueTransfer(Desc.Source, Desc.Destination) {}
		};
		struct FTestRHI final : FSplitBarrierTestRHI
		{
			using FSplitBarrierTestRHI::FSplitBarrierTestRHI;
			std::vector<FRHITransitionInfo> Transfers;
			auto RHICreateQueueTransfer(const FRHIQueueTransferDesc& Desc) -> std::shared_ptr<FRHIQueueTransfer> override
			{
				EXPECT_NE(Desc.Source, Desc.Destination);
				EXPECT_TRUE(Desc.Textures.empty());
				Transfers.insert(Transfers.end(), Desc.Buffers.begin(), Desc.Buffers.end());
				return std::make_shared<FTransfer>(Desc);
			}
		};
		struct FContext final : FBarrierRecordingContext
		{
			std::shared_ptr<FRHIQueueTransfer> Released;
			auto RHIGetQueueContext(FRHIQueueId) -> IRHICommandContext* override { return this; }
			auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc&) -> void override {}
			auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef&) -> void override {}
			auto RHIReleaseQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override
			{
				EXPECT_FALSE(Released);
				Released = Transfer;
				BarrierOperations.emplace_back("Release");
			}
			auto RHIAcquireQueueOwnership(const std::shared_ptr<FRHIQueueTransfer>& Transfer) -> void override
			{
				EXPECT_EQ(Released, Transfer);
				Released.reset();
				BarrierOperations.emplace_back("Acquire");
			}
		};
		for (bool Independent : {false, true})
		{
			FTestRHI RHI(true, Independent);
			TGuardValue Override(GDynamicRHI, static_cast<FDynamicRHI*>(&RHI));
			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Graph;
			Graph.Configure({.bEnableAsyncCompute = true});
			const auto Physical = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
				"Transfer", 64, 4, EBufferUsageFlags::SourceCopy | EBufferUsageFlags::ShaderResource));
			constexpr auto Copy = ERHIAccess::TransferRead;
			constexpr auto Read = ERHIAccess::ComputeShaderRead;
			const auto Buffer = Graph.RegisterExternalBuffer(Physical, "Transfer", Copy, Copy);
			const auto Pass = RDGTest::AddPass(Graph, "Read", ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 16, 16, ERDGUse::Read, Read}});
			Graph.SetPassAsyncComputeEligible(Pass);
			Graph.Execute(Executor.GetImmediateCommandList());
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			ASSERT_TRUE(Graph.GetPassQueueInfo(Pass));
			EXPECT_EQ(Graph.GetPassQueueInfo(Pass)->bUsesIndependentCompute, Independent);
			const std::vector<FRHITransitionInfo> Expected{
				{Physical.GetReference(), 0, 64, Copy, Read}, {Physical.GetReference(), 0, 64, Read, Copy}};
			if (Independent)
			{
				EXPECT_EQ(RHI.Transfers, Expected);
				EXPECT_TRUE(Backend.BufferBatches.empty());
				EXPECT_EQ(Backend.BarrierOperations, (std::vector<std::string>{"Release", "Acquire", "Release", "Acquire"}));
			}
			else
			{
				EXPECT_TRUE(RHI.Transfers.empty());
				EXPECT_EQ(Backend.BufferBatches, (std::vector<std::vector<FRHITransitionInfo>>{{Expected[0]}, {Expected[1]}}));
				EXPECT_EQ(Backend.BarrierOperations, (std::vector<std::string>{"FullBuffer", "BeginSplit", "EndSplit", "FullBuffer"}));
			}
		}
	}

	TEST_F(FRDGTests, EqualAccessQueueHandoffsIncludeInitialAndFinalGraphicsOwnership)
	{
		for (bool bEnabled : {false, true})
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			Builder.Configure({.bEnableAsyncCompute = bEnabled});
			const auto Physical = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
				"Input", 64, 4, EBufferUsageFlags::ShaderResource));
			const auto Buffer = Builder.RegisterExternalBuffer(Physical, "Input",
				ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
			const auto Pass = RDGTest::AddPass(Builder, "Read", ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
			Builder.SetPassAsyncComputeEligible(Pass);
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
		for (uint32 Index = 0; Index < 19; ++Index)
			RDGTest::AddPass(Builder, std::to_string(Index), ERDGPassType::Graphics, RDGTest::FEmpty{},
				[&, Index](FRHICommandListImmediate&) { Recorded.push_back(Index); });
		Builder.Execute(GetCommandList());
		const auto& Plan = Builder.GetExecutionPlan();
		ASSERT_FALSE(Plan.Batches.empty());
		EXPECT_EQ(Plan.Batches.front().NumPasses, 1u);
		EXPECT_EQ(Plan.Batches.back().Type, ERDGSubmissionBatchType::Epilogue);
		uint32 Next = 0;
		for (const auto& Batch : Plan.Batches)
		{
			if (Batch.Type == ERDGSubmissionBatchType::Epilogue) continue;
			EXPECT_EQ(Batch.Type, ERDGSubmissionBatchType::Ordinary);
			EXPECT_EQ(Batch.FirstPass, Next);
			EXPECT_GT(Batch.NumPasses, 0u);
			EXPECT_LE(Batch.NumPasses, 8u);
			Next += Batch.NumPasses;
		}
		EXPECT_EQ(Next, Recorded.size());
		EXPECT_TRUE(std::ranges::equal(Recorded, std::views::iota(0u, 19u)));
	}

	TEST_F(FRDGTests, FirstLiveCrossPipelineConsumerWaitsForLatestProducer)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true, .bEnableAsyncCompute = true});
		const auto Early = RDGTest::AddPass(Builder, "Early", ERDGPassType::Graphics, RDGTest::FEmpty{});
		const auto Late = RDGTest::AddPass(Builder, "Late", ERDGPassType::Graphics, RDGTest::FEmpty{});
		const auto AddConsumer = [&](const char* Name) {
			const auto Pass = RDGTest::AddPass(Builder, Name, ERDGPassType::Compute, RDGTest::FEmpty{});
			Builder.SetPassAsyncComputeEligible(Pass);
			Builder.AddPassDependency(Late, Pass);
			return Pass;
		};
		AddConsumer("Culled");
		const auto First = AddConsumer("First");
		Builder.AddPassDependency(Early, First);
		Builder.MarkPassRoot(First);
		Builder.MarkPassRoot(AddConsumer("Second"));
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
		const auto& Plan = Builder.GetExecutionPlan();
		const auto Scheduled = Builder.GetPasses();
		ASSERT_EQ(Scheduled.size(), 4u);
		EXPECT_EQ(Scheduled[2].Name, "First");
		EXPECT_EQ(Scheduled[3].Name, "Second");
		const auto& Consumer = Plan.Batches.at(SubmissionForPass(Plan, 2).Index);
		EXPECT_EQ(Consumer.Queue, ERDGQueueAssignment::AsyncCompute);
		EXPECT_EQ(Plan.Batches.at(SubmissionForPass(Plan, 3).Index).Queue, ERDGQueueAssignment::AsyncCompute);
		EXPECT_EQ(Consumer.Predecessors, (std::vector{SubmissionForPass(Plan, 1)}));
		EXPECT_EQ(Builder.GetStatistics().Dependencies, 3u);
	}

	TEST_F(FRDGTests, SubmissionBatchingPreservesCrossQueueForkAndLateJoin)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnableAsyncCompute = true});
		std::array<FRDGPassHandle, 6> Passes;
		for (uint32 Index = 0; Index < Passes.size(); ++Index)
			Passes[Index] = RDGTest::AddPass(Builder, std::to_string(Index), Index == 2 ? ERDGPassType::Compute : ERDGPassType::Graphics, RDGTest::FEmpty{});
		Builder.SetPassAsyncComputeEligible(Passes[2]);
		Builder.AddPassDependency(Passes[0], Passes[2]);
		Builder.AddPassDependency(Passes[2], Passes[4]);
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
		const auto& Plan = Builder.GetExecutionPlan();
		ASSERT_FALSE(Plan.Batches.empty());
		ASSERT_EQ(Plan.Batches.back().Type, ERDGSubmissionBatchType::Epilogue);
		const auto Compute = SubmissionForPass(Plan, 2);
		EXPECT_EQ(Plan.Batches.at(Compute.Index).Queue, ERDGQueueAssignment::AsyncCompute);
		EXPECT_TRUE(HasSubmissionEdge(Plan, SubmissionForPass(Plan, 0), Compute));
		EXPECT_TRUE(HasSubmissionEdge(Plan, Compute, SubmissionForPass(Plan, 4)));
		EXPECT_TRUE(HasSubmissionEdge(Plan, Compute, Plan.Batches.back().Id));
		EXPECT_FALSE(HasSubmissionEdge(Plan, SubmissionForPass(Plan, 1), Compute));
		EXPECT_FALSE(HasSubmissionEdge(Plan, Compute, SubmissionForPass(Plan, 3)));
	}

	TEST_F(FRDGTests, GroupedPassBarriersKeepConsumerLocationsAndAvoidSelfWaits)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		RDGTest::AddPass(Builder, "EarlyDispatch", ERDGPassType::Graphics, RDGTest::FEmpty{});
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
			EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource)}, "Grouped");
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			RDGTest::AddPass(Builder, std::to_string(Index), ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, 64, Index == 1 ? ERDGUse::Read : ERDGUse::Write, Index == 1 ? ERHIAccess::ComputeShaderRead : ERHIAccess::ComputeShaderReadWrite, Index == 0}});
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
			const auto Pass = RDGTest::AddPass(bForeign ? Other : Builder, "Invalid", bForeign ? ERDGPassType::Compute : ERDGPassType::Graphics, RDGTest::FEmpty{});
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
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const auto Physical = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Imported", 64, 4, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::UnorderedAccess));
		const auto Buffer = Builder.RegisterExternalBuffer(Physical, "Imported",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Output"), "Output",
			ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		const auto Read = RDGTest::AddPass(Builder, "ReadOnly", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		for (auto Name : {"Write", "Overwrite"})
		{
			const auto Write = RDGTest::AddPass(Builder, Name, ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		}
		RDGTest::AddPass(Builder, "Output", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Texture, WholeColor()}});
		RDGTest::AddPass(Builder, "Overlay", ERDGPassType::Graphics,
			RDGTest::FLoadColor{{Texture, WholeColor()}});
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result) << Result.error();
		const auto Snapshot = Builder.Capture();
		const auto& Decisions = Snapshot.CullingDecisions;
		ASSERT_EQ(Decisions.size(), 5u);
		EXPECT_TRUE(Decisions.front().bCulled);
		for (const auto& Decision : std::span(Decisions).subspan(1))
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
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const auto Retained = CreateTestBuffer(Builder, "Retained", RetainedBuffer);
		const auto Culled = CreateTestBuffer(Builder, "Culled", CulledBuffer);
		RDGTest::AddPass(Builder, "Produce", ERDGPassType::Compute,
			RDGTest::FBuffer{{Retained, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		const auto Consume = RDGTest::AddPass(Builder, "Present", ERDGPassType::Compute,
			RDGTest::FBuffer{{Retained, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		Builder.MarkPassRoot(Consume, "present");
		RDGTest::AddPass(Builder, "Unused", ERDGPassType::Compute,
			RDGTest::FBuffer{{Culled, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});

		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 2u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Produce");
		EXPECT_EQ(Builder.GetPasses()[1].Name, "Present");
		const auto Snapshot = Builder.Capture();
		EXPECT_EQ(Snapshot.Statistics.Dependencies, Snapshot.Dependencies.size());
		ASSERT_EQ(Snapshot.ResourceLifetimes.size(), 2u);
		EXPECT_EQ(Snapshot.ResourceLifetimes[0].FirstPass, 0u);
		EXPECT_EQ(Snapshot.ResourceLifetimes[0].LastPass, 1u);
		EXPECT_FALSE(Snapshot.ResourceLifetimes[0].IsCulled());
		EXPECT_TRUE(Snapshot.ResourceLifetimes[1].IsCulled());
		ASSERT_EQ(Snapshot.CullingDecisions.size(), 3u);
		EXPECT_FALSE(Snapshot.CullingDecisions[0].bCulled);
		EXPECT_EQ(Snapshot.CullingDecisions[0].Reason, "producer dependency");
		EXPECT_EQ(Snapshot.CullingDecisions[1].Reason, "present");
		EXPECT_TRUE(Snapshot.CullingDecisions[2].bCulled);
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
		Graph.BeginCapture();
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

		const auto NoGPUCommands = [](FRHICommandListImmediate&, const auto&) {};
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
		const auto Snapshot = Graph.Capture();
		ASSERT_EQ(Snapshot.ResourceLifetimes.size(), 1u);
		const auto& Dependencies = Snapshot.Dependencies;
		ASSERT_EQ(Dependencies.size(), 1u);
		EXPECT_EQ(Graph.GetPasses()[Dependencies[0].BeforePass].Name, "WriteMip0");
		EXPECT_EQ(Graph.GetPasses()[Dependencies[0].AfterPass].Name, "ReadMip0");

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
		Graph.BeginCapture();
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
		Graph.AddPass("Unused", ERDGPassType::Compute, Unused, [](FRHICommandList&, const FInputs&) {
			ADD_FAILURE() << "Culled pass recorded";
		});
		std::array<FRHITextureView*, 2> SharedViews{};
		std::array<bool, 2> DetachedRecorders{};
		for (uint32 I = 0; I < 2; ++I)
		{
			auto Inputs = Graph.AllocParameters<FInputs>();
			Inputs->Views = {Shared, PerPass[I]};
			auto Pass = Graph.AddPass(I == 0 ? "First" : "Second", ERDGPassType::Compute, Inputs,
				[&, I](FRHICommandList& Commands, const FInputs& P) {
					DetachedRecorders[I] = &Commands != &Executor.GetImmediateCommandList();
					SharedViews[I] = P.Views[0]->GetRHI();
					ASSERT_TRUE(SharedViews[I]);
					EXPECT_EQ(SharedViews[I]->GetDesc().Range.Aspects, ERHITextureAspect::Depth);
					auto* View = P.Views[1]->GetRHI();
					ASSERT_TRUE(View);
					EXPECT_EQ(View->GetDesc().Range, PerPass[I]->Range);
					EXPECT_EQ(View->GetDesc().Usage, ERHITextureViewUsage::Sampled);
					EXPECT_EQ(P.Views[1]->GetParentRHI(), View->GetTexture());
					EXPECT_FALSE(PerPass[1 - I]->GetParentRHI());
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
		EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), 0u);
	}

	TEST_F(FRDGTests, CanonicalizesEquivalentExternalIdentity)
	{
		auto Texture = MakeGraphTexture("Shared");
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"SharedBuffer", 64, 4, EBufferUsageFlags::UnorderedAccess
		));
		FRDGBuilder Builder;
		Builder.BeginCapture();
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
		EXPECT_RDG_CHECK(RDGTest::AddPass(Domain, "Copy", ERDGPassType::Copy,
			RDGTest::FTexture{{External, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead}}), "pass access incompatible");
	}

	TEST_F(FRDGTests, DiscardAndDontCareStorePreserveRetainedTextureAccess)
	{
		auto Texture = MakeGraphTexture("DiscardSync");
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Target = Builder.RegisterExternalTexture(Texture, "DiscardSync",
			ERHIAccess::ComputeShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Read = RDGTest::AddPass(Builder, "Read", ERDGPassType::Compute,
			RDGTest::FTexture{{Target, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		Builder.MarkPassRoot(Read, "read effect");
		const auto Clear = RDGTest::AddPass(Builder, "Clear", ERDGPassType::Graphics,
			RDGTest::FDiscardColor{{Target, WholeColor()}});
		Builder.MarkPassRoot(Clear, "write effect");
		const auto Rewrite = RDGTest::AddPass(Builder, "Rewrite", ERDGPassType::Compute,
			RDGTest::FTexture{{Target, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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

	TEST_F(FRDGTests, DiscardWriteRetainsOverwrittenProducer)
	{
		auto Texture = MakeGraphTexture("Versioned");
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const auto Resource = CreateTestTexture(Builder, "Versioned", Texture);
		RDGTest::AddPass(Builder, "Old", ERDGPassType::Compute,
			RDGTest::FTexture{{Resource, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		RDGTest::AddPass(Builder, "Replacement", ERDGPassType::Compute,
			RDGTest::FTexture{{Resource, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		const auto Consume = RDGTest::AddPass(Builder, "Consume", ERDGPassType::Compute,
			RDGTest::FTexture{{Resource, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		Builder.MarkPassRoot(Consume, "output");
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 3u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Old");
		const auto Snapshot = Builder.Capture();
		EXPECT_FALSE(Snapshot.CullingDecisions[0].bCulled);
	}

	TEST_F(FRDGTests, RetainedLogicalResourcesPublishExactPreparationCapture)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		FRDGBufferDesc Desc{
			.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)};
		const auto Retained = Builder.CreateBuffer(Desc, "Retained");
		const auto Culled = Builder.CreateBuffer(Desc, "Culled");
		const auto Produce = RDGTest::AddPass(Builder, "Produce", ERDGPassType::Compute,
			RDGTest::FBuffer{{Retained, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		Builder.MarkPassRoot(Produce, "effect");
		RDGTest::AddPass(Builder, "Unused", ERDGPassType::Compute,
			RDGTest::FBuffer{{Culled, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Capture.Resources.size(), 2u);
		EXPECT_EQ(Capture.Resources[0].Preparation, "requested");
		EXPECT_EQ(Capture.Resources[1].Preparation, "culled");
		ASSERT_EQ(Fields.size(), 2u);
		EXPECT_EQ(Fields[1].ResourceId, 1u);
	}

	TEST_F(FRDGTests, PassResourceViewRejectsUndeclaredLookup)
	{
		auto DeclaredTexture = MakeGraphTexture("Declared");
		auto HiddenTexture = MakeGraphTexture("Hidden");
		FRDGBuilder Builder;
		const auto Declared = Builder.RegisterExternalTexture(DeclaredTexture, "Declared", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Hidden = Builder.RegisterExternalTexture(HiddenTexture, "Hidden", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		RDGTest::AddPass(Builder, "Pass", ERDGPassType::Graphics,
			RDGTest::FTexture{{Declared, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead}},
			[=](FRHICommandListImmediate&) {
				Hidden->GetRHI();
			});

		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
			"undeclared texture");
	}

	TEST_F(FRDGTests, AttachmentWriteDrivesFollowingTransition)
	{
		auto Texture = MakeGraphTexture("Color");
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Target = CreateTestTexture(Builder, "Color", Texture);
		RDGTest::AddPass(Builder, "Render", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Target, WholeColor()}});
		RDGTest::AddPass(Builder, "Consume", ERDGPassType::Compute,
			RDGTest::FTexture{{Target, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ExpectCapturedBarriersMatchPlan(Builder);
		ASSERT_EQ(Builder.GetPasses()[0].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_TRUE(Builder.GetPasses()[0].Barriers.GetTextureTransitions()[0].bDiscardContents);
		ASSERT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions()[0].ExpectedBefore,
			ERHIAccess::ColorAttachmentReadWrite);
		EXPECT_EQ(Builder.Capture().Transitions.size(), 2u);
	}

	TEST_F(FRDGTests, RDGAllocationIsDescriptorDrivenAndExtractionIsTransactional)
	{
		FTextureRHIRef FirstExtraction;
		FTextureRHIRef SecondExtraction;
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const FRDGTextureDesc Desc{
			.Texture = FRHITextureCreateDesc::Create2D(
				"DiagnosticOnly", 16, 16, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::ShaderResource)};
		const auto First = Builder.CreateTexture(Desc, "Renamed.First");
		const auto Second = Builder.CreateTexture(Desc, "Renamed.Second");
		RDGTest::AddPass(Builder, "First", ERDGPassType::Graphics,
			RDGTest::FClearColor{{First, WholeColor()}});
		RDGTest::AddPass(Builder, "Second", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Second, WholeColor()}});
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
		const auto Graphics = RDGTest::AddPass(Builder, "Graphics", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Texture, WholeColor()}});
		const auto Compute = RDGTest::AddPass(Builder, "Compute", ERDGPassType::Compute,
			RDGTest::FBufferPair{
				{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
				{Transient, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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
			const auto Output = Index == 0 ? A : Index == 1 ? B : C;
			RDGTest::AddPass(Builder, "Compute", ERDGPassType::Compute,
				RDGTest::FBufferPair{
					{Output, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
					{Index == 1 ? A : nullptr, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead}},
				[&, Index](FRHICommandListImmediate&) {
					Events.push_back(std::format("pass{}", Index));
				});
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
		RDGTest::AddPass(Builder, "Write", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Texture, WholeColor()}},
			[&](FRHICommandListImmediate&) {
				throw std::runtime_error("unexpected recording");
			});
		Builder.QueueTextureExtraction(Texture, &Destination,
			ERHIAccess::GraphicsShaderRead);

		FTestRDGAllocator Allocator;
		Allocator.bFail = true;

		EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "allocation failed");
	}

	TEST_F(FRDGTests, ExternalRegistrationRetainsPhysicalResource)
	{
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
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
			RDGTest::AddPass(Builder, "Read", ERDGPassType::Graphics,
				RDGTest::FTexture{{External, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});

			Builder.Execute(Executor.GetImmediateCommandList());
			ASSERT_TRUE(Builder.HasCompiledPlan());
			EXPECT_GT(Texture.GetRefCount(), InitialReferences);
		}
		// Even without a layout change the queued publication owns the texture.
		EXPECT_EQ(Texture.GetRefCount(), InitialReferences + 1);
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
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
		Builder.BeginCapture();
		const auto External = Builder.RegisterExternalTexture(ExternalTexture,
			"External", ERHIAccess::GraphicsShaderRead,
			ERHIAccess::GraphicsShaderRead);
		const auto Allocated = CreateTestTexture(Builder, "Allocated", AllocatedTexture, ERHIAccess::GraphicsShaderRead);
		RDGTest::AddPass(Builder, "Read", ERDGPassType::Graphics,
			RDGTest::FTextureAndTarget{
				{External, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead},
				{Allocated, WholeColor()}});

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
				if (Mode == 1)
					RDGTest::AddPass(Builder, "Partial", ERDGPassType::Graphics, RDGTest::FClearColor{{Texture, WholeColor()}});
				if (Mode == 2)
					for (uint32 Mip = 0; Mip < 2; ++Mip)
						RDGTest::AddPass(Builder, "Discard", ERDGPassType::Graphics,
							RDGTest::FDiscardColor{{Texture, {ERHITextureAspect::Color, Mip, 1, 0, 1}}});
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
				Builder.BeginCapture();
				if (bFail) Builder.Configure({.Budget = {.MaxBufferTransitions = 1}});
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "Output");
				const auto Write = RDGTest::AddPass(Builder, "RDG.Export", ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				RDGTest::AddPass(Builder, "RDG.Export.Output", ERDGPassType::Compute, RDGTest::FEmpty{});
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
				EXPECT_EQ(Capture.Passes.front().ParameterStructName, "FBuffer");
				EXPECT_EQ(Capture.Passes[1].ParameterStructName, "FEmpty");
				EXPECT_TRUE(Capture.Passes.back().ParameterStructName.empty());
				ASSERT_EQ(Capture.CullingDecisions.size(), 3u);
				EXPECT_EQ(Capture.CullingDecisions.back().Reason, "graph output");
				EXPECT_EQ(PresentFields(Capture).size(), 1u);
				EXPECT_EQ(Capture.Transitions.size(), 2u);
			}
		}
	}

	TEST_F(FRDGTests, BufferExtractionRequiresAProducer)
	{
		for (bool Cull : {false, true})
			for (uint64 WrittenSize : {0u, 32u, 64u})
			{
				FRDGBuilder Builder;
				Builder.BeginCapture();
				Builder.Configure({.bEnablePassCulling = Cull});
				FBufferRHIRef Destination;
				const auto Buffer = Builder.CreateBuffer(FRDGBufferDesc{
					.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)},
					"Output");
				Builder.QueueBufferExtraction(Buffer, &Destination,
					ERHIAccess::ComputeShaderReadWrite);
				if (WrittenSize != 0)
				{
					RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, WrittenSize, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				}

				FTestRDGAllocator Allocator;

				if (WrittenSize != 0)
				{
					Builder.Execute(GetCommandList(), &Allocator);
					EXPECT_EQ(Builder.GetPasses().back().Name, "RDG.Export");
					const auto Snapshot = Builder.Capture();
					EXPECT_EQ(Snapshot.ResourceLifetimes[0].LastPass, 1u);
					EXPECT_EQ(Snapshot.Dependencies.size(), 1u);
					EXPECT_TRUE(Destination);
				}
				else
					EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "resource producer missing");
			}
	}

	TEST_F(FRDGTests, PartialBufferWritesRetainPriorProducersAcrossGapsAtExport)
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
					const auto Write = RDGTest::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, Ranges[Index].first, Ranges[Index].second, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				}
				FBufferRHIRef Destination;
				Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
				const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
				ASSERT_TRUE(Result.has_value()) << Result.error();
				EXPECT_EQ(Builder.GetPasses().size(), bCloseGap ? 4u : 3u);
			}
	}

	TEST_F(FRDGTests, BufferReadsRequireAnEarlierProducerRegardlessOfBindingRange)
	{
		for (const bool bInitialize : {false, true})
			for (const uint64 ReadOffset : {0u, 8u, 16u})
			{
				FRDGBuilder Builder;
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "PartialInput");
				if (bInitialize)
				{
					RDGTest::AddPass(Builder, "Initialize", ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				}
				RDGTest::AddPass(Builder, "Mixed", ERDGPassType::Compute,
					RDGTest::FBufferPair{
						{Buffer, 32, 32, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
						{Buffer, ReadOffset, 16, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
				const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
				EXPECT_EQ(Result.has_value(), bInitialize) << (Result ? "success" : Result.error());
				if (!Result.has_value()) EXPECT_TRUE(Result.error().contains("resource producer missing"));
			}
	}

	TEST_F(FRDGTests, SamePassDiscardWritesCanInitializeDisjointBufferRanges)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "Output");
		const auto Write = RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
			RDGTest::FBufferPair{
				{Buffer, 0, 32, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
				{Buffer, 32, 32, ERDGUse::ReadWrite, ERHIAccess::ComputeShaderReadWrite, true}});
		FBufferRHIRef Destination;
		Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		EXPECT_EQ(Builder.GetPasses().size(), 2u);
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, FullAndPartialBufferOverwritesRetainTheProducer)
	{
		for (const uint64 WrittenSize : {32u, 64u})
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			Builder.Configure({.bEnablePassCulling = true});
			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
			RDGTest::AddPass(Builder, "First", ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			RDGTest::AddPass(Builder, "Overwrite", ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, WrittenSize, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			FBufferRHIRef Destination;
			Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			ASSERT_EQ(Builder.GetPasses().size(), 3u);
			EXPECT_EQ(Builder.GetPasses()[0].Name, "First");
			const auto Snapshot = Builder.Capture();
			ASSERT_FALSE(Snapshot.Dependencies.empty());
			EXPECT_EQ(Snapshot.Dependencies[0], (FRDGDependency{0, 1, "Buffer"}));
			ExpectCapturedBarriersMatchPlan(Builder);
		}
	}

	TEST_F(FRDGTests, GraphicsReadUsesOnlyTheAsyncOverwriteAsItsValueProducer)
	{
		FRDGBuilder Graph;
		Graph.BeginCapture();
		Graph.Configure({.bEnablePassCulling = true, .bEnableAsyncCompute = true});
		const auto Buffer = CreateTestWordBuffer(Graph, "Output");
		RDGTest::AddPass(Graph, "GraphicsWrite", ERDGPassType::Graphics,
			RDGTest::FBuffer{{Buffer, 0, 4, ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true}});
		const auto Overwrite = RDGTest::AddPass(Graph, "AsyncOverwrite", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 4, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		Graph.SetPassAsyncComputeEligible(Overwrite);
		const auto Read = RDGTest::AddPass(Graph, "GraphicsRead", ERDGPassType::Graphics,
			RDGTest::FBuffer{{Buffer, 0, 4, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
		Graph.MarkPassRoot(Read);

		const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Passes = Graph.GetPasses();
		ASSERT_EQ(Passes.size(), 3u);
		constexpr uint32 AsyncIndex = 1;
		EXPECT_EQ(Passes[AsyncIndex].Name, "AsyncOverwrite");
		EXPECT_EQ(Passes[AsyncIndex + 1].Name, "GraphicsRead");
		const auto Snapshot = Graph.Capture();
		const auto& Edges = Snapshot.Dependencies;
		ASSERT_EQ(Edges.size(), 2u);
		EXPECT_EQ(Edges.back().BeforePass, 1u);
		EXPECT_EQ(Edges.back().AfterPass, 2u);


		const auto& Batches = Graph.GetExecutionPlan().Batches;
		ASSERT_GT(Batches.size(), AsyncIndex + 1);
		EXPECT_EQ(Batches[AsyncIndex].Queue, ERDGQueueAssignment::AsyncCompute);
		EXPECT_EQ(Batches[AsyncIndex + 1].Queue, ERDGQueueAssignment::Graphics);
		EXPECT_TRUE(std::ranges::contains(Batches[AsyncIndex + 1].Predecessors, Batches[AsyncIndex].Id));
		EXPECT_EQ(Passes[0].Name, "GraphicsWrite");
		EXPECT_EQ(Edges.front().BeforePass, 0u);
		EXPECT_EQ(Edges.front().AfterPass, 1u);

		EXPECT_EQ(Batches[0].Queue, ERDGQueueAssignment::Graphics);
		EXPECT_TRUE(std::ranges::contains(Batches[AsyncIndex].Predecessors, Batches[0].Id));
	}

	TEST_F(FRDGTests, CrossPipelineOverwriteOrdersOnlyTheNewestReaderOfThePreviousValue)
	{
		FRDGBuilder Graph;
		Graph.BeginCapture();
		Graph.Configure({.bEnablePassCulling = false, .bEnableAsyncCompute = true});
		const auto Buffer = CreateTestWordBuffer(Graph, "Output");
		const RDGTest::FBuffer Write{{Buffer, 0, 4, ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true}};
		RDGTest::AddPass(Graph, "Initialize", ERDGPassType::Graphics, Write);
		for (const char* Name : {"Read1", "Read2"})
		{
			const auto Read = RDGTest::AddPass(Graph, Name, ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, 4, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
			Graph.SetPassAsyncComputeEligible(Read);
		}
		RDGTest::AddPass(Graph, "Overwrite", ERDGPassType::Graphics, Write);
		RDGTest::AddPass(Graph, "NextWrite", ERDGPassType::Graphics, Write);

		const auto Result = FRDGBuilderTestAccessor::Compile(Graph);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		std::vector<std::pair<uint32, uint32>> ReaderEdges;
		const auto Snapshot = Graph.Capture();
		for (const auto& Edge : Snapshot.Dependencies)
		{
			if (Edge.BeforePass != 1 && Edge.BeforePass != 2) continue;

			ReaderEdges.emplace_back(Edge.BeforePass, Edge.AfterPass);
		}
		EXPECT_EQ(ReaderEdges, (std::vector<std::pair<uint32, uint32>>{{2, 3}}));
	}

	TEST_F(FRDGTests, BufferExtractionConservativelyRetainsEarlierPartialProducers)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		CreateTestWordBuffer(Builder, "UnusedBeforeExport");
		FBufferRHIRef Destination;
		const auto Buffer = Builder.CreateBuffer(FRDGBufferDesc{
			.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)}, "Output");
		CreateTestWordBuffer(Builder, "UnusedAfterExport");
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			RDGTest::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, Index == 2 ? 32u : 0u, Index == 0 ? 64u : 32u, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		}
		Builder.QueueBufferExtraction(Buffer, &Destination, ERHIAccess::ComputeShaderRead);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 4u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Write0");
		EXPECT_EQ(Builder.GetPasses()[1].Name, "Write1");
		const auto Snapshot = Builder.Capture();
		EXPECT_EQ(Snapshot.ResourceLifetimes[1].LastPass, 3u);
		EXPECT_EQ(Snapshot.Dependencies.size(), 3u);
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 3u);
		for (const auto& Field : Fields) EXPECT_EQ(Field.ResourceId, 1u);
		EXPECT_EQ(Fields.back().PassDeclarationIndex, 2u);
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
			RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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
				Graph.BeginCapture();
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
					[&](FRHICommandListImmediate&, const FFirstLifetimeGraphParameters&) {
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
				const auto Capture = Graph.Capture();
				const auto Fields = PresentFields(Capture);
				EXPECT_TRUE(Fields.empty());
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
		bool bReleased = false;
		Allocator.OnRelease = [&](uint32) {
			if (OutTexture != PreviousTexture || OutBuffer != PreviousBuffer) throw std::runtime_error("early publication");
			if (std::exchange(bReleased, true)) throw std::runtime_error("double release");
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
		Builder.BeginCapture();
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
		const auto Snapshot = Builder.Capture();
		EXPECT_FALSE(Snapshot.ResourceLifetimes[0].IsCulled());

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
		const auto Write = RDGTest::AddPass(Producer, "CrossGraph.Write", ERDGPassType::Compute,
			RDGTest::FBuffer{{Output, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		Producer.SetPassAsyncComputeEligible(Write);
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
		const auto Read = RDGTest::AddPass(Consumer, "CrossGraph.Read", ERDGPassType::Compute,
			RDGTest::FBuffer{{Imported, 0, 64, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		Consumer.SetPassAsyncComputeEligible(Read);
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
		RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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
		RDGTest::AddPass(TextureBuilder, "TextureWrite", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Texture, WholeColor()}});

		FTestRDGAllocator TextureAllocator;
		TextureAllocator.TextureOverride = TextureBacking;

		EXPECT_DEATH(TextureBuilder.Execute(GetCommandList(), &TextureAllocator), "backing");

		auto BufferBacking = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"BufferBacking", 64, 4, EBufferUsageFlags::StructuredBuffer));
		FRDGBuilder BufferBuilder;
		const auto Buffer = BufferBuilder.CreateBuffer(FRDGBufferDesc{
				.Buffer = FRHIBufferDesc(
					64, 4, EBufferUsageFlags::UnorderedAccess)}, "LogicalBuffer");
		RDGTest::AddPass(BufferBuilder, "BufferWrite", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});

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
		RDGTest::AddPass(TextureBuilder, "TextureWrite", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Texture, WholeColor()}});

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
		RDGTest::AddPass(BufferBuilder, "BufferWrite", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});

		FTestRDGAllocator BufferAllocator;
		BufferAllocator.BufferOverride = BufferBacking;

		BufferBuilder.Execute(GetCommandList(), &BufferAllocator);
		ASSERT_TRUE(BufferBuilder.HasCompiledPlan());

	}

	TEST_F(FRDGTests, ExplicitEffectRootSurvivesWithoutResourceOutputs)
	{
		FRDGBuilder Builder;
		Builder.Configure({.bEnablePassCulling = true});
		const auto Timestamp = RDGTest::AddPass(Builder, "Timestamp", ERDGPassType::Graphics, RDGTest::FEmpty{});
		Builder.MarkPassRoot(Timestamp, "timestamp");
		RDGTest::AddPass(Builder, "Unused", ERDGPassType::Graphics, RDGTest::FEmpty{});
		auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 1u);
		EXPECT_EQ(Builder.GetPasses()[0].Name, "Timestamp");
	}

	TEST_F(FRDGTests, GBufferParameterizedDeclarationFreezesCompletePassShape)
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
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		std::array<FRDGTextureRef, 4> Colors{};
		const std::array Names{"Scene.GBuffer.Material", "Scene.GBuffer.Normals",
			"Scene.GBuffer.Surface", "Scene.GBuffer.Emissive"};
		for (uint32 Index = 0; Index < Colors.size(); ++Index)
			Colors[Index] = CreateTestTexture(Builder, Names[Index], ColorTextures[Index], ERHIAccess::GraphicsShaderRead);
		const auto Depth = CreateTestTexture(Builder, "Scene.Depth", DepthTexture, ERHIAccess::GraphicsShaderRead);
		uint32 CallbackCount = 0;
		auto Inputs = Builder.AllocParameters<RDGTest::FGBuffer>();
		for (uint32 Index = 0; Index < Colors.size(); ++Index)
			Inputs->Colors[Index] = {Colors[Index], WholeColor()};
		Inputs->Depth = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
		const auto Pass = Builder.AddPass("Scene.GBuffer",
			ERDGPassType::Graphics, Inputs,
			[&](FRHICommandListImmediate&) {
				for (const auto Color : Colors)
					EXPECT_NE(Color->GetRHI(), nullptr);
				EXPECT_EQ(Depth->GetRHI(), DepthTexture.GetReference());
				++CallbackCount;
			});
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
		EXPECT_EQ(Capture.Statistics.TextureTransitions, 10u);
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 5u);
		for (uint32 Index = 0; Index < Colors.size(); ++Index)
		{
			const auto& Use = Fields[Index];
			EXPECT_EQ(Use.ResourceId, Index);
			EXPECT_EQ(Use.Use, ERDGUse::ReadWrite);
			EXPECT_EQ(Use.Access, ERHIAccess::ColorAttachmentReadWrite);
			EXPECT_TRUE(Use.bDiscard);
			EXPECT_TRUE(Use.bStore);
		}
		EXPECT_EQ(Fields[4].ResourceId, 4u);
		EXPECT_EQ(Fields[4].Access, ERHIAccess::DepthStencilReadWrite);
		EXPECT_EQ(Fields[4].TextureRange.Aspects,
			ERHITextureAspect::Depth);
		ASSERT_EQ(Capture.Transitions.size(), 10u);
		for (uint32 Index = 0; Index < 5; ++Index)
		{
			const auto& Entry = Capture.Transitions[Index];
			const ERHIAccess AttachmentAccess = Index < 4
				? ERHIAccess::ColorAttachmentReadWrite
				: ERHIAccess::DepthStencilReadWrite;
			EXPECT_EQ(Entry.ResourceId, Index);
			EXPECT_EQ(Entry.PassIndex, 0u);
			EXPECT_EQ(Entry.Before, ERHIAccess::Discard);
			EXPECT_EQ(Entry.After, AttachmentAccess);
			EXPECT_FALSE(Entry.bFinal);
			const auto& Exit = Capture.Transitions[5 + Index];
			EXPECT_TRUE(Exit.bFinal);
			EXPECT_EQ(Exit.ResourceId, Index);
			EXPECT_EQ(Exit.Before, AttachmentAccess);
			EXPECT_EQ(Exit.After, ERHIAccess::GraphicsShaderRead);
		}
		ASSERT_EQ(Capture.ResourceLifetimes.size(), 5u);
		for (const auto& Lifetime : Capture.ResourceLifetimes)
		{
			EXPECT_EQ(Lifetime.FirstPass, 0u);
			EXPECT_EQ(Lifetime.LastPass, 0u);
			EXPECT_FALSE(Lifetime.IsCulled());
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
		RDGTest::AddPass(Builder, "Scene.GBuffer", ERDGPassType::Graphics,
			RDGTest::FClearColor{{Material, WholeColor()}},
			[&](FRHICommandListImmediate&) { throw std::runtime_error("unexpected recording"); });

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
		EXPECT_RDG_CHECK(RDGTest::AddPass(InvalidGraph, "", ERDGPassType::Compute, RDGTest::FEmpty{}), "pass name empty");

		FRDGBuilder NoAllocator;
		const auto Buffer = NoAllocator.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "NeedsAllocator");
		const auto Write = RDGTest::AddPass(NoAllocator, "Write", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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
				RDGTest::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute,
					RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, Index, 1, Index, 1}, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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
			Builder.BeginCapture();
			// Partial writes preserve the previous whole-buffer producer.
			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferCreateDesc::Create(
				"Sparse", Count * 16, 4, EBufferUsageFlags::UnorderedAccess)}, "Sparse");
			for (uint32 Index = Count; Index-- > 0;)
			{
				const auto Write = RDGTest::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, Index * 16, 8, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
				const auto Read = RDGTest::AddPass(Builder, "Read" + std::to_string(Index), ERDGPassType::Compute,
					RDGTest::FBuffer{{Buffer, Index * 16, 8, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
			}
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			const auto Capture = Builder.Capture();
			const auto Fields = PresentFields(Capture);
			// Per write/read pair: one producer edge for the read, plus one write-after-
			// write edge for the next partial write. No same-queue WAR edge exists.
			EXPECT_EQ(Capture.Dependencies.size(), 2 * Count - 1);
			ASSERT_EQ(Fields.size(), 2u * Count);
			EXPECT_EQ(Capture.Transitions.size(), 2u * Count);
			for (uint32 Index = 0; Index < Fields.size(); ++Index)
			{
				EXPECT_EQ(Fields[Index].BufferOffset, (Count - 1 - Index / 2) * 16u);
				EXPECT_EQ(Fields[Index].BufferSize, 8u);
			}
		}
	}

	TEST_F(FRDGTests, TextureUseIndexKeepsDepthAndStencilStatesSeparate)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Texture = CreateTestTexture(Builder, "DepthStencil",
			MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("DepthStencil", 64, 64,
				EPixelFormat::D24S8).SetFlags(ETextureCreateFlags::DepthStencilTargetable
					| ETextureCreateFlags::ShaderResource)));
		const auto Write = RDGTest::AddPass(Builder, "WriteBoth", ERDGPassType::Graphics,
			RDGTest::FTexture{{Texture, {ERHITextureAspect::Depth | ERHITextureAspect::Stencil, 0, 1, 0, 1}, ERDGUse::Write, ERHIAccess::DepthStencilReadWrite, true}});
		const auto Read = RDGTest::AddPass(Builder, "ReadStencil", ERDGPassType::Graphics,
			RDGTest::FTexture{{Texture, {ERHITextureAspect::Stencil, 0, 1, 0, 1}, ERDGUse::Read, ERHIAccess::GraphicsShaderRead}});
		RDGTest::AddPass(Builder, "OverwriteDepth", ERDGPassType::Graphics,
			RDGTest::FTexture{{Texture, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERDGUse::Write, ERHIAccess::DepthStencilReadWrite, true}});
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		EXPECT_EQ(Capture.Dependencies.size(), 2u);
		ASSERT_EQ(Fields.size(), 3u);
		const std::array Aspects{ERHITextureAspect::Depth | ERHITextureAspect::Stencil,
			ERHITextureAspect::Stencil, ERHITextureAspect::Depth};
		for (size_t Index = 0; Index < Aspects.size(); ++Index)
		{
			EXPECT_EQ(Fields[Index].TextureRange.Aspects, Aspects[Index]);
		}
		ASSERT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions().size(), 1u);
		EXPECT_EQ(Builder.GetPasses()[1].Barriers.GetTextureTransitions()[0].Range.Aspects, ERHITextureAspect::Stencil);
	}

	TEST_F(FRDGTests, SparseLayerAndMipUsesMaterializePerSubresource)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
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
				const auto Write = RDGTest::AddPass(Builder, "Write" + std::to_string(Layer) + "."
					+ std::to_string(Mip), ERDGPassType::Compute,
					RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, Mip, 1, Layer * 2, 1}, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			}
			const auto Read = RDGTest::AddPass(Builder, "Read" + std::to_string(Layer), ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, 0, Mips, Layer * 2, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		EXPECT_EQ(Capture.Dependencies.size(), Layers * Mips);
		ASSERT_EQ(Fields.size(), Layers * (Mips + 1));
		EXPECT_EQ(Capture.Transitions.size(), 2u * Layers * Mips);
		for (uint32 Index = 0; Index < Fields.size(); ++Index)
		{
			const auto& Use = Fields[Index];
			const uint32 Field = Index % (Mips + 1);
			EXPECT_EQ(Use.TextureRange.FirstMip, Field == Mips ? 0u : Field);
			EXPECT_EQ(Use.TextureRange.NumMips, Field == Mips ? Mips : 1u);
			EXPECT_EQ(Use.TextureRange.FirstArrayLayer, (Layers - 1 - Index / (Mips + 1)) * 2);
			EXPECT_EQ(Use.TextureRange.NumArrayLayers, 1u);
		}
	}

	TEST_F(FRDGTests, MultiResourceInterleavedUsesKeepPerResourceIndices)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		// Range comparisons scale with each resource's subresources, not all 64 resources.
		auto Desc = DescribeGraphTexture(*MakeGraphTexture("Grid", 4));
		Desc.Texture.ArraySize = 4;
		for (uint32 Resource = 0; Resource < 64; ++Resource)
		{
			const auto Name = std::to_string(Resource);
			const auto Texture = Builder.CreateTexture(Desc, "Grid" + Name);
			for (uint32 Mip = 0; Mip < 4; ++Mip)
			{
				RDGTest::AddPass(Builder, "Mip" + Name + "." + std::to_string(Mip), ERDGPassType::Compute,
					RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, Mip, 1, 0, 4}, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			}
			auto Read = Builder.AllocParameters<RDGTest::FLayerReads>();
			for (uint32 Layer = 0; Layer < 4; ++Layer)
				Read->Textures[Layer] = {Texture, {ERHITextureAspect::Color, 0, 4, Layer, 1},
					ERDGUse::Read, ERHIAccess::ComputeShaderRead};
			Builder.AddPass("Read" + Name, ERDGPassType::Compute, Read, RDGTest::Noop);
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		EXPECT_EQ(Capture.Dependencies.size(), 64u * 4);
		EXPECT_EQ(Fields.size(), 64u * 8);
		EXPECT_EQ(Capture.Transitions.size(), 64u * (4 + 16));
		for (const auto& Use : Fields)
		{
			EXPECT_EQ(Use.TextureRange.NumMips * Use.TextureRange.NumArrayLayers, 4u);
		}
	}

	TEST_F(FRDGTests, RejectsDependenciesBeforeCullingAndTransitionsBeforeLaterUses)
	{
		{
			FRDGBuilder Builder;
			Builder.Configure({.bEnablePassCulling = true, .Budget = {.MaxDependencies = 0}});
			const auto Word = CreateTestWordBuffer(Builder, "Word");
			const auto Write = RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
				RDGTest::FWordBufferWrite{{Word, 0, 4}});
			RDGTest::AddPass(Builder, "Read", ERDGPassType::Compute,
				RDGTest::FWordBufferRead{{Word, 0, 4}});
			EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Builder));
		}
		for (bool bTexture : {false, true})
		{
			FRDGBuilder Builder;
			Builder.Configure({.Budget = {.MaxBufferTransitions = 0, .MaxTextureTransitions = 0}});
			if (bTexture)
			{
				const auto Texture = CreateTestTexture(Builder, "Texture", MakeGraphTexture("Texture"));
				for (const auto* Name : {"First", "Second"})
					RDGTest::AddPass(Builder, Name, ERDGPassType::Compute,
						RDGTest::FTexture{{Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			}
			else
			{
				const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferCreateDesc::Create(
					"Buffer", 64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
				for (const auto* Name : {"First", "Second"})
					RDGTest::AddPass(Builder, Name, ERDGPassType::Compute,
						RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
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
			const auto Write = RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
			FTextureRHIRef Destination;
			Builder.QueueTextureExtraction(Texture, &Destination, ERHIAccess::ComputeShaderRead);
			EXPECT_FALSE(FRDGBuilderTestAccessor::Compile(Builder));
		}
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.Budget = {.MaxDependencies = 1}});
		auto Outputs = Builder.AllocParameters<RDGTest::FWordBufferOutputs>();
		auto Inputs = Builder.AllocParameters<RDGTest::FWordBufferInputs>();
		for (uint32 Index = 0; Index < Outputs->Buffers.size(); ++Index)
		{
			const auto Word = CreateTestWordBuffer(Builder, "Word" + std::to_string(Index));
			Outputs->Buffers[Index] = Inputs->Buffers[Index] = {Word, 0, 4};
		}
		const auto Write = Builder.AddPass("Write", ERDGPassType::Compute, Outputs, RDGTest::Noop);
		const auto Read = Builder.AddPass("Read", ERDGPassType::Compute, Inputs, RDGTest::Noop);
		Builder.AddPassDependency(Write, Read);
		Builder.AddPassDependency(Write, Read);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.Dependencies.size(), 1u);
		EXPECT_FALSE(Snapshot.Dependencies[0].ResourceName.has_value());
	}

	TEST_F(FRDGTests, ConfigureReplacesGraphPoliciesBeforeCompilation)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true, .bEnableAsyncCompute = true, .Budget = {.MaxPasses = 0}});
		const auto Pass = RDGTest::AddPass(Builder, "Compute", ERDGPassType::Compute, RDGTest::FEmpty{});
		Builder.SetPassAsyncComputeEligible(Pass);
		Builder.Configure({});
		ASSERT_TRUE(FRDGBuilderTestAccessor::Compile(Builder));
		ASSERT_EQ(Builder.GetPasses().size(), 1u);
		EXPECT_EQ(Builder.GetExecutionPlan().Batches.front().Queue, ERDGQueueAssignment::Graphics);
		EXPECT_EQ(Builder.Capture().Budget.MaxPasses, FRDGBudget{}.MaxPasses);
	}

	TEST_F(FRDGTests, DetailedCaptureRequiresOptInBeforeTheFirstPass)
	{
		FRDGBuilder Builder;
		EXPECT_FALSE(Builder.IsCaptureEnabled());
		RDGTest::AddPass(Builder, "NoCapture", ERDGPassType::Copy, RDGTest::FEmpty{});
		EXPECT_DEATH(Builder.BeginCapture(), "before the first");
		Builder.Execute(GetCommandList());
		EXPECT_FALSE(Builder.IsCaptureEnabled());
		EXPECT_EQ(Builder.GetStatistics().DeclaredPasses, 1u);
		EXPECT_DEATH((void)Builder.Capture(), "BeginCapture");
	}

	TEST_F(FRDGTests, ExplicitCaptureRefreshesAllocationWithoutMutatingEarlierSnapshots)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		EXPECT_DEATH(Builder.BeginCapture(), "once");
		const auto Texture = CreateTestTexture(Builder, "Capture", MakeGraphTexture("Capture"));
		RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
			RDGTest::FTexture{{Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		FTestRDGAllocator Allocator;
		FRDGCapture Before;
		Allocator.OnAllocate = [&] { Before = Builder.Capture(); };
		Builder.Execute(GetCommandList(), &Allocator);
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Resources.size(), 1u);
		EXPECT_EQ(Capture.Resources[0].AllocationDisposition, "allocated");
		EXPECT_NE(Capture.Resources[0].PhysicalAllocationId, 0u);
		ASSERT_EQ(Before.Resources.size(), 1u);
		EXPECT_EQ(Before.Resources[0].AllocationDisposition, "pending");
		EXPECT_EQ(Before.Resources[0].PhysicalAllocationId, 0u);
	}

	TEST_F(FRDGTests, ExplicitParameterCapturePreservesOptionalHolesAndOwnsItsData)
	{
		FRDGCapture Capture;
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			EXPECT_FALSE(Builder.Capture().bCompiled);
			const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Frozen", 2),
				"Frozen", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FComposedTextureArrayParameters>();
			Parameters->Textures[1] = FRDGTextureParameter{Texture, {ERHITextureAspect::Color, 1, 1, 0, 1}};
			Builder.AddPass("Read", ERDGPassType::Graphics, Parameters, RDGTest::Noop);
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			Capture = Builder.Capture();
			EXPECT_TRUE(Builder.IsCaptureEnabled());
		}
		ASSERT_EQ(Capture.Parameters.size(), 2u);
		EXPECT_FALSE(Capture.Parameters[0].bPresent);
		EXPECT_EQ(Capture.Parameters[0].ResourceId, std::numeric_limits<uint32>::max());
		EXPECT_TRUE(Capture.Parameters[1].bPresent);
		EXPECT_EQ(Capture.Parameters[1].TextureRange.FirstMip, 1u);
		EXPECT_EQ(Capture.Parameters[1].FieldPath, "FComposedTextureArrayParameters.Textures[1]");
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 1u);
		EXPECT_EQ(Fields[0].TextureRange.FirstMip, 1u);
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
		Builder.BeginCapture();
		auto Desc = DescribeGraphTexture(*MakeGraphTexture("Sweep", 6));
		Desc.Texture.ArraySize = 6;
		const auto Texture = Builder.CreateTexture(Desc, "Sweep");
		for (uint32 Index = 0; Index < Ranges.size(); ++Index)
		{
			const auto& Range = Ranges[Index];
			RDGTest::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute,
				RDGTest::FTexture{{Texture, Range, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		std::array<std::array<bool, 6>, 6> Written{};
		ASSERT_EQ(Capture.Parameters.size(), Ranges.size());
		for (uint32 Pass = 0; Pass < Ranges.size(); ++Pass)
		{
			const auto& Range = Ranges[Pass];
			EXPECT_EQ(Capture.Parameters[Pass].TextureRange, Range);
			std::array<std::array<bool, 6>, 6> Covered{};
			for (const auto& Event : Capture.Transitions)
			{
				if (Event.PassIndex != Pass) continue;
				const auto& R = Event.TextureRange;
				for (uint32 Mip = R.FirstMip; Mip < R.FirstMip + R.NumMips; ++Mip)
					for (uint32 Layer = R.FirstArrayLayer; Layer < R.FirstArrayLayer + R.NumArrayLayers; ++Layer)
					{
						ASSERT_LT(Mip, 6u);
						ASSERT_LT(Layer, 6u);
						EXPECT_FALSE(Covered[Mip][Layer]);
						EXPECT_EQ(Event.Before, Written[Mip][Layer] ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::Discard);
						EXPECT_EQ(Event.After, ERHIAccess::ComputeShaderReadWrite);
						EXPECT_TRUE(Event.bDiscardContents);
						Covered[Mip][Layer] = Written[Mip][Layer] = true;
					}
			}
			for (uint32 Mip = 0; Mip < 6; ++Mip)
				for (uint32 Layer = 0; Layer < 6; ++Layer)
					EXPECT_EQ(Covered[Mip][Layer], Mip >= Range.FirstMip && Mip < Range.FirstMip + Range.NumMips
						&& Layer >= Range.FirstArrayLayer && Layer < Range.FirstArrayLayer + Range.NumArrayLayers);
		}
	}

	TEST_F(FRDGTests, BufferTrackingPreservesDeclaredRangesWithResourceVersions)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		CreateTestWordBuffer(Builder, "UnusedBefore");
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
		CreateTestWordBuffer(Builder, "UnusedAfter");
		const std::array<std::pair<uint64, uint64>, 3> Ranges{{{0, 16}, {32, 16}, {8, 32}}};
		for (uint32 Index = 0; Index < Ranges.size(); ++Index)
		{
			RDGTest::AddPass(Builder, "Write" + std::to_string(Index), ERDGPassType::Compute,
				RDGTest::FBuffer{{Buffer, Ranges[Index].first, Ranges[Index].second, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		}
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), Ranges.size());
		ASSERT_EQ(Capture.Transitions.size(), Ranges.size());
		for (size_t Index = 0; Index < Ranges.size(); ++Index)
		{
			EXPECT_EQ(Fields[Index].ResourceId, 1u);
			EXPECT_EQ(Fields[Index].BufferOffset, Ranges[Index].first);
			EXPECT_EQ(Fields[Index].BufferSize, Ranges[Index].second);
			EXPECT_EQ(Capture.Transitions[Index].BufferOffset, 0u);
			EXPECT_EQ(Capture.Transitions[Index].BufferSize, 64u);
			EXPECT_FALSE(Capture.Transitions[Index].bDiscardContents);
		}
	}

	TEST_F(FRDGTests, CombinesSamePassBufferAccessWithoutLosingBindingRanges)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
		RDGTest::AddPass(Builder, "Initialize", ERDGPassType::Compute,
			RDGTest::FBuffer{{Buffer, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		const auto Mixed = RDGTest::AddPass(Builder, "Mixed", ERDGPassType::Compute,
			RDGTest::FBufferRanges{
				{Buffer, 0, 16, ERDGUse::Read, ERHIAccess::ComputeShaderRead},
				{Buffer, 16, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
				{Buffer, 32, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		Builder.MarkPassRoot(Mixed);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 2u);
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.Dependencies.size(), 1u);

		const auto& Barriers = Builder.GetPasses()[1].Barriers.GetBufferTransitions();
		ASSERT_EQ(Barriers.size(), 1u);
		EXPECT_EQ(Barriers[0].RequiredAfter,
			ERHIAccess::ComputeShaderRead | ERHIAccess::ComputeShaderReadWrite);
		EXPECT_EQ(Barriers[0].Offset, 0u);
		EXPECT_EQ(Barriers[0].Size, 64u);
		EXPECT_FALSE(Barriers[0].bDiscardContents);
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 4u);
		for (uint32 Index = 1; Index < 4; ++Index)
		{
			EXPECT_EQ(Fields[Index].BufferOffset, (Index - 1) * 16u);
			EXPECT_EQ(Fields[Index].BufferSize, 16u);
		}
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, InterleavedBufferDeclarationsKeepRangesAcrossPasses)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const auto A = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "A");
		const auto Word = CreateTestWordBuffer(Builder, "Word");
		const auto B = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "B");
		RDGTest::AddPass(Builder, "Initialize", ERDGPassType::Compute, RDGTest::FBufferPair{
			{A, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
			{B, 0, 64, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		RDGTest::AddPass(Builder, "Culled", ERDGPassType::Compute, RDGTest::FEmpty{});
		const auto Mixed = RDGTest::AddPass(Builder, "Mixed", ERDGPassType::Compute,
			RDGTest::FInterleavedBuffers{
				{B, 0, 16, ERDGUse::Read, ERHIAccess::ComputeShaderRead},
				{Word, 0, 4},
				{A, 32, 16, ERDGUse::Read, ERHIAccess::ComputeShaderRead},
				{B, 16, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
				{A, 48, 16, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}});
		Builder.MarkPassRoot(Mixed);
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		ASSERT_EQ(Builder.GetPasses().size(), 2u);
		ASSERT_EQ(Builder.GetPasses()[1].Barriers.GetBufferTransitions().size(), 3u);
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 7u);
		// Capture follows field declaration order even when several fields share a buffer.
		const std::array<uint32, 5> ResourceIds{2, 1, 0, 2, 0};
		const std::array<uint64, 5> Offsets{0, 0, 32, 16, 48};
		for (size_t Index = 0; Index < ResourceIds.size(); ++Index)
		{
			const auto& Use = Fields[Index + 2];
			EXPECT_EQ(Use.ResourceId, ResourceIds[Index]);
			EXPECT_EQ(Use.BufferOffset, Offsets[Index]);
			EXPECT_EQ(Use.BufferSize, ResourceIds[Index] == 1 ? 4u : 16u);
		}
		ExpectCapturedBarriersMatchPlan(Builder);
	}

	TEST_F(FRDGTests, EpilogueCoversUnusedMipsWithoutRestoringCulledProducers)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		Builder.Configure({.bEnablePassCulling = true});
		const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Imported", 4),
			"Imported", ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead);
		const auto Used = RDGTest::AddPass(Builder, "Used", ERDGPassType::Compute,
			RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		Builder.MarkPassRoot(Used);
		RDGTest::AddPass(Builder, "Culled", ERDGPassType::Compute,
			RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, 3, 1, 0, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead}});
		const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
		ASSERT_TRUE(Result.has_value()) << Result.error();
		const auto Final = Builder.GetFinalBarriers().GetTextureTransitions();
		ASSERT_EQ(Final.size(), 3u);
		EXPECT_EQ(Final[0].Range.FirstMip, 0u);
		EXPECT_EQ(Final[0].ExpectedBefore, ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Final[1].Range.FirstMip, 1u);
		EXPECT_EQ(Final[1].ExpectedBefore, ERHIAccess::ComputeShaderRead);
		EXPECT_EQ(Final[2].Range.FirstMip, 2u);
		EXPECT_EQ(Final[2].Range.NumMips, 2u);
		EXPECT_EQ(Final[2].ExpectedBefore, ERHIAccess::GraphicsShaderRead);
		for (const auto& Entry : Final) EXPECT_EQ(Entry.RequiredAfter, ERHIAccess::TransferRead);
		const auto& Handoffs = Builder.GetExecutionPlan().Handoffs;
		ASSERT_EQ(Handoffs.size(), 4u);
		for (size_t Index : {0u, 1u, 3u}) EXPECT_TRUE(Handoffs[Index].GetProducers().empty());
		EXPECT_TRUE(std::ranges::equal(Handoffs[2].GetProducers(), (std::vector<FRDGSubmissionId>{{0}})));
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

	TEST_F(FRDGTests, ReaderFanoutOrdersOnlyTheNewestReaderAndProducer)
	{
		for (const bool bCapture : {false, true})
		{
			FRDGBuilder Builder;
			if (bCapture) Builder.BeginCapture();
			const auto Word = CreateTestWordBuffer(Builder, "Fanout");
			RDGTest::AddPass(Builder, "Write", ERDGPassType::Compute,
				RDGTest::FWordBufferWrite{{Word, 0, 4}});
			for (uint32 Index = 0; Index < 128; ++Index)
			{
				RDGTest::AddPass(Builder, "Read" + std::to_string(Index), ERDGPassType::Compute,
					RDGTest::FWordBufferRead{{Word, 0, 4}});
			}
			RDGTest::AddPass(Builder, "Overwrite", ERDGPassType::Compute,
				RDGTest::FWordBufferWrite{{Word, 0, 4}});
			const auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			EXPECT_EQ(Builder.IsCaptureEnabled(), bCapture);
			EXPECT_EQ(Builder.GetStatistics().Dependencies, 129u);
			if (!bCapture) continue;
			const auto Snapshot = Builder.Capture();
			const auto& Dependencies = Snapshot.Dependencies;
			// One producer edge per reader, plus one write-after-write edge from the
			// producer. Readers on the same queue need no individual WAR edge: their
			// order relative to the write already follows the submission sequence.
			EXPECT_EQ(Dependencies.size(), 129u);
			for (uint32 Index = 1; Index <= 128; ++Index)
			{
				EXPECT_TRUE(std::ranges::any_of(Dependencies, [&](const auto& Edge) {
					return Edge.BeforePass == 0 && Edge.AfterPass == Index;
				}));
				EXPECT_FALSE(std::ranges::any_of(Dependencies, [&](const auto& Edge) {
					return Edge.BeforePass == Index && Edge.AfterPass == 129;
				})) << Index;
			}
			EXPECT_TRUE(std::ranges::any_of(Dependencies, [&](const auto& Edge) {
				return Edge.BeforePass == 0 && Edge.AfterPass == 129;
			}));
		}
	}

	TEST_F(FRDGTests, CaptureOwnsPointerFreeDiagnosticsBeyondGraphLifetime)
	{
		FRDGCapture Capture;
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			Builder.Configure({.bEnablePassCulling = true});
			const auto Arguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
				EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DrawIndirect)}, "Arguments");
			auto Write = Builder.AllocParameters<FComputeBufferWriteParameters>();
			Write->Output = {Arguments, 0, 64};
			Builder.AddPass("Produce", ERDGPassType::Compute, Write, RDGTest::Noop);
			auto Read = Builder.AllocParameters<FIndirectArgumentParameters>();
			Read->Arguments = {Arguments, 0, sizeof(FRHIDispatchIndirectArguments)};
			std::string Name = "Consume with dynamic name";
			const auto Consume = Builder.AddPass(Name, ERDGPassType::Graphics, Read, RDGTest::Noop);
			Builder.MarkPassRoot(Consume, "first reason");
			Builder.MarkPassRoot(Consume, Name);
			Name.clear();
			EXPECT_TRUE(Builder.Capture().CullingDecisions.empty());
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			Capture = Builder.Capture();
		}
		ASSERT_EQ(Capture.Passes.size(), 2u);
		EXPECT_EQ(Capture.Passes[0].Name, "Produce");
		EXPECT_EQ(Capture.Passes[1].Name, "Consume with dynamic name");
		ASSERT_EQ(Capture.CullingDecisions.size(), 2u);
		EXPECT_EQ(Capture.CullingDecisions[1].Reason, "Consume with dynamic name");
		EXPECT_EQ(Capture.Statistics.DeclaredPasses, 2u);
		EXPECT_EQ(Capture.Statistics.ScheduledPasses, 2u);
		EXPECT_EQ(Capture.Statistics.Dependencies, 1u);
		EXPECT_EQ(Capture.Dependencies[0].ResourceName, "Arguments");
		ASSERT_EQ(Capture.Parameters.size(), 2u);
		EXPECT_EQ(Capture.Parameters[0].FieldPath,
			"FComputeBufferWriteParameters.Output");
		EXPECT_EQ(Capture.Parameters[0].Kind,
			ERDGParameterMemberKind::Buffer);
		EXPECT_EQ(Capture.Parameters[1].FieldPath,
			"FIndirectArgumentParameters.Arguments");
	}

	TEST_F(FRDGTests, PrecompileFallbackSelectionCapturesOnlyChosenImport)
	{
		for (const bool bCandidateReady : {false, true})
		{
			auto Candidate = MakeGraphTexture("Candidate");
			auto Fallback = MakeGraphTexture("Fallback");
			FTextureRHIRef Selected = bCandidateReady ? Candidate : Fallback;
			FRDGBuilder Builder;
			Builder.BeginCapture();
			const auto Input = Builder.RegisterExternalTexture(Selected, "Selected.Environment", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<
				FComposedTextureArrayParameters>();
			Parameters->Textures[0] = FRDGTextureParameter{
				Input, WholeColor()};
			Parameters->Textures[1] = {};
			const auto Pass = Builder.AddPass("Consume", ERDGPassType::Graphics, Parameters, RDGTest::Noop);
			Builder.MarkPassRoot(Pass, "publish");
			auto Result = FRDGBuilderTestAccessor::Compile(Builder);
			ASSERT_TRUE(Result.has_value()) << Result.error();
			const auto Capture = Builder.Capture();
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Capture.Resources.size(), 1u);
			EXPECT_EQ(Capture.Resources[0].Name, "Selected.Environment");
			EXPECT_EQ(Fields.size(), 1u);
			ASSERT_EQ(Capture.Parameters.size(), 2u);
			EXPECT_TRUE(Capture.Parameters[0].bPresent);
			EXPECT_EQ(Capture.Parameters[0].ResourceId, 0u);
			EXPECT_EQ(Capture.Parameters[0].ShaderBindingName, "Textures");
			EXPECT_FALSE(Capture.Parameters[1].bPresent);
		}
	}
} // namespace Durin
