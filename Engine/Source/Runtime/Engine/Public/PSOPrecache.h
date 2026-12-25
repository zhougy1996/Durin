#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Misc/Build.h"
#include "PipelineStateCache.h"
#include "RHIPipelineCreation.h"
#include "RHIResources.h"
#include "VertexFactory.h"
#include "Rendering/PrimitiveRenderParticipation.h"

#ifndef PSO_PRECACHING_VALIDATE
#define PSO_PRECACHING_VALIDATE (!DURIN_BUILD_SHIPPING)
#endif

namespace Durin
{
	struct FPSOPrecacheParams
	{
		FPrimitiveRenderParticipation Participation;
		FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology = FGraphicsPipelineStateInitializer::EPrimitiveTopology::TriangleList;
		bool bWireframe = false, bOrientationChanging = false;
		auto operator==(const FPSOPrecacheParams&) const -> bool = default;
	};


	// Submission description, separate from the asynchronous pipeline observation.
	// Descriptions retain their native inputs independently of collector reuse.
	struct FPSOPrecacheData
	{
		enum class EType : uint8 { Graphics, Compute };
		int32 PSOCollectorIndex = -1;
		const FVertexFactoryType* VertexFactoryType = nullptr;
		bool bRequired = true;
		EPSOPrecacheRetention Retention = EPSOPrecacheRetention::Transient;
		EPSOPrecachePriority Priority = EPSOPrecachePriority::Medium;

		FPSOPrecacheData() = default;
		explicit FPSOPrecacheData(FGraphicsPipelineStateInitializer Initializer,
			bool bInRequired = true, EPSOPrecachePriority InPriority = EPSOPrecachePriority::Medium)
			: bRequired(bInRequired), Priority(InPriority),
			Inputs(std::in_place_type<FRHIOwnedGraphicsPipelineInitializer>, std::move(Initializer)) {}
		explicit FPSOPrecacheData(FComputePipelineStateInitializer Initializer,
			bool bInRequired = true, EPSOPrecachePriority InPriority = EPSOPrecachePriority::Medium)
			: bRequired(bInRequired), Priority(InPriority),
			Inputs(std::in_place_type<FRHIOwnedComputePipelineInitializer>, std::move(Initializer)) {}
		auto GetType() const -> EType
		{ return std::holds_alternative<FRHIOwnedGraphicsPipelineInitializer>(Inputs) ? EType::Graphics : EType::Compute; }
		auto GetGraphicsInitializer() const -> const FGraphicsPipelineStateInitializer&
		{ return std::get<FRHIOwnedGraphicsPipelineInitializer>(Inputs).Initializer; }
		auto GetComputeInitializer() const -> const FComputePipelineStateInitializer&
		{ return std::get<FRHIOwnedComputePipelineInitializer>(Inputs).Initializer; }
		// Acquire borrowed inputs before releasing the old alternative, even on self-replacement.
		auto SetGraphicsInitializer(FGraphicsPipelineStateInitializer Initializer) -> void
		{ Inputs = FRHIOwnedGraphicsPipelineInitializer(std::move(Initializer)); }
		auto SetComputeInitializer(FComputePipelineStateInitializer Initializer) -> void
		{ Inputs = FRHIOwnedComputePipelineInitializer(std::move(Initializer)); }
		[[nodiscard]] auto IsValid() const -> bool
		{
			return Priority < EPSOPrecachePriority::Num
				&& std::visit([](const auto& Value) { return Value.Initializer.IsValid(); }, Inputs);
		}
	private:
		std::variant<FRHIOwnedGraphicsPipelineInitializer, FRHIOwnedComputePipelineInitializer> Inputs;
	};
	using FPSOPrecacheDataArray = std::vector<FPSOPrecacheData>;

	struct FPSOPrecacheBatch;
	[[nodiscard]] ENGINE_API auto RequestPrecachePSOs(std::span<const FPSOPrecacheData> Initializers,
		EPSOPrecachePriority Priority = EPSOPrecachePriority::Low) -> FPSOPrecacheBatch;

	// One wait per required ID. Moving transfers the independent retention lifetime.
	struct FPSOPrecacheBatch
	{
		FPSOPrecacheBatch() = default;
		FPSOPrecacheBatch(FPSOPrecacheBatch&&) noexcept = default;
		ENGINE_API ~FPSOPrecacheBatch();
		std::vector<FPSOPrecacheRequestResult> Required;
		std::string RequiredError;
		auto HasRetainedPSOs() const -> bool { return !Retained.empty(); }
	private:
		std::vector<FPSOPrecacheRequestID> Retained;
		friend ENGINE_API auto RequestPrecachePSOs(std::span<const FPSOPrecacheData>, EPSOPrecachePriority) -> FPSOPrecacheBatch;
	};

#if PSO_PRECACHING_VALIDATE
	// Optional full-identity validation. Records own value keys, never native resources.
	namespace PSOPrecacheValidation
	{
		enum class EResult : uint8 { Untracked, Missed, TooLate, Hit, Failed };
		struct FStatistics
		{
			uint64 Untracked = 0, Missed = 0, TooLate = 0, Hit = 0, Failed = 0;
			uint64 Identities = 0, RetainedAttempts = 0;
		};
		struct FRecord;
		struct FCheckResult
		{
			EResult Result = EResult::Untracked;
			int32 PSOCollectorIndex = -1;
			const FVertexFactoryType* VertexFactoryType = nullptr;
		};
		// Enabling starts a new capture. Clear at shader/device invalidation and shutdown.
		ENGINE_API auto SetEnabled(bool bEnabled) -> void;
		ENGINE_API auto IsEnabled() -> bool;
		ENGINE_API auto Clear() -> void;
		ENGINE_API auto Track(const FPSOPrecacheData& Data) -> std::shared_ptr<FRecord>;
		ENGINE_API auto Observe(const std::shared_ptr<FRecord>& Record,
			FRHIPipelineStateObservation Outcome) -> void;
		ENGINE_API auto Withdraw(const std::shared_ptr<FRecord>& Record) -> void;
		ENGINE_API auto Check(const FGraphicsPipelineStateInitializer& Initializer, int32 CollectorIndex,
			const FVertexFactoryType* VertexFactoryType) -> FCheckResult;
		ENGINE_API auto Check(const FComputePipelineStateInitializer& Initializer, int32 CollectorIndex,
			const FVertexFactoryType* VertexFactoryType = nullptr) -> FCheckResult;
		// Record actual draw/dispatch use once per full identity in a capture.
		ENGINE_API auto RecordUse(const FGraphicsPipelineStateInitializer& Initializer, int32 CollectorIndex,
			const FVertexFactoryType* VertexFactoryType) -> FCheckResult;
		ENGINE_API auto RecordUse(const FComputePipelineStateInitializer& Initializer, int32 CollectorIndex,
			const FVertexFactoryType* VertexFactoryType = nullptr) -> FCheckResult;
		ENGINE_API auto GetStatistics() -> FStatistics;
	}
#endif

	enum class EPSOPrecacheVertexFactoryError : uint8
	{
		UnsupportedVertexFactory,
		UnsupportedStream,
		MissingVertexElements,
		InvalidVertexElements,
	};

	// CPU-only snapshot. Custom elements override Default; reduced streams always
	// come from the type, matching the UE precache contract. Type registrations
	// must outlive these values. No native declaration or vertex buffer is retained.
	struct FPSOPrecacheVertexFactoryData
	{
		const FVertexFactoryType* VertexFactoryType = nullptr;
		std::optional<FVertexDeclarationElementList> CustomDefaultVertexElements;

		FPSOPrecacheVertexFactoryData() = default;
		explicit FPSOPrecacheVertexFactoryData(const FVertexFactoryType* Type) : VertexFactoryType(Type) {}
		FPSOPrecacheVertexFactoryData(const FVertexFactoryType* Type, const FVertexDeclarationElementList& Elements)
			: VertexFactoryType(Type), CustomDefaultVertexElements(Elements) {}

		ENGINE_API auto GetVertexElements(EVertexInputStreamType StreamType = EVertexInputStreamType::Default) const
			-> std::expected<FVertexDeclarationElementList, EPSOPrecacheVertexFactoryError>;
		ENGINE_API auto MatchesVertexElements(const FVertexDeclarationElementList& Elements,
			EVertexInputStreamType StreamType = EVertexInputStreamType::Default) const -> bool;
		auto operator==(const FPSOPrecacheVertexFactoryData&) const -> bool = default;
	};
}
