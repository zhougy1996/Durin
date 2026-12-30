#include "../../TestShaderCode.h"
#include "RHIBufferUploadData.h"
#include "Backend/RHITextureUpload.h"
#include "RHIGlobals.h"
#include "../../StubDynamicRHI.h"
#include "NativeTaskEnvironment.h"
#include "RDGParameterTestSupport.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RHIResources.h"
#include "RHITransition.h"
#include "Backend/RHIValidation.h"
#include "Templates/GuardValue.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Task.h"
#include "Tasks/Pipe.h"
#include "RDGTestAllocator.h"
#include "../../RDGBarrierTestSupport.h"
#include "../../RDGTestParameters.h"
#include "RDG/RDG.h"
#include "RenderGraphUtils.h"
#include "RHIPipelineCreation.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGBufferTransfer.h"
#include "RDG/RDGTextureTransfer.h"
#include "RHIGPUReadback.h"
#include "RDG/RDGParameterStruct.h"

#include "RHICommandList.h"
#include "RHIContext.h"
#include "Shader/Shader.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"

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
		return MakeRDGResourceMetadata<Owner, Member>(Name, Offset, Use,
			Use == ERDGUse::Read ? ERHIAccess::ComputeShaderRead : ERHIAccess::ComputeShaderReadWrite, Use != ERDGUse::Read);
	}

	BEGIN_RDG_PARAMETERS(FWordBufferWrite)
		RDG_PARAMETER_FIELD(Output, (FRDGBufferRef), WordBufferMetadata, ERDGUse::Write)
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
		RDG_PARAMETER_FIELD(Ready, (FRDGBufferRef), WordBufferMetadata, ERDGUse::Write)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FTypedStateWrites)

	BEGIN_RDG_PARAMETERS(FManagedRead)
		RDG_PARAMETER_FIELD(Texture, (FRDGManagedTextureParameter), MakeRDGResourceMetadata,
			ERDGUse::Read, ERHIAccess::GraphicsShaderRead, false, ERHIAccess::TransferRead)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FManagedRead)

	BEGIN_RDG_PARAMETERS(FWordBufferRead)
		RDG_PARAMETER_FIELD(Input, (FRDGBufferRef), WordBufferMetadata, ERDGUse::Read)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FWordBufferRead)

	BEGIN_RDG_PARAMETERS(FTextureAndTarget)
		RDG_PARAMETER_FIELD(Texture, (FRDGTextureAccess), MakeRDGTextureAccessMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FTextureAndTarget)
}

namespace Durin
{

	namespace
	{
		template<typename Builder>
		concept CPublicRawPass = requires(Builder& Graph) {
			Graph.AddPass("Raw", ERDGPassFlags::Raster);
		};
		static_assert(!CPublicRawPass<FRDGBuilder>);

		template<class Callback>
		concept CGraphPassCallback = requires(FRDGBuilder& Graph,
			const FInstanceAccessParameters* Parameters, Callback Record) {
			Graph.AddPass("Pass", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, Record);
		};
		template<class Callback>
		concept CRasterPassCallback = requires(FRDGBuilder& Graph,
			const FInstanceAccessParameters* Parameters, Callback Record) {
			Graph.AddPass("Raster", Parameters, ERDGPassFlags::Raster, Record);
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

		class FUploadRecordingContext final : public FBarrierRecordingContext
		{
		public:
			struct FUpload
			{
				FRHIBuffer* Buffer = nullptr;
				uint32 Offset = 0;
				FByteBuffer Data;
				uintptr_t SourceAddress;
			};
			std::vector<FUpload> Uploads;
			auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset,
				const FRHIBufferUploadData& Data) -> void override
			{
				EXPECT_EQ(LastAccess(Buffer), ERHIAccess::TransferWrite);
				FByteBuffer Bytes(Data.GetSize());
				Data.CopyTo(Bytes.data());
				Uploads.push_back({Buffer, Offset, std::move(Bytes), reinterpret_cast<uintptr_t>(Data.GetContiguousData().data())});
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
			auto RHIUpdateTexture(FRHITexture& Texture, const FRHITextureUploadData& Upload) -> void override
			{
				const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, Upload.GetMip(), 1, Upload.GetLayer(), 1};
				EXPECT_EQ(LastAccess({&Texture, Range}), ERHIAccess::TransferWrite);
				const auto Data = Upload.GetData();
				Uploads.push_back({Upload.GetMip(), Upload.GetLayer(), FByteBuffer(Data.begin(), Data.end())});
			}
		};

		class FIndirectRecordingContext : public FBarrierRecordingContext
		{
		public:
			std::vector<std::string> Operations;
			std::vector<std::pair<FRHIBuffer*, uint64>> IndirectOperations;
			auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState&) -> void override
			{ Operations.emplace_back("GraphicsPipeline"); }
			void RHIBindIndexBuffer(FRHIBuffer*, uint32) override { Operations.emplace_back("IndexBuffer"); }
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

		using RDGTest::FTestRDGAllocator;

		BEGIN_RDG_PARAMETERS(FNestedGraphParameters)
			RDG_PARAMETER_FIELD(Completion, (FRDGBufferRef), MakeRDGResourceMetadata, ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FNestedGraphParameters)

		struct alignas(64) FGraphParameterLayoutFixture final
		{
			FRDGTextureParameter Input;
			std::array<FRDGBufferRef, 2> Buffers;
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
				MakeRDGTextureReadMetadata<FGraphParameterLayoutFixture, decltype(Input)>("Input", offsetof(FGraphParameterLayoutFixture, Input)),
				MakeRDGResourceMetadata<FGraphParameterLayoutFixture, decltype(Buffers)>("Buffers", offsetof(FGraphParameterLayoutFixture, Buffers),
					ERDGUse::ReadWrite, ERHIAccess::ComputeShaderReadWrite),
				MakeRDGNestedFieldMetadata<FGraphParameterLayoutFixture, decltype(RenderTargets)>(
					"RenderTargets", offsetof(FGraphParameterLayoutFixture, RenderTargets)),
				MakeRDGResourceMetadata<FGraphParameterLayoutFixture, decltype(Managed)>("Managed", offsetof(FGraphParameterLayoutFixture, Managed),
					ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true, ERHIAccess::GraphicsShaderRead),
				MakeRDGNestedFieldMetadata<FGraphParameterLayoutFixture, decltype(Nested)>("Nested", offsetof(FGraphParameterLayoutFixture, Nested)),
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
						.Access = ERHIAccess::GraphicsShaderRead,
					},
				};
				static const auto Metadata =
					MakeInlineRDGParametersMetadata<FMalformedGraphParameters>(
						"FMalformedGraphParameters", Members);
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

		BEGIN_RDG_PARAMETERS(FDeferredResultParameters)
			uint32 Count = 0;
			RDG_PARAMETER_FIELD(Texture, (FRDGTextureParameter), MakeRDGTextureReadMetadata)
			uint64 Generation = 0;
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FDeferredResultParameters)

		BEGIN_RDG_PARAMETERS(FAllGraphUseParameters)
			RDG_PARAMETER_FIELD(Inputs, (std::array<FRDGTextureParameter, 2>), MakeRDGTextureReadMetadata)
			RDG_PARAMETER_FIELD(Buffer, (FRDGBufferRef), MakeRDGResourceMetadata, ERDGUse::ReadWrite, ERHIAccess::GraphicsShaderReadWrite)
			RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
			RDG_PARAMETER_FIELD(Nested, (FNestedGraphParameters), MakeRDGNestedFieldMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FAllGraphUseParameters)

		BEGIN_RDG_PARAMETERS(FTwoTextureGraphParameters)
			RDG_PARAMETER_FIELD(Textures, (std::array<FRDGTextureParameter, 2>), MakeRDGTextureReadMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FTwoTextureGraphParameters)

		struct FTextureArrayShader final : FShader
		{
			using FShader::FShader;
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FTextureArrayShader, "FComposedTextureArrayParameters", ERDGAccessDomain::Graphics)
				RDG_SHADER_TEXTURE_SRV_ARRAY(Textures, 2, "")
			END_RDG_SHADER_PARAMETER_STRUCT()
		};
		using FComposedTextureArrayParameters = FTextureArrayShader::FParameters;

		struct FTextureArrayFixture
		{
			struct FDevice final : Testing::FStubDynamicRHI
			{
				auto RHICreateShader(const FShaderCode& Code) noexcept -> FShaderRHIRef override
				{
					return MakeRefCount<FRHIShader>(Code);
				}
			} Device;
			TGuardValue<FDynamicRHI*> Override{GDynamicRHI, &Device};
			FShaderType Type{"TextureArray", "/Unit/Array", EShaderFrequency::Fragment, "main", {},
				&CreateDefaultShaderInstance<FTextureArrayShader>, {},
				GetShaderParametersMetadataOrNull<FTextureArrayShader>()};
			FShaderMapBase Map;
			TShaderRef<FTextureArrayShader> Shader;

			FTextureArrayFixture()
			{
				const std::array Entries{&Type};
				FTestShaderParameters Fixture;
				Fixture.push_back({.Name = "Textures", .Type = ERHIBindingType::Texture, .ArraySize = 2});
				auto Result = Map.Initialize(Entries,
					{EShaderBuildStatus::Ok, {FShaderCompilerOutput::Finalize(Testing::MakeTestShaderInput(EShaderFrequency::Fragment, {}, std::move(Fixture))).value()}}, VulkanShaderTarget);
				require(Result.has_value());
				Shader = TShaderRef<FTextureArrayShader>(static_cast<FTextureArrayShader*>(Map.GetShader(&Type)));
			}
		};

		struct FPruningShader final : FShader
		{
			using FShader::FShader;
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FPruningShader, "Prune", ERDGAccessDomain::Graphics)
				RDG_SHADER_TEXTURE_SRV(FirstInput, "")
				RDG_SHADER_SAMPLER(InputSampler)
				RDG_SHADER_STORAGE_BUFFER(InputBuffer, ERDGUse::Read)
				RDG_SHADER_STRUCT_INCLUDE(FTextureArrayShader, Nested)
				RDG_SHADER_TEXTURE_SRV(SecondInput, "")
			END_RDG_SHADER_PARAMETER_STRUCT()
		};

		struct FComputeBufferShader final : FShader
		{
			using FShader::FShader;
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FComputeBufferShader, "ComputeBuffers", ERDGAccessDomain::Compute)
				RDG_SHADER_STORAGE_BUFFER(InputBuffer, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(OutputBuffer, ERDGUse::Write)
				RDG_DISPATCH_INDIRECT_ARGS()
			END_RDG_SHADER_PARAMETER_STRUCT()
		};

		BEGIN_RDG_PARAMETERS(FIndirectArgumentParameters)
			RDG_PARAMETER_FIELD(Arguments, (FRDGBufferRef), MakeRDGIndirectArgumentMetadata)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FIndirectArgumentParameters)

		BEGIN_RDG_PARAMETERS(FComputeBufferWriteParameters)
			RDG_PARAMETER_FIELD(Output, (FRDGBufferRef), MakeRDGResourceMetadata, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FComputeBufferWriteParameters)

		BEGIN_RDG_PARAMETERS(FComputeResolutionParameters)
			RDG_PARAMETER_FIELD(Texture, (FRDGTextureParameter), MakeRDGResourceMetadata, ERDGUse::Read, ERHIAccess::ComputeShaderRead)
			RDG_PARAMETER_FIELD(Buffer, (FRDGBufferRef), MakeRDGResourceMetadata, ERDGUse::Read, ERHIAccess::ComputeShaderRead)
		END_RDG_PARAMETERS();
		DEFINE_RDG_PARAMETERS(FComputeResolutionParameters)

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

	using FScheduledRDGTests = TRDGTests<Testing::FTaskTest>;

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
		EXPECT_DEATH(Graph.AddSetupTask([&] { Graph.BeginTiming(); }), "setup tasks cannot modify");
		EXPECT_DEATH(Graph.AddSetupTask([&] { Graph.GetBlackboard().GetOrCreate<int>(); }), "setup tasks cannot modify");
		Graph.Execute(GetCommandList());
		EXPECT_DEATH(Graph.AddSetupTask([] {}), "Building state");
	}

	TEST_F(FScheduledRDGTests, PrerequisitesOverlapAuthoringAndFeedInlineWork)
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

	TEST_F(FScheduledRDGTests, DiscardedPipeTasksPublishInputsBeforeBufferFinalization)
	{
		Tasks::FPipe Pipe;
		FRDGBuilder Graph;
		auto* Count = Graph.AllocObject<uint64>(0);
		Graph.AddSetupTask([Count] { *Count = 3; }, &Pipe);
		Graph.AddSetupTask([Count] { ++*Count; }, &Pipe);
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::StructuredBuffer)},
			"Setup", 4, [Count] { EXPECT_EQ(*Count, 4u); return *Count; });
		bool bRecorded = false;
		RDGTest::AddPass(Graph, "ReadSetup", RDGTest::FEmpty{}, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, [&](FRHICommandListImmediate&) {
			EXPECT_EQ(*Count, 4u);
			bRecorded = true;
		});
		Graph.Execute(GetCommandList());
		EXPECT_EQ(Buffer->GetDesc().Size, 16u);
		EXPECT_TRUE(bRecorded);
	}

	TEST_F(FScheduledRDGTests, DispatchOrdersRangesAndDiscardsCancelledParallelGroups)
	{
		struct FDevice final : Testing::FStubDynamicRHI
		{
			bool Parallel = true;
			auto RHISupportsParallelRenderPasses() const -> bool override { return Parallel; }
		} Device;
		TGuardValue<FDynamicRHI*> Override(GDynamicRHI, &Device);
		struct FUniform
		{
			std::array<uint32, 4> Data{};
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{MakeRDGUniformConstantsMetadata<decltype(Data)>("Data", 0)};
				static const FRDGUniformBufferLayout Layout(Members, ERHIUniformBufferStaticSlot::View);
				static const auto Metadata = MakeInlineRDGParametersMetadata<FUniform>("View", Members, &Layout);
				return &Metadata;
			}
		};
		struct FInputs
		{
			TRDGUniformBufferRef<FUniform> View;
			FRenderTargetBindingSlots Targets;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGUniformBufferMetadata<FUniform>("View", offsetof(FInputs, View)),
					MakeRDGNestedFieldMetadata<FInputs, decltype(Targets)>("Targets", offsetof(FInputs, Targets))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FInputs>("Dispatch", Members);
				return &Metadata;
			}
		};
		for (const auto Mode : {"parallel", "fallback", "cancel", "empty"})
		{
			SCOPED_TRACE(Mode);
			Device.Parallel = std::string_view(Mode) != "fallback";
			const bool Cancel = std::string_view(Mode) == "cancel";
			const bool Empty = std::string_view(Mode) == "empty";
			FIndirectRecordingContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Graph;
			auto Params = Graph.AllocParameters<FInputs>();
			Params->View = Graph.CreateUniformBuffer(FUniform{});
			Params->Targets[0] = {Graph.RegisterExternalTexture(MakeGraphTexture("Dispatch"), "Target",
				ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite), WholeColor(), ERHIRenderTargetLoadAction::Clear};
			Tasks::FTaskEvent Gate("Input");
			bool Ready = false;
			std::atomic<int> Recorded{0};
			auto Input = Tasks::Launch("Prepare", [&] { Ready = true; }, Tasks::Prerequisites(Gate));
			auto* Lifetime = Graph.AllocObject<std::shared_ptr<int>>(std::make_shared<int>(7));
			Graph.AddDispatchPass("Ranges", Params, ERDGPassFlags::Raster,
				[&](FRDGDispatchPassBuilder& Builder, const FInputs& P) {
					Builder.AddPrerequisite(Input);
					if (Empty) return;
					auto* View = P.View.GetRHI();
					EXPECT_NE(View, nullptr);
					Tasks::FTaskEvent Second("Second");
					for (int Index = 0; Index < 2; ++Index)
						Builder.Launch([&, Second, Index, View](FRHICommandList& Commands) mutable {
							EXPECT_TRUE(Ready);
							EXPECT_EQ(**Lifetime, 7);
							EXPECT_EQ(Commands.GetStaticUniformBuffer(ERHIUniformBufferStaticSlot::View), View);
							if (Index == 1) Second.Trigger();
							else if (Device.Parallel) EXPECT_TRUE(Second.Wait(2.0));
							Commands.EnqueueLambda([&, Index] { Backend.Operations.push_back(std::to_string(Index)); });
							++Recorded;
							return !Cancel || Index != 0;
						});
				});
			const auto Flags = ERDGPassFlags::Copy | ERDGPassFlags::NeverCull;
			Graph.AddPass("Unrelated", Graph.AllocParameters<RDGTest::FEmpty>(), Flags,
				[&](FRHICommandListImmediate&) { Gate.Trigger(); });
			Graph.Execute(Executor.GetImmediateCommandList());
			EXPECT_TRUE(Ready);
			EXPECT_EQ(Recorded.load(), Empty ? 0 : 2);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			std::vector<std::string> Expected{"BeginRenderPass"};
			if (!Cancel && !Empty) Expected.insert(Expected.end(), {"0", "1"});
			Expected.push_back("EndRenderPass");
			EXPECT_EQ(Backend.Operations, Expected);
		}
	}

	TEST_F(FRDGTests, DispatchRequiresManagedRasterAndCullsUnusedRanges)
	{
		FRDGBuilder Graph;
		auto P = Graph.AllocParameters<FRenderTargetBindingSlots>();
		P->Output[0] = {CreateTestTexture(Graph, "Unused", MakeGraphTexture("Unused")), WholeColor(), ERHIRenderTargetLoadAction::Clear};
		auto Dispatch = [](FRDGDispatchPassBuilder&, const FRenderTargetBindingSlots&) { ADD_FAILURE(); };
		for (auto Flags : {ERDGPassFlags::Compute, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass})
			EXPECT_DEATH(Graph.AddDispatchPass("Bad", P, Flags, Dispatch), "Dispatch requires managed raster");
		EXPECT_DEATH(Graph.AddPass("Manual", P, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, RDGTest::Noop),
			"Attachments require managed raster");
		Graph.AddDispatchPass("Culled", P, ERDGPassFlags::Raster, Dispatch);
		Graph.Execute(GetCommandList());
	}

	TEST_F(FScheduledRDGTests, RasterRecordingKeepsGraphStorageAliveUntilReadersFinish)
	{
		struct FContext final : FBarrierRecordingContext
		{
			void RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) override {}
			void RHIEndRenderPass() override {}
		} Backend;
		FRHICommandListExecutor Executor(Backend);
		std::atomic<uint32> Recorded = 0;
		std::array<std::weak_ptr<int>, 2> Tokens;
		for (auto& Token : Tokens)
		{
			FRDGBuilder Graph;
			Token = *Graph.AllocObject<std::shared_ptr<int>>(std::make_shared<int>(42));
			auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Owned", 16, 16,
				EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable));
			auto Parameters = Graph.AllocParameters<FRenderTargetBindingSlots>();
			Parameters->Output[0] = {Graph.RegisterExternalTexture(Physical, "Owned", ERHIAccess::Discard,
				ERHIAccess::ColorAttachmentReadWrite), WholeColor(), ERHIRenderTargetLoadAction::Clear};
			Graph.AddPass("Owned", Parameters, ERDGPassFlags::Raster,
				[Token, &Recorded, Physical](FRHICommandList&, const FRenderTargetBindingSlots& Values) {
					EXPECT_FALSE(Token.expired());
					EXPECT_EQ(Values.Output[0].Texture->GetRHI(), Physical.GetReference());
					++Recorded;
				});
			Graph.Execute(Executor.GetImmediateCommandList());
		}
		EXPECT_EQ(Recorded.load(), Tokens.size());
		for (const auto& Token : Tokens) EXPECT_TRUE(Token.expired());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
	}

	TEST_F(FScheduledRDGTests, RasterAttachmentsAreWritableWhenRecordingReachesTheirRenderPass)
	{
		struct FContext final : FBarrierRecordingContext
		{
			void RHIBeginRenderPass(const FRHIRenderPassInfo& Info, FName) override
			{
				auto* Target = Info.ColorRenderTargets[0];
				ASSERT_TRUE(Target);
				EXPECT_EQ(LastAccess({Target, WholeColor()}), ERHIAccess::ColorAttachmentReadWrite);
				Targets.insert(Target);
			}
			void RHIEndRenderPass() override {}
			std::unordered_set<FRHITexture*> Targets;
		} Backend;
		FRHICommandListExecutor Executor(Backend);
		FRDGBuilder Builder;
		auto Add = [&](const char* Name) {
			auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(Name, 16, 16,
				EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
			auto Target = Builder.RegisterExternalTexture(Physical, Name, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
			Parameters->Output[0] = FRDGColorAttachmentBinding{Target, WholeColor(),
				ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::Store};
			return Builder.AddPass(Name, Parameters, ERDGPassFlags::Raster, [](FRHICommandList& Commands) {
				EXPECT_TRUE(Commands.IsInsideRenderPass());
			});
		};
		const auto First = Add("First");
		const auto Second = Add("Second");
		Builder.AddPassDependency(First, Second);
		Builder.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Backend.Targets.size(), 2u);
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
				ASSERT_TRUE(Info.DepthStencilRange);
				EXPECT_EQ(Info.DepthStencilRange->Aspects, ERHITextureAspect::Depth);
				for (uint32 Slot = 0; Slot < 2; ++Slot)
				{
					ASSERT_TRUE(Info.ColorRenderTargetRanges[Slot]);
					EXPECT_EQ(Info.ColorRenderTargetRanges[Slot]->FirstArrayLayer, 1u - Slot);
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
		Builder.AddPass("Raster", Parameters, ERDGPassFlags::Raster,
			[](FRHICommandListImmediate&, const FRenderTargetBindingSlots&) {});
		Builder.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Backend.Begins, 1u);
	}

	TEST_F(FRDGTests, RenderTargetSlotsRejectAHoleBeforeAnActiveShaderOutput)
	{
		FRDGBuilder Graph;
		auto Targets = Graph.AllocParameters<FRenderTargetBindingSlots>();
		Targets->Output[1] = {CreateTestTexture(Graph, "Color", MakeGraphTexture("Color")),
			WholeColor(), ERHIRenderTargetLoadAction::Clear};
		EXPECT_DEATH(Graph.AddPass("MissingSlotZero", Targets, ERDGPassFlags::Raster, [](FRHICommandListImmediate&) {}),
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
					ASSERT_TRUE(Info.ColorRenderTargetRanges[Slot]);
					EXPECT_EQ(Info.ColorRenderTargetRanges[Slot]->FirstArrayLayer, MaxSimultaneousRenderTargets - 1u - Slot);
				}
				ASSERT_TRUE(Info.DepthStencilRange);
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
		SeedExternalAccess(Depth.GetReference(), ERHIAccess::DepthStencilReadWrite);
		Targets->DepthStencil = { .Texture = Builder.RegisterExternalTexture(Depth, "Depth", ERHIAccess::DepthStencilReadWrite, ERHIAccess::DepthStencilRead),
			.Range = {ERHITextureAspect::Depth, 0, 1, 0, 1}, .Access = ERHIAccess::DepthStencilRead };
		Builder.AddPass("ReadDepth", Targets, ERDGPassFlags::Raster, [](FRHICommandListImmediate& Commands) {
			FGraphicsPipelineStateInitializer Pipeline;
			Commands.ApplyCachedRenderTargets(Pipeline);
			EXPECT_EQ(Pipeline.RenderTargetLayout.DepthStencilAccess, ERHIAccess::DepthStencilRead);
			EXPECT_EQ(Pipeline.RenderTargetLayout.NumColorRenderTargets, MaxSimultaneousRenderTargets);
		});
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

	TEST_F(FRDGTests, RasterBufferReadReplaysWholeBufferBarrierAfterWrite)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			void RHIBeginRenderPass(const FRHIRenderPassInfo&, FName) override {}
			void RHIEndRenderPass() override {}
			std::vector<ERHIAccess> Uses;
		};
		FContext Context;
		FRHICommandListExecutor Executor(Context);
		FRDGBuilder Graph;
		const auto Target = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Color", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable));
		const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Words", 1280, 4, EBufferUsageFlags::DestinationCopy |
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource));
		const auto Color = Graph.RegisterExternalTexture(Target, "Color", ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite);
		SeedExternalAccess(Buffer.GetReference(), ERHIAccess::TransferWrite);
		const auto Words = Graph.RegisterExternalBuffer(Buffer, "Words", ERHIAccess::TransferWrite, ERHIAccess::TransferWrite);
		for (bool bStore : {true, false})
		{
			auto P = Graph.AllocParameters<FRasterBufferDrawParameters>();
			P->RenderTargets[0] = {Color, WholeColor(), bStore ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load};
			P->Input = {Words, bStore ? ERDGUse::ReadWrite : ERDGUse::Read,
				bStore ? ERHIAccess::GraphicsShaderReadWrite : ERHIAccess::GraphicsShaderRead};
			Graph.AddPass(bStore ? "Store" : "Read", P, ERDGPassFlags::Raster, [&](FRHICommandListImmediate& Commands) {
				Commands.EnqueueLambda([&Context, Buffer] { Context.Uses.push_back(Context.LastAccess(Buffer.GetReference())); });
			});
		}
		Graph.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Context.Uses, (std::vector{ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderRead}));
	}

	TEST_F(FRDGTests, PooledDiscardDoesNotPublishRetiredLifetimes)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) override
			{
				EXPECT_TRUE(Infos.empty()) << "Retired pool allocations must not publish access";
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
			RDGTest::AddPass(Graph, Name,
				RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull);
		}
		Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
	}

	TEST_F(FRDGTests, PhysicalAliasingRecordsAcquireBeforeFirstUseAndPreservesIndependentFallback)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			uint32 Acquires = 0, Handoffs = 0, Discards = 0;
			auto RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void override
			{
				EXPECT_NE(Barrier.Before, Barrier.After);
				if (!Barrier.Before) ++Acquires;
				else if (!Barrier.After) ++Discards;
				else ++Handoffs;
			}
		};
		for (bool bAlias : {false, true})
		{
			FContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FRDGBuilder Builder;
			const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc{64, 4, EBufferUsageFlags::UnorderedAccess}};
			for (uint32 Index = 0; Index != 3; ++Index)
			{
				const auto Buffer = Builder.CreateBuffer(Desc, std::format("Buffer{}", Index));
				RDGTest::AddPass(Builder, std::format("Write{}", Index),
					RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull);
			}
			FTestRDGAllocator Allocator;
			Allocator.bAliasResources = bAlias;
			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
			Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			EXPECT_EQ(Backend.Acquires, Backend.Discards);
			if (!bAlias) EXPECT_EQ(Backend.Acquires + Backend.Handoffs, 0u);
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
		Builder.AddPass("Attachment", Parameters, ERDGPassFlags::Raster, [&](FRHICommandListImmediate& Commands) {
			const auto Pass = Commands.GetActiveRenderPass();
			EXPECT_EQ(Pass->Info.ColorRenderTargetRanges[0], Parameters->Output[0].Range);
			EXPECT_EQ(Pass->Info.RenderTargetLayout.ColorAttachments[0].RenderTarget.LoadAction, ERHIRenderTargetLoadAction::Clear);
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
	}

	TEST_F(FRDGTests, VisualizePassOutputsTracksStoredVersionsWithinViewAndSkipsCapturePasses)
	{
		FRDGBuilder Graph;
		const auto Write = [&](FRDGTextureRef Texture, ERHIRenderTargetStoreAction Store) {
			auto Targets = Graph.AllocParameters<FRenderTargetBindingSlots>();
			Targets->Output[0] = {Texture, {ERHITextureAspect::Color, 1, 1, 0, 1},
				ERHIRenderTargetLoadAction::Clear, Store};
			Graph.AddPass("Write", Targets, ERDGPassFlags::Raster, RDGTest::Noop);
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
			const auto Handle = CreateTestTexture(Builder, "Color", MakeGraphTexture("Color"));
			for (uint32 Index = 0; Index < 2; ++Index)
			{
				auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
				Parameters->Output[0] = FRDGColorAttachmentBinding{Handle, WholeColor(),
					Index == 0 ? ERHIRenderTargetLoadAction::Clear : ERHIRenderTargetLoadAction::Load,
					Index == 0 ? Store : ERHIRenderTargetStoreAction::Store};
				Builder.AddPass(Index == 0 ? "Clear" : "Load", Parameters, ERDGPassFlags::Raster | (Index == 1 ? ERDGPassFlags::NeverCull : ERDGPassFlags::None), RDGTest::Noop);
			}
			if (Store == ERHIRenderTargetStoreAction::Store)
			{
				RDGTest::Execute(Builder);
			}
			else
			{
				EXPECT_DEATH(RDGTest::Execute(Builder), "resource producer missing");
			}
		}
	}

	TEST_F(FRDGTests, ResolveProducesOnlySelectedDestinationAfterSourceDiscard)
	{
		for (uint32 Case = 0; Case < 3; ++Case)
		{
			SCOPED_TRACE(Case);
			FRDGBuilder Graph;
			const auto MS = CreateTestTexture(Graph, "MS", MakeRefCount<FRHITexture>(
				FRHITextureCreateDesc::Create2D("MS", 32, 32, EPixelFormat::RGBA8_UNORM)
					.SetNumSamples(4).SetFlags(ETextureCreateFlags::RenderTargetable)));
			const auto Target = CreateTestTexture(Graph, "Target", MakeGraphTexture("Target", 2));
			const FRHITextureSubresourceRange Selected{ERHITextureAspect::Color, 1, 1, 0, 1};
			auto First = Graph.AllocParameters<FRenderTargetBindingSlots>();
			First->Output[0] = {MS, WholeColor(), ERHIRenderTargetLoadAction::Clear,
				ERHIRenderTargetStoreAction::DontCare, {Target, Selected}};
			Graph.AddPass("Resolve", First, ERDGPassFlags::Raster, [](FRHICommandListImmediate&) {});
			auto Next = Graph.AllocParameters<FRenderTargetBindingSlots>();
			Next->Output[0] = {Case == 1 ? MS : Target, Case == 0 ? Selected : WholeColor()};
			Graph.AddPass("Load", Next, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull, [](FRHICommandListImmediate&) {});
			if (Case == 0)
			{
				RDGTest::Execute(Graph);
			}
			else
			{
				EXPECT_DEATH(RDGTest::Execute(Graph), "resource producer missing");
			}
		}
	}

	TEST_F(FRDGTests, ResolveRetainsNativeBoundaryAndExactDestination)
	{
		FRDGBuilder Graph;
		auto MS = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("MS", 32, 32, EPixelFormat::RGBA8_UNORM)
			.SetNumSamples(4).SetFlags(ETextureCreateFlags::RenderTargetable));
		auto Output = MakeGraphTexture("Output", 2);
		const auto Source = Graph.RegisterExternalTexture(MS, "MS", ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite);
		const auto Target = Graph.RegisterExternalTexture(Output, "Output", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		const FRHITextureSubresourceRange Selected{ERHITextureAspect::Color, 1, 1, 0, 1};
		auto First = Graph.AllocParameters<FRenderTargetBindingSlots>();
		First->Output[0] = {Source, WholeColor(), ERHIRenderTargetLoadAction::Clear,
			ERHIRenderTargetStoreAction::Store, {Target, Selected}};
		Graph.AddPass("Resolve", First, ERDGPassFlags::Raster, [&](FRHICommandListImmediate& Commands) {
			const auto Pass = Commands.GetActiveRenderPass();
			EXPECT_EQ(Pass->Info.ColorResolveTargets[0], Output.GetReference());
			EXPECT_EQ(Pass->Info.ColorResolveTargetRanges[0], Selected);
			FGraphicsPipelineStateInitializer Pipeline;
			Commands.ApplyCachedRenderTargets(Pipeline);
			EXPECT_EQ(Pipeline.RenderTargetLayout, Pass->Info.RenderTargetLayout);
			EXPECT_TRUE(Pipeline.RenderTargetLayout.ColorAttachments[0].bHasResolveTarget);
			EXPECT_EQ(Pipeline.MultisampleState.RasterSamples, 4u);
		});
		auto Next = Graph.AllocParameters<FRenderTargetBindingSlots>();
		Next->Output[0] = {Source, WholeColor(), ERHIRenderTargetLoadAction::Load};
		Graph.AddPass("ContinueMS", Next, ERDGPassFlags::Raster, [](FRHICommandListImmediate&) {});
		Graph.Execute(GetCommandList());
	}

	TEST_F(FRDGTests, ResolveRejectsInvalidPairsBeforeCulling)
	{
		for (uint32 Case = 0; Case < 5; ++Case)
		{
			SCOPED_TRACE(Case);
			FRDGBuilder Graph;
			auto Params = Graph.AllocParameters<FRenderTargetBindingSlots>();
			auto& Color = Params->Output[0];
			if (Case != 0)
				Color = {CreateTestTexture(Graph, "MS", MakeRefCount<FRHITexture>(
					FRHITextureCreateDesc::Create2D("MS", 64, 64, EPixelFormat::RGBA8_UNORM)
						.SetNumSamples(Case == 1 ? 1 : 4).SetFlags(ETextureCreateFlags::RenderTargetable))),
					WholeColor(), ERHIRenderTargetLoadAction::Clear};
			Color.Resolve = {CreateTestTexture(Graph, "Target", MakeRefCount<FRHITexture>(
				FRHITextureCreateDesc::Create2D("Target", Case == 2 ? 32 : 64, 64,
					Case == 3 ? EPixelFormat::R32_FLOAT : EPixelFormat::RGBA8_UNORM)
					.SetNumSamples(Case == 4 ? 4 : 1).SetFlags(ETextureCreateFlags::RenderTargetable))), WholeColor()};
			EXPECT_DEATH(Graph.AddPass("Dead", Params, ERDGPassFlags::Raster, [](FRHICommandListImmediate&) {}),
				Case == 0 ? "requires a color source" : "invalid color resolve target");
		}
	}

	TEST_F(FRDGTests, StencilLoadRetainsOnlyStoredStencilAcrossDepthClear)
	{
		using Load = ERHIRenderTargetLoadAction;
		using Store = ERHIRenderTargetStoreAction;
		for (auto StencilStore : {Store::Store, Store::DontCare})
		{
			FRDGBuilder Graph;
			const auto Planes = CreateTestTexture(Graph, "Planes", MakeRefCount<FRHITexture>(
				FRHITextureCreateDesc::Create2D("Planes", 64, 64, EPixelFormat::D32S8)
					.SetFlags(ETextureCreateFlags::DepthStencilTargetable)));
			const FRHITextureSubresourceRange Both{ERHITextureAspect::Depth | ERHITextureAspect::Stencil, 0, 1, 0, 1};
			auto First = Graph.AllocParameters<FRenderTargetBindingSlots>();
			First->DepthStencil = {Planes, Both, Load::Clear, Store::DontCare,
				ERHIAccess::DepthStencilReadWrite, Load::Clear, StencilStore};
			Graph.AddPass("Stencil", First, ERDGPassFlags::Raster, [](FRHICommandListImmediate&) {});
			auto Next = Graph.AllocParameters<FRenderTargetBindingSlots>();
			Next->DepthStencil = {Planes, Both, Load::Clear, Store::Store,
				ERHIAccess::DepthStencilReadWrite, Load::Load, Store::DontCare};
			Graph.AddPass("Depth", Next, ERDGPassFlags::Raster, [](FRHICommandListImmediate&) {});
			if (StencilStore == Store::Store)
			{
				RDGTest::Execute(Graph);
			}
			else
			{
				EXPECT_DEATH(RDGTest::Execute(Graph), "resource producer missing");
			}
		}
	}

	TEST_F(FRDGTests, RuntimeAttachmentRejectsUnrepresentableRangesAndPoliciesBeforeCulling)
	{
		for (uint32 Case = 0; Case < 4; ++Case)
		{
			FRDGBuilder Builder;
			const auto Handle = CreateTestTexture(Builder, "Dead", MakeGraphTexture("Dead", 2));
			auto Parameters = Builder.AllocParameters<FRenderTargetBindingSlots>();
			Parameters->Output[0] = FRDGColorAttachmentBinding{Handle, WholeColor(), ERHIRenderTargetLoadAction::Clear};
			if (Case == 0) Parameters->Output[0].Range.NumMips = 2;
			if (Case == 1) Parameters->Output[0].LoadAction = static_cast<ERHIRenderTargetLoadAction>(255);
			if (Case == 2) Parameters->DepthStencil = {Handle, WholeColor(), ERHIRenderTargetLoadAction::Clear,
				ERHIRenderTargetStoreAction::Store, ERHIAccess::ColorAttachmentReadWrite};
			if (Case == 3) Parameters->Output[0].StoreAction = static_cast<ERHIRenderTargetStoreAction>(255);
			EXPECT_DEATH(Builder.AddPass("Dead", Parameters, ERDGPassFlags::Raster, RDGTest::Noop), Case == 0 ? "texture range invalid" : "required access invalid");
		}
		EXPECT_FALSE(NormalizeRDGAttachment(ERHIAccess::GraphicsShaderRead,
			ERHIRenderTargetLoadAction::Load, ERHIRenderTargetStoreAction::Store));
	}

	TEST_F(FRDGTests, RuntimeDepthAttachmentPreservesDepthAndCombinedRanges)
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
				Builder.AddPass("Depth", Parameters, ERDGPassFlags::Raster, [Aspect](FRHICommandListImmediate& Commands) {
					const auto Pass = Commands.GetActiveRenderPass();
					EXPECT_EQ(Pass->Info.DepthStencilRange->Aspects, Aspect);
				});
			};
			if (Aspect == ERHITextureAspect::Stencil)
			{
				EXPECT_DEATH(Add(), "texture range");
				continue;
			}
			Add();
			Builder.Execute(GetCommandList());
		}
	}

	TEST_F(FRDGTests, ManyAliasReadsReportConflictingWriter)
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
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DestinationCopy));
			const auto Handle = Graph.RegisterExternalBuffer(Buffer, "Aliases", ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Graph.AllocParameters<FParameters>();
			for (uint32 Index = 0; Index < 256; ++Index)
				Parameters->Reads[Index] = {Handle, ERDGUse::Read,
					Index % 2 ? ERHIAccess::VertexBufferRead : ERHIAccess::GraphicsShaderRead};
			if (bConflict) Parameters->Reads.back() = {Handle, ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite};
			auto Add = [&] {
				return Graph.AddPass("Aliases", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
					[](FRHICommandListImmediate&, const FParameters&) {});
			};
			if (bConflict)
			{
				EXPECT_RDG_CHECK(Add(), R"(uses overlap.*field=AliasReads\.Reads\[255\])");
				continue;
			}
			Add();
			RDGTest::Execute(Graph);
			const auto Capture = Graph.Capture();
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 256u);
			EXPECT_EQ(Fields.back().BufferOffset, 0u);
			EXPECT_EQ(Fields.back().BufferSize, 4096u);
		}
	}

	TEST_F(FRDGTests, CompatibleBufferReadsPreserveFieldDiagnostics)
	{
		for (auto Access : {ERHIAccess::GraphicsShaderRead, ERHIAccess::VertexBufferRead, ERHIAccess::GraphicsShaderReadWrite})
		{
			SCOPED_TRACE(static_cast<uint32>(Access));
			FRDGBuilder Graph;
			Graph.BeginCapture();
			const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("SharedRead", 64, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource
				| EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DestinationCopy));
			const auto Handle = Graph.RegisterExternalBuffer(Buffer, "SharedRead",
				ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Graph.AllocParameters<FNestedInstanceAccessParameters>();
			Parameters->Inputs[0].Buffer = FRDGBufferAccess{Handle, ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
			const bool bWrite = Access == ERHIAccess::GraphicsShaderReadWrite;
			Parameters->Inputs[1].Buffer = {Handle, bWrite ? ERDGUse::Write : ERDGUse::Read, Access};
			auto Add = [&] {
				return Graph.AddPass("Read", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
					[](FRHICommandListImmediate&, const FNestedInstanceAccessParameters&) {});
			};
			if (bWrite)
			{
				EXPECT_RDG_CHECK(Add(), R"(uses overlap.*Inputs\[1\]\.Buffer.*other-field=.*Inputs\[0\]\.Buffer)");
				continue;
			}
			Add();
			RDGTest::Execute(Graph);
			const auto Capture = Graph.Capture();
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 2u);
			EXPECT_EQ(Fields[1].BufferSize, 64u);
		}
	}

	TEST_F(FRDGTests, InstanceAccessSharesLayoutAcrossDomainsAndResolvesExactMembers)
	{
		const auto* Layout = GetRDGParameterLayout<FInstanceAccessParameters>();
		ASSERT_NE(Layout, nullptr);
		for (const auto Domain : {ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, ERDGPassFlags::Compute, ERDGPassFlags::Copy})
		{
			const auto Access = EnumHasAnyFlags(Domain, ERDGPassFlags::Raster) ? ERHIAccess::GraphicsShaderRead
				: Domain == ERDGPassFlags::Compute ? ERHIAccess::ComputeShaderRead : ERHIAccess::TransferRead;
			auto Texture = MakeGraphTexture("Instance", 2);
			auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Buffer", 256, 4,
				EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::SourceCopy));
			FRDGBuilder Builder;
			Builder.BeginCapture();
			const auto Handle = Builder.RegisterExternalTexture(Texture, "Instance", Access, Access);
			const auto BufferHandle = Builder.RegisterExternalBuffer(Buffer, "Buffer", Access, Access);
			auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
			Parameters->Textures[1] = FRDGTextureAccess{Handle, {ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, Access};
			Parameters->Buffer = FRDGBufferAccess{BufferHandle, ERDGUse::Read, Access};
			uint32 Calls = 0;
			Builder.AddPass("Instance", Parameters, Domain | ERDGPassFlags::NeverCull,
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
			EXPECT_EQ(GetRDGParameterLayout<FInstanceAccessParameters>(), Layout);
		}
	}

	TEST_F(FRDGTests, CapturesNestedAccessAfterSubmission)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Handle = Builder.RegisterExternalTexture(MakeGraphTexture("Frozen", 2), "Frozen",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		auto Parameters = Builder.AllocParameters<FNestedInstanceAccessParameters>();
		Parameters->Inputs[1].Textures[1] = FRDGTextureAccess{Handle,
			{ERHITextureAspect::Color, 1, 1, 0, 1}, ERDGUse::Read, ERHIAccess::ComputeShaderRead};
		Builder.AddPass("Frozen", Parameters, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull, RDGTest::Noop);
		RDGTest::Execute(Builder);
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
			const auto Handle = CreateTestTexture(Builder, "Dead", MakeGraphTexture("Dead"));
			auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
			Parameters->Textures[0] = FRDGTextureAccess{Handle, WholeColor(), Case.Use, Case.Access, Case.bDiscard};
			auto Declare = [&] { Builder.AddPass("Dead", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, RDGTest::Noop); };
			if (Case.Access == ERHIAccess::None)
				EXPECT_DEATH(Declare(), "required access invalid");
			else
				EXPECT_RDG_CHECK(Declare(), std::string(Case.Error));
		}
	}

	TEST_F(FRDGTests, InstanceAccessRejectsInvalidTextureRangesAndForeignHandles)
	{
		for (uint32 Case = 0; Case < 3; ++Case)
		{
			FRDGBuilder Builder, Other;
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
				const auto Handle = Other.RegisterExternalBuffer(Buffer, "Buffer", ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
				Parameters->Buffer = {Handle, ERDGUse::Read, ERHIAccess::ComputeShaderRead};
			}
			EXPECT_DEATH(Builder.AddPass("Dead", Parameters, ERDGPassFlags::Compute, RDGTest::Noop), Case == 0 ? "texture range invalid" : "resource handle invalid");
		}
	}

	TEST_F(FRDGTests, InstanceAccessAllowsCopiedResourceReference)
	{
		FRDGBuilder Builder;
		const auto Handle = Builder.RegisterExternalTexture(MakeGraphTexture("Input"), "Input",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FInstanceAccessParameters>();
		Parameters->Textures[0] = FRDGTextureAccess{Handle, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead};
		Builder.AddPass("Copied", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[](FRHICommandListImmediate&, const FInstanceAccessParameters& Values) {
				const auto Copy = Values.Textures[0];
				EXPECT_NE(Copy.Texture->GetRHI(), nullptr);
			});
		Builder.Execute(GetCommandList());
	}

	TEST_F(FRDGTests, PassNamesSurviveTemporaryInputsAndScopeChanges)
	{
		FRDGBuilder Graph;
		Graph.BeginCapture();
		auto Inputs = Graph.AllocParameters<RDGTest::FEmpty>();
		auto Record = [](FRHICommandListImmediate&) {};
		Graph.AddPass(RDG_EVENT_NAME("Static"), Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, Record);
		std::string Dynamic = "BorrowedName";
		Graph.AddPass(Dynamic, Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, Record);
		const auto Face = RDG_EVENT_NAME("{}.Face{}", Dynamic, 3);
		Dynamic.assign(128, 'x');
		Graph.AddPass(Face, Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, Record);
		Graph.SetNameScope("View[0]");
		Graph.AddPass(RDG_EVENT_NAME("Static"), Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, Record);
		Graph.AddPass(RDG_EVENT_NAME("Dynamic{}", 7), Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, Record);
		Graph.SetNameScope({});
		Graph.Execute(GetCommandList());
		const auto Passes = Graph.Capture().Passes;
		ASSERT_EQ(Passes.size(), 5u);
		EXPECT_EQ(Passes[0].Name, "Static");
		EXPECT_EQ(Passes[1].Name, "BorrowedName");
		EXPECT_EQ(Passes[2].Name, "BorrowedName.Face3");
		EXPECT_EQ(Passes[3].Name, "View[0]/Static");
		EXPECT_EQ(Passes[4].Name, "View[0]/Dynamic7");
	}

	TEST_F(FRDGTests, BreadcrumbNamesSurviveGraphDestruction)
	{
		static constexpr char Bytes[] = "Scene.Fixed";
		static constexpr std::string_view Label = Bytes;
		struct FNameContext final : FBarrierRecordingContext
		{
			auto RHIBeginBreadcrumbGPU(const FRHIBreadcrumbNode& Node) -> void override
			{
				FBarrierRecordingContext::RHIBeginBreadcrumbGPU(Node);
				if (Node.Name == Label) EXPECT_EQ(Node.Name.data(), Bytes);
				Names.emplace_back(Node.Name);
			}
			std::vector<std::string> Names;
		} Context;
		FRHICommandListExecutor Executor(Context);
		{
			FRDGBuilder Graph;
			auto* Inputs = Graph.AllocParameters<RDGTest::FEmpty>();
			auto Record = [](FRHICommandListImmediate&) {};
			Graph.AddPass(RDG_EVENT_NAME(Label), Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, Record);
			Graph.AddPass(RDG_EVENT_NAME("Face{}", 2), Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, Record);
			Graph.SetNameScope("View");
			Graph.AddPass("Depth", Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, Record);
			Graph.Execute(Executor.GetImmediateCommandList());
		}
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.BreadcrumbDepth, 0u);
		if (IsRHICommandDiagnosticsEnabled())
			EXPECT_EQ(Context.Names, (std::vector<std::string>{"Scene.Fixed", "Face2", "View/Depth"}));
		else EXPECT_TRUE(Context.Names.empty());
	}

	TEST_F(FRDGTests, UnexecutedPassRetainsItsCaptureUntilGraphDestruction)
	{
		std::weak_ptr<int> Token;
		{
			FRDGBuilder Graph;
			auto Inputs = Graph.AllocParameters<RDGTest::FEmpty>();
			auto Owner = std::make_shared<int>();
			Token = Owner;
			Graph.AddPass("Unexecuted", Inputs, ERDGPassFlags::Copy,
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
		Outputs->Writes.Buffer1 = {Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Writes.Texture1 = {Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Writes.Texture2 = {Texture, {ERHITextureAspect::Color, 1, 1, 0, 1},
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true};
		Outputs->Ready = Ready;
		uint32 Observed = 0;
		Graph.AddPass(std::string("AlignedMixed"), Outputs, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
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
		const auto* Submitted = Inputs;
		Graph.AddPass("Immediate", Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
			[State = std::make_unique<uint32>(1), Submitted, &ImmediateCalls](
				FRHICommandListImmediate&, const RDGTest::FEmpty& Values) mutable {
				EXPECT_EQ(&Values, Submitted);
				ImmediateCalls += *State;
				State.reset();
			});
		Graph.AddPass("Owned", Inputs, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
			[State = std::make_unique<uint32>(2), Submitted, &OwnedCalls](
				FRHICommandList&, const RDGTest::FEmpty& Values) {
				EXPECT_EQ(&Values, Submitted);
				OwnedCalls += *State;
			});
		for (uint32 Index = 0; Index < 32; ++Index)
			RDGTest::AddPass(Graph, "Grow", RDGTest::FEmpty{}, ERDGPassFlags::Copy);
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		Graph.Execute(Executor.GetImmediateCommandList());
		Executor.Submit(ERHISubmitFlags::None);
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
			if (Shape == 1)
				RDGTest::AddPass(Builder, "EmptyParameters", RDGTest::FEmpty{}, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
					[&](FRHICommandListImmediate&) { ++Calls; });
			if (Shape == 2)
			{
				auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();

				const auto* Submitted = Parameters;
				Builder.AddPass("Parameterized", Parameters, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
					[&, Submitted](FRHICommandListImmediate&, const FNestedGraphParameters& Values) { EXPECT_EQ(&Values, Submitted); ++Calls; });
			}
			Builder.Execute(GetCommandList());
			EXPECT_EQ(Builder.GetState(), ERDGBuilderState::Recorded);
			const auto Capture = Builder.Capture();
			EXPECT_DEATH(Builder.Execute(GetCommandList()), "Building state");
			EXPECT_EQ(Calls, Shape == 0 ? 0 : 1);
			EXPECT_EQ(Builder.GetTiming().ExecuteMicroseconds, Capture.Timing.ExecuteMicroseconds);
		}
	}

	TEST_F(FRDGTests, ExecutionTimingIsOptInAndIndependentOfCapture)
	{
		for (const bool bMeasure : {false, true})
		{
			FRDGBuilder Builder;
			if (bMeasure) Builder.BeginTiming();
			RDGTest::AddPass(Builder, "TimedPass", RDGTest::FEmpty{}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
				[](FRHICommandListImmediate&) { std::this_thread::sleep_for(std::chrono::milliseconds(2)); });
			Builder.Execute(GetCommandList());
			const auto Stats = Builder.GetTiming();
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

	TEST_F(FRDGTests, QueuedTextureUploadsOwnPitchedCubeSourcesAndTransitionToCompute)
	{
		FTextureUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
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
			std::fill(Source.begin(), Source.end(), std::byte{99});
			auto Params = Builder.AllocParameters<FInstanceAccessParameters>();
			Params->Textures[0] = FRDGTextureAccess{Texture, Range, ERDGUse::Read,
				ERHIAccess::ComputeShaderRead, false};
			Builder.AddPass("ComputeConsumer", Params, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
				[&Context](FRHICommandList& Commands, const FInstanceAccessParameters& P) {
					const auto& Input = P.Textures[0];
					Commands.EnqueueLambda([&Context, Resource = Input.Texture->GetRHI(), Range = Input.Range] {
						EXPECT_TRUE(EnumHasAllFlags(Context.LastAccess({Resource, Range}), ERHIAccess::ComputeShaderRead));
					});
				});
			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

			const auto Capture = Builder.Capture();
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 2u);
			EXPECT_EQ(Fields[0].TextureRange, Range);
			EXPECT_TRUE(Fields[0].bDiscard);
		}
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 1u);
		EXPECT_EQ(Context.Uploads[0].Mip, 1u);
		EXPECT_EQ(Context.Uploads[0].Layer, 2u);
		EXPECT_EQ(Context.Uploads[0].Data,
			(FByteBuffer{std::byte{5}, std::byte{6}, std::byte{9}, std::byte{10}}));
	}

	TEST_F(FRDGTests, QueuedVolumePatchRetainsItsInitialProducerWhenCulling)
	{
		FTextureUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Texture = Builder.CreateTexture({.Texture =
			FRHITextureCreateDesc::Create3D("Volume").SetExtent(2, 2).SetDepth(2)
				.SetFormat(EPixelFormat::R8_UNORM).SetFlags(ETextureCreateFlags::DestinationCopy)}, "Volume");
		FByteBuffer Source(40, std::byte{99});
		for (const size_t Index : {17u, 18u, 21u, 22u, 29u, 30u, 33u, 34u})
			Source[Index] = std::byte{7};
		Builder.QueueTextureUpload(Texture, 0, {0, 0, 0, 1, 1, 1, 2, 2, 2}, 4, 12, Source);
		std::fill(Source.begin(), Source.end(), std::byte{0});
		Builder.QueueTextureUpload(Texture, 0,
			{1, 1, 1, 0, 0, 0, 1, 1, 1}, 1, 1, FByteBuffer{std::byte{9}}, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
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
		Builder.QueueTextureUpload(Texture, 0, 0, {0, 0, 4, 4, 8, 8}, 48, Source, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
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
		EXPECT_DEATH(RDGTest::Execute(Builder), "resource producer missing");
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

	TEST_F(FScheduledRDGTests, SegmentedPayloadResolvesAfterSetupAndRecordsOneExactRange)
	{
		FUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		uint32 Calls = 0;
		{
			FRDGBuilder Graph;
			Graph.BeginCapture();
			const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(16, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy)}, "Segments");
			auto Parts = Tasks::Launch("SegmentedPayload", [] {
				return std::vector<FByteBuffer>{FByteBuffer(4, std::byte{3}), FByteBuffer(4, std::byte{5})};
			});
			Graph.QueueBufferUploadPayload(Buffer, 4, [Parts, &Calls] {
				++Calls;
				return FRHIBufferUploadData::TakeSegments(std::move(Parts.GetResult()));
			}, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
			EXPECT_EQ(Calls, 0u);
			Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
			EXPECT_EQ(Calls, 1u);
			const auto Capture = Graph.Capture();
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 1u);
			EXPECT_EQ(Fields[0].BufferOffset, 4u);
			EXPECT_EQ(Fields[0].BufferSize, 8u);
		}
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 1u);
		EXPECT_EQ(Context.Uploads.front().Offset, 4u);
		FByteBuffer Expected(4, std::byte{3});
		Expected.resize(8, std::byte{5});
		EXPECT_EQ(Context.Uploads.front().Data, Expected);
	}

	TEST_F(FScheduledRDGTests, GeneratedUploadUsesOutputSizeAndFillsAfterGraphRetirement)
	{
		FUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		{
			FRDGBuilder Graph;
			Graph.BeginCapture();
			const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(20, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy)}, "Generated");
			auto Parts = Tasks::Launch("GeneratedPayload", [] {
				return std::vector<std::vector<uint16>>{{5, 8}, {}, {2}};
			});
			Graph.QueueBufferUploadPayload(Buffer, 4, [Parts] {
				constexpr auto Fill = [](std::span<const uint16> Source, std::span<std::byte> Out) noexcept {
					for (uint32 I = 0; I < Source.size(); ++I)
					{
						const uint32 Value = 10 * Source[I] + I;
						std::memcpy(Out.data() + I * sizeof(Value), &Value, sizeof(Value));
					}
				};
				return FRHIBufferUploadData::TakeSegments<uint16, uint32, Fill>(std::move(Parts.GetResult()));
			}, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
			Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
			const auto Capture = Graph.Capture();
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 1u);
			EXPECT_EQ(Fields.front().BufferOffset, 4u);
			EXPECT_EQ(Fields.front().BufferSize, 12u);
		}
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 1u);
		const std::array<uint32, 3> Expected{50, 81, 20};
		ASSERT_EQ(Context.Uploads.front().Data.size(), sizeof(Expected));
		EXPECT_EQ(std::memcmp(Context.Uploads.front().Data.data(), Expected.data(), sizeof(Expected)), 0);
	}

	TEST_F(FRDGTests, DeferredAndFixedUploadsPreserveRangesAndWriteDependencies)
	{
		for (bool Deferred : {false, true})
		{
			FUploadRecordingContext Context;
			FRHICommandListExecutor Executor(Context);
			FTestRDGAllocator Allocator;
			FRDGBuilder Graph;
			Graph.BeginCapture();
			uint32 Calls = 0;
			auto Payload = [&] { ++Calls; return FByteBuffer(16, std::byte{1}); };
			const auto Buffer = Deferred ? Graph.CreateStructuredBufferOwned("Data", 4, Payload)
				: Graph.CreateStructuredBufferOwned("Data", 4, Payload());
			auto Tail = [&] { ++Calls; return FByteBuffer(4, std::byte{2}); };
			if (Deferred) Graph.QueueBufferUploadOwned(Buffer, 12, Tail, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
			else Graph.QueueBufferUploadOwned(Buffer, 12, Tail(), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
			const auto View = Graph.CreateSRV(Buffer);
			EXPECT_EQ(Buffer->HasSize(), !Deferred);
			Graph.Execute(Executor.GetImmediateCommandList(), &Allocator);
			Executor.Submit(ERHISubmitFlags::None);
			EXPECT_EQ(Calls, 2u);
			EXPECT_EQ(View->GetRange().Size, 16u);
			ASSERT_EQ(Context.Uploads.size(), 2u);
			EXPECT_EQ(Context.Uploads[0].Data, FByteBuffer(16, std::byte{1}));
			EXPECT_EQ(Context.Uploads[1].Data, FByteBuffer(4, std::byte{2}));
			EXPECT_EQ(Context.Uploads[1].Offset, 12u);
			const auto Capture = Graph.Capture();
			const auto Fields = PresentFields(Capture);
			ASSERT_EQ(Fields.size(), 2u);
			EXPECT_EQ(Fields[0].BufferSize, 16u);
			EXPECT_EQ(Fields[1].BufferOffset, 12u);
			EXPECT_EQ(Fields[1].BufferSize, 4u);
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
		Builder.QueueBufferUpload(Buffer, 0, Source, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
		FByteBuffer Owned{std::byte{5}, std::byte{6}};
		const auto Address = reinterpret_cast<uintptr_t>(Owned.data());
		Builder.QueueBufferUploadOwned(Buffer, 8, std::move(Owned), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
		std::fill(Source.begin(), Source.end(), std::byte{9});

		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.Uploads.size(), 2u);
		EXPECT_EQ(Context.Uploads[0].Offset, 0u);
		EXPECT_EQ(Context.Uploads[0].Data,
			(FByteBuffer{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}}));
		EXPECT_EQ(Context.Uploads[1].Offset, 8u);
		EXPECT_EQ(Context.Uploads[1].SourceAddress, Address);
		EXPECT_EQ(Context.Uploads[1].Data,
			(FByteBuffer{std::byte{5}, std::byte{6}}));
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 2u);
		EXPECT_EQ(Fields[0].BufferOffset, 0u);
		EXPECT_EQ(Fields[0].BufferSize, 4u);
		EXPECT_EQ(Fields[1].BufferOffset, 8u);
		EXPECT_EQ(Fields[1].BufferSize, 2u);
	}

	TEST_F(FScheduledRDGTests, QueuedUploadsOwnReplayDataAcrossGraphDestruction)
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
						FByteBuffer(Cases[Case][Index], static_cast<std::byte>(Index + 1)), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
				Builder.Execute(Executor->GetImmediateCommandList(), &Allocator);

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

	TEST_F(FRDGTests, QueuedUploadsRespectCullingAndInterveningCallbacks)
	{
		FUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		FRDGBuilder Builder;
		const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc(16, 4, EBufferUsageFlags::DestinationCopy)};
		const auto Live = Builder.CreateBuffer(Desc, "Live");
		const auto Dead = Builder.CreateBuffer(Desc, "Dead");
		const auto First = Builder.QueueBufferUploadOwned(Live, 0, FByteBuffer(16, std::byte{1}), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
		Builder.QueueBufferUploadOwned(Dead, 0, FByteBuffer(16, std::byte{99}));
		size_t ObservedUploads = 0;
		const auto Observe = RDGTest::AddPass(Builder, "Observe", RDGTest::FEmpty{}, ERDGPassFlags::Copy,
			[&](FRHICommandListImmediate& Commands) {
				Commands.EnqueueLambda([&] { ObservedUploads = Context.Uploads.size(); });
			});
		const auto Second = Builder.QueueBufferUploadOwned(Live, 0, FByteBuffer(16, std::byte{2}), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
		const auto Third = Builder.QueueBufferUploadOwned(Live, 0, FByteBuffer(16, std::byte{3}), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
		EXPECT_NE(First, Second);
		EXPECT_NE(Second, Third);
		Builder.AddPassDependency(First, Observe);
		Builder.AddPassDependency(Observe, Second);
		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);

		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(ObservedUploads, 1u);
		ASSERT_EQ(Context.Uploads.size(), 3u);
		for (size_t Index = 0; Index < 3; ++Index)
			EXPECT_EQ(Context.Uploads[Index].Data.front(), static_cast<std::byte>(Index + 1));
	}

	TEST_F(FScheduledRDGTests, ReplayObservesTheInterveningUpload)
	{
		FUploadRecordingContext Context;
		FRHICommandListExecutor Executor(Context);
		FTestRDGAllocator Allocator;
		FRDGBuilder Builder;
		std::vector<size_t> Replay;
		auto AddObserver = [&] {
			Builder.AddPass("Observer", Builder.AllocParameters<FFirstLifetimeGraphParameters>(), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
				[&](FRHICommandList& Commands, const FFirstLifetimeGraphParameters&) {
					Commands.EnqueueLambda([&] { Replay.push_back(Context.Uploads.size()); });
				});
		};
		const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(16, 4, EBufferUsageFlags::DestinationCopy)}, "Upload");
		AddObserver();
		Builder.QueueBufferUploadOwned(Buffer, 0, FByteBuffer(16), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull);
		AddObserver();
		Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Replay, (std::vector<size_t>{0, 1}));
		ASSERT_EQ(Context.Uploads.size(), 1u);
		EXPECT_EQ(Context.BreadcrumbDepth, 0u);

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
		const auto Buffer = Builder.CreateStructuredBuffer("Elements", 4, Source);
		FBufferRHIRef Output;
		Builder.QueueBufferExtraction(Buffer, &Output, ERHIAccess::ComputeShaderRead);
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
		const auto Pass = Builder.AddPass("Write", Parameters, ERDGPassFlags::Copy, RDGTest::Noop);
		Builder.Execute(GetCommandList());
		EXPECT_DEATH(Builder.AddPass("Late", Parameters, ERDGPassFlags::Copy, RDGTest::Noop), "require Building state");
		EXPECT_DEATH(Builder.AllocParameters<FNestedGraphParameters>(), "require Building state");
		EXPECT_DEATH(Builder.BeginTiming(), "require Building state");
		EXPECT_DEATH(Builder.AddPassDependency(Pass, Pass), "require Building state");
		EXPECT_DEATH(Builder.QueueBufferExtraction({}, nullptr, ERHIAccess::None), "require Building state");
	}

	TEST_F(FRDGTests, AllocatorAndCallbackRejectReentrantExecution)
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
			EXPECT_FALSE(Extraction);
			EXPECT_EQ(Calls, 0);
			EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "Building state");
		};
		RDGTest::AddPass(Builder, "Write",
			RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute,
			[&](FRHICommandListImmediate&) {
				++Calls;
				EXPECT_EQ(Builder.GetState(), ERDGBuilderState::Recording);
				EXPECT_FALSE(Extraction);
				EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "Building state");
			});
		Builder.Execute(GetCommandList(), &Allocator);
		EXPECT_EQ(AllocatorCalls, 1);
		EXPECT_EQ(Calls, 1);
		EXPECT_TRUE(Extraction);
	}

	TEST_F(FRDGTests, ReentrantDeclarationFailsBeforeChangingGraph)
	{
		for (bool InAllocator : {false, true})
		{
			FRDGBuilder Builder;
			FTestRDGAllocator Allocator;

			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "Buffer");
			RDGTest::AddPass(Builder, "Write",
				RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
				[&](FRHICommandListImmediate&) { CreateTestWordBuffer(Builder, "Late"); });
			if (InAllocator) Allocator.OnAllocate = [&] { CreateTestWordBuffer(Builder, "Late"); };
			EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList(), &Allocator)), "require Building state");
		}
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
		Parameters->Textures[0] = Builder.CreateSRV(HandleA, {ERHITextureAspect::Color, 0, 1, 0, 1});
		Parameters->Textures[1] = Builder.CreateSRV(HandleB, {ERHITextureAspect::Color, 1, 1, 0, 1});
		bool bExecuted = false;
		Builder.AddPass("Composed",
			Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate&,
				const FComposedTextureArrayParameters& Values) {
				EXPECT_EQ(Values.Textures[0]->GetRHI()->GetTexture(), TextureA.GetReference());
				EXPECT_EQ(Values.Textures[1]->GetRHI()->GetTexture(), TextureB.GetReference());
				EXPECT_EQ(Values.Textures[1]->GetRHI()->GetDesc().Texture.Range.FirstMip, 1u);
				bExecuted = true;
			});
		Builder.AddPass("Compute", Parameters, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull, RDGTest::Noop);

		Builder.Execute(GetCommandList());
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 4u);
		EXPECT_EQ(Fields[0].Access, ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Fields[2].Access, ERHIAccess::ComputeShaderRead);
		EXPECT_EQ(Fields[3].TextureRange.FirstMip, 1u);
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

	TEST_F(FRDGTests, ShaderBindingRequiresTheExecutingCommandListAndParameterObject)
	{
		const auto Record = [&](bool bUseOtherList) {
			FTextureArrayFixture Fixture;
			FRDGBuilder Graph;
			auto Parameters = Graph.AllocParameters<FComposedTextureArrayParameters>();
			const auto* Declared = Parameters;
			Graph.AddPass("CheckShaderBinding", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
				[bUseOtherList, Declared, Shader = Fixture.Shader](FRHICommandListImmediate& Commands) {
					FRHICommandList Other;
					FRHIComputeCommandList& List = bUseOtherList ? Other : Commands;
					const auto Copy = *Declared;
					SetShaderParameters(List, Shader, bUseOtherList ? *Declared : Copy);
				});
			Graph.Execute(GetCommandList());
		};
		EXPECT_DEATH(Record(true), "executing pass command list");
		EXPECT_DEATH(Record(false), "copied or foreign parameter object");
	}

	TEST_F(FRDGTests, ShaderBindingRejectsMismatchedReflectionArrayExtent)
	{
		FShaderType Type("TextureArrayMismatch", "/Unit/Array", EShaderFrequency::Fragment, "main", {},
			nullptr, {}, GetShaderParametersMetadataOrNull<FTextureArrayShader>());
		FShaderMapBase Map;
		const std::array Entries{&Type};
		FTestShaderParameters Fixture;
		Fixture.push_back({.Name = "Textures", .StageFlags = EShaderStageFlags::Fragment,
			.Type = ERHIBindingType::Texture, .ArraySize = 1});
		EXPECT_FALSE(Map.Initialize(Entries,
			{EShaderBuildStatus::Ok, {FShaderCompilerOutput::Finalize(Testing::MakeTestShaderInput(EShaderFrequency::Fragment, {}, std::move(Fixture))).value()}}, VulkanShaderTarget));
	}

	TEST_F(FRDGTests, ShaderPruningKeepsInterleavedViewsAndCullsUnusedArrayProducer)
	{
		FTextureArrayFixture::FDevice Device;
		TGuardValue<FDynamicRHI*> Override(GDynamicRHI, &Device);
		const auto Sampler = MakeRefCount<FRHISampler>();
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Unused = CreateTestTexture(Builder, "Unused", MakeGraphTexture("Unused"));
		RDGTest::AddPass(Builder, "UnusedProducer",
			RDGTest::ColorTarget({Unused, WholeColor()}), ERDGPassFlags::Raster);
		const auto Input = Builder.RegisterExternalTexture(MakeGraphTexture("Used"), "Used",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Backing = MakeRefCount<FRHIBuffer>(
			FRHIBufferCreateDesc::Create("InputBuffer", 64, 4, EBufferUsageFlags::StructuredBuffer));
		const auto Buffer = Builder.RegisterExternalBuffer(Backing, "InputBuffer",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);

		auto Parameters = Builder.AllocParameters<FPruningShader::FParameters>();
		Parameters->Nested.Textures.fill(Builder.CreateSRV(Unused, WholeColor()));
		const auto InputView = Builder.CreateSRV(Input, WholeColor());
		Parameters->FirstInput = InputView;
		Parameters->SecondInput = InputView;
		Parameters->InputBuffer = Builder.CreateSRV(Buffer);

		FShaderType Shader("Prune", "/Unit/Prune", EShaderFrequency::Fragment, "main", {},
			&CreateDefaultShaderInstance<FPruningShader>, {}, GetShaderParametersMetadataOrNull<FPruningShader>());
		FShaderMapBase Map;
		const std::array Entries{&Shader};
		FTestShaderParameters Fixture;
		Fixture.push_back({.Name = "SecondInput", .Type = ERHIBindingType::Texture});
		Fixture.push_back({.Name = "InputBuffer", .BindingIndex = 1, .Type = ERHIBindingType::BufferSRV,
			.ResourceShape = EShaderResourceShape::Buffer});
		Fixture.push_back({.Name = "FirstInput", .BindingIndex = 2, .Type = ERHIBindingType::Texture});
		Fixture.push_back({.Name = "InputSampler", .BindingIndex = 3, .Type = ERHIBindingType::Sampler});
		auto Result = Map.Initialize(Entries,
			{EShaderBuildStatus::Ok, {FShaderCompilerOutput::Finalize(Testing::MakeTestShaderInput(EShaderFrequency::Fragment, {}, std::move(Fixture))).value()}}, VulkanShaderTarget);
		ASSERT_TRUE(Result) << Result.error();

		bool bExecuted = false;
		ClearUnusedGraphResources(TShaderRef<FPruningShader>(static_cast<FPruningShader*>(Map.GetShader(&Shader))), Parameters);
		Builder.AddPass("Consume", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate& Commands, const FPruningShader::FParameters& Frozen) {
				FPruningShader::FParameters Draw{};
				Draw.InputSampler = Sampler.GetReference();
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				SetShaderParameters(Commands, TShaderRef<FPruningShader>(
					static_cast<FPruningShader*>(Map.GetShader(&Shader))), Frozen, Draw);
				for (const auto& Element : Frozen.Nested.Textures)
					EXPECT_EQ(Element, nullptr);
				EXPECT_EQ(Frozen.FirstInput, InputView);
				EXPECT_EQ(Frozen.SecondInput, InputView);
				ASSERT_TRUE(Frozen.InputBuffer);
				EXPECT_EQ(Frozen.InputBuffer->GetBuffer(), Buffer);
				bExecuted = true;
			});
		Builder.Execute(GetCommandList());

		EXPECT_TRUE(bExecuted);
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.Passes.size(), 1u);
		EXPECT_EQ(Snapshot.Passes.front().Name, "Consume");
	}

	TEST_F(FScheduledRDGTests, ComputePassResolvesOnlyLiveWorkAndRetainsIndirectArguments)
	{
		struct FDevice final : Testing::FStubDynamicRHI
		{
			FDevice()
			{
				InitializePipelineStateCache(*RHIGetCapabilities(), {
					.FindCompute = [](const auto&) { return FComputePipelineStateRHIRef{}; },
					.CreateCompute = [](const auto& Inputs, const auto&) {
						return MakeRefCount<FRHIComputePipelineState>(Inputs.Initializer.ComputeShader);
					}});
			}
			auto RHICreateShader(const FShaderCode& Code) noexcept -> FShaderRHIRef override
			{ return MakeRefCount<FRHIShader>(Code); }
		} Device;
		TGuardValue<FDynamicRHI*> Override(GDynamicRHI, &Device);
		struct FContext final : FIndirectRecordingContext
		{
			void RHISetShaderParameters(FRHIShader*, const std::span<const FRHIShaderParameterResource>&) override {}
		} Backend;
		FRHICommandListExecutor Executor(Backend);
		using FParameters = FComputeBufferShader::FParameters;
		FShaderType Type("DispatchTest", "/Unit/Dispatch", EShaderFrequency::Compute, "main", {},
			&CreateDefaultShaderInstance<FComputeBufferShader>, {}, GetShaderParametersMetadataOrNull<FComputeBufferShader>());
		FShaderMapBase Map;
		const std::array Entries{&Type};
		auto Result = Map.Initialize(Entries, {EShaderBuildStatus::Ok,
			{FShaderCompilerOutput::Finalize(Testing::MakeTestShaderInput(EShaderFrequency::Compute, {}, {})).value()}},
			VulkanShaderTarget);
		ASSERT_TRUE(Result) << Result.error();
		const TShaderRef<FComputeBufferShader> Shader(static_cast<FComputeBufferShader*>(Map.GetShader(&Type)));
		EXPECT_FALSE(FComputeShaderUtils::TryPrepare(TShaderRef<FComputeBufferShader>{}, "Missing"));
		FRDGBuilder Graph;
		Graph.BeginCapture();
		const auto Flags = ERDGPassFlags::AsyncCompute | ERDGPassFlags::NeverCull;
		int Evaluations = 0;
		auto Groups = Tasks::Launch("DispatchSize", [] { return FComputeShaderUtils::FGroupCount{2, 1, 1}; });
		auto* P = Graph.AllocParameters<FParameters>();
		P->OutputBuffer = Graph.CreateUAV(Graph.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "UnusedOutput"));
		const auto CulledPass = FComputeShaderUtils::AddPass(Graph, "Culled", Shader, P, [] {
			ADD_FAILURE() << "Culled group count was evaluated";
			return FComputeShaderUtils::FGroupCount{1, 1, 1};
		});
		EXPECT_FALSE(P->OutputBuffer);
		const auto EmptyPass = FComputeShaderUtils::AddPass(Graph, "Empty", Flags, Shader, Graph.AllocParameters<FParameters>(),
			{1, 0, 1});
		FComputeShaderUtils::AddPass(Graph, "Deferred", Flags, Shader, Graph.AllocParameters<FParameters>(), [Groups, &Evaluations] {
			++Evaluations;
			return Groups.GetResult();
		});
		EXPECT_EQ(Evaluations, 0);
		const auto Args = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Args", 16, 4, EBufferUsageFlags::DrawIndirect));
		SeedExternalAccess(Args.GetReference(), ERHIAccess::IndirectArgumentRead);
		const auto Buffer = Graph.RegisterExternalBuffer(Args, "Args", ERHIAccess::IndirectArgumentRead, ERHIAccess::IndirectArgumentRead);
		const auto Pipeline = PipelineStateCache::TryGetOrCreateComputePipelineState({Shader.GetRHIShader()});
		ASSERT_TRUE(Pipeline);
		ASSERT_EQ(Pipeline->Wait(), ERHIPipelineState::Ready);
		const auto Ready = FComputeShaderUtils::TryPrepare(Shader, "Ready");
		ASSERT_TRUE(Ready);
		FComputeShaderUtils::AddPass(Graph, "Indirect", Flags, *Ready, Graph.AllocParameters<FParameters>(), Buffer, 4);
		Graph.Execute(Executor.GetImmediateCommandList());
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Evaluations, 1);
		EXPECT_TRUE(Graph.IsPassCulled(CulledPass));
		EXPECT_FALSE(Graph.IsPassCulled(EmptyPass));
		EXPECT_EQ(std::ranges::count(Backend.Operations, "Dispatch"), 1);
		ASSERT_EQ(Backend.IndirectOperations.size(), 1u);
		EXPECT_EQ(Backend.IndirectOperations.front().first, Args.GetReference());
		EXPECT_EQ(Backend.IndirectOperations.front().second, 4u);
		const auto Capture = Graph.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 1u);
		EXPECT_EQ(Fields.front().Access, ERHIAccess::IndirectArgumentRead);

		auto DispatchInvalid = [&](uint64 Offset) {
			FRDGBuilder Invalid;
			const auto Indirect = Invalid.RegisterExternalBuffer(Args, "Args", ERHIAccess::IndirectArgumentRead,
				ERHIAccess::IndirectArgumentRead);
			FComputeShaderUtils::AddPass(Invalid, "Invalid", Flags, Shader,
				Invalid.AllocParameters<FParameters>(), Indirect, Offset);
			Invalid.Execute(Executor.GetImmediateCommandList());
		};
		EXPECT_DEATH(DispatchInvalid(2), "Invalid indirect arguments");
		EXPECT_DEATH(DispatchInvalid(8), "Invalid indirect arguments");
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

		auto Parameters = Builder.AllocParameters<FComputeBufferShader::FParameters>();
		Parameters->InputBuffer = Builder.CreateSRV(Input);
		Parameters->OutputBuffer = Builder.CreateUAV(Unused);
		const auto* Metadata = GetShaderParametersMetadataOrNull<FComputeBufferShader>();
		FShaderType Shader("PruneCompute", "/Unit/Prune", EShaderFrequency::Compute, "main", {},
			&CreateDefaultShaderInstance<FComputeBufferShader>, {}, Metadata);
		FShaderMapBase Map;
		const std::array Entries{&Shader};
		FTestShaderParameters Fixture;
		Fixture.push_back({.Name = "InputBuffer", .Type = ERHIBindingType::BufferSRV,
			.ResourceShape = EShaderResourceShape::Buffer});
		auto Result = Map.Initialize(Entries,
			{EShaderBuildStatus::Ok, {FShaderCompilerOutput::Finalize(Testing::MakeTestShaderInput(EShaderFrequency::Compute, {}, std::move(Fixture))).value()}}, VulkanShaderTarget);
		ASSERT_TRUE(Result) << Result.error();

		bool bExecuted = false;
		ClearUnusedGraphResources(TShaderRef<FComputeBufferShader>(
			static_cast<FComputeBufferShader*>(Map.GetShader(&Shader))), Parameters);
		Builder.AddPass("Compute", Parameters, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate&, const FComputeBufferShader::FParameters& Frozen) {
				ASSERT_TRUE(Frozen.InputBuffer);
				EXPECT_EQ(Frozen.InputBuffer->GetBuffer(), Input);
				EXPECT_FALSE(Frozen.OutputBuffer);
				bExecuted = true;
			});
		Builder.Execute(GetCommandList());

		EXPECT_TRUE(bExecuted);
	}

	TEST_F(FRDGTests,
		ComposedShaderSubmissionRejectsMissingReflectedResource)
	{
		FTextureArrayFixture Fixture;
		FRDGBuilder Builder;
		auto Parameters = Builder.AllocParameters<
			FComposedTextureArrayParameters>();
		const auto First = Builder.RegisterExternalTexture(MakeGraphTexture("First"), "First",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		Parameters->Textures[0] = Builder.CreateSRV(First, WholeColor());
		Builder.AddPass("ComposedOptional",
			Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[Shader = Fixture.Shader](FRHICommandListImmediate& Commands,
				const FComposedTextureArrayParameters& Values) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				SetShaderParameters(Commands, Shader, Values);
			});

		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
			"set 0, binding 0, element 1.*unavailable");
	}

	TEST_F(FRDGTests, AllocatesAlignedParametersWithExactRuntimeValues)
	{
		FRDGBuilder Builder;
		auto Parameters = Builder.AllocParameters<FGraphParameterLayoutFixture>();
		EXPECT_EQ(reinterpret_cast<uintptr_t>(Parameters) % 64u, 0u);

		auto Texture = MakeGraphTexture("ParameterTexture", 2);
		const auto TextureHandle = CreateTestTexture(Builder, "ParameterTexture", Texture);
		const auto BufferHandle = CreateTestWordBuffer(Builder, "ParameterBuffer");
		Parameters->Input = {TextureHandle,
			{ERHITextureAspect::Color, 1, 1, 0, 1}};
		Parameters->Buffers[0] = {};
		Parameters->RenderTargets[0] = {TextureHandle, WholeColor(2)};
		Parameters->Nested.Completion = BufferHandle;

		EXPECT_EQ(Parameters->Input.Texture, TextureHandle);
		EXPECT_EQ(Parameters->Input.Range.FirstMip, 1u);
		EXPECT_FALSE(Parameters->Buffers[0]);
		ASSERT_TRUE(Parameters->RenderTargets[0].Texture);
		EXPECT_EQ(Parameters->RenderTargets[0].Range.NumMips, 2u);
		EXPECT_EQ(Parameters->Nested.Completion, BufferHandle);
	}

	TEST_F(FRDGTests, ParameterAddressesSurviveGrowthAndReverseSubmission)
	{
		FRDGBuilder Builder;
		std::vector<FFirstLifetimeGraphParameters*> Parameters;
		for (size_t Index = 0; Index < 256; ++Index)
			Parameters.push_back(Builder.AllocParameters<FFirstLifetimeGraphParameters>());
		size_t Calls = 0;
		for (size_t Index = Parameters.size(); Index-- > 0;)
		{
			const auto* Address = Parameters[Index];
			if (Index % 2 == 0)
			{
				Builder.AddPass("Typed" + std::to_string(Index),
					Address, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, [&, Address](FRHICommandListImmediate&,
						const FFirstLifetimeGraphParameters& Values) {
						EXPECT_EQ(&Values, Address);
						++Calls;
					});
			}
			else
			{
				Builder.AddPass("Untyped" + std::to_string(Index), Address, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, [&](FRHICommandListImmediate&) { ++Calls; });
			}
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
			const auto Producer = Builder.AddPass("OwnedProducer", Write, ERDGPassFlags::Copy,
				[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
					EXPECT_FALSE(Recorded.IsFinished());
					Recorded.EnqueueLambda([&Replay] { Replay.push_back(1); });
				});
			auto Read = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
			const auto Consumer = Builder.AddPass("ImmediateConsumer", Read, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
				[&](FRHICommandListImmediate& Immediate, const FFirstLifetimeGraphParameters&) {
					EXPECT_EQ(&Immediate, &Commands);
					Immediate.EnqueueLambda([&Replay] { Replay.push_back(2); });
				});
			Builder.AddPassDependency(Producer, Consumer);
			Builder.Execute(Commands);
		}
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Replay, (std::vector<int>{1, 2}));
	}

	BEGIN_RDG_PARAMETERS(FCullingBufferParameters)
		RDG_PARAMETER_FIELD(Arguments, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
		RDG_PARAMETER_FIELD(Visibility, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();

	DEFINE_RDG_PARAMETERS(FCullingBufferParameters)

	TEST_F(FScheduledRDGTests, BufferConsumersReplayAfterTheirProducer)
	{
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		FRDGBuilder Builder;
		auto ArgumentsRHI = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Arguments",
			64, 4, EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::UnorderedAccess));
		auto VisibilityRHI = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Visibility",
			64, 4, EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess));
		SeedExternalAccess(ArgumentsRHI.GetReference(), ERHIAccess::ComputeShaderReadWrite);
		const auto Arguments = Builder.RegisterExternalBuffer(ArgumentsRHI, "Arguments",
			ERHIAccess::ComputeShaderReadWrite, ERHIAccess::IndirectArgumentRead);
		SeedExternalAccess(VisibilityRHI.GetReference(), ERHIAccess::ComputeShaderReadWrite);
		const auto Visibility = Builder.RegisterExternalBuffer(VisibilityRHI, "Visibility",
			ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderRead);
		std::vector<uint32> Replay;
		for (uint32 Index = 0; Index != 2; ++Index)
		{
			const bool bCull = Index == 0;
			auto Parameters = Builder.AllocParameters<FCullingBufferParameters>();
			Parameters->Arguments = {Arguments, bCull ? ERDGUse::Write : ERDGUse::Read,
				bCull ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::IndirectArgumentRead, bCull};
			Parameters->Visibility = {Visibility, bCull ? ERDGUse::Write : ERDGUse::Read,
				bCull ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::ComputeShaderRead, bCull};
			const auto* Declared = Parameters;
			Builder.AddPass(bCull ? "Cull" : "Consume", Parameters, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
				[&, Index, Declared](FRHICommandList& Commands) {
					EXPECT_EQ(Declared->Arguments.Buffer->GetRHI(), ArgumentsRHI.GetReference());
					EXPECT_EQ(Declared->Visibility.Buffer->GetRHI(), VisibilityRHI.GetReference());
					Commands.EnqueueLambda([&, Index] { Replay.push_back(Index); });
				});
		}
		Builder.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Replay, (std::vector<uint32>{0, 1}));
	}

	TEST_F(FScheduledRDGTests, ExplicitDependencyOrdersReplayWithCulledAndIndependentPasses)
	{
		std::vector<int> Replay;
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		FRDGBuilder Builder;
		auto AddCulledPass = [&](std::string_view Name) {
			Builder.AddPass(Name,
				Builder.AllocParameters<FFirstLifetimeGraphParameters>(), ERDGPassFlags::Copy,
				[](FRHICommandList&, const FFirstLifetimeGraphParameters&) {
					ADD_FAILURE() << "Unreachable recording callback ran";
				});
		};
		AddCulledPass("CulledPrefix");
		auto Write = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
		const auto Producer = Builder.AddPass("Producer", Write, ERDGPassFlags::Copy,
			[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
				Recorded.EnqueueLambda([&Replay] { Replay.push_back(1); });
			});
		AddCulledPass("CulledGap");
		const auto Independent = Builder.AddPass("Independent",
			Builder.AllocParameters<FFirstLifetimeGraphParameters>(), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
			[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
				Recorded.EnqueueLambda([&Replay] { Replay.push_back(2); });
			});
		auto Read = Builder.AllocParameters<FFirstLifetimeGraphParameters>();
		const auto Consumer = Builder.AddPass("Consumer", Read, ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
			[&](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
				Recorded.EnqueueLambda([&Replay] { Replay.push_back(3); });
			});
		Builder.AddPassDependency(Producer, Consumer);
		Builder.Execute(Commands);
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Replay.size(), 3u);
		EXPECT_TRUE(std::ranges::is_permutation(Replay, std::array{1, 2, 3}));
		EXPECT_LT(std::ranges::find(Replay, 1), std::ranges::find(Replay, 3));
	}

	TEST_F(FScheduledRDGTests, RecordedCommandsRetainPayloadsAcrossGraphDestruction)
	{
		std::array<std::weak_ptr<int>, 19> Owners;
		std::vector<int> Replay;
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		{
			FRDGBuilder Builder;
			for (uint32 Index = 0; Index < Owners.size(); ++Index)
			{
				Builder.AddPass(std::to_string(Index),
					Builder.AllocParameters<FFirstLifetimeGraphParameters>(), ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
					[&, Index](FRHICommandList& Recorded, const FFirstLifetimeGraphParameters&) {
						auto Payload = std::make_shared<int>(static_cast<int>(Index));
						Owners[Index] = Payload;
						Recorded.EnqueueLambda([Payload, &Replay] { Replay.push_back(*Payload); });
					});
			}
			Builder.Execute(Commands);
		}
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		ASSERT_EQ(Replay.size(), Owners.size());
		std::ranges::sort(Replay);
		for (uint32 Index = 0; Index < Owners.size(); ++Index)
		{
			EXPECT_EQ(Replay[Index], Index);
			EXPECT_TRUE(Owners[Index].expired());
		}
	}

	TEST_F(FRDGTests, RejectsMalformedGraphParameterMetadataAtomically)
	{
		FRDGBuilder Builder;
		auto* Parameters = Builder.AllocParameters<FMalformedGraphParameters>();
		EXPECT_DEATH(Builder.AddPass("BadOffset", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, RDGTest::Noop),
			"FMalformedGraphParameters.Texture");
	}

	TEST_F(FRDGTests, PublishesCpuResultOutsideResourceMetadata)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		// An imported texture already has contents, so the declared read needs no
		// producer pass of its own.
		const auto Texture = Builder.RegisterExternalTexture(
			MakeGraphTexture("DeferredTexture"), "DeferredTexture",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FDeferredResultParameters>();
		Parameters->Texture = {Texture, WholeColor()};
		auto& Count = Parameters->Count;
		Builder.CreateBuffer({.Buffer = FRHIBufferDesc(0, 4, EBufferUsageFlags::VertexBuffer)},
			"DeferredCount", sizeof(uint32), [&Count] { return Count = 7u; });
		Parameters->Generation = 11;
		const auto Pass = Builder.AddPass("DeferredResultPass", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[](FRHICommandListImmediate&, const FDeferredResultParameters&) {});
		ASSERT_TRUE(Pass.IsValid());
		EXPECT_EQ(Parameters->Count, 0u);
		RDGTest::Execute(Builder);
		EXPECT_EQ(Parameters->Count, 7u);
		EXPECT_EQ(Parameters->Generation, 11u);
		// One declared read; the CPU-only members must not appear as uses.
		const auto Uses = PresentFields(Builder.Capture());
		ASSERT_EQ(Uses.size(), 1u);
		EXPECT_EQ(Uses[0].FieldPath, "FDeferredResultParameters.Texture");
	}

	TEST_F(FRDGTests, RasterPassRejectsManagedAttachmentAtDeclaration)
	{
		FRDGBuilder Builder;
		const auto Texture = Builder.CreateTexture(
			DescribeGraphTexture(*MakeGraphTexture("ManagedRaster")),
			"ManagedRaster");
		auto Parameters = Builder.AllocParameters<FManagedRasterParameters>();
		Parameters->Color = {Texture, WholeColor()};
		EXPECT_DEATH(Builder.AddPass("ManagedRasterPass",
			Parameters, ERDGPassFlags::Raster,
			[](FRHICommandListImmediate&, const FManagedRasterParameters&) {}), "raster binding unsupported: ManagedRasterPass");
	}

	TEST_F(FRDGTests, RasterPassRejectsMissingAttachmentAtDeclaration)
	{
		FRDGBuilder Builder;
		const auto Texture = Builder.CreateTexture(
			DescribeGraphTexture(*MakeGraphTexture("RasterInput")), "RasterInput");
		auto Parameters = Builder.AllocParameters<FReadOnlyRasterParameters>();
		Parameters->Input = {Texture, WholeColor()};
		EXPECT_DEATH(Builder.AddPass("AttachmentFreeRasterPass",
			Parameters, ERDGPassFlags::Raster,
			[](FRHICommandListImmediate&, const FReadOnlyRasterParameters&) {}), "raster binding unsupported");
	}

	TEST_F(FRDGTests, ParameterViewSkipsAbsentUniformsAndChecksGraphOwnership)
	{
		struct FUniform
		{
			FRDGTextureSRVRef Input;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{
					MakeRDGTextureSRVMetadata<FUniform, decltype(Input)>("Input", offsetof(FUniform, Input))};
				static const FRDGUniformBufferLayout Layout(Members);
				static const auto Metadata = MakeInlineRDGParametersMetadata<FUniform>("FUniform", Members, &Layout);
				return &Metadata;
			}
		};
		struct FInputs
		{
			TRDGUniformBufferRef<FUniform> Uniform;
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static const std::array Members{
					MakeRDGUniformBufferMetadata<FUniform>("Uniform", offsetof(FInputs, Uniform))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FInputs>("FInputs", Members);
				return &Metadata;
			}
		};
		FRDGBuilder Graph;
		Graph.BeginCapture();
		auto* Inputs = Graph.AllocParameters<FInputs>();
		const auto Texture = Graph.RegisterExternalTexture(MakeGraphTexture("Nested"), "Nested",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		Graph.AddPass("Absent", Graph.AllocParameters<FInputs>(), ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull, RDGTest::Noop);
		Inputs->Uniform = Graph.CreateUniformBuffer(FUniform{Graph.CreateSRV(Texture, WholeColor())});
		Graph.AddPass("Nested", Inputs, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull, RDGTest::Noop);
		FRDGBuilder Other;
		auto* Foreign = Other.AllocParameters<FInputs>();
		*Foreign = *Inputs;
		EXPECT_DEATH(Other.AddPass("Foreign", Foreign, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, RDGTest::Noop), "Foreign RDG uniform buffer");
		Graph.Execute(GetCommandList());
		const auto Capture = Graph.Capture();
		ASSERT_EQ(Capture.Parameters.size(), 2u);
		EXPECT_FALSE(Capture.Parameters[0].bPresent);
		EXPECT_TRUE(Capture.Parameters[1].bPresent);
		EXPECT_EQ(Capture.Parameters[1].FieldPath, "FInputs.Uniform.Input");
	}

	TEST_F(FRDGTests, GraphArenaPreservesAlignedReferencesAcrossGrowthAndNestedBuilders)
	{
		FRDGBuilder Outer;
		auto First = Outer.AllocParameters<FGraphParameterLayoutFixture>();
		First->Input.Range.FirstMip = 3;
		{
			FRDGBuilder Inner;
			auto* Nested = Inner.AllocParameters<FGraphParameterLayoutFixture>();
			for (uint32 Index = 0; Index < 256; ++Index)
			{
				auto More = Outer.AllocParameters<FGraphParameterLayoutFixture>();
				EXPECT_EQ(reinterpret_cast<uintptr_t>(More) % alignof(FGraphParameterLayoutFixture), 0u);
			}
			EXPECT_NE(Nested, First);
		}
		EXPECT_EQ(First->Input.Range.FirstMip, 3u);
	}

	TEST_F(FRDGTests, DestroysUncompiledParametersExactlyOnceInReverseOrder)
	{
		std::vector<int> DestructionOrder;
		GParameterDestructionOrder = &DestructionOrder;
		{
			FRDGBuilder Builder;
			Builder.AllocParameters<FFirstLifetimeGraphParameters>();
			Builder.AllocParameters<FSecondLifetimeGraphParameters>();
		}
		GParameterDestructionOrder = nullptr;
		EXPECT_EQ(DestructionOrder, (std::vector<int>{2, 1}));
	}

	TEST_F(FRDGTests, KeepsParametersUntilBuilderDestruction)
	{
		std::vector<int> DestructionOrder;
		GParameterDestructionOrder = &DestructionOrder;
		{
			FRDGBuilder Builder;
			Builder.AllocParameters<FFirstLifetimeGraphParameters>();
			Builder.Execute(GetCommandList());
			EXPECT_TRUE(DestructionOrder.empty());
		}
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

		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Input = Builder.RegisterExternalTexture(InputTexture, "Input", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto BufferHandle = Builder.RegisterExternalBuffer(Buffer, "Buffer", ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderReadWrite);
		const auto Color = CreateTestTexture(Builder, "Color", ColorTexture);
		const auto Depth = CreateTestTexture(Builder, "Depth", DepthTexture);
		const auto Completion = CreateTestWordBuffer(Builder, "Completion");

		auto Parameters = Builder.AllocParameters<FAllGraphUseParameters>();
		Parameters->Inputs[0] = FRDGTextureParameter{
			Input, WholeColor()};
		Parameters->Inputs[1] = {};
		Parameters->Buffer = BufferHandle;
		Parameters->RenderTargets[0] = {Color, WholeColor(), ERHIRenderTargetLoadAction::Clear};
		Parameters->RenderTargets.DepthStencil = {Depth,
			{ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		Parameters->Nested.Completion = Completion;
		const auto Pass = Builder.AddPass("AllUses", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull, RDGTest::Noop);
		EXPECT_TRUE(Pass.IsValid());

		RDGTest::AddPass(Builder, "ManagedRead", RDGTest::FManagedRead{{Input, WholeColor()}},
			ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
		RDGTest::Execute(Builder);
		const auto Capture = Builder.Capture();
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Capture.Passes.size(), 2u);
		ASSERT_EQ(Fields.size(), 6u);
		EXPECT_EQ(Capture.Passes[0].ParameterStructName,
			"FAllGraphUseParameters");
		ASSERT_EQ(Capture.Parameters.size(), 6u + MaxSimultaneousRenderTargets);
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
		EXPECT_EQ(Capture.Parameters[Capture.Parameters.size() - 2].Kind,
			ERDGParameterMemberKind::Buffer);
		const std::array ExpectedPaths{
			"FAllGraphUseParameters.Inputs[0]",
			"FAllGraphUseParameters.Buffer",
			"FAllGraphUseParameters.RenderTargets.Output[0]",
			"FAllGraphUseParameters.RenderTargets.DepthStencil",
			"FAllGraphUseParameters.Nested.Completion",
			"FManagedRead.Texture",
		};
		const std::array ExpectedAccess{
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderReadWrite,
			ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::DepthStencilReadWrite,
			ERHIAccess::GraphicsShaderReadWrite, ERHIAccess::GraphicsShaderRead};
		for (uint32 Index = 0; Index < ExpectedPaths.size(); ++Index)
		{
			EXPECT_EQ(Fields[Index].FieldPath, ExpectedPaths[Index]);
			EXPECT_EQ(Fields[Index].Access, ExpectedAccess[Index]);
		}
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
			Builder.AddPass("Reads", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull, RDGTest::Noop);
			RDGTest::Execute(Builder);
			const auto Capture = Builder.Capture();
			ASSERT_EQ(Capture.Parameters.size(), 2u);
			EXPECT_EQ(Capture.Parameters[0].TextureRange, First);
			EXPECT_EQ(Capture.Parameters[1].TextureRange, Second);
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
			EXPECT_DEATH(Builder.AddPass("ForeignHandle", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, RDGTest::Noop), "resource handle invalid");
		}

		{
			FRDGBuilder Builder;
			const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
			Parameters->Textures = {{{Local,
				{ERHITextureAspect::Color, 1, 1, 0, 1}},
				{Local, WholeColor()}}};
			EXPECT_DEATH(Builder.AddPass("InvalidRange", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, RDGTest::Noop), "texture range invalid");
		}

		{
			FRDGBuilder Builder;
			const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters =
				Builder.AllocParameters<FTwoTextureGraphParameters>();
			Parameters->Textures = {{{Local, WholeColor()},
				{Local, {ERHITextureAspect::Color, 0, 1, 0, 1}}}};
			EXPECT_TRUE(Builder.AddPass("Overlap", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, RDGTest::Noop).IsValid());
			Builder.Execute(GetCommandList());
		}

		{
			FRDGBuilder Builder;
			const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
			Parameters->Textures = {{{Local, WholeColor()},
			{Local, WholeColor()}}};
			EXPECT_RDG_CHECK(Builder.AddPass("WrongDomain", Parameters, ERDGPassFlags::Compute, RDGTest::Noop), "pass access incompatible");
		}
	}

	TEST_F(FRDGTests, ValidatedParameterDeclarationsStillRequireGraphValidation)
	{
		FRDGBuilder Builder;
		const auto Texture = CreateTestTexture(Builder, "Missing", MakeGraphTexture("Missing"));
		auto Parameters = Builder.AllocParameters<FComposedTextureArrayParameters>();
		Parameters->Textures[0] = Builder.CreateSRV(Texture, WholeColor());
		ASSERT_TRUE(Builder.AddPass("Read", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass, RDGTest::Noop).IsValid());
		EXPECT_DEATH(RDGTest::Execute(Builder), "resource producer missing");
	}

	TEST_F(FRDGTests, InvalidTextureRangeFailsAtDeclaration)
	{
		auto Texture = MakeGraphTexture("Texture");
		FRDGBuilder Builder;
		const auto Local = Builder.RegisterExternalTexture(Texture, "Texture", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters = Builder.AllocParameters<FTwoTextureGraphParameters>();
		Parameters->Textures = {{{Local,
			{ERHITextureAspect::Color, 4, 1, 0, 1}}, {Local, WholeColor()}}};
		EXPECT_DEATH(Builder.AddPass("Invalid", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass,
			[](FRHICommandListImmediate&, const FTwoTextureGraphParameters&) {}),
			"texture range invalid");
	}

	TEST_F(FRDGTests, ParameterTraversalPreservesEveryArrayElement)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		auto Parameters = Builder.AllocParameters<FLargeBufferGraphParameters>();
		for (uint32 Index = 0; Index < Parameters->Buffers.size(); ++Index)
			Parameters->Buffers[Index] = CreateTestWordBuffer(Builder, "Buffer." + std::to_string(Index));
		const auto Pass = Builder.AddPass("LargeParameters", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull, RDGTest::Noop);
		ASSERT_TRUE(Pass.IsValid());
		RDGTest::Execute(Builder);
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
		Parameters->RenderTargets[0] = {Color, WholeColor(), ERHIRenderTargetLoadAction::Clear};
		Parameters->RenderTargets.DepthStencil = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}};
		auto Manual = Builder.AllocParameters<FGraphParameterLayoutFixture>();
		Manual->Managed = {Managed, WholeColor()};
		Parameters->Nested.Completion = Completion;
		uint32 CallbackCount = 0;
		Builder.AddPass("ResolveGraphics",
			Parameters, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate&,
				const FGraphParameterLayoutFixture& Values) {
				static_assert(std::is_const_v<std::remove_reference_t<decltype(Values)>>);
				EXPECT_EQ(Values.Input.Texture->GetRHI(), InputTexture.GetReference());
				EXPECT_EQ(Values.Buffers[0], nullptr);
				EXPECT_EQ(Values.RenderTargets[0].Texture->GetRHI(), ColorTexture.GetReference());
				EXPECT_EQ(Values.RenderTargets.DepthStencil.Texture->GetRHI(), DepthTexture.GetReference());
				++CallbackCount;
			});
		Builder.AddPass("ResolveManual", Manual, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate&, const FGraphParameterLayoutFixture& Values) {
				EXPECT_EQ(Values.Managed.Texture->GetRHI(), ManagedTexture.GetReference());
				++CallbackCount;
			});

		FTestRDGAllocator Allocator;
		Allocator.TextureOverrides.emplace(1, ColorTexture);
		Allocator.TextureOverrides.emplace(3, ManagedTexture);

		Builder.Execute(GetCommandList(), &Allocator);

		EXPECT_EQ(CallbackCount, 2u);
	}

	TEST_F(FRDGTests, GraphParametersPreserveEmptyResource)
	{
		auto Texture = MakeGraphTexture("Optional", 2);
		FRDGBuilder Builder;
		const auto Handle = Builder.RegisterExternalTexture(Texture, "Optional",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		auto Parameters =
			Builder.AllocParameters<FComposedTextureArrayParameters>();
		Parameters->Textures[0] = Builder.CreateSRV(Handle,
			{ERHITextureAspect::Color, 0, 1, 0, 1});
		Builder.AddPass("NullableResource",
			Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate&,
				const FComposedTextureArrayParameters& Values) {
				EXPECT_EQ(Values.Textures[0]->GetRHI()->GetTexture(),
					Texture.GetReference());
				EXPECT_EQ(Values.Textures[1], nullptr);
			});

		Builder.Execute(GetCommandList());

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
		ComputeParameters->Buffer = BufferHandle;
		uint32 CallbackCount = 0;
		Builder.AddPass("ResolveCompute", ComputeParameters, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull, [&](FRHICommandListImmediate&, const FComputeResolutionParameters& Values) {
			EXPECT_EQ(Values.Texture.Texture->GetRHI(), ComputeTexture.GetReference());
			EXPECT_EQ(Values.Buffer->GetRHI(), Buffer.GetReference());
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
		Builder.AddPass("FirstPass",
			FirstParameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[WrongPassMember](FRHICommandListImmediate&,
				const FTwoTextureGraphParameters&) {
				WrongPassMember->Texture->GetRHI();
			});
		Builder.AddPass("SecondPass", SecondParameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull, RDGTest::Noop);

		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
			"FirstPass.*undeclared texture");
	}

	TEST_F(FRDGTests, CulledPassCapturesParametersWithoutExecutingCallback)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Word = CreateTestWordBuffer(Builder, "CulledBuffer");
		auto Parameters = Builder.AllocParameters<FNestedGraphParameters>();
		Parameters->Completion = Word;
		bool bExecuted = false;
		Builder.AddPass("Culled",
			Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass,
			[&](FRHICommandListImmediate&, const FNestedGraphParameters&) { bExecuted = true; });

		Builder.Execute(GetCommandList());
		const auto Capture = Builder.Capture();
		EXPECT_TRUE(Capture.Passes.empty());
		ASSERT_EQ(Capture.Parameters.size(), 1u);
		EXPECT_EQ(Capture.Parameters[0].PassDeclarationIndex, 0u);
		EXPECT_EQ(Capture.Parameters[0].FieldPath,
			"FNestedGraphParameters.Completion");

		EXPECT_FALSE(bExecuted);
	}

	TEST_F(FScheduledRDGTests, ExecutesComputeWrittenIndirectDrawAndDispatchChains)
	{
		FIndirectRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		Testing::FStubDynamicRHI TestRHI{SplitBarrierQueues()};
		TGuardValue<FDynamicRHI*> Override(GDynamicRHI, &TestRHI);
		FTestRDGAllocator Allocator;
		auto ComputePipeline = MakeRefCount<FRHIComputePipelineState>();
		auto GraphicsPipeline = MakeRefCount<FRHIGraphicsPipelineState>();

		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto DrawArguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess
				| EBufferUsageFlags::DrawIndirect)}, "DrawArguments");
		const auto DispatchArguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess
				| EBufferUsageFlags::DrawIndirect)}, "DispatchArguments");

		auto DrawWrite = Builder.AllocParameters<FComputeBufferWriteParameters>();
		DrawWrite->Output = DrawArguments;
		(void)Builder.AddPass("WriteDrawArguments",
			DrawWrite, ERDGPassFlags::Compute, [ComputePipeline](FRHICommandList& Commands,
				const FComputeBufferWriteParameters&) {
				Commands.SetComputePipelineState(*ComputePipeline);
				Commands.Dispatch(1, 1, 1);
			});
		auto Draw = Builder.AllocParameters<FIndirectArgumentParameters>();
		Draw->Arguments = DrawArguments;
		Builder.AddPass("DrawIndexedIndirect", Draw, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[GraphicsPipeline](FRHICommandList& Commands,
				const FIndirectArgumentParameters& Parameters) {
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				Commands.SetGraphicsPipelineState(*GraphicsPipeline);
				auto Indices = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Indices", 64, 4, EBufferUsageFlags::IndexBuffer));
				Commands.Transition({Indices, ERHIAccess::Discard, ERHIAccess::IndexBufferRead});
				Commands.BeginRenderPass(FRHIRenderPassInfo{}, "RDGIndirectDraw");
				Commands.BindIndexBuffer(Indices, 0);
				Commands.DrawIndexedIndirect(
					Parameters.Arguments->GetRHI(),
					16);
				Commands.EndRenderPass();
			});

		auto DispatchWrite = Builder.AllocParameters<FComputeBufferWriteParameters>();
		DispatchWrite->Output = DispatchArguments;
		(void)Builder.AddPass("WriteDispatchArguments",
			DispatchWrite, ERDGPassFlags::Compute, [ComputePipeline](FRHICommandListImmediate& Commands,
				const FComputeBufferWriteParameters&) {
				Commands.SetComputePipelineState(*ComputePipeline);
				Commands.Dispatch(1, 1, 1);
			});
		auto Dispatch = Builder.AllocParameters<FIndirectArgumentParameters>();
		Dispatch->Arguments = DispatchArguments;
		Builder.AddPass("DispatchIndirect", Dispatch, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
			[ComputePipeline](FRHICommandListImmediate& Commands,
				const FIndirectArgumentParameters& Parameters) {
				Commands.SetComputePipelineState(*ComputePipeline);
				Commands.DispatchIndirect(
					Parameters.Arguments->GetRHI(),
					4);
			});

		std::vector<uint32> Releases;
		Allocator.OnRelease = [&](uint32 Id) {
			Releases.push_back(Id);
		};
		Allocator.OnAllocate = [&] {
			if (Allocator.AllocationCount) return;
			const auto Capture = Builder.Capture();
			ASSERT_EQ(Capture.Resources.size(), 2u);
			EXPECT_EQ(Capture.Resources.front().AllocationDisposition, "pending");
			EXPECT_EQ(Capture.Resources.front().PhysicalAllocationId, 0u);
		};
		Builder.Execute(
			Executor.GetImmediateCommandList(), &Allocator);

		std::ranges::sort(Releases);
		EXPECT_EQ(Releases, (std::vector<uint32>{0, 1}));
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Resources.size(), 2u);
		EXPECT_EQ(Capture.Resources.front().AllocationDisposition, "allocated");
		EXPECT_NE(Capture.Resources.front().PhysicalAllocationId, 0u);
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

	TEST_F(FRDGTests, CubePublicationCoversWrittenAndUntouchedFacesAndMips)
	{
		class FContext final : public FBarrierRecordingContext
		{
		public:
			FRHITexture* Expected = nullptr;
			void RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) override
			{
				for (const auto& Info : Infos)
				{
					if (Info.GetResource() != Expected || Info.Access != ERHIAccess::TransferRead) continue;
					for (uint32 Layer = 0; Layer < Expected->GetArraySize(); ++Layer)
						for (uint32 Mip = 0; Mip < Expected->GetNumMips(); ++Mip)
							EXPECT_EQ(LastAccess({Expected, {ERHITextureAspect::Color, Mip, 1, Layer, 1}}), Info.Access);
				}
				FBarrierRecordingContext::RHISetTrackedAccess(Infos);
			}
		} Backend;
		FRHICommandListExecutor Executor(Backend);
		auto& Commands = Executor.GetImmediateCommandList();
		auto Physical = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::CreateCube("Untouched")
			.SetExtent(16).SetNumMips(3).SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::Storage | ETextureCreateFlags::SourceCopy));
		FRDGBuilder Graph;
		Backend.Expected = Physical.GetReference();
		SeedExternalAccess(Physical.GetReference(), ERHIAccess::GraphicsShaderRead);
		const auto Texture = Graph.RegisterExternalTexture(Physical, "Cube",
			ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead);
		RDGTest::AddPass(Graph, "RewriteLastFaceMip",
			RDGTest::FTexture{{Texture, {ERHITextureAspect::Color, 2, 1, 5, 1},
				ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute);
		Graph.Execute(Commands);
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Physical->GetTrackedAccess().Access, ERHIAccess::TransferRead);
		EXPECT_EQ(Physical->GetTrackedAccess().Pipelines, ERHIPipeline::Graphics);
	}

	TEST_F(FRDGTests, TrackedLayersPublishFinalAccessOnEachBacking)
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
			SeedExternalAccess(Physical.GetReference(), ERHIAccess::GraphicsShaderRead);
			Backend.RHISetTrackedAccess(std::array{FRHITrackedAccessInfo{Physical.GetReference(), Graphics, ERHIPipeline::Graphics}});
			const auto Texture = Graph.RegisterExternalTexture(Physical, "Tracked", ERHIAccess::Tracked, ERHIAccess::TransferRead);
			RDGTest::AddPass(Graph, "Initialize",
				RDGTest::FTexture{{Texture, Both, ERDGUse::Write, Write, true}}, ERDGPassFlags::Compute);
			RDGTest::AddPass(Graph, "Rewrite",
				RDGTest::FTexture{{Texture, Both, ERDGUse::ReadWrite, Write}}, ERDGPassFlags::Compute);
			RDGTest::AddPass(Graph, "Sample",
				RDGTest::FTexture{{Texture, Both, ERDGUse::Read, Graphics}}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
			RDGTest::AddPass(Graph, "Inspect",
				RDGTest::FTexture{{Texture, Both, ERDGUse::Read, Compute}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull);
			Graph.Execute(Commands);
		}
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		for (const auto& Physical : Backings)
			EXPECT_EQ(Physical->GetTrackedAccess().Access, ERHIAccess::TransferRead);
	}

	TEST_F(FRDGTests, ManagedReadPublishesFinalAccessAndCapturesDeclaredResult)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Physical = MakeGraphTexture("ManagedRead");
		SeedExternalAccess(Physical.GetReference(), ERHIAccess::TransferRead);
		const auto Texture = Builder.RegisterExternalTexture(Physical,
			"ManagedRead", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		RDGTest::AddPass(Builder, "ManagedRead",
			RDGTest::FManagedRead{{Texture, WholeColor()}}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);
		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		Builder.Execute(Executor.GetImmediateCommandList());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Backend.LastAccess({Physical.GetReference(), WholeColor()}), ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Physical->GetTrackedAccess().Access, ERHIAccess::GraphicsShaderRead);
		EXPECT_TRUE(Builder.IsCaptureEnabled());
		const auto Capture = Builder.Capture();
		ASSERT_EQ(Capture.Parameters.size(), 1u);
		EXPECT_TRUE(Capture.Parameters[0].bPassManagedTransition);
		EXPECT_EQ(Capture.Parameters[0].ResultAccess, ERHIAccess::TransferRead);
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
					MakeRDGTextureSRVMetadata<FInputs, decltype(Views)>("Views", offsetof(FInputs, Views)),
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
			Graph.AddPass(Reverse ? RDG_EVENT_NAME("BA") : RDG_EVENT_NAME("AB"), P, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
				[&Executed](FRHICommandListImmediate&, const FInputs& Inputs) {
					EXPECT_NE(Inputs.Direct.Texture->GetRHI(), nullptr);
					++Executed;
				});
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
					MakeRDGTextureSRVMetadata<FInputs, decltype(View)>("View", offsetof(FInputs, View))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FInputs>("FInputs", Members);
				return &Metadata;
			}
		};
		FRDGBuilder Graph;
		const auto Texture = Graph.RegisterExternalTexture(MakeGraphTexture("Parent"), "Parent",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		auto P = Graph.AllocParameters<FInputs>();
		P->View = Graph.CreateSRV(Texture, WholeColor());
		Graph.AddPass("ViewOnly", P, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
			[Texture](FRHICommandListImmediate&, const FInputs&) { Texture->GetRHI(); });
		EXPECT_DEATH(static_cast<void>(Graph.Execute(GetCommandList())), "undeclared texture");
	}

	TEST_F(FRDGTests, BufferCopyWithoutSchedulerRetainsRequestAndPropagatesFailure)
	{
		struct FContext final : FBarrierRecordingContext
		{
			void RHIEnqueueBufferReadback(FRHIBuffer* Source, uint32 Offset, uint32 Size,
				std::shared_ptr<RHIPrivate::FReadbackState> Request) override
			{
				EXPECT_EQ(LastAccess(Source), ERHIAccess::TransferRead);
				EXPECT_EQ(Offset, 4u);
				EXPECT_EQ(Size, 8u);
				Request->Fail();
			}
		} Backend;
		FRHICommandListExecutor Executor(Backend);
		FRHIGPUBufferReadback Request;
		{
			FRDGBuilder Graph;
			auto Native = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Source", 16, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::SourceCopy));
			SeedExternalAccess(Native.GetReference(), ERHIAccess::GraphicsShaderRead);
			const auto Buffer = Graph.RegisterExternalBuffer(Native, "Source", ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferRead);
			AddEnqueueCopyPass(Graph, "Readback", Request, Buffer, 8, 4);
			Graph.Execute(Executor.GetImmediateCommandList());
		}
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		EXPECT_EQ(Request.GetState(), ERHIGPUReadbackState::Failed);
		EXPECT_FALSE(Request.IsInFlight());
	}

	TEST_F(FRDGTests, ReadbackRejectsOutOfBoundsTransfer)
	{
		auto Native = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Source", 64, 4, EBufferUsageFlags::SourceCopy));
		FRDGBuilder Graph;
		const auto Buffer = Graph.RegisterExternalBuffer(Native, "Source", ERHIAccess::TransferRead, ERHIAccess::TransferRead);
		FRHIGPUBufferReadback Request;
		AddEnqueueCopyPass(Graph, "Readback", Request, Buffer, 8, 60);
		EXPECT_DEATH(Graph.Execute(GetCommandList()), "buffer readback range invalid");
	}

	TEST_F(FRDGTests, FormattedBufferViewPreservesFormatAndRange)
	{
		FRDGBuilder Graph;
		Graph.BeginCapture();
		auto Backing = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Result", 512, 4,
			EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::UnorderedAccess));
		const auto Buffer = Graph.RegisterExternalBuffer(Backing, "Result",
			ERHIAccess::ComputeShaderReadWrite, ERHIAccess::ComputeShaderReadWrite);
		auto Parameters = Graph.AllocParameters<FComputeBufferShader::FParameters>();
		Parameters->OutputBuffer = Graph.CreateUAV({Buffer, 256, 16}, EPixelFormat::R32_UINT);
		bool Executed = false;
		Graph.AddPass("Produce", Parameters, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate&, const FComputeBufferShader::FParameters& P) {
				const auto* View = P.OutputBuffer->GetRHI();
				EXPECT_TRUE(MatchesShaderView(View, ERHIBindingType::TexelBufferUAV));
				EXPECT_EQ(View->GetDesc().Buffer.Format, EPixelFormat::R32_UINT);
				EXPECT_EQ(View->GetDesc().Buffer.Offset, 256u);
				EXPECT_EQ(View->GetDesc().Buffer.Size, 16u);
				Executed = true;
			});
		Graph.Execute(GetCommandList());
		EXPECT_TRUE(Executed);
		const auto Fields = PresentFields(Graph.Capture());
		ASSERT_EQ(Fields.size(), 1u);
		EXPECT_EQ(Fields[0].ShaderBindingType, ERHIBindingType::TexelBufferUAV);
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
		EXPECT_DEATH(Graph.CreateSRV({Buffer, 2, 12}), "Invalid RDG storage buffer view");
		const auto BufferRead = Graph.CreateSRV({Buffer, 4, 12});
		const auto BufferWrite = Graph.CreateUAV({Buffer, 16, 48});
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
		EXPECT_EQ(Buffer->GetDesc().Size, BufferDesc.Buffer.Size);
		EXPECT_EQ(BufferRead->GetBuffer(), Buffer);
		EXPECT_EQ(BufferRead->GetRange().Offset, 4u);
		EXPECT_EQ(BufferRead->GetRange().Size, 12u);
		EXPECT_EQ(BufferWrite->GetRange().Offset, 16u);
		EXPECT_EQ(BufferWrite->GetRange().Size, 48u);
		EXPECT_DEATH(Graph.CreateUAV({Buffer, 16, 49}), "buffer view range invalid");
		FRDGBuilder OtherGraph;
		EXPECT_DEATH(OtherGraph.CreateSRV({Buffer, 0, 4}), "resource from this graph");
		CheckReference(Texture);
		CheckReference(SRV);
		CheckReference(UAV);
		CheckReference(Buffer);
		CheckReference(RDGTest::AddPass(Graph, "Pass", RDGTest::FEmpty{}, ERDGPassFlags::Compute));

	}

	TEST_F(FRDGTests, ExplicitDependencyCannotRepairReadBeforeProducer)
	{
		FRDGBuilder Builder;
		const auto Word = CreateTestWordBuffer(Builder, "Word");
		const auto Read = RDGTest::AddPass(Builder, "Read",
			RDGTest::FWordBufferRead{Word}, ERDGPassFlags::Compute);
		const auto Write = RDGTest::AddPass(Builder, "Write",
			RDGTest::FWordBufferWrite{Word}, ERDGPassFlags::Compute);
		Builder.AddPassDependency(Read, Write);
		EXPECT_DEATH(RDGTest::Execute(Builder), "resource producer missing");
	}

	TEST_F(FRDGTests, ValidatesDependencyHandlesBeforeCulling)
	{
		for (bool bInvalidConsumer : {false, true})
			for (bool bForeign : {false, true})
			{
				FRDGBuilder Owner;
				const auto Foreign = RDGTest::AddPass(Owner, "Foreign", RDGTest::FEmpty{}, ERDGPassFlags::Compute);
				FRDGBuilder Builder;
				const auto Local = RDGTest::AddPass(Builder, "Local", RDGTest::FEmpty{}, ERDGPassFlags::Compute);
				const auto Invalid = bForeign ? Foreign : FRDGPassHandle{};
				EXPECT_DEATH(Builder.AddPassDependency(bInvalidConsumer ? Local : Invalid,
					bInvalidConsumer ? Invalid : Local), bInvalidConsumer ? "consumer handle invalid" : "producer handle invalid");
			}
		FRDGBuilder Builder;
		const auto First = RDGTest::AddPass(Builder, "First", RDGTest::FEmpty{}, ERDGPassFlags::Compute);
		const auto Second = RDGTest::AddPass(Builder, "Second", RDGTest::FEmpty{}, ERDGPassFlags::Compute);
		Builder.AddPassDependency(First, Second);
		EXPECT_DEATH(Builder.AddPassDependency(First, First), "dependency not forward");
		EXPECT_DEATH(Builder.AddPassDependency(Second, First), "dependency not forward");
	}

	TEST_F(FRDGTests, RejectsTextureAspectsOutsideResourceFormat)
	{
		auto Texture = MakeGraphTexture("ColorOnly");
		FRDGBuilder Builder;
		const auto Resource = CreateTestTexture(Builder, "ColorOnly", Texture);
		EXPECT_DEATH(RDGTest::AddPass(Builder, "InvalidAspects",
			RDGTest::FTexture{{Resource, {ERHITextureAspect::Color | ERHITextureAspect::Depth, 0, 1, 0, 1}, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute), "texture range invalid");
	}

	TEST_F(FRDGTests, DiscardedAttachmentStoreCannotBecomeAProducer)
	{
		auto Texture = MakeGraphTexture("Discarded");
		for (const bool bAsyncRead : {false, true})
		{
			FRDGBuilder Builder;
			const auto Target = CreateTestTexture(Builder, "Discarded", Texture);
			RDGTest::AddPass(Builder, "Clear",
				RDGTest::ColorTarget({Target, WholeColor()}, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::DontCare), ERDGPassFlags::Raster);
			const auto Read = RDGTest::AddPass(Builder, "Read",
				RDGTest::FTexture{{Target, WholeColor(), ERDGUse::Read, ERHIAccess::ComputeShaderRead}}, bAsyncRead ? ERDGPassFlags::AsyncCompute : ERDGPassFlags::Compute);
			EXPECT_DEATH(RDGTest::Execute(Builder), "resource producer missing");
		}
	}

	TEST_F(FRDGTests, RejectsAttachmentLoadWithoutPriorContents)
	{
		auto Texture = MakeGraphTexture("Load");
		FRDGBuilder Builder;
		const auto Target = CreateTestTexture(Builder, "Load", Texture);
		RDGTest::AddPass(Builder, "Load",
			RDGTest::ColorTarget({Target, WholeColor()}, ERHIRenderTargetLoadAction::Load), ERDGPassFlags::Raster);
		EXPECT_DEATH(RDGTest::Execute(Builder), "resource producer missing");
	}

	TEST_F(FRDGTests, RejectsInvalidPassFlagsAtRegistration)
	{
		for (auto Flags : {ERDGPassFlags::None, ERDGPassFlags::NeverCull,
			ERDGPassFlags::Compute | ERDGPassFlags::Raster, ERDGPassFlags::AsyncCompute | ERDGPassFlags::Compute,
			ERDGPassFlags::Copy | ERDGPassFlags::SkipRenderPass, static_cast<ERDGPassFlags>(0x80)})
		{
			FRDGBuilder Builder;
			EXPECT_DEATH(RDGTest::AddPass(Builder, "Invalid", RDGTest::FEmpty{}, Flags), "invalid RDG pass flags");
		}
	}

	TEST_F(FRDGTests, ExternalWritesRootEachProducerWhileUnusedReadersAreCulled)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Physical = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Imported", 64, 4, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::UnorderedAccess));
		const auto Buffer = Builder.RegisterExternalBuffer(Physical, "Imported",
			ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Output"), "Output",
			ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		const auto Read = RDGTest::AddPass(Builder, "ReadOnly",
			RDGTest::FBuffer{{Buffer, ERDGUse::Read, ERHIAccess::ComputeShaderRead}}, ERDGPassFlags::Compute);
		for (auto Name : {"Write", "Overwrite"})
		{
			const auto Write = RDGTest::AddPass(Builder, Name,
				RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute);
		}
		RDGTest::AddPass(Builder, "Output",
			RDGTest::ColorTarget({Texture, WholeColor()}), ERDGPassFlags::Raster);
		RDGTest::AddPass(Builder, "Overlay",
			RDGTest::ColorTarget({Texture, WholeColor()}, ERHIRenderTargetLoadAction::Load), ERDGPassFlags::Raster);
		RDGTest::Execute(Builder);
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.Passes.size(), 4u);
		for (auto Name : {"Write", "Overwrite", "Output", "Overlay"})
			EXPECT_NE(std::ranges::find(Snapshot.Passes, Name, &FRDGPassCapture::Name), Snapshot.Passes.end());
	}

	TEST_F(FRDGTests, CullingRetainsProducersOfExplicitOutputs)
	{
		auto RetainedBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Retained", 64, 4, EBufferUsageFlags::UnorderedAccess
		));
		auto CulledBuffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"Culled", 64, 4, EBufferUsageFlags::UnorderedAccess
		));
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const auto Retained = CreateTestBuffer(Builder, "Retained", RetainedBuffer);
		const auto Culled = CreateTestBuffer(Builder, "Culled", CulledBuffer);
		RDGTest::AddPass(Builder, "Produce",
			RDGTest::FBuffer{{Retained, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute);
		RDGTest::AddPass(Builder, "Present",
			RDGTest::FBuffer{{Retained, ERDGUse::Read, ERHIAccess::ComputeShaderRead}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull);
		RDGTest::AddPass(Builder, "Unused",
			RDGTest::FBuffer{{Culled, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute);

		RDGTest::Execute(Builder);
		const auto Snapshot = Builder.Capture();
		ASSERT_EQ(Snapshot.Passes.size(), 2u);
		EXPECT_EQ(Snapshot.Passes[0].Name, "Produce");
		EXPECT_EQ(Snapshot.Passes[1].Name, "Present");
	}

	TEST_F(FScheduledRDGTests, TextureViewsArePreparedOnlyForRetainedPassesAndScopedToEachRecorder)
	{
		struct FInputs
		{
			std::array<FRDGTextureSRVRef, 2> Views{};
			static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
			{
				static constexpr std::array Members{
					MakeRDGTextureSRVMetadata<FInputs, decltype(Views)>("Views", offsetof(FInputs, Views))};
				static const auto Metadata = MakeInlineRDGParametersMetadata<FInputs>("FInputs", Members);
				return &Metadata;
			}
		};

		FBarrierRecordingContext Backend;
		FRHICommandListExecutor Executor(Backend);
		FRDGBuilder Graph;
		auto Import = [&](FTextureRHIRef Texture, std::string_view Name) {
			SeedExternalAccess(Texture.GetReference(), ERHIAccess::ComputeShaderRead);
			return Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::ComputeShaderRead, ERHIAccess::ComputeShaderRead);
		};
		const auto Input = Import(MakeGraphTexture("Mips", 2), "Mips");
		const auto Depth = Import(MakeRefCount<FRHITexture>(
			FRHITextureCreateDesc::Create2D("Depth", 64, 64, EPixelFormat::D32)
				.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource)), "Depth");
		const auto Shared = Graph.CreateSRV(Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1});
		const std::array PerPass{Graph.CreateSRV(Input, WholeColor()),
			Graph.CreateSRV(Input, {ERHITextureAspect::Color, 1, 1, 0, 1})};
		const auto Dead = Graph.CreateSRV(Input, WholeColor(2));
		auto Unused = Graph.AllocParameters<FInputs>();
		Unused->Views[0] = Dead;
		Graph.AddPass("Unused", Unused, ERDGPassFlags::Compute, [](FRHICommandList&, const FInputs&) {
			ADD_FAILURE() << "Culled pass recorded";
		});
		std::array<FRHIView*, 2> SharedViews{};
		for (uint32 I = 0; I < 2; ++I)
		{
			auto Inputs = Graph.AllocParameters<FInputs>();
			Inputs->Views = {Shared, PerPass[I]};
			Graph.AddPass(I == 0 ? "First" : "Second", Inputs, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
				[&, I](FRHICommandList&, const FInputs& P) {
					SharedViews[I] = P.Views[0]->GetRHI();
					ASSERT_TRUE(SharedViews[I]);
					EXPECT_EQ(SharedViews[I]->GetDesc().Texture.Range.Aspects, ERHITextureAspect::Depth);
					auto* View = P.Views[1]->GetRHI();
					ASSERT_TRUE(View);
					EXPECT_EQ(View->GetDesc().Texture.Range, PerPass[I]->Range);
					EXPECT_EQ(View->GetDesc().Texture.Usage, ERHITextureViewUsage::Sampled);
					EXPECT_EQ(P.Views[1]->GetParentRHI(), View->GetTexture());
					EXPECT_FALSE(PerPass[1 - I]->GetParentRHI());
					EXPECT_FALSE(PerPass[1 - I]->GetRHI());
					EXPECT_FALSE(Dead->GetRHI());
				});
		}
		EXPECT_FALSE(Shared->GetRHI());
		Graph.Execute(Executor.GetImmediateCommandList());
		EXPECT_TRUE(SharedViews[0]);
		EXPECT_TRUE(SharedViews[1]);
		EXPECT_EQ(SharedViews[0], SharedViews[1]);
		EXPECT_FALSE(Shared->GetRHI());
		Executor.GetImmediateCommandList().ImmediateFlush(EImmediateFlushType::FlushRHIThread);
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
		RDGTest::Execute(Builder);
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
		EXPECT_RDG_CHECK(RDGTest::AddPass(Domain, "Copy",
			RDGTest::FTexture{{External, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead}}, ERDGPassFlags::Copy), "pass access incompatible");
	}

	TEST_F(FRDGTests, PassResourceViewRejectsUndeclaredLookup)
	{
		auto DeclaredTexture = MakeGraphTexture("Declared");
		auto HiddenTexture = MakeGraphTexture("Hidden");
		FRDGBuilder Builder;
		const auto Declared = Builder.RegisterExternalTexture(DeclaredTexture, "Declared", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		const auto Hidden = Builder.RegisterExternalTexture(HiddenTexture, "Hidden", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
		RDGTest::AddPass(Builder, "Pass",
			RDGTest::FTexture{{Declared, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead}}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[=](FRHICommandListImmediate&) {
				Hidden->GetRHI();
			});

		EXPECT_DEATH(static_cast<void>(Builder.Execute(GetCommandList())),
			"undeclared texture");
	}

	TEST_F(FRDGTests, RDGAllocationIsDescriptorDrivenAndExtractionIsTransactional)
	{
		FTextureRHIRef FirstExtraction;
		FTextureRHIRef SecondExtraction;
		FRDGBuilder Builder;
		Builder.BeginCapture();
		const FRDGTextureDesc Desc{
			.Texture = FRHITextureCreateDesc::Create2D(
				"DiagnosticOnly", 16, 16, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable
					| ETextureCreateFlags::ShaderResource)};
		const auto First = Builder.CreateTexture(Desc, "Renamed.First");
		const auto Second = Builder.CreateTexture(Desc, "Renamed.Second");
		RDGTest::AddPass(Builder, "First",
			RDGTest::ColorTarget({First, WholeColor()}), ERDGPassFlags::Raster);
		RDGTest::AddPass(Builder, "Second",
			RDGTest::ColorTarget({Second, WholeColor()}), ERDGPassFlags::Raster);
		Builder.QueueTextureExtraction(First, &FirstExtraction,
			ERHIAccess::GraphicsShaderRead);
		Builder.QueueTextureExtraction(Second, &SecondExtraction,
			ERHIAccess::GraphicsShaderRead);

		FTestRDGAllocator Allocator;

		EXPECT_FALSE(FirstExtraction);
		EXPECT_FALSE(SecondExtraction);
		Builder.Execute(GetCommandList(), &Allocator);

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
		const auto Graphics = RDGTest::AddPass(Builder, "Graphics",
			RDGTest::ColorTarget({Texture, WholeColor()}), ERDGPassFlags::Raster);
		const auto Compute = RDGTest::AddPass(Builder, "Compute",
			RDGTest::FBufferPair{
				{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
				{Transient, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute);
		Builder.QueueTextureExtraction(Texture, &ExportedTexture,
			ERHIAccess::ColorAttachmentReadWrite);
		Builder.QueueBufferExtraction(Buffer, &ExportedBuffer,
			ERHIAccess::ComputeShaderReadWrite);

		FTestRDGAllocator Allocator;

		Builder.Execute(GetCommandList(), &Allocator);

		ASSERT_EQ(Allocator.LastRequests.size(), 3u);
		std::ranges::sort(Allocator.LastRequests, {}, &FRDGAllocationRequest::ResourceId);
		EXPECT_TRUE(Allocator.LastRequests[0].bExtracted);
		EXPECT_TRUE(Allocator.LastRequests[1].bExtracted);
		EXPECT_FALSE(Allocator.LastRequests[2].bExtracted);
		EXPECT_TRUE(ExportedTexture);
		EXPECT_TRUE(ExportedBuffer);
	}

	TEST_F(FRDGTests, TransientBuffersResolveDuringUseAndReturnExactlyOnce)
	{
		FRDGBuilder Builder;
		FTestRDGAllocator Allocator;
		std::vector<uint32> Released;
		Allocator.OnRelease = [&](uint32 Id) { Released.push_back(Id); };
		uint32 Recorded = 0;
		const FRDGBufferDesc Desc{.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)};
		const auto A = Builder.CreateBuffer(Desc, "A");
		const auto B = Builder.CreateBuffer(Desc, "B");
		const auto C = Builder.CreateBuffer(Desc, "C");
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			const auto Output = Index == 0 ? A : Index == 1 ? B : C;
			RDGTest::AddPass(Builder, "Compute",
				RDGTest::FBufferPair{
					{Output, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true},
					{Index == 1 ? A : nullptr, ERDGUse::Read, ERHIAccess::ComputeShaderRead}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
				[&Recorded](FRHICommandListImmediate&, const RDGTest::FBufferPair& Params) {
					EXPECT_NE(Params.Buffer1.Buffer->GetRHI(), nullptr);
					if (Params.Buffer2.Buffer)
						EXPECT_NE(Params.Buffer1.Buffer->GetRHI(), Params.Buffer2.Buffer->GetRHI());
					++Recorded;
				});
		}
		Builder.Execute(GetCommandList(), &Allocator);
		EXPECT_EQ(Recorded, 3u);
		ASSERT_EQ(Allocator.LastRequests.size(), 3u);
		for (const auto& Request : Allocator.LastRequests)
			EXPECT_EQ(std::ranges::count(Released, Request.ResourceId), 1);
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
			SeedExternalAccess(Texture.GetReference(), ERHIAccess::GraphicsShaderRead);
			const auto External = Builder.RegisterExternalTexture(Texture,
				"External", ERHIAccess::GraphicsShaderRead,
				ERHIAccess::GraphicsShaderRead);
			RDGTest::AddPass(Builder, "Read",
				RDGTest::FTexture{{External, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead}}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull);

			Builder.Execute(Executor.GetImmediateCommandList());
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
		RDGTest::AddPass(Builder, "Read",
			RDGTest::FTextureAndTarget{
				{External, WholeColor(), ERDGUse::Read, ERHIAccess::GraphicsShaderRead},
				RDGTest::ColorTarget({Allocated, WholeColor()})}, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull);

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
		for (uint32 Mode = 0; Mode < 3; ++Mode)
		{
			FRDGBuilder Builder;
			FTextureRHIRef Destination = MakeRefCount<FRHITexture>(
				FRHITextureCreateDesc::Create2D("Previous", 8, 8, EPixelFormat::RGBA8_UNORM));
			const auto Texture = Builder.CreateTexture(FRDGTextureDesc{
				.Texture = FRHITextureCreateDesc::Create2D(
					"Output", 8, 8, EPixelFormat::RGBA8_UNORM)
					.SetNumMips(2).SetFlags(ETextureCreateFlags::RenderTargetable)},
				"Output");
			Builder.QueueTextureExtraction(Texture, &Destination,
				ERHIAccess::GraphicsShaderRead);
			if (Mode == 1)
				RDGTest::AddPass(Builder, "Partial", RDGTest::ColorTarget({Texture, WholeColor()}), ERDGPassFlags::Raster);
			if (Mode == 2)
				for (uint32 Mip = 0; Mip < 2; ++Mip)
					RDGTest::AddPass(Builder, "Discard",
						RDGTest::ColorTarget({Texture, {ERHITextureAspect::Color, Mip, 1, 0, 1}}, ERHIRenderTargetLoadAction::Clear, ERHIRenderTargetStoreAction::DontCare), ERDGPassFlags::Raster);
			EXPECT_DEATH(RDGTest::Execute(Builder), "resource producer missing");
		}
	}

	TEST_F(FRDGTests, BufferExtractionRequiresAProducer)
	{
		for (bool bWritten : {false, true})
		{
			FRDGBuilder Builder;
			FBufferRHIRef Destination;
			const auto Buffer = Builder.CreateBuffer(FRDGBufferDesc{
				.Buffer = FRHIBufferDesc(64, 4, EBufferUsageFlags::UnorderedAccess)},
				"Output");
			Builder.QueueBufferExtraction(Buffer, &Destination,
				ERHIAccess::ComputeShaderReadWrite);
			if (bWritten)
			{
				RDGTest::AddPass(Builder, "Write",
					RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute);
			}

			FTestRDGAllocator Allocator;

			if (bWritten)
			{
				Builder.Execute(GetCommandList(), &Allocator);
				EXPECT_TRUE(Destination);
			}
			else
				EXPECT_DEATH(Builder.Execute(GetCommandList(), &Allocator), "resource producer missing");
		}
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
			EXPECT_DEATH(Builder.QueueBufferExtraction(Buffer, &Destination, Access), "invalid");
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
		EXPECT_DEATH(RDGTest::Execute(Builder), "resource producer missing");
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
				const auto Observe = Graph.AddPass("Observe",
					Graph.AllocParameters<FFirstLifetimeGraphParameters>(), ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
					[&](FRHICommandListImmediate&, const FFirstLifetimeGraphParameters&) {
						ObservedDuringRecording = true;
						EXPECT_EQ(OutTexture, PreviousTexture);
						EXPECT_EQ(OutBuffer, PreviousBuffer);
					});
				if (Execute) Graph.Execute(GetCommandList());
			}
			EXPECT_EQ(ObservedDuringRecording, Execute);
			EXPECT_EQ(OutTexture, Execute ? Texture : PreviousTexture);
			EXPECT_EQ(OutBuffer, Execute ? Buffer : PreviousBuffer);
		}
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

		EXPECT_EQ(Extracted.GetReference(), Texture.GetReference());
	}

	TEST_F(FRDGTests, ExtractedBufferCanBeReadByAnotherGraph)
	{
		FBufferRHIRef Extracted;
		FRDGBuilder Producer;
		const auto Output = Producer.CreateBuffer(
			FRDGBufferDesc{.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "CrossGraph.Output");
		const auto Write = RDGTest::AddPass(Producer, "CrossGraph.Write",
			RDGTest::FBuffer{{Output, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::AsyncCompute);
		Producer.QueueBufferExtraction(Output, &Extracted,
			ERHIAccess::GraphicsShaderRead);
		FTestRDGAllocator ProducerAllocator;
		Producer.Execute(GetCommandList(), &ProducerAllocator);
		ASSERT_TRUE(Extracted);

		FRDGBuilder Consumer;
		const auto Imported = Consumer.RegisterExternalBuffer(Extracted,
			"CrossGraph.Input", ERHIAccess::GraphicsShaderRead,
			ERHIAccess::GraphicsShaderRead);
		const auto Read = RDGTest::AddPass(Consumer, "CrossGraph.Read",
			RDGTest::FBuffer{{Imported, ERDGUse::Read, ERHIAccess::ComputeShaderRead}}, ERDGPassFlags::AsyncCompute | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate&) { EXPECT_EQ(Imported->GetRHI(), Extracted.GetReference()); });
		Consumer.Execute(GetCommandList());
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
		EXPECT_DEATH(Builder.QueueTextureExtraction(Other, &First, ERHIAccess::GraphicsShaderRead),
			"extraction destination reused");
	}

	TEST_F(FRDGTests, BufferExtractionPublishesCountedAllocation)
	{
		FBufferRHIRef Extracted;
		FRDGBuilder Builder;
		const auto Buffer = Builder.CreateBuffer(
			FRDGBufferDesc{.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "LogicalBuffer");
		RDGTest::AddPass(Builder, "Write",
			RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute);
		Builder.QueueBufferExtraction(Buffer, &Extracted,
			ERHIAccess::ComputeShaderRead);

		FTestRDGAllocator Allocator;

		Builder.Execute(GetCommandList(), &Allocator);

		EXPECT_TRUE(Extracted);
		EXPECT_EQ(Extracted->GetDesc().Size, 64u);
	}

	TEST(FRDGBackingTests, TextureBackingRequiresAllDeclaredUsageFlags)
	{
		auto Execute = [](ETextureCreateFlags Flags) {
			FTestRDGAllocator Allocator;
			Allocator.TextureOverride = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
				"TextureBacking", 16, 16, EPixelFormat::RGBA8_UNORM).SetFlags(Flags));
			FRDGBuilder Builder;
			const auto Texture = Builder.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
				"LogicalTexture", 16, 16, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable)}, "LogicalTexture");
			RDGTest::AddPass(Builder, "TextureWrite",
				RDGTest::ColorTarget({Texture, WholeColor()}), ERDGPassFlags::Raster | ERDGPassFlags::NeverCull);
			FRHICommandListExecutor Executor;
			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
		};
		EXPECT_DEATH(Execute(ETextureCreateFlags::ShaderResource), "backing");
		Execute(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
	}

	TEST(FRDGBackingTests, BufferBackingRequiresAllDeclaredUsageFlags)
	{
		auto Execute = [](EBufferUsageFlags Flags) {
			FTestRDGAllocator Allocator;
			Allocator.BufferOverride = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
				"BufferBacking", 64, 4, Flags));
			FRDGBuilder Builder;
			const auto Buffer = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(
				64, 4, EBufferUsageFlags::UnorderedAccess)}, "LogicalBuffer");
			RDGTest::AddPass(Builder, "BufferWrite",
				RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull);
			FRHICommandListExecutor Executor;
			Builder.Execute(Executor.GetImmediateCommandList(), &Allocator);
		};
		EXPECT_DEATH(Execute(EBufferUsageFlags::StructuredBuffer), "backing");
		Execute(EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::StructuredBuffer);
	}

	TEST_F(FRDGTests, ExplicitEffectRootSurvivesWithoutResourceOutputs)
	{
		FRDGBuilder Builder;
		bool Recorded = false;
		const auto Timestamp = RDGTest::AddPass(Builder, "Timestamp", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate&) { Recorded = true; });
		RDGTest::AddPass(Builder, "Unused", RDGTest::FEmpty{}, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass,
			[](FRHICommandListImmediate&) { ADD_FAILURE() << "Unreachable pass executed"; });
		Builder.Execute(GetCommandList());
		EXPECT_TRUE(Recorded);
	}

	TEST_F(FRDGTests, GBufferCallbackReceivesDeclaredAttachments)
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
		std::array<FRDGTextureRef, 4> Colors{};
		const std::array Names{"Scene.GBuffer.Material", "Scene.GBuffer.Normals",
			"Scene.GBuffer.Surface", "Scene.GBuffer.Emissive"};
		for (uint32 Index = 0; Index < Colors.size(); ++Index)
			Colors[Index] = CreateTestTexture(Builder, Names[Index], ColorTextures[Index], ERHIAccess::GraphicsShaderRead);
		const auto Depth = CreateTestTexture(Builder, "Scene.Depth", DepthTexture, ERHIAccess::GraphicsShaderRead);
		uint32 CallbackCount = 0;
		auto Inputs = Builder.AllocParameters<FRenderTargetBindingSlots>();
		for (uint32 Index = 0; Index < Colors.size(); ++Index)
			Inputs->Output[Index] = {Colors[Index], WholeColor(), ERHIRenderTargetLoadAction::Clear};
		Inputs->DepthStencil = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
		Builder.AddPass("Scene.GBuffer", Inputs, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull,
			[&](FRHICommandListImmediate&) {
				for (const auto Color : Colors)
					EXPECT_NE(Color->GetRHI(), nullptr);
				EXPECT_EQ(Depth->GetRHI(), DepthTexture.GetReference());
				++CallbackCount;
			});

		FTestRDGAllocator Allocator;
		for (uint32 Index = 0; Index < ColorTextures.size(); ++Index)
			Allocator.TextureOverrides.emplace(Index, ColorTextures[Index]);
		Allocator.TextureOverrides.emplace(4, DepthTexture);

		Builder.Execute(GetCommandList(), &Allocator);
		const FRDGCapture Capture = Builder.Capture();
		ASSERT_EQ(Capture.Passes.size(), 1u);
		EXPECT_EQ(Capture.Passes[0].Name, "Scene.GBuffer");
		EXPECT_EQ(Capture.Passes[0].Type, ERDGAccessDomain::Graphics);
		const auto Fields = PresentFields(Capture);
		ASSERT_EQ(Fields.size(), 5u);
		for (uint32 Index = 0; Index < Colors.size(); ++Index)
		{
			const auto& Use = Fields[Index];
			EXPECT_EQ(Use.ResourceId, Index);
			EXPECT_EQ(Use.Use, ERDGUse::Write);
			EXPECT_EQ(Use.Access, ERHIAccess::ColorAttachmentReadWrite);
			EXPECT_TRUE(Use.bDiscard);
			EXPECT_TRUE(Use.bStore);
		}
		EXPECT_EQ(Fields[4].ResourceId, 4u);
		EXPECT_EQ(Fields[4].Access, ERHIAccess::DepthStencilReadWrite);
		EXPECT_EQ(Fields[4].TextureRange.Aspects,
			ERHITextureAspect::Depth);
		EXPECT_EQ(CallbackCount, 1u);
	}

	TEST_F(FRDGTests, ExecuteRequiresValidDeclarationsAndAnAllocatorForTransientResources)
	{
		FRDGBuilder InvalidGraph;
		EXPECT_RDG_CHECK(RDGTest::AddPass(InvalidGraph, "", RDGTest::FEmpty{}, ERDGPassFlags::Compute), "pass name empty");

		FRDGBuilder NoAllocator;
		const auto Buffer = NoAllocator.CreateBuffer({.Buffer = FRHIBufferDesc(
			64, 4, EBufferUsageFlags::UnorderedAccess)}, "NeedsAllocator");
		const auto Write = RDGTest::AddPass(NoAllocator, "Write",
			RDGTest::FBuffer{{Buffer, ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull);
		EXPECT_DEATH(NoAllocator.Execute(GetCommandList()), "allocator");
	}

	TEST_F(FRDGTests, DetailedCaptureRequiresOptInBeforeTheFirstPass)
	{
		FRDGBuilder Builder;
		EXPECT_FALSE(Builder.IsCaptureEnabled());
		RDGTest::AddPass(Builder, "NoCapture", RDGTest::FEmpty{}, ERDGPassFlags::Copy);
		EXPECT_DEATH(Builder.BeginCapture(), "before the first");
		Builder.Execute(GetCommandList());
		EXPECT_FALSE(Builder.IsCaptureEnabled());
		EXPECT_DEATH((void)Builder.Capture(), "BeginCapture");
	}

	TEST_F(FRDGTests, ExplicitCaptureRefreshesAllocationWithoutMutatingEarlierSnapshots)
	{
		FRDGBuilder Builder;
		Builder.BeginCapture();
		EXPECT_DEATH(Builder.BeginCapture(), "once");
		const auto Texture = CreateTestTexture(Builder, "Capture", MakeGraphTexture("Capture"));
		RDGTest::AddPass(Builder, "Write",
			RDGTest::FTexture{{Texture, WholeColor(), ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true}}, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull);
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
			const auto Texture = Builder.RegisterExternalTexture(MakeGraphTexture("Frozen", 2),
				"Frozen", ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			auto Parameters = Builder.AllocParameters<FComposedTextureArrayParameters>();
			Parameters->Textures[1] = Builder.CreateSRV(Texture, {ERHITextureAspect::Color, 1, 1, 0, 1});
			Builder.AddPass("Read", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull, RDGTest::Noop);
			RDGTest::Execute(Builder);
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

	TEST_F(FRDGTests, CaptureOwnsPointerFreeDiagnosticsBeyondGraphLifetime)
	{
		FRDGCapture Capture;
		{
			FRDGBuilder Builder;
			Builder.BeginCapture();
			const auto Arguments = Builder.CreateBuffer({.Buffer = FRHIBufferDesc(64, 4,
				EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DrawIndirect)}, "Arguments");
			auto Write = Builder.AllocParameters<FComputeBufferWriteParameters>();
			Write->Output = Arguments;
			Builder.AddPass("Produce", Write, ERDGPassFlags::Compute, RDGTest::Noop);
			RDGTest::AddPass(Builder, "Unused", RDGTest::FEmpty{}, ERDGPassFlags::Compute);
			auto Read = Builder.AllocParameters<FIndirectArgumentParameters>();
			Read->Arguments = Arguments;
			std::string Name = "Consume with dynamic name";
			Builder.AddPass(Name, Read, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull, RDGTest::Noop);
			Name.clear();
			FBufferRHIRef Extracted;
			Builder.QueueBufferExtraction(Arguments, &Extracted, ERHIAccess::IndirectArgumentRead);
			RDGTest::Execute(Builder);
			ASSERT_TRUE(Extracted);
			Capture = Builder.Capture();
		}
		EXPECT_EQ(Capture.DeclaredPasses, 3u);
		ASSERT_EQ(Capture.Passes.size(), 2u);
		EXPECT_EQ(Capture.Passes[0].Name, "Produce");
		EXPECT_EQ(Capture.Passes[1].Name, "Consume with dynamic name");
		ASSERT_EQ(Capture.Dependencies.size(), 1u);
		EXPECT_EQ(Capture.Dependencies[0].BeforePass, Capture.Passes[0].DeclarationIndex);
		EXPECT_EQ(Capture.Dependencies[0].AfterPass, Capture.Passes[1].DeclarationIndex);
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
			Parameters->Textures[0] = Builder.CreateSRV(Input, WholeColor());
			Parameters->Textures[1] = {};
			Builder.AddPass("Consume", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::SkipRenderPass | ERDGPassFlags::NeverCull, RDGTest::Noop);
			RDGTest::Execute(Builder);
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
