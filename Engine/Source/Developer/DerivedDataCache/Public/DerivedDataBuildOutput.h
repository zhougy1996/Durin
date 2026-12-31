#pragma once

#include "CoreMinimal.h"

#include "Containers/ContainersFwd.h"
#include "DerivedDataCacheRecord.h"
#include "Serialization/CompactBinary.h"

namespace Durin::DerivedData
{
	class FBuildOutput;
	enum class EBuildMessageSeverity : uint8 { Note, Warning, Error };
	struct FBuildOutputMessage { EBuildMessageSeverity Severity = EBuildMessageSeverity::Note; std::string Text; };
	enum class EBuildLogSeverity : uint8 { Display, Warning, Error };
	struct FBuildOutputLog
	{
		std::string Category;
		EBuildLogSeverity Severity = EBuildLogSeverity::Display;
		std::string Text;
	};
	struct FBuildOutputMeta { FValueId Id; FCbObject Object; };
	DERIVEDDATACACHE_API auto MakeBuildMetadata(FByteView Payload) -> FCbObject;
	DERIVEDDATACACHE_API auto GetBuildMetadataPayload(const FBuildOutput& Output,
		FValueId Id = FValueId::FromName("Metadata")) -> FSharedByteBuffer;

	struct FBuildOutputLimits
	{
		uint64 MaximumTotalBytes = 2ull * 1024 * 1024 * 1024;
		uint64 MaximumMetadataBytes = 4ull * 1024 * 1024;
		uint32 MaximumValues = 4096;
		uint32 MaximumMetadata = 4096;
		uint32 MaximumMessages = 128;
		uint32 MaximumLogs = 128;
		uint32 MaximumObservations = 128;
		uint64 MaximumObservationBytes = 1024 * 1024;
	};

	class FBuildOutput
	{
	public:
		// For failures before a usable output exists.
		DERIVEDDATACACHE_API static auto MakeError(std::string Diagnostic) -> FBuildOutput;
		// A selective read retains descriptors for values whose data was not requested.
		DERIVEDDATACACHE_API static auto Load(const FCacheRecord& Record, FBuildOutputLimits Limits = {}) -> std::expected<FBuildOutput, FCacheError>;
		DERIVEDDATACACHE_API auto Save(const FCacheKey& Key) const -> std::expected<FCacheRecord, FCacheError>;
		FBuildOutput() = default;
		auto IsValid() const -> bool { return State != nullptr; }
		DERIVEDDATACACHE_API auto HasError() const -> bool;
		DERIVEDDATACACHE_API auto HasLogs() const -> bool;
		auto SharesStateWith(const FBuildOutput& Other) const -> bool { return State && State == Other.State; }
		DERIVEDDATACACHE_API auto CheckLimits(FBuildOutputLimits Limits = {}) const -> std::expected<void, std::string>;
		DERIVEDDATACACHE_API auto GetSchema() const -> std::string_view;
		DERIVEDDATACACHE_API auto GetSchemaVersion() const -> uint32;
		DERIVEDDATACACHE_API auto GetValues() const -> std::span<const FValueWithId>;
		DERIVEDDATACACHE_API auto GetMetadata() const -> std::span<const FBuildOutputMeta>;
		// Optional measurements are returned only for this build, never persisted.
		DERIVEDDATACACHE_API auto GetObservations() const -> std::span<const FBuildOutputMeta>;
		DERIVEDDATACACHE_API auto GetMessages() const -> std::span<const FBuildOutputMessage>;
		DERIVEDDATACACHE_API auto GetLogs() const -> std::span<const FBuildOutputLog>;
		DERIVEDDATACACHE_API auto FindValue(FValueId Id) const -> const FValue*;
		DERIVEDDATACACHE_API auto FindMeta(FValueId Id) const -> const FCbObject*;
	private:
		friend class FBuildOutputBuilder;
		struct FState;
		std::shared_ptr<const FState> State;
	};

	class FBuildOutputBuilder
	{
	public:
		DERIVEDDATACACHE_API FBuildOutputBuilder(std::string Schema, uint32 SchemaVersion, FBuildOutputLimits Limits = {});
		DERIVEDDATACACHE_API ~FBuildOutputBuilder();
		FBuildOutputBuilder(FBuildOutputBuilder&&) noexcept = default;
		auto operator=(FBuildOutputBuilder&&) noexcept -> FBuildOutputBuilder& = default;
		FBuildOutputBuilder(const FBuildOutputBuilder&) = delete;
		auto operator=(const FBuildOutputBuilder&) -> FBuildOutputBuilder& = delete;
		DERIVEDDATACACHE_API auto AddValue(FValueId Id, FSharedByteBuffer Data) -> bool;
		// Retain the identity and residency of an existing value.
		DERIVEDDATACACHE_API auto AddValue(FValueId Id, FValue Value) -> bool;
		DERIVEDDATACACHE_API auto AddMeta(FValueId Id, FCbObject Object) -> bool;
		DERIVEDDATACACHE_API auto AddObservation(FValueId Id, FCbObject Object) -> bool;
		DERIVEDDATACACHE_API auto AddMessage(EBuildMessageSeverity Severity, std::string Text) -> bool;
		DERIVEDDATACACHE_API auto AddLog(std::string Category, EBuildLogSeverity Severity,
			std::string Text) -> bool;
		DERIVEDDATACACHE_API auto Build() && -> std::expected<FBuildOutput, std::string>;
	private:
		struct FState;
		std::unique_ptr<FState> State;
	};

	// Borrowed append-only access. Only the execution owner may freeze the builder.
	class FBuildOutputWriter
	{
	public:
		FBuildOutputWriter(FBuildOutputBuilder& Builder) : Output(Builder) {}
		auto AddValue(FValueId Id, FSharedByteBuffer Data) -> bool { return Output.AddValue(Id, std::move(Data)); }
		auto AddMeta(FValueId Id, FCbObject Object) -> bool { return Output.AddMeta(Id, std::move(Object)); }
	private:
		friend class FBuildContext;
		FBuildOutputBuilder& Output;
	};

}
