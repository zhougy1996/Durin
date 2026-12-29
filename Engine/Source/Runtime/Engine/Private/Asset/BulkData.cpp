#include "Asset/BulkData.h"
#include "BulkDataValidation.h"

namespace Durin
{
	namespace AssetPrivate
	{
		auto VerifyBulkField(FPackageResourceReadResult Read, uint64 Offset, uint64 Size, FXxHash128 Expected)
			-> FPackageResourceReadResult
		{
			if (!Read) return Read;
			if (Read->GetSize() != Size)
				return std::unexpected(FPackageResourceReadError{.Status = EPackageResourceReadStatus::TruncatedSegment,
					.Message = std::format("Bulk field at offset {} has {} bytes, expected {}.", Offset, Read->GetSize(), Size)});
			const auto Actual = FXxHash128::HashBuffer(Read->GetBytes());
			if (Actual != Expected)
				return std::unexpected(FPackageResourceReadError{.Status = EPackageResourceReadStatus::SegmentDigestMismatch,
					.Message = std::format("Bulk field at offset {} ({} bytes) has digest {}, expected {}.",
						Offset, Size, Actual.ToString(), Expected.ToString())});
			return Read;
		}

		static std::atomic_uint64_t NextContentRevision = 1;
		static auto AllocateContentRevision() -> uint64
		{
			const auto Result = NextContentRevision.fetch_add(1, std::memory_order_relaxed);
			require(Result != 0 && Result != std::numeric_limits<uint64>::max());
			return Result;
		}
		struct FBulkDataState
		{
			mutable std::mutex Mutex;
			uint64 ContentRevision = AllocateContentRevision();
			FBulkDataMetadata Metadata;
			std::shared_ptr<FByteBuffer> Allocation;
			EBulkDataState State = EBulkDataState::Empty;
			uint32 ReadLocks = 0;

			// Called under Mutex after verification outside the field lock.
			auto CompleteRead(FPackageResourceReadResult& Result) -> void
			{
				check(State == EBulkDataState::Loading);
				if (Result && Metadata.Range.Resource->IsRetired())
					Result = std::unexpected(FPackageResourceReadError{.Status = EPackageResourceReadStatus::Retired,
						.Message = "Package resource retired during field read."});
				if (!Result)
				{
					State = Result.error().Status == EPackageResourceReadStatus::Retired
						? EBulkDataState::Retired : EBulkDataState::Failed;
					return;
				}
				Allocation = std::make_shared<FByteBuffer>(Result->GetBytes().begin(), Result->GetBytes().end());
				State = EBulkDataState::Resident;
			}
		};
	}

	namespace
	{
		auto NewEmptyState() -> std::shared_ptr<AssetPrivate::FBulkDataState>
		{
			return std::make_shared<AssetPrivate::FBulkDataState>();
		}

		auto ValidateMetadata(const FBulkDataMetadata& Metadata) -> FBulkDataResult
		{
			if (Metadata.LogicalSize != Metadata.Range.StoredSize)
				return std::unexpected(FBulkDataError{.Code = EBulkDataError::LogicalSizeMismatch,
					.Actual = Metadata.LogicalSize, .Expected = Metadata.Range.StoredSize});
			if (Metadata.LogicalSize > MaximumBulkDataBytes)
				return std::unexpected(FBulkDataError{.Code = EBulkDataError::LogicalSizeLimit,
					.Actual = Metadata.LogicalSize, .Expected = MaximumBulkDataBytes});
			if (auto Validation = ValidatePackageResourceRange(Metadata.Range, MaximumBulkDataBytes); !Validation)
				return std::unexpected(FBulkDataError{.Code = EBulkDataError::InvalidRange, .RangeCause = Validation.error()});
			if (Metadata.ContentHash.IsZero())
				return std::unexpected(FBulkDataError{.Code = EBulkDataError::MissingContentHash});
			return {};
		}

		auto ReadField(const FBulkDataMetadata& Metadata) -> FPackageResourceReadResult
		{
			const auto& Range = Metadata.Range;
			return AssetPrivate::VerifyBulkField(Range.Resource->ReadRange(Range.SegmentOffset, Range.StoredSize),
				Range.SegmentOffset, Range.StoredSize, Metadata.ContentHash);
		}

		auto Snapshot(const std::shared_ptr<AssetPrivate::FBulkDataState>& Source)
			-> std::shared_ptr<AssetPrivate::FBulkDataState>
		{
			auto Result = NewEmptyState();
			std::lock_guard Lock(Source->Mutex);
			require(Source->State != EBulkDataState::WriteLocked);
			Result->Metadata = Source->Metadata;
			Result->Allocation = Source->Allocation;
			if (Source->State == EBulkDataState::Empty) Result->State = EBulkDataState::Empty;
			else if (Source->State == EBulkDataState::Detached || !Source->Metadata.Range.Resource)
				Result->State = EBulkDataState::Detached;
			else if (Source->Allocation) Result->State = EBulkDataState::Resident;
			else if (Source->Metadata.Range.Resource->IsRetired()) Result->State = EBulkDataState::Retired;
			else Result->State = EBulkDataState::Attached;
			return Result;
		}
	}

	auto FormatBulkDataError(const FBulkDataError& Error) -> std::string
	{
		if (Error.RangeCause) return FormatPackageResourceRangeError(*Error.RangeCause);
		if (Error.Code == EBulkDataError::MissingContentHash) return "Attached bulk data requires a content hash.";
		if (Error.Code == EBulkDataError::None) return {};
		if (Error.Code == EBulkDataError::DetachedSizeLimit) return "Detached bulk data exceeds the 1 GiB limit.";
		return "Bulk data package metadata is invalid or unsupported.";
	}

	FBulkData::FBulkData() : State(NewEmptyState()) {}
	FBulkData::~FBulkData() = default;
	FBulkData::FBulkData(const FBulkData& Other) : State(Snapshot(Other.State)) {}

	auto FBulkData::operator=(const FBulkData& Other) -> FBulkData&
	{
		if (this != &Other) State = Snapshot(Other.State);
		return *this;
	}

	FBulkData::FBulkData(FBulkData&& Other) noexcept : State(std::move(Other.State))
	{
		Other.State = NewEmptyState();
	}

	auto FBulkData::operator=(FBulkData&& Other) noexcept -> FBulkData&
	{
		if (this != &Other)
		{
			State = std::move(Other.State);
			Other.State = NewEmptyState();
		}
		return *this;
	}

	auto FBulkData::TryCreateDetached(
		FByteView Bytes) -> std::expected<FBulkData, FBulkDataError>
	{
		if (Bytes.size() > MaximumBulkDataBytes)
			return std::unexpected(FBulkDataError{.Code = EBulkDataError::DetachedSizeLimit, .Actual = Bytes.size(), .Expected = MaximumBulkDataBytes});
		auto Candidate = NewEmptyState();
		Candidate->Metadata.LogicalSize = Bytes.size();
		Candidate->Metadata.Range.StoredSize = Bytes.size();
		Candidate->Allocation = std::make_shared<FByteBuffer>(Bytes.begin(), Bytes.end());
		Candidate->State = EBulkDataState::Detached;
		return FBulkData(std::move(Candidate));
	}

	auto FBulkData::TryAttach(
		FBulkDataMetadata Metadata) -> std::expected<FBulkData, FBulkDataError>
	{
		if (auto Validation = ValidateMetadata(Metadata); !Validation) return std::unexpected(std::move(Validation.error()));
		auto Candidate = NewEmptyState();
		Candidate->Metadata = std::move(Metadata);
		Candidate->State = Candidate->Metadata.Range.Resource->IsRetired()
			? EBulkDataState::Retired : EBulkDataState::Attached;
		return FBulkData(std::move(Candidate));
	}

	auto FBulkData::GetState() const -> EBulkDataState
	{
		std::lock_guard Lock(State->Mutex);
		return State->State;
	}

	auto FBulkData::GetMetadata() const -> FBulkDataMetadata
	{
		std::lock_guard Lock(State->Mutex);
		return State->Metadata;
	}

	auto FBulkData::GetContentRevision() const -> uint64
	{
		std::lock_guard Lock(State->Mutex);
		return State->ContentRevision;
	}

	auto FBulkData::HasData() const -> bool
	{
		std::lock_guard Lock(State->Mutex);
		return State->Metadata.LogicalSize != 0;
	}

	FBulkDataReadScope::~FBulkDataReadScope() { Reset(); }
	FBulkDataReadScope::FBulkDataReadScope(FBulkDataReadScope&& Other) noexcept
		: State(std::move(Other.State))
	{
	}
	auto FBulkDataReadScope::operator=(FBulkDataReadScope&& Other) noexcept -> FBulkDataReadScope&
	{
		if (this != &Other)
		{
			Reset();
			State = std::move(Other.State);
		}
		return *this;
	}
	auto FBulkDataReadScope::GetBytes() const -> FByteView
	{
		require(State != nullptr);
		std::lock_guard Guard(State->Mutex);
		check(State->State == EBulkDataState::ReadLocked);
		return *State->Allocation;
	}
	auto FBulkDataReadScope::Reset() -> void
	{
		if (!State) return;
		auto Previous = std::move(State);
		std::lock_guard Guard(Previous->Mutex);
		// Only the lease implementation can change the matching read count.
		check(Previous->State == EBulkDataState::ReadLocked && Previous->ReadLocks > 0);
		if (--Previous->ReadLocks == 0)
			Previous->State = Previous->Metadata.Range.Resource ? EBulkDataState::Resident : EBulkDataState::Detached;
	}

	FBulkDataWriteScope::~FBulkDataWriteScope() { Reset(); }
	FBulkDataWriteScope::FBulkDataWriteScope(FBulkDataWriteScope&& Other) noexcept
		: State(std::move(Other.State))
	{
	}
	auto FBulkDataWriteScope::operator=(FBulkDataWriteScope&& Other) noexcept -> FBulkDataWriteScope&
	{
		if (this != &Other)
		{
			Reset();
			State = std::move(Other.State);
		}
		return *this;
	}
	auto FBulkDataWriteScope::GetBytes() const -> FMutableByteView
	{
		require(State != nullptr);
		std::lock_guard Guard(State->Mutex);
		check(State->State == EBulkDataState::WriteLocked);
		return *State->Allocation;
	}
	auto FBulkDataWriteScope::TryResize(uint64 Size) -> bool
	{
		require(State != nullptr);
		std::lock_guard Guard(State->Mutex);
		check(State->State == EBulkDataState::WriteLocked);
		if (Size > MaximumBulkDataBytes || Size > std::numeric_limits<size_t>::max()) return false;
		State->Allocation->resize(static_cast<size_t>(Size));
		State->Metadata.LogicalSize = Size;
		State->Metadata.Range.StoredSize = Size;
		return true;
	}
	auto FBulkDataWriteScope::Reset() -> void
	{
		if (!State) return;
		auto Previous = std::move(State);
		std::lock_guard Guard(Previous->Mutex);
		check(Previous->State == EBulkDataState::WriteLocked);
		Previous->State = EBulkDataState::Detached;
	}

	auto FBulkData::AcquireRead() -> FBulkDataReadResult
	{
		const auto Target = State;
		std::unique_lock Guard(Target->Mutex);
		if (Target->State == EBulkDataState::Attached || Target->State == EBulkDataState::Failed)
		{
			const FBulkDataMetadata Metadata = Target->Metadata;
			Target->State = EBulkDataState::Loading;
			Guard.unlock();
			auto Result = ReadField(Metadata);
			Guard.lock();
			Target->CompleteRead(Result);
			if (!Result)
				return std::unexpected(FBulkReadError{Target->State == EBulkDataState::Retired ? EBulkReadError::Retired
					: Result.error().Status == EPackageResourceReadStatus::Cancelled ? EBulkReadError::Cancelled : EBulkReadError::ReadFailed,
					FormatPackageResourceReadError(Result.error())});
		}
		if (Target->State == EBulkDataState::Retired)
			return std::unexpected(FBulkReadError{EBulkReadError::Retired, "Bulk data is retired."});
		if (Target->State != EBulkDataState::Resident && Target->State != EBulkDataState::ReadLocked && Target->State != EBulkDataState::Detached)
			return std::unexpected(FBulkReadError{Target->State == EBulkDataState::Empty ? EBulkReadError::Empty : EBulkReadError::Busy, "Bulk data is empty, loading, or write locked."});
		++Target->ReadLocks;
		Target->State = EBulkDataState::ReadLocked;
		return FBulkDataReadScope(Target);
	}

	auto FBulkData::AcquireWrite() -> FBulkDataWriteScope
	{
		std::lock_guard Guard(State->Mutex);
		require(State->State == EBulkDataState::Detached || State->State == EBulkDataState::Empty);
		if (!State->Allocation) State->Allocation = std::make_shared<FByteBuffer>();
		else if (State->Allocation.use_count() != 1)
			State->Allocation = std::make_shared<FByteBuffer>(*State->Allocation);
		State->Metadata.Range.Resource.reset();
		State->Metadata.ContentHash = {};
		State->ContentRevision = AssetPrivate::AllocateContentRevision();
		State->State = EBulkDataState::WriteLocked;
		return FBulkDataWriteScope(State);
	}

	auto FBulkData::TryUnload() -> EBulkUnloadResult
	{
		std::lock_guard Guard(State->Mutex);
		if (State->State == EBulkDataState::ReadLocked || State->State == EBulkDataState::WriteLocked || State->State == EBulkDataState::Loading)
			return EBulkUnloadResult::Busy;
		if (State->State != EBulkDataState::Resident || !State->Metadata.Range.Resource) return EBulkUnloadResult::NotResident;
		State->Allocation.reset();
		State->State = State->Metadata.Range.Resource->IsRetired() ? EBulkDataState::Retired : EBulkDataState::Attached;
		return EBulkUnloadResult::Unloaded;
	}

	auto FBulkData::ReloadAsync() -> FPackageResourceRequest
	{
		auto Target = State;
		FBulkDataMetadata Metadata;
		{
			std::lock_guard Lock(Target->Mutex);
			if ((Target->State == EBulkDataState::Resident
					|| Target->State == EBulkDataState::Detached)
				&& Target->Allocation)
			{
				return FPackageResourceRequest::Completed(FSharedByteBuffer::Share(Target->Allocation));
			}
			if ((Target->State != EBulkDataState::Attached && Target->State != EBulkDataState::Failed)
				|| !Target->Metadata.Range.Resource)
				return FPackageResourceRequest::Completed(std::unexpected(FPackageResourceReadError{
					.Status = EPackageResourceReadStatus::InvalidRange,
					.Message = "Bulk data cannot reload in its current state."}));
			Metadata = Target->Metadata;
			Target->State = EBulkDataState::Loading;
		}
		FPackageResourceRequest Request = Metadata.Range.Resource->ReadRangeAsync(
			Metadata.Range.SegmentOffset, Metadata.Range.StoredSize);
		return FPackageResourceRequest::Transform(std::move(Request),
			[Target, Metadata](FPackageResourceReadResult Read) {
				auto Result = AssetPrivate::VerifyBulkField(std::move(Read), Metadata.Range.SegmentOffset,
					Metadata.Range.StoredSize, Metadata.ContentHash);
				std::lock_guard Lock(Target->Mutex);
				Target->CompleteRead(Result);
				return Result;
			});
	}

	auto FBulkData::Serialize(
		FArchive& Ar, FArchiveBulkDataParameters Parameters) -> void
	{
		FArchiveBulkDataValue Value;
		if (Ar.IsSaving() && !Ar.IsDiscovering() && Ar.GetBulkDataPolicy() != EArchiveBulkDataPolicy::Skip)
		{
			FBulkDataMetadata Metadata;
			std::shared_ptr<FByteBuffer> Allocation;
			{
				std::lock_guard Lock(State->Mutex);
				Metadata = State->Metadata;
				Allocation = State->Allocation;
			}
			FSharedByteBuffer Buffer;
			if (Allocation) Buffer = FSharedByteBuffer::Copy(*Allocation);
			else if (Metadata.Range.Resource)
			{
				const auto Result = ReadField(Metadata);
				if (!Result)
				{
					Ar.Fail(EArchiveFailureCode::InvalidData,
						FormatPackageResourceReadError(Result));
					return;
				}
				Buffer = *Result;
			}
			if (Buffer.GetSize() != Metadata.LogicalSize)
			{
				Ar.Fail(EArchiveFailureCode::InvalidData,
					"Bulk data serialization captured an inconsistent logical size.");
				return;
			}
			Value.LogicalSize = Metadata.LogicalSize;
			Value.StoredSize = Metadata.LogicalSize;
			Value.ContentHash = Metadata.Range.Resource ? Metadata.ContentHash : FXxHash128::HashBuffer(Buffer.GetBytes());
			Value.Buffer = std::move(Buffer);
		}
		if (!Parameters.Owner) Parameters.Owner = this;
		Ar.SerializeBulkData(Value, Parameters);
		if (!Ar.IsLoading() || Ar.IsError() || Ar.GetBulkDataPolicy() == EArchiveBulkDataPolicy::Skip) return;

		if (Value.StorageKind == EArchiveBulkDataStorageKind::External
			? !Value.PackageResource : Value.Buffer.GetSize() != Value.LogicalSize)
		{
			Ar.Fail(EArchiveFailureCode::InvalidData, "Loaded runtime bulk data is invalid.");
			return;
		}
		auto Loaded = Value.StorageKind == EArchiveBulkDataStorageKind::External
			? TryAttach({.LogicalSize = Value.LogicalSize,
				.Range = {.Resource = std::static_pointer_cast<FPackageResource>(Value.PackageResource),
					.SegmentOffset = Value.SegmentOffset, .StoredSize = Value.StoredSize,
					.Alignment = Value.Alignment}, .ContentHash = Value.ContentHash})
			: TryCreateDetached(Value.Buffer.GetBytes());
		if (!Loaded)
		{
			Ar.Fail(EArchiveFailureCode::InvalidData, FormatBulkDataError(Loaded.error()));
			return;
		}
		*this = std::move(*Loaded);
	}
}
