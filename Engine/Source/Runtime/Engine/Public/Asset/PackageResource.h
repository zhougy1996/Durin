#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Asset/PackageResourceError.h"
#include "Asset/PackageBulkData.h"
#include "Tasks/Task.h"

namespace Durin
{
	class FPackagePath;
	class IAsyncReadRequest;

	struct FPackageResourceReadStats
	{
		uint64 ValidationReadCount = 0;
		uint64 ValidationBytesRead = 0;
		uint64 PeakValidationScratchBytes = 0;
		uint64 RequestCount = 0;
		uint64 RequestedBytes = 0;
	};

	namespace AssetPrivate { struct FPackageResourceRequestState; }

	// Owns one exactly-once package range result and an advisory cancellation request.
	class FPackageResourceRequest
	{
	public:
		FPackageResourceRequest() = default;

		ENGINE_API auto IsReady() const -> bool;
		// Runs once on the publishing thread, or immediately if already ready.
		ENGINE_API auto OnComplete(std::function<void(const FPackageResourceReadResult&)> Callback) const -> void;
		ENGINE_API auto Cancel() -> void;
		// Zero polls. A timeout leaves the request available for a later wait.
		ENGINE_API auto Wait(std::optional<double> TimeoutSeconds = std::nullopt) const -> bool;
		// Wait for completion and retrieve the shared read result.
		ENGINE_API auto GetResult() const -> FPackageResourceReadResult;
		// Completion dependency for Transform requests. Plain reads have no worker task.
		ENGINE_API auto GetTransformTask() const -> Tasks::FTask;

		ENGINE_API static auto Completed(FPackageResourceReadResult Result)
			-> FPackageResourceRequest;
		ENGINE_API static auto Transform(
			FPackageResourceRequest Input,
			std::function<FPackageResourceReadResult(FPackageResourceReadResult)> Function)
			-> FPackageResourceRequest;

	private:
		explicit FPackageResourceRequest(
			std::shared_ptr<AssetPrivate::FPackageResourceRequestState> InState)
			: State(std::move(InState)) {}

		std::shared_ptr<AssetPrivate::FPackageResourceRequestState> State;

		friend class FPackageResource;
	};

	// Serves bounded reads from one already validated logical package bulk segment.
	class FPackageResource : public std::enable_shared_from_this<FPackageResource>
	{
	public:
		ENGINE_API virtual ~FPackageResource();

		ENGINE_API auto ReadRangeAsync(uint64 Offset, uint64 Size)
			-> FPackageResourceRequest;
		ENGINE_API auto ReadRange(uint64 Offset, uint64 Size)
			-> FPackageResourceReadResult;
		ENGINE_API auto Retire() -> void;
		ENGINE_API auto IsRetired() const -> bool;
		ENGINE_API auto GetReadStats() const -> FPackageResourceReadStats;
		auto GetSegmentExtent() const -> uint64 { return SegmentExtent; }

	protected:
		explicit FPackageResource(uint64 InSegmentExtent,
			FPackageResourceReadStats InReadStats = {})
			: SegmentExtent(InSegmentExtent), ReadStats(InReadStats) {}

		using FReadCompletion = std::function<void(FPackageResourceReadResult)>;
		// Inline reads must only create a bounded view of immutable resident bytes.
		virtual auto IsMemoryResident() const -> bool { return false; }
		virtual auto ReadRangeImpl(
			uint64 Offset,
			uint64 Size,
			const std::atomic_bool& bCancelled) -> FPackageResourceReadResult = 0;
		// Called on a file I/O worker. Implementations may complete asynchronously.
		ENGINE_API virtual auto StartReadRange(uint64 Offset, uint64 Size,
			const std::atomic_bool& Cancelled, FReadCompletion Complete) -> std::shared_ptr<IAsyncReadRequest>;

	private:
		auto BeginReadRange(uint64 Offset, uint64 Size, bool RunOnCaller) -> FPackageResourceRequest;
		uint64 SegmentExtent = 0;
		mutable std::mutex Mutex;
		bool bRetired = false;
		FPackageResourceReadStats ReadStats;
		std::vector<std::weak_ptr<AssetPrivate::FPackageResourceRequestState>> Requests;
	};

	using FPackageResourceHandle = std::shared_ptr<FPackageResource>;

	// Revalidation has no returned value; preparation returns its owned closure.
	using FPreparedPackageResourceResult = std::expected<void, FPreparedPackageResourceError>;

	// Owns an unpublished immutable main/bulk closure. Main schema validation
	// belongs to the existing codec; this owner preserves the validated bytes.
	class FPreparedPackageResource
	{
	public:
		// Reads and validates through the existing package codec without creating
		// objects. The budget bounds retained bytes, not parser scratch allocations.
		[[nodiscard]] ENGINE_API static auto Read(
			const FPackagePath& LogicalPath,
			const std::filesystem::path& PackagePath,
			uint64 MaximumRetainedBytes,
			const std::function<bool()>& IsCancelled = {}) -> std::expected<FPreparedPackageResource, FPreparedPackageResourceError>;

		// Requires main bytes and directory facts already validated by the codec.
		// Failure returns no closure. No registry publication or disk recovery.
		// The byte budget covers retained main/bulk bytes; callers separately
		// account decoded values, object graphs, and runtime products.
		[[nodiscard]] ENGINE_API static auto Prepare(
			const std::filesystem::path& PackagePath,
			FSharedByteBuffer ValidatedMain,
			FXxHash128 MainDigest,
			const FPackageBulkSegmentSummary& Summary,
			std::span<const FPackageBulkDataEntry> Entries,
			uint64 MaximumRetainedBytes,
			const std::function<bool()>& IsCancelled = {}) -> std::expected<FPreparedPackageResource, FPreparedPackageResourceError>;

		// Rehashes both physical files with bounded scratch. Owners must still
		// hold their save/edit lease between this check and memory publication.
		[[nodiscard]] ENGINE_API auto Revalidate(const std::function<bool()>& IsCancelled = {}) const
			-> FPreparedPackageResourceResult;
		auto GetMainDigest() const -> FXxHash128 { return MainDigest; }
		auto GetMainBytes() const -> const FSharedByteBuffer& { return MainBytes; }
		auto GetBulkResource() const -> const FPackageResourceHandle& { return BulkResource; }
		auto GetRetainedBytes() const -> uint64 { return MainBytes.GetSize() + BulkExtent; }

	private:
		std::filesystem::path MainPath;
		FSharedByteBuffer MainBytes;
		FPackageResourceHandle BulkResource;
		FXxHash128 MainDigest;
		FXxHash128 BulkDigest;
		uint64 BulkExtent = 0;
	};

	// Copies and validates one bulk generation before exposing it to lazy readers.
	// The caller keeps Segment stable during this call; successful reads retain
	// owned bytes without filesystem access or global resource registration.
	[[nodiscard]] ENGINE_API auto CreateOwnedPackageResource(
		const FPackageBulkSegmentSummary& Summary,
		std::span<const FPackageBulkDataEntry> Entries,
		FByteView Segment) -> std::expected<FPackageResourceHandle, FPackageBulkDataError>;

	// Identifies one bounded stored range in a validated logical package segment.
	struct FPackageResourceRange
	{
		FPackageResourceHandle Resource;
		uint64 SegmentOffset = 0;
		uint64 StoredSize = 0;
		uint32 StorageFlags = 0;
		uint32 Alignment = 1;
	};

	enum class EPackageResourceRangeError : uint8
	{
		None, MissingResource, UnsupportedFlags, SizeLimit, InvalidAlignment, MisalignedOffset, OutsideSegment,
	};
	struct FPackageResourceRangeError
	{
		EPackageResourceRangeError Code = EPackageResourceRangeError::None;
		uint64 SegmentOffset = 0;
		uint64 StoredSize = 0;
		uint64 SegmentExtent = 0;
		uint64 MaximumStoredSize = 0;
		uint32 StorageFlags = 0;
		uint32 Alignment = 0;
	};
	using FPackageResourceRangeResult = std::expected<void, FPackageResourceRangeError>;
	ENGINE_API auto FormatPackageResourceRangeError(const FPackageResourceRangeError& Error) -> std::string;

	// Validates storage facts only; the caller retains logical-size and domain limits.
	[[nodiscard]] ENGINE_API auto ValidatePackageResourceRange(
		const FPackageResourceRange& Range,
		uint64 MaximumStoredSize) -> FPackageResourceRangeResult;

	// Owns a published resource or the stage and causes of failed registration.
	using FPackageResourceRegistrationResult = std::expected<FPackageResourceHandle, FPackageResourceRegistrationError>;

	// Owns loose package resources and retires them before package I/O shutdown.
	class FPackageResourceManager
	{
	public:
		ENGINE_API ~FPackageResourceManager();

		[[nodiscard]] ENGINE_API auto RegisterLoosePackage(
			std::string LogicalPackageId,
			const std::filesystem::path& PackagePath,
			const FPackageBulkSegmentSummary& Summary,
			std::span<const FPackageBulkDataEntry> Entries
		) -> FPackageResourceRegistrationResult;
		ENGINE_API auto RetirePackage(std::string_view LogicalPackageId) -> void;
		ENGINE_API auto FindPackage(std::string_view LogicalPackageId) const
			-> FPackageResourceHandle;
		ENGINE_API auto GetRegisteredPackageCount() const -> uint64;
		ENGINE_API auto RetireAllPackages() -> void;
		ENGINE_API auto Shutdown() -> void;

	private:
		mutable std::mutex Mutex;
		bool bShutdown = false;
		std::unordered_map<std::string, FPackageResourceHandle> Resources;
	};

	ENGINE_API auto GetPackageResourceManager() -> FPackageResourceManager&;
}
