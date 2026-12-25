#include "PipelineStateCache.h"
#include "Backend/RHICreation.h"
#include "Backend/RHIPipelineStateCacheBackend.h"
#include "PendingPipelineCompilations.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"

namespace Durin
{
	FPipelineState::FPipelineState(FPipelineCompilation&& InCompilation, std::shared_ptr<void> InMetadata)
		: Compilation(std::make_unique<FPipelineCompilation>(std::move(InCompilation))), Metadata(std::move(InMetadata)) {}
	FPipelineState::~FPipelineState() = default;
	auto FPipelineState::GetState() const -> ERHIPipelineState { return Compilation->GetState(); }
	auto FPipelineState::GetStateObservation() const -> FRHIPipelineStateObservation { return Compilation->GetStateObservation(); }
	auto FPipelineState::GetPipelineLayout() const -> std::shared_ptr<const FPipelineLayoutDesc> { return Compilation->GetPipelineLayout(); }
	auto FPipelineState::Wait() const -> ERHIPipelineState { return Compilation->Wait(); }
	auto FPipelineState::BoostPriority(EPSOPrecachePriority Priority) const -> void { Compilation->BoostPriority(Priority); }
	auto FPipelineState::GetPriority() const -> EPSOPrecachePriority { return Compilation->GetPriority(); }

	auto FGraphicsPipelineState::GetRHIPipeline() const -> FGraphicsPipelineStateRHIRef
	{ return FRHIPipelineStateCacheBackend::GetGraphicsPipeline(*this); }
	auto FComputePipelineState::GetRHIPipeline() const -> FComputePipelineStateRHIRef
	{ return FRHIPipelineStateCacheBackend::GetComputePipeline(*this); }

	struct FRHIPipelineStateCache::FState
	{
		struct FGraphicsHash
		{
			auto operator()(const FGraphicsPipelineStateInitializer& Init) const -> size_t
			{
				// Shader and declaration identities select the bucket. Equality resolves
				// fixed state and attachment variants of the same shader combination.
				size_t Hash = std::hash<FRHIShader*>{}(Init.BoundShaders.VertexShader);
				const auto Combine = [&](size_t Value) {
					Hash ^= Value + 0x9e3779b97f4a7c15ull + (Hash << 6) + (Hash >> 2);
				};
				Combine(std::hash<FRHIShader*>{}(Init.BoundShaders.FragmentShader));
				Combine(std::hash<FRHIVertexDeclaration*>{}(Init.VertexDeclaration));
				Combine(std::hash<const void*>{}(Init.RasterizerState.get()));
				Combine(std::hash<const void*>{}(Init.DepthStencilState.get()));
				Combine(std::hash<const void*>{}(Init.BlendState.get()));
				Combine(static_cast<size_t>(Init.PrimitiveTopology));
				if (Init.RenderTargetLayout.NumColorRenderTargets)
					Combine(static_cast<size_t>(Init.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format));
				return Hash;
			}
		};
		struct FGraphicsEqual
		{
			auto operator()(const FGraphicsPipelineStateInitializer& A, const FGraphicsPipelineStateInitializer& B) const -> bool
			{
				if (A.BoundShaders != B.BoundShaders || A.VertexDeclaration != B.VertexDeclaration
					|| A.PrimitiveTopology != B.PrimitiveTopology || A.RasterizerState != B.RasterizerState
					|| A.DepthStencilState != B.DepthStencilState || A.BlendState != B.BlendState
					|| A.MultisampleState != B.MultisampleState || A.PipelineLayout != B.PipelineLayout) return false;
				if (A.RenderTargetLayout == B.RenderTargetLayout) return true;
				// This lookup precedes validation. A malformed layout must never hit a valid PSO.
				const auto Valid = [](const FGraphicsPipelineStateInitializer& Init) {
					const auto& Layout = Init.RenderTargetLayout;
					return Layout.IsValid() && Init.MultisampleState.RasterSamples == (Layout.NumColorRenderTargets
						? Layout.ColorAttachments[0].RenderTarget.NumSamples : Layout.DepthStencilAttachment.NumSamples);
				};
				return Valid(A) && Valid(B)
					&& FGraphicsPipelineRenderTargets(A.RenderTargetLayout) == FGraphicsPipelineRenderTargets(B.RenderTargetLayout);
			}
		};
		template<typename TMap>
		struct TRuntimeCache
		{
			TMap Current, Previous;

			auto Find(const typename TMap::key_type& Key) -> typename TMap::mapped_type::FRef
			{
				if (auto It = Current.find(Key); It != Current.end()) return It->second.Pipeline;
				auto Node = Previous.extract(Key);
				if (Node.empty()) return {};
				return Current.insert(std::move(Node)).position->second.Pipeline;
			}

			void Rotate(TMap& Retiring)
			{
				Retiring.swap(Previous);
				Previous.swap(Current);
				for (auto It = Retiring.begin(); It != Retiring.end();)
				{
					auto Candidate = It++;
					if (Candidate->second.Pipeline->GetState() == ERHIPipelineState::Pending)
						Previous.insert(Retiring.extract(Candidate));
				}
			}
		};

		struct FGraphicsEntry
		{
			using FRef = FGraphicsPipelineStateRef;
			FRef Pipeline;
			FVertexDeclarationRHIRef Declaration;
		};
		struct FComputeEntry
		{
			using FRef = FComputePipelineStateRef;
			FRef Pipeline;
		};
		using FGraphicsMap = std::unordered_map<FGraphicsPipelineStateInitializer, FGraphicsEntry, FGraphicsHash, FGraphicsEqual>;
		using FComputeMap = std::unordered_map<FComputePipelineStateKey, FComputeEntry, FComputePipelineStateKeyHasher>;

		struct FRecord
		{
			FPSOPrecacheRequestID ID;
			FRHIPipelineStateObservation Outcome;
			std::weak_ptr<FPipelineCompilation::FState> Active;
			FPipelineCompilation Retained;
			size_t RetainCount = 0;
			EPSOPrecacheFirstUse FirstUse = EPSOPrecacheFirstUse::Unused;
			std::shared_ptr<void> Metadata;
			bool UntilFirstUse = false;
			bool CleanupQueued = false;
		};
		// The maps own stable nodes for this device generation. IDs and cleanup
		// lists refer to them only under Mutex and are cleared together on close.
		std::unordered_map<FGraphicsPipelineStateKey, FRecord, FGraphicsPipelineStateKeyHasher> GraphicsHistory;
		std::unordered_map<FComputePipelineStateKey, FRecord, FComputePipelineStateKeyHasher> ComputeHistory;
		std::vector<FRecord*> Records, Cleanup;
		inline static std::atomic<uint64> NextDevice{1};
		const uint64 Device = NextDevice.fetch_add(1);

		FState(const FRHICapabilities& InCapabilities, FRHIPipelineCompileBackend Backend)
			: Capabilities(InCapabilities), Compilations(std::move(Backend)) { require(Device != 0); }

		auto Lookup(FPSOPrecacheRequestID ID) -> FRecord*
		{
			if (ID.Device != Device || ID.Index >= Records.size() || Compilations.IsClosed()) return nullptr;
			auto* Record = Records[ID.Index];
			return Record->ID == ID ? Record : nullptr;
		}

		auto DeferRelease(FRecord& Record) -> void
		{
			if (Record.UntilFirstUse || Record.RetainCount || Record.CleanupQueued) return;
			Cleanup.push_back(&Record);
			Record.CleanupQueued = true;
		}

		template<typename T> auto BuildKey(const T& Initializer) const
		{
			if constexpr (std::same_as<T, FGraphicsPipelineStateInitializer>)
				return BuildGraphicsPipelineStateKey(Initializer, &Capabilities);
			else return BuildComputePipelineStateKey(Initializer, &Capabilities);
		}

		template<typename T> auto& History()
		{
			if constexpr (std::same_as<T, FGraphicsPipelineStateInitializer>) return GraphicsHistory;
			else return ComputeHistory;
		}

		template<typename T>
		auto Precache(const T& Initializer, std::string_view Name, EPSOPrecachePriority Priority,
			EPSOPrecacheRetention Retention) -> FPSOPrecacheRequestResult
		try
		{
			if (Priority >= EPSOPrecachePriority::Num) return {};
			auto Key = BuildKey(Initializer);
			if (!Key) return {};
			std::unique_lock Lock(Mutex);
			if (Compilations.IsClosed()) return {};
			auto [It, Inserted] = History<T>().try_emplace(std::move(*Key));
			auto& Record = It->second;
			if (Inserted)
			{
				using EType = FPSOPrecacheRequestID::EType;
				Record.ID = {Device, Records.size(), std::same_as<T, FGraphicsPipelineStateInitializer> ? EType::Graphics : EType::Compute};
				Record.Metadata = Compilations.ReserveCacheMetadata(sizeof(FRecord) + GetPipelineKeyOwnedBytes(It->first));
				Records.push_back(&Record);
			}

			FPendingPipelineCompilations::FAdmission Admission;
			const bool UntilUse = Retention == EPSOPrecacheRetention::UntilFirstUse
				&& Record.FirstUse == EPSOPrecacheFirstUse::Unused;
			const bool Retain = UntilUse || Retention == EPSOPrecacheRetention::Retained;
			if (Inserted || (Retain && !Record.Retained && Record.Outcome.GetState() != ERHIPipelineState::Failed))
			{
				Admission = Compilations.Admit(It->first, Priority);
				if (!Admission.Compilation) return {};
				Record.Outcome = Admission.Compilation.GetStateObservation();
				Record.Active = Admission.Compilation.State;
			}
			else if (Retain || Record.Outcome.GetState() == ERHIPipelineState::Pending)
			{
				Admission.Compilation.State = Record.Active.lock();
				Admission.Compilation.BoostPriority(Priority);
			}
			FPSOPrecacheRequestResult Result;
			Result.RequestID = Record.ID;
			Result.Observation = Record.Outcome;
			if (Retain && Admission.Compilation && Result.GetState() != ERHIPipelineState::Failed)
			{
				Record.Retained = Admission.Compilation;
				if (UntilUse) Record.UntilFirstUse = true;
				else
				{
					++Record.RetainCount;
					Result.bRetained = true;
				}
			}
			Lock.unlock();
			if (Admission.NewJob)
			{
				if constexpr (std::same_as<T, FGraphicsPipelineStateInitializer>)
					Compilations.Start(*Admission.NewJob, Initializer, Name, Retain
						? EGraphicsPipelinePurpose::RetainedPrecache : EGraphicsPipelinePurpose::Precache);
				else Compilations.Start(*Admission.NewJob, Initializer, Name);
			}
			return Result;
		}
		catch (const std::bad_alloc&) { RHITerminateOnOutOfMemory("RHI precache metadata"); }

		template<typename T>
		auto Get(const T& Initializer, std::string_view Name, EPSOPrecachePriority Priority)
		try
		{
			constexpr bool Graphics = std::same_as<T, FGraphicsPipelineStateInitializer>;
			using TPipeline = std::conditional_t<Graphics, FGraphicsPipelineState, FComputePipelineState>;
			using TResult = std::shared_ptr<TPipeline>;
			if (Priority >= EPSOPrecachePriority::Num) return TResult{};
			std::unique_lock Lock(Mutex);
			if (Compilations.IsClosed()) return TResult{};
			if constexpr (Graphics)
				if (auto Hit = GraphicsStates.Find(Initializer)) { Hit->BoostPriority(Priority); return Hit; }
			auto Key = BuildKey(Initializer);
			if (!Key) return TResult{};
			if constexpr (!Graphics)
				if (auto Hit = ComputeStates.Find(*Key)) { Hit->BoostPriority(Priority); return Hit; }

			FPendingPipelineCompilations::FAdmission Admission;
			auto& Table = History<T>();
			if (auto It = Table.find(*Key); It != Table.end())
			{
				auto& Record = It->second;
				const auto Status = Record.Outcome.GetState();
				if (Record.FirstUse == EPSOPrecacheFirstUse::Unused)
					Record.FirstUse = Status == ERHIPipelineState::Pending ? EPSOPrecacheFirstUse::TooLate
						: Status == ERHIPipelineState::Ready ? EPSOPrecacheFirstUse::Ready : EPSOPrecacheFirstUse::Failed;
				if (Status == ERHIPipelineState::Ready && Record.Retained)
					Admission.Compilation = Record.Retained;
				if (Record.UntilFirstUse)
				{
					Record.UntilFirstUse = false;
					DeferRelease(Record);
				}
			}
			if (!Admission.Compilation) Admission = Compilations.Admit(*Key, Priority);
			if (!Admission.Compilation) return TResult{};
			uint64 Bytes = sizeof(TPipeline) + 256;
			if constexpr (Graphics)
			{
				Bytes += sizeof(FGraphicsMap::value_type)
					+ Initializer.PipelineLayout.BindingLayouts.size() * sizeof(FBindingLayout)
					+ Initializer.PipelineLayout.PushConstantRanges.size() * sizeof(FPushConstantRange);
				for (const auto& Set : Initializer.PipelineLayout.BindingLayouts)
					Bytes += Set.BindingLayouts.size() * sizeof(FBindingLayoutItem);
			}
			else Bytes += sizeof(FComputeEntry) + GetPipelineKeyOwnedBytes(*Key);
			auto Pipeline = std::shared_ptr<TPipeline>(new TPipeline(std::move(Admission.Compilation), Compilations.ReserveCacheMetadata(Bytes)));
			if constexpr (Graphics)
			{
				Pipeline->Shaders = {Initializer.BoundShaders.VertexShader, Initializer.BoundShaders.FragmentShader};
				GraphicsStates.Current.emplace(Initializer, FGraphicsEntry{Pipeline, Initializer.VertexDeclaration});
			}
			else ComputeStates.Current.emplace(std::move(*Key), FComputeEntry{Pipeline});
			Lock.unlock();
			if (Admission.NewJob) Compilations.Start(*Admission.NewJob, Initializer, Name);
			return Pipeline;
		}
		catch (const std::bad_alloc&) { RHITerminateOnOutOfMemory("RHI pipeline metadata"); }

		FRHICapabilities Capabilities;
		FPendingPipelineCompilations Compilations;
		std::mutex Mutex;
		std::unordered_map<FVertexDeclarationElementList, FVertexDeclarationRHIRef, FVertexDeclarationElementListHasher> Declarations;
		TRuntimeCache<FGraphicsMap> GraphicsStates;
		TRuntimeCache<FComputeMap> ComputeStates;
	};

	FRHIPipelineStateCache::FRHIPipelineStateCache(const FRHICapabilities& Capabilities, FRHIPipelineCompileBackend Backend)
		: State(std::make_unique<FState>(Capabilities, std::move(Backend))) {}
	FRHIPipelineStateCache::~FRHIPipelineStateCache() { Shutdown(); }
	auto FRHIPipelineStateCache::GetGraphics(const FGraphicsPipelineStateInitializer& Initializer, std::string_view Name, EPSOPrecachePriority Priority)
		-> FGraphicsPipelineStateRef
	{
		return State->Get(Initializer, Name, Priority);
	}
	auto FRHIPipelineStateCache::GetCompute(const FComputePipelineStateInitializer& Initializer, std::string_view Name, EPSOPrecachePriority Priority)
		-> FComputePipelineStateRef
	{
		return State->Get(Initializer, Name, Priority);
	}

	auto FRHIPipelineStateCache::PrecacheGraphics(const FGraphicsPipelineStateInitializer& Initializer, std::string_view Name,
		EPSOPrecachePriority Priority, EPSOPrecacheRetention Retention) -> FPSOPrecacheRequestResult
	{ return State->Precache(Initializer, Name, Priority, Retention); }
	auto FRHIPipelineStateCache::PrecacheCompute(const FComputePipelineStateInitializer& Initializer, std::string_view Name,
		EPSOPrecachePriority Priority, EPSOPrecacheRetention Retention) -> FPSOPrecacheRequestResult
	{ return State->Precache(Initializer, Name, Priority, Retention); }
	auto FRHIPipelineStateCache::GetPrecacheStatus(FPSOPrecacheRequestID ID) const -> std::optional<FPSOPrecacheStatus>
	{
		std::lock_guard Lock(State->Mutex);
		auto* Record = State->Lookup(ID);
		if (!Record) return {};
		const auto Status = Record->Outcome.GetState();
		FPipelineCompilation Active;
		if (Status == ERHIPipelineState::Pending) Active.State = Record->Active.lock();
		return FPSOPrecacheStatus{Status, Record->FirstUse, Record->RetainCount, Record->UntilFirstUse, Active.GetPriority()};
	}
	auto FRHIPipelineStateCache::BoostPrecachePriority(FPSOPrecacheRequestID ID, EPSOPrecachePriority Priority) -> bool
	{
		std::lock_guard Lock(State->Mutex);
		auto* Record = State->Lookup(ID);
		if (!Record || Priority >= EPSOPrecachePriority::Num || Record->Outcome.GetState() != ERHIPipelineState::Pending) return false;
		FPipelineCompilation Work;
		Work.State = Record->Active.lock();
		if (!Work) return false;
		Work.BoostPriority(Priority);
		return true;
	}
	auto FRHIPipelineStateCache::ReleasePrecachedPSO(FPSOPrecacheRequestID ID) -> bool
	{
		std::lock_guard Lock(State->Mutex);
		auto* Record = State->Lookup(ID);
		if (!Record || !Record->RetainCount) return false;
		--Record->RetainCount;
		State->DeferRelease(*Record);
		return true;
	}
	auto FRHIPipelineStateCache::BeginFrame() -> void
	{
		FState::FGraphicsMap Graphics;
		FState::FComputeMap Compute;
		std::vector<FPipelineCompilation> Released;
		std::lock_guard Lock(State->Mutex);
		State->GraphicsStates.Rotate(Graphics);
		State->ComputeStates.Rotate(Compute);
		std::erase_if(State->Cleanup, [&](auto* Record) {
			if (!Record->RetainCount && !Record->UntilFirstUse)
			{
				if (Record->Outcome.GetState() == ERHIPipelineState::Pending) return false;
				Released.push_back(std::move(Record->Retained));
			}
			Record->CleanupQueued = false;
			return true;
		});
	}

	auto FRHIPipelineStateCache::Shutdown() -> void
	{
		{
			std::lock_guard Lock(State->Mutex);
			State->Compilations.CloseAdmission();
			State->Records.clear();
			State->Cleanup.clear();
			State->GraphicsHistory.clear();
			State->ComputeHistory.clear();
			State->GraphicsStates = {};
			State->ComputeStates = {};
			State->Declarations.clear();
		}
		State->Compilations.Shutdown();
	}
	auto FRHIPipelineStateCache::GetStatistics() const -> FRHIPipelineCreationStatistics
	{
		std::lock_guard Lock(State->Mutex);
		auto Result = State->Compilations.GetStatistics();
		Result.GraphicsPrecacheRecords = State->GraphicsHistory.size();
		Result.ComputePrecacheRecords = State->ComputeHistory.size();
		Result.GraphicsRuntimeEntries = State->GraphicsStates.Current.size() + State->GraphicsStates.Previous.size();
		Result.ComputeRuntimeEntries = State->ComputeStates.Current.size() + State->ComputeStates.Previous.size();
		return Result;
	}

	namespace PipelineStateCache
	{
		auto GetOrCreateVertexDeclaration(const FVertexDeclarationElementList& Elements) -> FVertexDeclarationRHIRef
		{
			if (!GDynamicRHI) return {};
			auto* Cache = GDynamicRHI->RHIGetPipelineStateCache();
			if (!Cache) return GDynamicRHI->RHICreateVertexDeclaration(Elements);
			auto& State = *Cache->State;
			auto Key = Elements;
			std::fill(std::ranges::find(Key, EVertexElementType::None, &FVertexElement::Type), Key.end(), FVertexElement{});
			std::lock_guard Lock(State.Mutex);
			if (State.Compilations.IsClosed()) return {};
			if (auto It = State.Declarations.find(Key); It != State.Declarations.end()) return It->second;
			if (!ValidateVertexDeclarationElements(Key)) return {};
			auto Declaration = GDynamicRHI->RHICreateVertexDeclaration(Key);
			if (Declaration) State.Declarations.emplace(Key, Declaration);
			return Declaration;
		}

		static auto DeviceCache() -> FRHIPipelineStateCache*
		{ return GDynamicRHI ? GDynamicRHI->RHIGetPipelineStateCache() : nullptr; }

		template<typename TResult, typename T> static auto Acquire(const T& Initializer, FName Name,
			EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium, EPSOPrecacheRetention Retention = EPSOPrecacheRetention::Transient) -> TResult
		{
			auto* Cache = DeviceCache();
			if (!Cache) return {};
			char NameBuffer[FName::StringBufferSize];
			std::string_view NameView = Name.GetPlainNameView();
			if (Name.HasNumber())
			{
				size_t Length = 0;
				const bool Written = Name.TryWriteString(NameBuffer, Length);
				require(Written);
				NameView = std::string_view(NameBuffer, Length);
			}
			if constexpr (std::same_as<TResult, FGraphicsPipelineStateRef>) return Cache->GetGraphics(Initializer, NameView);
			else if constexpr (std::same_as<TResult, FComputePipelineStateRef>) return Cache->GetCompute(Initializer, NameView);
			else if constexpr (std::same_as<T, FGraphicsPipelineStateInitializer>) return Cache->PrecacheGraphics(Initializer, NameView, Priority, Retention);
			else return Cache->PrecacheCompute(Initializer, NameView, Priority, Retention);
		}
		auto TryGetOrCreateGraphicsPipelineState(const FGraphicsPipelineStateInitializer& Initializer, FName Name) -> FGraphicsPipelineStateRef
		{ return Acquire<FGraphicsPipelineStateRef>(Initializer, Name); }
		auto TryGetOrCreateComputePipelineState(const FComputePipelineStateInitializer& Initializer, FName Name) -> FComputePipelineStateRef
		{ return Acquire<FComputePipelineStateRef>(Initializer, Name); }
		auto PrecacheGraphicsPipelineState(const FGraphicsPipelineStateInitializer& Initializer, FName Name,
			EPSOPrecachePriority Priority, EPSOPrecacheRetention Retention) -> FPSOPrecacheRequestResult
		{ return Acquire<FPSOPrecacheRequestResult>(Initializer, Name, Priority, Retention); }
		auto PrecacheComputePipelineState(const FComputePipelineStateInitializer& Initializer, FName Name,
			EPSOPrecachePriority Priority, EPSOPrecacheRetention Retention) -> FPSOPrecacheRequestResult
		{ return Acquire<FPSOPrecacheRequestResult>(Initializer, Name, Priority, Retention); }
		auto GetPrecacheStatus(FPSOPrecacheRequestID ID) -> std::optional<FPSOPrecacheStatus>
		{
			if (auto* Cache = DeviceCache()) return Cache->GetPrecacheStatus(ID);
			return {};
		}
		auto BoostPrecachePriority(FPSOPrecacheRequestID ID, EPSOPrecachePriority Priority) -> bool
		{
			auto* Cache = DeviceCache();
			return Cache && Cache->BoostPrecachePriority(ID, Priority);
		}
		auto ReleasePrecachedPSO(FPSOPrecacheRequestID ID) -> bool
		{
			auto* Cache = DeviceCache();
			return Cache && Cache->ReleasePrecachedPSO(ID);
		}
		template<typename T> static auto AcquireRequired(const T& Initializer, FName Name)
		{
			const char* Kind = std::same_as<T, FGraphicsPipelineStateInitializer> ? "Graphics PSO" : "Compute PSO";
			using TResult = std::conditional_t<std::same_as<T, FGraphicsPipelineStateInitializer>, FGraphicsPipelineStateRef, FComputePipelineStateRef>;
			auto Pipeline = Acquire<TResult>(Initializer, Name);
			if (!Pipeline) RHITerminateOnFailure(Kind, "Required pipeline could not be acquired");
			if (Pipeline->GetState() == ERHIPipelineState::Failed)
				RHITerminateOnFailure(Kind, "Required pipeline compilation failed");
			return Pipeline;
		}
		auto GetAndOrCreateGraphicsPipelineState(FRHICommandList& CommandList, const FGraphicsPipelineStateInitializer& Initializer, FName Name) -> FGraphicsPipelineStateRef
		{
			auto Pipeline = AcquireRequired(Initializer, Name);
			CommandList.RequirePipeline(Pipeline);
			return Pipeline;
		}
		auto GetAndOrCreateComputePipelineState(FRHIComputeCommandList& CommandList, const FComputePipelineStateInitializer& Initializer, FName Name) -> FComputePipelineStateRef
		{
			auto Pipeline = AcquireRequired(Initializer, Name);
			CommandList.RequirePipeline(Pipeline);
			return Pipeline;
		}
	}

	auto SetGraphicsPipelineState(FRHICommandList& CommandList, const FGraphicsPipelineStateInitializer& Initializer, FName Name) -> void
	{
		const auto* Active = CommandList.GetActiveRenderTargetLayout();
		const auto& Layout = Initializer.RenderTargetLayout;
		requiref(Active && Layout.NumColorRenderTargets <= MaxSimultaneousRenderTargets && Active->NumColorRenderTargets == Layout.NumColorRenderTargets
			&& Active->bHasDepthStencil == Layout.bHasDepthStencil, "Graphics PSO requires matching active render-pass attachments.");
		const auto Matches = [](const FRHIAttachmentLayout& Left, const FRHIAttachmentLayout& Right) {
			return Left.Format == Right.Format && Left.NumSamples == Right.NumSamples;
		};
		for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
		{
			const auto& Expected = Layout.ColorAttachments[Index];
			const auto& Actual = Active->ColorAttachments[Index];
			requiref(Matches(Expected.RenderTarget, Actual.RenderTarget) && Expected.bHasResolveTarget == Actual.bHasResolveTarget
				&& (!Expected.bHasResolveTarget || Matches(Expected.ResolveTarget, Actual.ResolveTarget)), "Graphics PSO color attachment mismatch.");
		}
		requiref(!Layout.bHasDepthStencil || (Matches(Layout.DepthStencilAttachment, Active->DepthStencilAttachment)
			&& IsReadOnlyDepthAccess(Layout.DepthStencilAccess)
				== IsReadOnlyDepthAccess(Active->DepthStencilAccess)), "Graphics PSO depth/stencil attachment mismatch.");
		CommandList.SetGraphicsPipelineState(PipelineStateCache::GetAndOrCreateGraphicsPipelineState(CommandList, Initializer, Name));
	}
	auto SetComputePipelineState(FRHIComputeCommandList& CommandList, const FComputePipelineStateInitializer& Initializer, FName Name) -> void
	{
		CommandList.SetComputePipelineState(PipelineStateCache::GetAndOrCreateComputePipelineState(CommandList, Initializer, Name));
	}
}
