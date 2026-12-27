#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ComputePass.h"
#include "ComputeShaderUtils.h"
#include "Math/Operations.h"
#include "PipelineStateCache.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RHICommandList.h"
#include "RHIBufferUploadData.h"
#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "Renderers/MeshRendererShared.h"
#include "Shader/GlobalShader.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneView.h"

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace Durin
{
	struct alignas(16) FInstanceCullingView final
	{
		std::array<FVector4f, 6> Planes{};
		FVector4f WorldOriginAndRelativeTolerance{};
		FVector4f ViewOriginLow{}; // w enables visibility testing for this view.
		uint32 FirstBatch = 0;
		uint32 PlaneCount = 0;
		uint32 FirstArgument = 0;
		uint32 FirstVisibleInstance = 0;
	};
	static_assert(sizeof(FInstanceCullingView) == 144);

	namespace
	{
		struct alignas(16) FCullingDispatch
		{
			uint32 NumBatches;
			uint32 Padding[3]{};
		};

		class FInstanceCullingComputeShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FInstanceCullingComputeShader,
				"FInstanceCullingPassParameters", ERDGPassType::Compute)
				RDG_SHADER_STORAGE_BUFFER(ItemBuffer, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(VisibleInstances, ERDGUse::Write)
				RDG_SHADER_STORAGE_BUFFER(IndirectArguments, ERDGUse::ReadWrite)
				RDG_SHADER_STORAGE_BUFFER(InstanceSceneData, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(CullingViews, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(BatchBuffer, ERDGUse::Read)
				RDG_SHADER_UNIFORM_BUFFER(Dispatch)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FInstanceCullingComputeShader, FGlobalShader, "/Engine/InstanceCulling",
				EShaderFrequency::Compute, "CullMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FInstanceCullingComputeShader);
		class FUnCulledInstanceShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FUnCulledInstanceShader, "FUnCulledInstanceParameters", ERDGPassType::Compute)
				RDG_SHADER_STORAGE_BUFFER(ItemBuffer, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(VisibleInstances, ERDGUse::Write)
				RDG_SHADER_STORAGE_BUFFER(BatchBuffer, ERDGUse::Read)
				RDG_SHADER_UNIFORM_BUFFER(Dispatch)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FUnCulledInstanceShader, FGlobalShader, "/Engine/InstanceCullingUnCulled",
				EShaderFrequency::Compute, "UnCulledMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FUnCulledInstanceShader);
		const FGlobalShaderSetRegistration GInstanceCullingShaderSet(
			"Renderer", "InstanceCulling", EShaderRequestEligibility::GameAndEditor, {&FInstanceCullingComputeShader::StaticType()}
		);
		const FGlobalShaderSetRegistration GUnCulledInstanceShaderSet(
			"Renderer", "InstanceCullingUnCulled", EShaderRequestEligibility::GameAndEditor, {&FUnCulledInstanceShader::StaticType()}
		);

		using FBalancer = FInstanceCullingLoadBalancer;
		constexpr uint32 InstancesPerCullingGroup = FBalancer::ThreadGroupSize;

		struct FMergedBatch
		{
			FBalancer::FPackedBatch Batch;
			uint32 ViewOrOutputBase;
		};
		static_assert(sizeof(FMergedBatch) == 8);

		struct FBinSize
		{
			uint64 Items = 0, Groups = 0;

			auto Add(uint64 NumInstances, uint64 NumItems) -> void
			{
				Items += NumItems;
				Groups += (NumInstances + InstancesPerCullingGroup - 1) / InstancesPerCullingGroup;
			}

			auto Fits(uint32 MaxBytes, uint32 MaxGroups) const -> bool
			{
				return Items <= FBalancer::OffsetLimit && Items <= MaxBytes / sizeof(FBalancer::FPackedItem)
					&& Groups <= MaxBytes / sizeof(FMergedBatch) && Groups <= MaxGroups;
			}

			auto Bytes() const -> size_t { return Items * sizeof(FBalancer::FPackedItem) + Groups * sizeof(FMergedBatch); }
		};

		struct FCullingBatchSize
		{
			uint64 Instances = 0, Arguments = 0, Views = 0;
			FBinSize Generic, UnCulled;

			auto With(const FBalancer& Ranges, uint32 Singles, size_t NumArguments) const -> FCullingBatchSize
			{
				auto Size = *this;
				Size.Instances += Ranges.GetTotalNumInstances() + Singles;
				Size.Arguments += NumArguments;
				Size.Views += Ranges.GetTotalNumInstances() != 0;
				Size.Generic.Add(Ranges.GetTotalNumInstances(), Ranges.GetNumItems());
				Size.UnCulled.Add(Singles, Singles);
				return Size;
			}

			auto Fits(uint32 MaxBytes, uint32 MaxGroups) const -> bool
			{
				return Instances <= MaxBytes / sizeof(uint32) && Generic.Fits(MaxBytes, MaxGroups)
					&& UnCulled.Fits(MaxBytes, MaxGroups) && Arguments <= MaxBytes / sizeof(FRHIDrawIndexedIndirectArguments)
					&& Views <= MaxBytes / sizeof(FInstanceCullingView);
			}

			auto GetGeneratedBytes() const -> size_t
			{
				return Generic.Bytes() + UnCulled.Bytes() + Instances * sizeof(uint32)
					+ Arguments * sizeof(FRHIDrawIndexedIndirectArguments);
			}
		};

		auto MakeInstanceCullingView(FRDGBuilder& Graph, const FVector3& ViewLocation, const FViewFrustum* Frustum)
			-> const FInstanceCullingView*
		{
			FInstanceCullingView Uniform;
			const FVector3f OriginHigh(ViewLocation);
			Uniform.WorldOriginAndRelativeTolerance = FVector4f(OriginHigh, PlaneTouchRelativeEpsilon);
			Uniform.ViewOriginLow = FVector4f(FVector3f(ViewLocation - FVector3(OriginHigh)), 0.f);
			if (!Math::IsFinite(Uniform.WorldOriginAndRelativeTolerance) || !Math::IsFinite(Uniform.ViewOriginLow)) return {};
			if (Frustum)
			{
				for (const FVector4& Plane : Frustum->Planes)
				{
					const FVector3 Normal(Plane);
					const FVector4f TranslatedPlane(FVector4(Normal, Plane.w + Math::Dot(Normal, ViewLocation)));
					if (!Math::IsFinite(TranslatedPlane)) return {};
					Uniform.Planes[Uniform.PlaneCount++] = TranslatedPlane;
				}
			}
			return Graph.AllocObject<FInstanceCullingView>(Uniform);
		}

	} // namespace
	struct FInstanceCullingResources::FState
	{
		template<typename T>
		struct TKernel
		{
			TShaderMapRef<T> Shader = GetGlobalShaderMap().GetShader<T>();
			FComputePipelineStateInitializer Pipeline = RendererPrivate::MakeComputePipelineInitializer(Shader, false);
		};
		TKernel<FInstanceCullingComputeShader> Generic;
		TKernel<FUnCulledInstanceShader> UnCulled;
	};
	FInstanceCullingResources::FInstanceCullingResources() = default;
	FInstanceCullingResources::~FInstanceCullingResources() = default;

	auto FInstanceCullingResources::Prepare_RenderThread() -> bool
	{
		if (!State)
		{
			auto Prepared = std::make_unique<FState>();
			if (!Prepared->Generic.Pipeline.ComputeShader || !Prepared->UnCulled.Pipeline.ComputeShader) return false;
			State = std::move(Prepared);
		}
		return true;
	}

	FInstanceCullingManager::FInstanceCullingManager(FRDGBuilder& InGraph, FSceneUniformBuffer& InSceneUniforms, FInstanceCullingResources& InResources)
		: SceneUniforms(InSceneUniforms)
		, Graph(InGraph)
		, Resources(InResources)
	{
		if (const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr)
		{
			bSupportsIndirectDraw = Caps->bSupportsIndirectDraw;
			MaxStorageBytes = Caps->MaxStorageBufferRange;
			DispatchLimits = Caps->MaxComputeWorkGroupCount;
			MaxGroups = FComputeShaderUtils::GetMaxGroupCountWrapped(DispatchLimits);
		}
	}

	auto FInstanceCullingManager::PrepareResources(FInstanceCullingTelemetry& Stats) -> bool
	{
		if (!bSupportsIndirectDraw || !MaxGroups || MaxStorageBytes < sizeof(FInstanceCullingView))
		{
			++Stats.GPUCullingUnsupportedViews;
			return false;
		}
		if (Resources.Prepare_RenderThread()) return true;
		++Stats.GPUCullingResourcesUnavailableViews;
		return false;
	}

	auto FInstanceCullingContext::IsForGraph(const FRDGBuilder& Graph) const -> bool
	{
		return !InstanceCullingManager || &InstanceCullingManager->Graph == &Graph;
	}

	FInstanceCullingContext::FInstanceCullingContext(RendererPrivate::EMeshPipelinePass InPass,
		FInstanceCullingManager& Manager, const FSceneView& View, const FSceneViewRenderOptions& Options,
		FInstanceCullingTelemetry& Stats, bool ObserveVisibility, const FViewFrustum* Frustum)
		: Pass(InPass)
	{
		const bool Cull = Pass == RendererPrivate::EMeshPipelinePass::GBuffer && Options.bEnableGPUCulling;
		if (Cull) ++Stats.GPUCullingRequestedViews;
		else ++Stats.GPUCullingPolicyDisabledViews;
		if (!Options.bEnableIndirectDraws || !Manager.PrepareResources(Stats)) return;

		Scene = Manager.SceneUniforms.GetBuffer(Manager.Graph).operator->();
		if (!Scene || !Scene->GPUSceneInstanceSceneData) return;
		InstanceCullingManager = &Manager;
		CullingView = MakeInstanceCullingView(Manager.Graph, View.ViewLocation, Frustum);
		BuildStats = &Stats;
		bCullInstances = Cull;
		bObserveVisibility = ObserveVisibility;
	}

	void FInstanceCullingContext::SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& Visible,
		FGPUSceneDynamicContext& Submission, bool bMerge, uint32 InstanceCount)
	{
		using namespace RendererPrivate;
		using Info = FMeshDrawCommandInfo;
		const auto* Instances = Scene ? Scene->GPUSceneInstanceSceneData : nullptr;
		if (Instances)
			InstanceCount = std::min<uint32>(Scene->GPUSceneNumAllocatedInstances,
				static_cast<uint32>(Instances->GetRange().Size / sizeof(FInstanceSceneShaderData)));
		const bool Generate = InstanceCullingManager && CullingView && InstanceCullingManager->SceneUniforms.IsFor(Submission.GetGPUScene());
		const auto PackedLimit = std::min(InstanceCount, FBalancer::OffsetLimit);

		// Offsets stay local to their bin. Merge resolves capacity after all setup tasks finish.
		size_t Output = 0;
		FVisibleMeshDrawCommand* Leader = nullptr;
		for (auto& Draw : Visible)
		{
			const auto& Data = Draw.SceneData;
			if (!Draw.Command || !Data.HasInstanceId()) return InvalidateInstanceIds();
			const auto& Command = *Draw.Command;
			const uint32 Range = Data.GetInstanceCountOverride();
			const uint32 Count = Range ? Range : std::max(1u, Command.GetGeometryInstanceCount());
			if (NumInstances() + DirectIds.size() + Count > UINT32_MAX / sizeof(uint32)) return InvalidateInstanceIds();
			const bool Stream = Command.PrimitiveIdStreamIndex != INDEX_NONE && Command.HasSingleInstance();
			const bool Single = Stream && !Range && !Draw.bSpline && Draw.BasePass != EMeshBasePass::Translucent;
			const bool Mergeable = bMerge && Single && Draw.StateBucketId != INDEX_NONE && Data.InstanceId < InstanceCount;
			auto Mode = Info::Direct;
			if (Generate && Stream && Command.CachedPipelineId && Data.FitsInstanceCount(PackedLimit))
			{
				// Bound packed indices before writing. Device limits apply to the actual merged tables.
				if ((Range || (Single && Data.bSceneRow && bCullInstances)) && Command.IndexBuffer
					&& std::holds_alternative<FRHIDrawIndexedArguments>(Command.DrawParameters)
					&& IndirectArgs.size() < FBalancer::PayloadLimit
					&& Count <= FBalancer::OffsetLimit - Generic.GetTotalNumInstances())
					Mode = Info::Indirect;
				else if (Single && UnCulled.GetTotalNumInstances() < FBalancer::OffsetLimit)
					Mode = Info::UnCulled;
			}

			const bool Join = Mergeable && Leader && Leader->StateBucketId == Draw.StateBucketId
				&& Leader->BasePass == Draw.BasePass && Leader->DepthBias == Draw.DepthBias && Leader->DrawInfo.Mode == Mode;
			if (!Join)
			{
				Draw.NumSourceDraws = 1;
				Draw.NumInstances = Range;
				++BasePassRanges[static_cast<uint32>(Draw.BasePass)].NumCommands;
			}
			else Leader->NumInstances = ++Leader->NumSourceDraws;

			if (Mode == Info::Indirect)
			{
				if (!Join)
				{
					Draw.DrawInfo = {Mode, static_cast<uint32>(IndirectArgs.size())};
					Draw.NumInstances = Count;
					const auto& Args = std::get<FRHIDrawIndexedArguments>(Command.DrawParameters);
					IndirectArgs.push_back({.IndexCount = Args.IndexCount, .FirstIndex = Args.FirstIndex,
						.VertexOffset = Args.VertexOffset, .FirstInstance = Generic.GetTotalNumInstances()});
				}
				if (!bCullInstances) IndirectArgs.back().InstanceCount += Count;
				const uint32 Argument = static_cast<uint32>(IndirectArgs.size() - 1);
				Data.ForEachInstanceRange([&](uint32 First, uint32 Length) { Generic.Add(First, Length, Argument); });
			}
			else if (Mode == Info::UnCulled)
			{
				Draw.DrawInfo = {Mode, UnCulled.GetTotalNumInstances()};
				UnCulled.AddSingle(Data.InstanceId);
			}
			else
			{
				Draw.DrawInfo = {Mode, static_cast<uint32>(DirectIds.size())};
				if (!Range) DirectIds.insert(DirectIds.end(), Count, Data.InstanceId);
				else Data.ForEachInstanceRange([&](uint32 First, uint32 Length) {
					DirectIds.resize(DirectIds.size() + Length);
					std::iota(DirectIds.end() - Length, DirectIds.end(), First);
				});
			}
			if (Join) continue;
			if (&Visible[Output] != &Draw) Visible[Output] = std::move(Draw);
			Leader = Mergeable ? &Visible[Output] : nullptr;
			++Output;
		}
		Visible.resize(Output);
		uint32 Cursor = 0;
		for (auto& Range : BasePassRanges)
		{
			Range.FirstCommand = Cursor;
			Cursor += Range.NumCommands;
		}
	}

	void FInstanceCullingContext::InvalidateInstanceIds()
	{
		bValidIds = false;
		Generic = {};
		UnCulled = {};
		IndirectArgs.clear();
		DirectIds.clear();
	}

	// Reconstruct the same view-local layout from packed ranges before RDG takes the items.
	// The draw list and argument bases remain immutable after setup.
	void FInstanceCullingContext::UseDirectFallback()
	{
		DirectIds.insert(DirectIds.begin(), NumInstances(), 0u);
		auto Out = DirectIds.begin();
		for (const auto& Item : Generic.TakeItems())
		{
			std::iota(Out, Out + Item.GetNumInstances(), Item.GetInstanceDataOffset());
			Out += Item.GetNumInstances();
		}
		const auto Singles = UnCulled.TakeIds();
		std::ranges::copy(Singles, Out);
		bDirectFallback = true;
	}

	auto FInstanceCullingDrawParams::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FInstanceCullingDrawParams;
		static const std::array Members{
			MakeRDGUniformBufferMetadata<FGPUSceneResourceParameters>("Scene", offsetof(P, Scene)),
			MakeRDGResourceParameterMemberMetadata<P, decltype(InstanceIds), FRDGBufferParameter>(
				"InstanceIds", offsetof(P, InstanceIds), ERDGParameterMemberKind::Buffer, ERDGResourceKind::Buffer,
				ERDGParameterRangeKind::BufferBytes, ERDGUse::Read, ERHIAccess::VertexBufferRead),
			MakeRDGIndirectArgumentMetadata<P, decltype(DrawIndirectArgsBuffer)>("DrawIndirectArgsBuffer", offsetof(P, DrawIndirectArgsBuffer)),
			MakeRDGOpaqueMemberMetadata<P, decltype(Result)>("Result", offsetof(P, Result))};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FInstanceCullingDrawParams", Members);
		return &Metadata;
	}
	auto GetMeshDrawCommandOverrideArgs(const FInstanceCullingDrawParams& P) -> RendererPrivate::FMeshDrawCommandOverrideArgs
	{
		RendererPrivate::FMeshDrawCommandOverrideArgs Args;
		if (P.Result.InstanceData.Size)
		{
			Args.InstanceBuffer = P.InstanceIds.GetBuffer()->GetRHI();
			Args.InstanceData = P.Result.InstanceData;
			require(Args.InstanceData.Fits(Args.InstanceBuffer->GetSize()));
		}
		if (P.Result.IndirectArgs.Size)
		{
			Args.IndirectArgsBuffer = P.DrawIndirectArgsBuffer.GetBuffer()->GetRHI();
			Args.IndirectArgs = P.Result.IndirectArgs;
			require(Args.IndirectArgs.Fits(Args.IndirectArgsBuffer->GetSize()));
		}
		return Args;
	}

	auto FUnCulledInstanceLoadBalancer::FillItems(std::span<const uint32> Source,
		std::span<std::byte> Destination) noexcept -> void
	{
		check(Destination.size() == Source.size() * sizeof(FBalancer::FPackedItem));
		auto* Out = Destination.data();
		size_t I = 0;
#if defined(_M_X64) || defined(__SSE2__)
		// Interleave four offsets and their view-local prefixes. Keep writes
		// sequential and unaligned: a preceding view can end on an odd item.
		auto Prefix = _mm_setr_epi32(0, 1, 2, 3);
		for (; I + 4 <= Source.size(); I += 4)
		{
			const auto Ids = _mm_loadu_si128(reinterpret_cast<const __m128i*>(Source.data() + I));
			const auto Offsets = _mm_or_si128(_mm_slli_epi32(Ids, FBalancer::CountBits), _mm_set1_epi32(1));
			_mm_storeu_si128(reinterpret_cast<__m128i*>(Out), _mm_unpacklo_epi32(Offsets, Prefix));
			_mm_storeu_si128(reinterpret_cast<__m128i*>(Out + 16), _mm_unpackhi_epi32(Offsets, Prefix));
			Prefix = _mm_and_si128(_mm_add_epi32(Prefix, _mm_set1_epi32(4)), _mm_set1_epi32(FBalancer::PrefixMask));
			Out += 4 * sizeof(FBalancer::FPackedItem);
		}
#endif
		for (; I < Source.size(); ++I)
		{
			const FBalancer::FPackedItem Item{(Source[I] << FBalancer::CountBits) | 1u,
				static_cast<uint32>(I) & FBalancer::PrefixMask};
			std::memcpy(Out, &Item, sizeof(Item));
			Out += sizeof(Item);
		}
	}

	// The command owns the original ID allocation through replay or cancellation.
	static auto TakeInstanceIds(std::vector<uint32> Ids) -> std::shared_ptr<const FRHIBufferUploadData>
	{
		std::vector<std::vector<uint32>> Segments;
		Segments.push_back(std::move(Ids));
		return FRHIBufferUploadData::TakeSegments(std::move(Segments));
	}

	auto FInstanceCullingContext::UploadInstanceIds(FRDGBuilder& Graph, std::vector<uint32> Ids) -> FRDGBufferRef
	{
		if (Ids.empty() || Ids.size() > UINT32_MAX / sizeof(uint32)) return nullptr;
		const auto Bytes = static_cast<uint32>(Ids.size() * sizeof(uint32));
		const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(Bytes, sizeof(uint32),
			EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy)}, "GPUScene.InstanceIds");
		Graph.QueueBufferUploadPayload(Buffer, 0, [Ids = std::move(Ids)]() mutable { return TakeInstanceIds(std::move(Ids)); });
		return Buffer;
	}

	// RDG owns the merged tables and the item segments transferred by completed setup tasks.
	struct FInstanceCullingMergedContext
	{
		struct FBatch
		{
			FInstanceCullingContext& Context;
			FInstanceCullingDrawParams::FResult& Result;
			Tasks::FTask Setup;
		};

		std::vector<FBatch> Batches;
		struct FDirectUpload
		{
			uint32 ByteOffset;
			std::shared_ptr<const FRHIBufferUploadData> Data;
		};
		std::vector<FDirectUpload> DirectUploads;
		FRDGBufferRef VisibleInstances = nullptr;
		FRDGBufferRef IndirectArgsBuffer = nullptr;
		const FGPUSceneResourceParameters* Scene = nullptr;
		FCullingBatchSize Size;
		uint32 MaxStorageBytes = 0;
		uint32 MaxGroups = 0;
		bool bObserveVisibility = false;
		bool bAsyncCompute = false;
		template<typename T>
		struct TBin
		{
			FByteBuffer Groups;
			std::vector<std::vector<T>> Segments;

			auto TakeUpload() -> std::shared_ptr<const FRHIBufferUploadData>
			{
				if (Segments.empty()) return FRHIBufferUploadData::Take(FByteBuffer(sizeof(FBalancer::FPackedItem)));
				if constexpr (std::is_same_v<T, uint32>)
					return FRHIBufferUploadData::TakeSegments<uint32, FBalancer::FPackedItem,
						FUnCulledInstanceLoadBalancer::FillItems>(std::move(Segments));
				else
					return FRHIBufferUploadData::TakeSegments(std::move(Segments));
			}

			auto Append(FBalancer::FPackedBatch Batch, uint32 ItemBase, uint32 ViewOrOutputBase) -> void
			{
				const FMergedBatch Header{{Batch.FirstAndCount + (ItemBase << FBalancer::CountBits)}, ViewOrOutputBase};
				AppendBytes(Groups, std::span(&Header, 1));
			}
		};
		TBin<FBalancer::FPackedItem> Generic;
		TBin<uint32> UnCulled;
		FByteBuffer Views, Arguments;

		template<typename T>
		static auto AppendBytes(FByteBuffer& Out, std::span<const T> Values) -> void
		{
			const auto Bytes = std::as_bytes(Values);
			Out.insert(Out.end(), Bytes.begin(), Bytes.end());
		}

		auto AppendBatch(FInstanceCullingContext& Context) -> void
		{
			if (Context.Generic.GetTotalNumInstances())
			{
				auto View = *Context.CullingView;
				View.FirstVisibleInstance = static_cast<uint32>(Size.Instances);
				View.FirstBatch = static_cast<uint32>(Size.Generic.Groups);
				View.ViewOriginLow.w = Context.bCullInstances ? 1.f : 0.f;
				check(Arguments.size() == static_cast<uint32>(Size.Arguments) * sizeof(FRHIDrawIndexedIndirectArguments));
				View.FirstArgument = static_cast<uint32>(Size.Arguments);
				for (const auto Group : Context.Generic.GetBatches())
					Generic.Append(Group, static_cast<uint32>(Size.Generic.Items), static_cast<uint32>(Size.Views));
				Generic.Segments.push_back(Context.Generic.TakeItems());
				AppendBytes(Views, std::span(&std::as_const(View), 1));
				AppendBytes(Arguments, std::span(std::as_const(Context.IndirectArgs)));
			}
			if (Context.UnCulled.GetTotalNumInstances())
			{
				const uint32 FirstSingle = static_cast<uint32>(Size.Instances) + Context.Generic.GetTotalNumInstances();
				for (uint32 I = 0; I < Context.UnCulled.GetNumBatches(); ++I)
					UnCulled.Append(Context.UnCulled.GetBatch(I), static_cast<uint32>(Size.UnCulled.Items),
					FirstSingle + I * InstancesPerCullingGroup);
				UnCulled.Segments.push_back(Context.UnCulled.TakeIds());
			}
		}

		auto MergeBatches() -> void
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.InstanceCulling.MergeBatches");
			Views.reserve(Batches.size() * sizeof(FInstanceCullingView));
			for (auto& Batch : Batches)
			{
				auto& Context = Batch.Context;
				if (Batch.Setup.IsValid()) require(Batch.Setup.Wait());
				const auto FirstInstance = Size.Instances;
				const auto FirstArgument = Size.Arguments;
				const auto Next = Size.With(Context.Generic, Context.UnCulled.GetTotalNumInstances(), Context.IndirectArgs.size());
				// A vertex buffer can exceed the UAV limit, but RDG byte offsets must still fit uint32.
				if (Next.Instances + Context.DirectIds.size() > UINT32_MAX / sizeof(uint32))
				{
					Context.InvalidateInstanceIds();
					continue;
				}
				if (Context.NumInstances())
				{
					if (Next.Fits(MaxStorageBytes, MaxGroups))
					{
						auto& Stats = *Context.BuildStats;
						Stats.GPUCullingCandidates += Context.GetCandidateCount();
						Stats.GPUCullingCommands += Context.IndirectArgs.size();
						Stats.GPUCullingBufferBytes += Next.GetGeneratedBytes() - Size.GetGeneratedBytes();
						Stats.GPUCullingAsyncComputeEligibleViews += bAsyncCompute ? 1u : 0u;
						AppendBatch(Context);
						Size = Next;
					}
					else Context.UseDirectFallback();
				}
				// Publish the final slices after capacity fallback, before moving the CPU tail.
				const auto Count = Size.Instances - FirstInstance + Context.DirectIds.size();
				Batch.Result.InstanceData = {FirstInstance * sizeof(uint32), Count * sizeof(uint32)};
				Batch.Result.IndirectArgs = {FirstArgument * sizeof(FRHIDrawIndexedIndirectArguments),
					(Size.Arguments - FirstArgument) * sizeof(FRHIDrawIndexedIndirectArguments)};
				if (!Context.DirectIds.empty())
				{
					const auto Offset = static_cast<uint32>(Size.Instances * sizeof(uint32));
					Size.Instances += Context.DirectIds.size();
					DirectUploads.push_back({Offset, TakeInstanceIds(std::move(Context.DirectIds))});
				}
			}
			Batches.clear();
			check(Generic.Groups.size() == Size.Generic.Groups * sizeof(FMergedBatch)
				&& UnCulled.Groups.size() == Size.UnCulled.Groups * sizeof(FMergedBatch));
		}
	};

	auto FInstanceCullingManager::AddBatch(FInstanceCullingContext& Context, FInstanceCullingDrawParams& Output,
		const Tasks::FTask& Setup) -> void
	{
		const bool Observe = Context.ObservesVisibility();
		if (!DeferredContext || (Observe && !DeferredContext->bObserveVisibility))
		{
			DeferredContext = Graph.AllocObject<FInstanceCullingMergedContext>();
			DeferredContext->Scene = Context.Scene;
			DeferredContext->bObserveVisibility = Observe;
			DeferredContext->bAsyncCompute = bAsyncCompute;
			DeferredContext->MaxStorageBytes = MaxStorageBytes;
			DeferredContext->MaxGroups = MaxGroups;
			DeclareBatch(*DeferredContext, Context.GetPass());
		}

		Output.InstanceIds = DeferredContext->VisibleInstances;
		Output.DrawIndirectArgsBuffer = DeferredContext->IndirectArgsBuffer;
		DeferredContext->Batches.push_back({Context, Output.Result, Setup});
	}

	BEGIN_RDG_PARAMETERS(FInstanceIdUploadParameters)
		RDG_PARAMETER_FIELD(Destination, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FInstanceIdUploadParameters)

	auto FInstanceCullingManager::DeclareBatch(FInstanceCullingMergedContext& Merged, RendererPrivate::EMeshPipelinePass Phase) -> void
	{
		const auto Upload = [&](FByteBuffer& Data, uint32 Stride, const char* Name) {
			const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, Stride,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy)}, Name,
				Stride, [&Data, Stride] {
					if (Data.empty()) Data.resize(Stride);
					return Data.size() / Stride;
				});
			Graph.QueueBufferUploadOwned(Buffer, 0, [&Data] { return std::move(Data); });
			return Graph.CreateSRV(Buffer);
		};
		// RDG resolves this first size callback before the packed tables and uploads.
		Merged.VisibleInstances = Graph.CreateBuffer({
			.Buffer = FRHIBufferDesc(0, sizeof(uint32),
				EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DestinationCopy
				| (Merged.bObserveVisibility ? EBufferUsageFlags::SourceCopy : EBufferUsageFlags::None)),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingVisible)},
			"Scene.InstanceCulling.VisibleInstances", sizeof(uint32), [&Merged] {
				Merged.MergeBatches();
				return std::max<uint64>(1, Merged.Size.Instances);
		});
		// Vertex fetch can use the entire buffer. Only the GPU-written prefix needs a storage descriptor.
		const auto VisibleUAV = Graph.CreateUAV(Graph.CreateBufferRange(Merged.VisibleInstances, [&Merged] {
			const auto Slots = std::min<uint64>(Merged.MaxStorageBytes / sizeof(uint32), Merged.Size.Instances);
			return FRDGBufferInterval{0, std::max<uint64>(1, Slots) * sizeof(uint32)};
		}));
		// One transfer declaration for the batch. Compute writes only the generated
		// prefix of each view, preserving the CPU fallback tail.
		auto UploadIds = Graph.AllocParameters<FInstanceIdUploadParameters>();
		UploadIds->Destination = {Merged.VisibleInstances, ERDGUse::Write, ERHIAccess::TransferWrite, true};
		Graph.AddPass("Scene.UploadFallbackInstanceIds", ERDGPassType::Copy, UploadIds,
			[&Uploads = Merged.DirectUploads](FRHICommandList& Commands, const FInstanceIdUploadParameters& P) {
				for (auto& Upload : Uploads)
					Commands.WriteBuffer(P.Destination.Binding.GetBuffer()->GetRHI(), Upload.ByteOffset, std::move(Upload.Data));
			});
		static constexpr std::array PassNames{"Forward", "SortedTranslucency", "ShadowDepth", "GBuffer", "HitProxy",
			"SingleLayerWater", "SingleLayerWaterDepth", "Sky", "HybridSky"};
		static_assert(PassNames.size() == RendererPrivate::MeshPassSlotCount);
		const auto PassName = std::format("Scene.{}.GPUCulling", PassNames[static_cast<size_t>(Phase)]);
		using FState = FInstanceCullingResources::FState;
		const auto AddBin = [&]<typename T>(auto& Bin, const FBinSize& Size,
			FState::TKernel<T> FState::* KernelMember, TRDGParametersRef<typename T::FParameters>& Parameters) {
			const bool Single = std::is_same_v<T, FUnCulledInstanceShader>;
			constexpr uint32 ItemStride = sizeof(FBalancer::FPackedItem);
			const auto Items = Graph.CreateBuffer({
				.Buffer = FRHIBufferDesc(0, ItemStride,
					EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingCandidates)},
				Single ? "Scene.InstanceCulling.UnCulled.Items" : "Scene.InstanceCulling.Items", ItemStride, [&Size] { return std::max<uint64>(1, Size.Items); });
			Graph.QueueBufferUploadPayload(Items, 0, [&Bin] { return Bin.TakeUpload(); });
			Parameters->ItemBuffer = Graph.CreateSRV(Items);
			Parameters->BatchBuffer = Upload(Bin.Groups, sizeof(FMergedBatch),
				Single ? "Scene.InstanceCulling.UnCulled.Batches" : "Scene.InstanceCulling.Batches");
			Parameters->VisibleInstances = VisibleUAV;
			const auto Pass = Graph.AddPass(Single ? PassName + ".UnCulled" : PassName, ERDGPassType::Compute, Parameters,
				[State = Resources.State.get(), KernelMember, &Size, Limits = DispatchLimits, Single]
				(FRHICommandListImmediate& Commands, const typename T::FParameters& P) {
					if (!Size.Groups) return;
					require(State);
					const auto& Kernel = State->*KernelMember;
					const auto Groups = FComputeShaderUtils::GetGroupCountWrapped(Size.Groups, Limits);
					require(Groups.has_value());
					const FCullingDispatch Dispatch{static_cast<uint32>(Size.Groups)};
					const auto Range = Commands.CreateUniformBufferRange(&Dispatch, sizeof(Dispatch));
					TScopedRendererGPUTimingQuery Timing(Commands, RendererSamples::GPUCulling.Get());
					SetComputePipelineState(Commands, Kernel.Pipeline, Single ? "UnCulledInstancePipeline" : "InstanceCullingPipeline");
					SetShaderParameters(Commands, Kernel.Shader, P, {.Dispatch = Range});
					Commands.Dispatch((*Groups)[0], (*Groups)[1], (*Groups)[2]);
					Timing.Commit();
				});
			if (bAsyncCompute) Graph.SetPassAsyncComputeEligible(Pass);
		};

		// Declare both producers before setup chooses the bin for each draw.
		{
			Merged.IndirectArgsBuffer = Graph.CreateBuffer({
				.Buffer = FRHIBufferDesc(0, sizeof(uint32),
					EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::DestinationCopy
						| (Merged.bObserveVisibility ? EBufferUsageFlags::SourceCopy : EBufferUsageFlags::None)),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingArguments)},
				"Scene.InstanceCulling.IndirectArguments", sizeof(FRHIDrawIndexedIndirectArguments), [&Merged] {
					if (Merged.Arguments.empty()) Merged.Arguments.resize(sizeof(FRHIDrawIndexedIndirectArguments));
					return std::max<uint64>(1, Merged.Size.Arguments);
				});
			Graph.QueueBufferUploadOwned(Merged.IndirectArgsBuffer, 0, [&Merged] { return std::move(Merged.Arguments); });
			auto Parameters = Graph.AllocParameters<FInstanceCullingComputeShader::FParameters>();
			Parameters->IndirectArguments = Graph.CreateUAV(Merged.IndirectArgsBuffer);
			Parameters->InstanceSceneData = Merged.Scene->GPUSceneInstanceSceneData;
			Parameters->CullingViews = Upload(Merged.Views, sizeof(FInstanceCullingView), "Scene.InstanceCulling.Views");
			AddBin(Merged.Generic, Merged.Size.Generic, &FState::Generic, Parameters);
		}
		{
			auto Parameters = Graph.AllocParameters<FUnCulledInstanceShader::FParameters>();
			AddBin(Merged.UnCulled, Merged.Size.UnCulled, &FState::UnCulled, Parameters);
		}
	}

	auto FInstanceCullingContext::BuildRenderingCommands(FRDGBuilder& Graph, FInstanceCullingDrawParams& Output,
		const Tasks::FTask& Setup) -> bool
	{
		if (!Setup.IsValid() && !bValidIds) return false;
		if (!Setup.IsValid() && !NumInstances())
		{
			if (DirectIds.empty()) return true;
			Output.Result.InstanceData = {0, DirectIds.size() * sizeof(uint32)};
			Output.InstanceIds = UploadInstanceIds(Graph, std::move(DirectIds));
			return Output.InstanceIds.GetBuffer() != nullptr;
		}
		InstanceCullingManager->AddBatch(*this, Output, Setup);
		return true;
	}

	auto FInstanceCullingContext::SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands,
		const RendererPrivate::FGraphicsMinimalPipelineStateSet& Pipelines, const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands,
		FRHICommandList& Commands, FMeshDrawCommandStateCache* StateCache, RendererPrivate::FMeshDrawCommandPassStats* Statistics) const -> RendererPrivate::FMeshDrawCommandPassResult
	{
		RendererPrivate::FMeshDrawCommandPassResult Result;
		if (!bValidIds || StartIndex > VisibleMeshDrawCommands.size() || NumMeshDrawCommands > VisibleMeshDrawCommands.size() - StartIndex)
		{ Result.bComplete = false; return Result; }
		FMeshDrawCommandStateCache LocalCache;
		auto& Cache = StateCache ? *StateCache : LocalCache;
		for (uint32 DrawIndex = StartIndex; DrawIndex < StartIndex + NumMeshDrawCommands; ++DrawIndex)
		{
			const auto& Visible = VisibleMeshDrawCommands[DrawIndex];
			const uint32 Before = Cache.DrawCalls;
			const bool Indirect = !bDirectFallback && Visible.DrawInfo.UsesIndirectArgs();
			auto Submit = [&]() -> bool {
				if (Visible.DrawInfo.UsesIndirectArgs() && Visible.DrawInfo.Offset >= IndirectArgs.size()) return false;
				if (!bDirectFallback && Visible.DrawInfo.UsesGeneratedIds() && !OverrideArgs.InstanceBuffer) return false;
				const auto Index = Visible.DrawInfo.Offset;
				if (!Indirect)
				{
					uint32 Offset = Index;
					if (Visible.DrawInfo.UsesIndirectArgs()) Offset = IndirectArgs[Index].FirstInstance;
					else if (Visible.DrawInfo.Mode == RendererPrivate::FMeshDrawCommandInfo::UnCulled)
						Offset += Generic.GetTotalNumInstances();
					else Offset += Generic.GetTotalNumInstances() + UnCulled.GetTotalNumInstances();
					auto Args = OverrideArgs;
					Args.IndirectArgsBuffer = nullptr;
					if (Args.InstanceBuffer)
					{
						const uint64 Bytes = uint64(Offset) * sizeof(uint32);
						if (Bytes >= Args.InstanceData.Size) return false;
						Args.InstanceData.Offset += Bytes;
						Args.InstanceData.Size -= Bytes;
					}
					return Visible.SubmitDraw(Commands, Pipelines, &Cache, Args);
				}
				if (!OverrideArgs.IndirectArgsBuffer) return false;
				auto Args = OverrideArgs;
				constexpr auto Stride = sizeof(FRHIDrawIndexedIndirectArguments);
				if (Index >= Args.IndirectArgs.Size / Stride) return false;
				Args.IndirectArgs.Offset += uint64(Index) * Stride;
				return Visible.SubmitDraw(Commands, Pipelines, &Cache, Args);
			};
			const bool Submitted = Submit();
			Result.Record(Visible.NumSourceDraws, Submitted, Cache.DrawCalls - Before, Indirect);
			if (Statistics) Statistics->Record(Visible.bSpline, Visible.NumSourceDraws, Submitted, Cache.DrawCalls - Before, Indirect);
		}
		return Result;
	}
}
