#include "Serialization/Archive.h"
#include "Serialization/MemoryArchive.h"

namespace Durin
{
	namespace
	{
		struct FVersionRegistryStorage
		{
			std::mutex Mutex;
			std::vector<FCustomVersionDefinition> Definitions;
		};

		auto VersionRegistry() -> FVersionRegistryStorage&
		{
			static FVersionRegistryStorage Storage;
			return Storage;
		}

		auto IsPersistentPurpose(EArchivePurpose Purpose) -> bool
		{
			return Purpose == EArchivePurpose::AuthoredPackage
				|| Purpose == EArchivePurpose::DerivedDataKey
				|| Purpose == EArchivePurpose::DerivedDataPayload
				|| Purpose == EArchivePurpose::CookedPackage
				|| Purpose == EArchivePurpose::CookedPayload
				|| Purpose == EArchivePurpose::BulkData;
		}

		template<typename T>
		auto SerializeCanonicalInteger(FArchive& Ar, T& Value) -> FArchive&
		{
			std::array<std::byte, sizeof(T)> Bytes{};
			if (Ar.IsSaving()) Bytes = EncodeBinaryInteger(Value);
			Ar.SerializeRawBytes(Bytes);
			if (Ar.IsLoading() && !Ar.IsError()) Value = DecodeBinaryInteger<T>(Bytes);
			return Ar;
		}

		template<typename T, typename U>
		auto SerializeCanonicalFloat(FArchive& Ar, T& Value) -> FArchive&
		{
			U Bits = Ar.IsSaving() ? std::bit_cast<U>(Value) : U{};
			SerializeCanonicalInteger(Ar, Bits);
			if (Ar.IsLoading() && !Ar.IsError()) Value = std::bit_cast<T>(Bits);
			return Ar;
		}

		auto MakeMemoryState(EArchiveDirection Direction, EArchivePurpose Purpose, FArchiveState Context) -> FArchiveState
		{
			Context.Direction = Direction;
			Context.Purpose = Purpose;
			Context.Capabilities |= EArchiveCapability::RawBytes | EArchiveCapability::Position;
			if (Direction == EArchiveDirection::Load)
				Context.Capabilities |= EArchiveCapability::RemainingPayload;
			return Context;
		}

		auto MakeByteSinkState(EArchivePurpose Purpose, FArchiveState Context) -> FArchiveState
		{
			// Context carries serialization policy, not capabilities implemented by another archive.
			Context.Capabilities = EArchiveCapability::None;
			return MakeMemoryState(EArchiveDirection::Save, Purpose, std::move(Context));
		}
	}

	auto FCustomVersionRegistry::Register(FCustomVersionDefinition Definition) -> bool
	{
		if (!Definition.Guid.IsValid() || Definition.MinimumSupportedVersion < 0
			|| Definition.CurrentVersion < Definition.MinimumSupportedVersion || Definition.Name.empty()) return false;
		auto& Registry = VersionRegistry();
		std::lock_guard Lock(Registry.Mutex);
		const auto It = std::ranges::find(Registry.Definitions, Definition.Guid, &FCustomVersionDefinition::Guid);
		if (It != Registry.Definitions.end())
			return It->CurrentVersion == Definition.CurrentVersion && It->Name == Definition.Name
				&& It->MinimumSupportedVersion == Definition.MinimumSupportedVersion
				&& It->RequiredByClasses == Definition.RequiredByClasses;
		Registry.Definitions.push_back(std::move(Definition));
		std::ranges::sort(Registry.Definitions, {}, &FCustomVersionDefinition::Guid);
		return true;
	}

	auto FCustomVersionRegistry::GetAll() -> std::vector<FCustomVersionDefinition>
	{
		auto& Registry = VersionRegistry();
		std::lock_guard Lock(Registry.Mutex);
		return Registry.Definitions;
	}

	FCustomVersionRegistration::FCustomVersionRegistration(FGuid Guid, int32 Version, std::string_view Name,
		int32 MinimumSupportedVersion, std::vector<std::string> RequiredByClasses)
	{
		const bool Registered = FCustomVersionRegistry::Register({Guid, Version, std::string(Name), MinimumSupportedVersion, std::move(RequiredByClasses)});
		requiref(Registered, "Invalid or conflicting custom version registration: {}", Name);
	}

	auto FCustomVersionRegistry::Validate(std::span<const FCustomVersion> Versions, std::string& Error) -> bool
	{
		Error.clear();
		const auto Definitions = GetAll();
		std::unordered_set<FGuid> Seen;
		for (const auto& Version : Versions)
		{
			const auto It = std::ranges::find(Definitions, Version.Guid, &FCustomVersionDefinition::Guid);
			if (!Version.Guid.IsValid() || Version.Version < 0 || !Seen.insert(Version.Guid).second)
				Error = std::format("Invalid or duplicate custom version {} ({}).", Version.Guid.ToString(), Version.Version);
			else if (It == Definitions.end())
				Error = std::format("Unknown custom version {} (file version {}).", Version.Guid.ToString(), Version.Version);
			else if (Version.Version < It->MinimumSupportedVersion)
				Error = std::format("Custom version '{}' {} is unsupported: file {}, minimum {}.",
					It->Name, Version.Guid.ToString(), Version.Version, It->MinimumSupportedVersion);
			else if (Version.Version > It->CurrentVersion)
				Error = std::format("Custom version '{}' {} is newer than supported: file {}, current {}.",
					It->Name, Version.Guid.ToString(), Version.Version, It->CurrentVersion);
			if (!Error.empty()) return false;
		}
		return true;
	}

	auto FArchive::UsingCustomVersion(const FGuid& Guid) -> void
	{
		if (!IsSaving() || IsError()) return;
		int32 CurrentVersion;
		{
			auto& Registry = VersionRegistry();
			std::lock_guard Lock(Registry.Mutex);
			const auto It = std::ranges::lower_bound(Registry.Definitions, Guid, {}, &FCustomVersionDefinition::Guid);
			if (It == Registry.Definitions.end() || It->Guid != Guid)
				return Fail(EArchiveFailureCode::UnsupportedVersion, std::format("Unregistered custom version {}.", Guid.ToString()));
			CurrentVersion = It->CurrentVersion;
		}
		if (const auto* Existing = Versions.FindCustom(Guid))
		{
			if (Existing->Version != CurrentVersion)
				Fail(EArchiveFailureCode::UnsupportedVersion, "Saving cannot override the registered current custom version.");
			return;
		}
		Versions.CustomVersions.push_back({Guid, CurrentVersion});
	}

	auto FArchiveVersionContext::FindFormat(FName Format) const -> const FArchiveFormatVersion*
	{
		const auto It = std::ranges::find(Formats, Format, &FArchiveFormatVersion::Format);
		return It == Formats.end() ? nullptr : &*It;
	}

	auto FArchiveVersionContext::FindCustom(const FGuid& Key) const -> const FArchiveCustomVersion*
	{
		const auto It = std::ranges::find(CustomVersions, Key, &FArchiveCustomVersion::Guid);
		return It == CustomVersions.end() ? nullptr : &*It;
	}

	FArchive::FArchive(FArchiveState InState, FArchiveVersionContext InVersions)
		: State(std::move(InState)), Versions(std::move(InVersions))
	{
		State.bPersistent = State.bPersistent || IsPersistentPurpose(State.Purpose);
		State.bCooking = State.bCooking || State.Purpose == EArchivePurpose::CookedPackage
			|| State.Purpose == EArchivePurpose::CookedPayload;
	}

	auto FArchive::Fail(EArchiveFailureCode Code, std::string_view Message) -> void
	{
		if (Failure) return;
		Failure = std::make_unique<FArchiveFailure>(FArchiveFailure{
			Code, GetPathString(), std::string(Message)});
	}

	auto FArchive::SetCriticalError(EArchiveFailureCode Code, std::string_view Message) -> void
	{
		bCriticalError = true;
		Fail(Code, Message);
	}

	auto FArchive::FormatFailure() const -> std::string
	{
		if (!Failure) return {};
		static constexpr std::string_view Names[] = {
			"UnsupportedCapability", "UnsupportedType", "UnsupportedOperation", "InvalidData", "TruncatedPayload",
			"UnbalancedScope", "MissingBaseReflectedFields", "DuplicateBaseReflectedFields",
			"DuplicateField", "MalformedSerializer", "InvalidObjectReference", "InvalidPath",
			"UnsupportedVersion", "Overflow", "LimitExceeded", "InvalidAlignment",
			"NonZeroPadding", "TrailingData", "UnsupportedTarget"};
		static_assert(std::size(Names) == static_cast<size_t>(EArchiveFailureCode::UnsupportedTarget) + 1);
		return std::format("ArchiveFailure:{}:{}: {}", Names[static_cast<size_t>(Failure->Code)],
			Failure->Path, Failure->Message);
	}

	auto FArchive::GetError() const -> std::string_view
	{
		FormattedFailure = FormatFailure();
		return FormattedFailure;
	}

	auto FArchive::SerializeObjectReference(DObject*&) -> void
	{
		Fail(EArchiveFailureCode::UnsupportedCapability, "Archive does not support hard object references.");
	}
	auto FArchive::SerializeWeakObjectReference(FWeakObjectPtr&) -> void
	{
		Fail(EArchiveFailureCode::UnsupportedCapability, "Archive does not support weak object references.");
	}
	auto FArchive::SerializeSoftObjectValue(FSoftObjectPath&) -> void
	{
		Fail(EArchiveFailureCode::UnsupportedCapability, "Archive does not support soft object paths.");
	}

	auto FArchive::SerializeRawBytes(FMutableByteView) -> void
	{
		Fail(EArchiveFailureCode::UnsupportedCapability, "This Archive does not support RawBytes.");
	}

	auto FArchive::Serialize(void* Data, uint64 Size) -> void
	{
		if (Size > static_cast<uint64>(std::numeric_limits<size_t>::max()))
		{
			SetCriticalError(EArchiveFailureCode::Overflow, "Raw byte size exceeds the addressable span range.");
			return;
		}
		if (Size != 0 && Data == nullptr)
		{
			Fail(EArchiveFailureCode::InvalidData, "A nonempty raw byte transfer requires storage.");
			return;
		}
		SerializeRawBytes({static_cast<std::byte*>(Data), static_cast<size_t>(Size)});
	}

	auto FArchive::WriteBytes(FByteView Bytes) -> void
	{
		if (!IsSaving())
		{
			Fail(EArchiveFailureCode::InvalidData, "WriteBytes requires a saving Archive.");
			return;
		}
		Serialize(const_cast<std::byte*>(Bytes.data()), static_cast<uint64>(Bytes.size()));
	}

	auto FArchive::ReadBytes(FMutableByteView Bytes) -> void
	{
		if (!IsLoading())
		{
			Fail(EArchiveFailureCode::InvalidData, "ReadBytes requires a loading Archive.");
			return;
		}
		Serialize(Bytes.data(), static_cast<uint64>(Bytes.size()));
	}

	namespace
	{
		template<class T>
		auto SerializePayload(FArchive& Ar, T& Value, uint64 Maximum, bool bBlob = false) -> void
		{
			if (Ar.IsError()) return;
			uint64 Size = Ar.IsSaving() ? Value.size() : 0;
			if (Ar.IsLoading()) Ar << Size;
			if (Ar.IsError()) return;
			const bool bTruncated = Ar.IsLoading() && Size > Ar.GetRemainingPayloadBytes();
			if (Size > Maximum || Size > Value.max_size() || (bBlob && bTruncated))
			{
				Ar.Fail(EArchiveFailureCode::LimitExceeded, bBlob
					? "Byte Blob is truncated or exceeds the 1 GiB allocation limit."
					: "Payload exceeds its serialization limit.");
				return;
			}
			if (bTruncated)
				return Ar.SetCriticalError(EArchiveFailureCode::TruncatedPayload, "Payload is truncated.");
			Ar.CheckPayloadSize(Size, std::is_same_v<T, std::string>);
			if (Ar.IsError()) return;
			if (Ar.IsSaving())
			{
				Ar << Size;
				if (Size && !Ar.IsError()) Ar.WriteBytes(std::as_bytes(std::span(Value)));
				return;
			}
			T Loaded;
			Loaded.resize(static_cast<size_t>(Size));
			if (Size) Ar.ReadBytes(std::as_writable_bytes(std::span(Loaded)));
			if (!Ar.IsError()) Value = std::move(Loaded);
		}
	}

	auto FArchive::SerializeByteBlob(FByteBuffer& Bytes) -> void
	{
		SerializePayload(*this, Bytes, 1024ull * 1024 * 1024, true);
	}

	auto FArchive::SerializeBulkData(
		FArchiveBulkDataValue& Value,
		const FArchiveBulkDataParameters& Parameters) -> void
	{
		if (Parameters.ElementSize == 0 || Parameters.Alignment == 0
			|| (Parameters.Alignment & (Parameters.Alignment - 1)) != 0
			|| Parameters.Alignment > 4096
			|| (Value.LogicalSize != 0 && Value.LogicalSize % Parameters.ElementSize != 0))
		{
			Fail(EArchiveFailureCode::InvalidAlignment,
				"BulkData serialization parameters are invalid or disagree with logical size.");
			return;
		}
		if (GetBulkDataPolicy() == EArchiveBulkDataPolicy::Skip) return;
		if (Parameters.StoragePolicy == EArchiveBulkDataStoragePolicy::ForceInline
			&& GetBulkDataPolicy() == EArchiveBulkDataPolicy::External)
		{
			Fail(EArchiveFailureCode::UnsupportedCapability,
				"BulkData field requires inline storage in an external archive.");
			return;
		}
		if (GetBulkDataPolicy() == EArchiveBulkDataPolicy::External)
		{
			Fail(EArchiveFailureCode::UnsupportedCapability,
				"External bulk data requires an Archive-owned payload adapter.");
			return;
		}

		FGuid PayloadId = Value.PayloadId;
		FGuid ReservedIdentity;
		uint32 ReservedVersion = 0;
		uint64 LogicalSize = Value.LogicalSize;
		uint64 StoredSize = Value.StoredSize;
		uint64 HashLow = Value.ContentHash.HashLow;
		uint64 HashHigh = Value.ContentHash.HashHigh;
		uint64 ContainerHashLow = 0;
		uint64 ContainerHashHigh = 0;
		uint8 StorageKind = static_cast<uint8>(EArchiveBulkDataStorageKind::Inline);
		*this << StorageKind << PayloadId << ReservedIdentity << ReservedVersion
			<< LogicalSize << StoredSize << HashLow << HashHigh
			<< ContainerHashLow << ContainerHashHigh;
		if (IsError()) return;
		if (IsLoading() && StorageKind != static_cast<uint8>(EArchiveBulkDataStorageKind::Inline))
		{
			Fail(EArchiveFailureCode::UnsupportedCapability,
				"Inline Archive encountered an externally stored bulk payload.");
			return;
		}

		if (IsSaving())
		{
			const FByteView Bytes = Value.Buffer.GetBytes();
			if (LogicalSize != Bytes.size() || StoredSize != Bytes.size()
				|| FXxHash128::HashBuffer(Bytes) != Value.ContentHash)
			{
				Fail(EArchiveFailureCode::InvalidData,
					"Inline bulk descriptor size or content hash does not match its resident bytes.");
				return;
			}
			FByteBuffer Candidate(Bytes.begin(), Bytes.end());
			SerializeByteBlob(Candidate);
			return;
		}

		FByteBuffer Candidate;
		SerializeByteBlob(Candidate);
		if (IsError()) return;
		if (LogicalSize != Candidate.size() || StoredSize != Candidate.size()
			|| FXxHash128::HashBuffer(Candidate) != FXxHash128{HashLow, HashHigh})
		{
			Fail(EArchiveFailureCode::InvalidData,
				"Inline bulk payload size or content hash verification failed.");
			return;
		}
		Value = {
			.PayloadId = PayloadId,
			.LogicalSize = LogicalSize,
			.StoredSize = StoredSize,
			.ContentHash = {HashLow, HashHigh},
			.ContainerHash = {ContainerHashLow, ContainerHashHigh},
			.StorageKind = EArchiveBulkDataStorageKind::Inline,
			.Buffer = FSharedByteBuffer::Take(std::move(Candidate))};
	}


	auto FArchive::operator<<(bool& Value) -> FArchive&
	{
		uint8 Encoded = IsSaving() && Value ? 1 : 0;
		SerializeCanonicalInteger(*this, Encoded);
		if (IsLoading() && !IsError())
		{
			if (Encoded > 1) Fail(EArchiveFailureCode::InvalidData, "Boolean encoding must be zero or one.");
			else Value = Encoded != 0;
		}
		return *this;
	}

#define DURIN_ARCHIVE_INTEGER(Type) auto FArchive::operator<<(Type& Value) -> FArchive& \
	{ \
		return SerializeCanonicalInteger(*this, Value); \
	}
	DURIN_ARCHIVE_INTEGER(int8)
	DURIN_ARCHIVE_INTEGER(int16)
	DURIN_ARCHIVE_INTEGER(int32)
	DURIN_ARCHIVE_INTEGER(int64)
	DURIN_ARCHIVE_INTEGER(uint8)
	DURIN_ARCHIVE_INTEGER(uint16)
	DURIN_ARCHIVE_INTEGER(uint32)
	DURIN_ARCHIVE_INTEGER(uint64)
#undef DURIN_ARCHIVE_INTEGER

	auto FArchive::operator<<(float& Value) -> FArchive&
	{
		return SerializeCanonicalFloat<float, uint32>(*this, Value);
	}
	auto FArchive::operator<<(double& Value) -> FArchive&
	{
		return SerializeCanonicalFloat<double, uint64>(*this, Value);
	}
	auto FArchive::operator<<(FName& Value) -> FArchive&
	{
		std::string Text = IsSaving() ? Value.ToString() : std::string();
		*this << Text;
		if (IsLoading() && !IsError()) Value = FName(Text);
		return *this;
	}
	auto FArchive::operator<<(FGuid& Value) -> FArchive&
	{
		return *this << Value.A << Value.B << Value.C << Value.D;
	}
	auto FArchive::operator<<(std::string& Value) -> FArchive&
	{
		return SerializeBoundedString(*this, Value, std::numeric_limits<uint64>::max()), *this;
	}

	FMemoryArchive::FMemoryArchive(EArchiveDirection Direction, EArchivePurpose Purpose,
		FArchiveState Context, FArchiveVersionContext Versions, FMemoryArchiveLimits InLimits, uint64 Size)
		: FArchive(MakeMemoryState(Direction, Purpose, std::move(Context)), std::move(Versions)), Limits(InLimits)
	{
		EnableCapabilities(EArchiveCapability::Seek);
		if (Size > Limits.MaximumTotalBytes)
			Fail(EArchiveFailureCode::LimitExceeded, "Memory archive exceeds its total limit.");
	}

	auto FMemoryArchive::Seek(uint64 Position) -> void
	{
		if (IsError()) return;
		if (Position > TotalSize())
			return Fail(EArchiveFailureCode::InvalidData, "Seek beyond the memory archive.");
		Offset = Position;
	}

	FMemoryWriter::FMemoryWriter(FByteBuffer& InBytes, FMemoryArchiveLimits InLimits, EMemoryWriteMode Mode)
		: FMemoryArchive(EArchiveDirection::Save, EArchivePurpose::DerivedDataPayload, {}, {}, InLimits, InBytes.size()), Bytes(InBytes)
	{
		if (Mode == EMemoryWriteMode::Append) Offset = TotalSize();
	}

	FMemoryWriter::FMemoryWriter(FByteBuffer& InBytes, EArchivePurpose Purpose,
		FArchiveState Context, FArchiveVersionContext Versions, EMemoryWriteMode Mode)
		: FMemoryArchive(EArchiveDirection::Save, Purpose, std::move(Context), std::move(Versions), {}, InBytes.size()), Bytes(InBytes)
	{
		if (Mode == EMemoryWriteMode::Append) Offset = TotalSize();
	}

	auto FMemoryWriter::CanWrite(uint64 Size, uint64 FieldSize) -> bool
	{
		if (IsError()) return false;
		const uint64 Maximum = std::min<uint64>(Limits.MaximumTotalBytes, Bytes.max_size());
		if (FieldSize > Limits.MaximumFieldBytes || Offset > TotalSize() || Offset > Maximum || Size > Maximum - Offset)
		{
			Fail(EArchiveFailureCode::LimitExceeded, "Memory write exceeds its field or total limit.");
			return false;
		}
		return true;
	}

	auto FMemoryWriter::Reserve(uint64 Capacity) -> void
	{
		if (IsError()) return;
		if (Capacity > Limits.MaximumTotalBytes || Capacity > Bytes.max_size())
			return Fail(EArchiveFailureCode::LimitExceeded, "Memory reserve exceeds its total limit.");
		Bytes.reserve(static_cast<size_t>(Capacity));
	}

	auto FMemoryWriter::Truncate(uint64 Size) -> void
	{
		if (IsError()) return;
		if (Size > TotalSize()) return Fail(EArchiveFailureCode::InvalidData, "Cannot truncate past the end.");
		Bytes.resize(static_cast<size_t>(Size));
		Offset = Size;
	}

	auto FMemoryWriter::WriteZeros(uint64 Size) -> void
	{
		if (!CanWrite(Size, Size) || !Size) return;
		const uint64 End = Offset + Size;
		if (Offset < TotalSize()) std::fill_n(Bytes.data() + Offset, static_cast<size_t>(std::min(End, TotalSize()) - Offset), std::byte{});
		if (End > TotalSize()) Bytes.resize(static_cast<size_t>(End));
		Offset = End;
	}

	auto FMemoryWriter::SerializeRawBytes(FMutableByteView Data) -> void
	{
		if (Data.empty() || !CanWrite(Data.size(), Data.size())) return;
		if (Offset == TotalSize())
			Bytes.insert(Bytes.end(), Data.begin(), Data.end());
		else
		{
			const auto End = static_cast<size_t>(Offset + Data.size());
			if (End > Bytes.size()) Bytes.resize(End);
			std::memcpy(Bytes.data() + Offset, Data.data(), Data.size());
		}
		Offset += Data.size();
	}

	auto FMemoryWriter::WriteVarUInt(uint64 Value) -> void
	{
		std::array<std::byte, MaxVarUIntBytes> Encoded{};
		const auto Size = EncodeVarUInt(Value, Encoded);
		WriteBytes(FByteView(Encoded).first(Size));
	}

	auto FMemoryWriter::WriteGuid(const FGuid& Value) -> void
	{
		if (!CanWrite(16, 16)) return;
		WriteInteger(Value.A); WriteInteger(Value.B); WriteInteger(Value.C); WriteInteger(Value.D);
	}

	auto FMemoryWriter::WriteHash128(const FXxHash128& Value) -> void
	{
		if (!CanWrite(16, 16)) return;
		WriteInteger(Value.HashLow); WriteInteger(Value.HashHigh);
	}

	auto FMemoryArchive::CheckPayloadSize(uint64 Size, bool bString) -> void
	{
		if (Size > Limits.MaximumFieldBytes || (bString && Size > Limits.MaximumStringBytes))
			Fail(EArchiveFailureCode::LimitExceeded, "Payload exceeds its memory archive limit.");
	}

	auto FMemoryWriter::CheckPayloadSize(uint64 Size, bool bString) -> void
	{
		FMemoryArchive::CheckPayloadSize(Size, bString);
		if (Size > std::numeric_limits<uint64>::max() - sizeof(uint64))
			return Fail(EArchiveFailureCode::Overflow, "Payload length overflow.");
		CanWrite(sizeof(uint64) + Size, sizeof(uint64));
	}

	auto FMemoryWriter::WriteString(std::string_view Value) -> void
	{
		CheckPayloadSize(Value.size(), true);
		if (IsError()) return;
		WriteInteger<uint64>(Value.size());
		WriteBytes(std::as_bytes(std::span(Value)));
	}

	FMemoryReader::FMemoryReader(FByteView InBytes, FMemoryArchiveLimits InLimits)
		: FMemoryArchive(EArchiveDirection::Load, EArchivePurpose::DerivedDataPayload, {}, {}, InLimits, InBytes.size()), Bytes(InBytes)
	{
	}

	FMemoryReader::FMemoryReader(FByteView InBytes, EArchivePurpose Purpose, FArchiveState Context, FArchiveVersionContext Versions)
		: FMemoryArchive(EArchiveDirection::Load, Purpose, std::move(Context), std::move(Versions), {}, InBytes.size()), Bytes(InBytes)
	{
	}

	auto FMemoryReader::SerializeRawBytes(FMutableByteView Data) -> void
	{
		FByteView Region;
		if (ReadRegion(Data.size(), Region) && !Region.empty())
			std::memcpy(Data.data(), Region.data(), Data.size());
	}

	auto FMemoryReader::ReadRegion(uint64 Size, FByteView& Region) -> bool
	{
		Region = {};
		if (IsError()) return false;
		if (Size > Limits.MaximumFieldBytes)
		{
			Fail(EArchiveFailureCode::LimitExceeded, "Read exceeds field limit.");
			return false;
		}
		if (Size > GetRemainingPayloadBytes())
		{
			SetCriticalError(EArchiveFailureCode::TruncatedPayload, "Bounded Archive region is truncated.");
			return false;
		}
		Region = Bytes.subspan(static_cast<size_t>(Offset), static_cast<size_t>(Size));
		Offset += Size;
		return true;
	}

	auto FMemoryReader::ReadRegion(uint64 Size, FByteView& Region, uint64 Maximum) -> bool
	{
		Region = {};
		return Size <= Maximum && ReadRegion(Size, Region);
	}

	auto FMemoryReader::ReadBuffer(FByteBuffer& Value, uint64 Size, uint64 Maximum) -> bool
	{
		FByteView Region;
		if (Size > Value.max_size() || !ReadRegion(Size, Region, Maximum)) return false;
		Value.assign(Region.begin(), Region.end());
		return true;
	}

	auto FMemoryReader::ReadVarUInt(uint64& Value) -> bool
	{
		if (IsError()) return false;
		const uint64 Available = std::min(GetRemainingPayloadBytes(), Limits.MaximumFieldBytes);
		const auto Size = DecodeVarUInt(Bytes.subspan(static_cast<size_t>(Offset), static_cast<size_t>(Available)), Value);
		Offset += Size;
		return Size != 0;
	}

	auto FMemoryReader::ReadVarInt(int64& Value) -> bool
	{
		uint64 Encoded;
		if (!ReadVarUInt(Encoded)) return false;
		Value = DecodeZigZag(Encoded);
		return true;
	}

	auto FMemoryReader::ReadGuid(FGuid& Value) -> bool
	{
		if (16 > Limits.MaximumFieldBytes || 16 > GetRemainingPayloadBytes()) return false;
		FGuid Candidate;
		*this << Candidate;
		if (IsError()) return false;
		Value = Candidate;
		return true;
	}

	auto FMemoryReader::ReadHash128(FXxHash128& Value) -> bool
	{
		if (16 > Limits.MaximumFieldBytes || 16 > GetRemainingPayloadBytes()) return false;
		FXxHash128 Candidate;
		if (!ReadInteger(Candidate.HashLow) || !ReadInteger(Candidate.HashHigh)) return false;
		Value = Candidate;
		return true;
	}

	auto FMemoryReader::ReadString(std::string& Value, uint64 Maximum) -> bool
	{
		uint64 Size;
		FByteView Region;
		if (!ReadInteger(Size) || Size > Value.max_size() ||
			!ReadRegion(Size, Region, std::min(Maximum, Limits.MaximumStringBytes))) return false;
		Value.assign(reinterpret_cast<const char*>(Region.data()), Region.size());
		return true;
	}

	FCountingArchive::FCountingArchive(EArchivePurpose Purpose,
		FArchiveState Context, FArchiveVersionContext Versions)
		: FArchive(MakeByteSinkState(Purpose, std::move(Context)),
			std::move(Versions))
	{
	}

	auto FCountingArchive::SerializeRawBytes(FMutableByteView Bytes) -> void
	{
		if (IsError()) return;
		if (Bytes.size() > std::numeric_limits<uint64>::max() - Count)
		{
			SetCriticalError(EArchiveFailureCode::Overflow, "Counting Archive byte extent overflowed.");
			return;
		}
		Count += static_cast<uint64>(Bytes.size());
	}

	FHashingArchive::FHashingArchive(EArchivePurpose Purpose,
		FArchiveState Context, FArchiveVersionContext Versions)
		: FArchive(MakeByteSinkState(Purpose, std::move(Context)),
			std::move(Versions))
	{
	}

	auto FHashingArchive::SerializeRawBytes(FMutableByteView Bytes) -> void
	{
		if (IsError()) return;
		if (Bytes.size() > std::numeric_limits<uint64>::max() - Count)
		{
			SetCriticalError(EArchiveFailureCode::Overflow, "Hashing Archive byte extent overflowed.");
			return;
		}
		Builder.Update(Bytes);
		Count += static_cast<uint64>(Bytes.size());
	}

	auto SerializeByteBuffer(FArchive& Ar, FByteBuffer& Value, uint64 MaximumBytes) -> void
	{
		SerializePayload(Ar, Value, MaximumBytes);
	}

	auto SerializeBoundedString(FArchive& Ar, std::string& Value, uint64 MaximumBytes) -> void
	{
		SerializePayload(Ar, Value, MaximumBytes);
	}

	auto FArchive::WriteZeros(uint64 Size) -> void
	{
		static constexpr std::array<std::byte, 4096> Zeros{};
		while (Size && !IsError())
		{
			const auto Chunk = static_cast<size_t>(std::min<uint64>(Size, Zeros.size()));
			WriteBytes(FByteView(Zeros).first(Chunk));
			Size -= Chunk;
		}
	}

	auto SerializeAlignment(FArchive& Ar, uint64 Alignment) -> void
	{
		if (Ar.IsError()) return;
		if (!Ar.HasCapability(EArchiveCapability::Position))
			return Ar.Fail(EArchiveFailureCode::UnsupportedCapability, "Alignment requires a position.");
		if (!std::has_single_bit(Alignment))
			return Ar.Fail(EArchiveFailureCode::InvalidAlignment, "Archive alignment must be a nonzero power of two.");
		uint64 Padding = (Alignment - (Ar.Tell() & (Alignment - 1))) & (Alignment - 1);
		if (Padding > std::numeric_limits<uint64>::max() - Ar.Tell())
			return Ar.Fail(EArchiveFailureCode::Overflow, "Aligned position overflows.");
		if (Ar.IsSaving()) return Ar.WriteZeros(Padding);
		if (Padding > Ar.GetRemainingPayloadBytes())
			return Ar.SetCriticalError(EArchiveFailureCode::TruncatedPayload, "Truncated alignment padding.");
		std::array<std::byte, 256> Buffer;
		while (Padding && !Ar.IsError())
		{
			auto Chunk = FMutableByteView(Buffer).first(static_cast<size_t>(std::min<uint64>(Padding, Buffer.size())));
			Ar.ReadBytes(Chunk);
			if (!Ar.IsError() && std::ranges::any_of(Chunk, [](std::byte Byte) { return Byte != std::byte{}; }))
				return Ar.Fail(EArchiveFailureCode::NonZeroPadding, "Archive alignment padding must be zero.");
			Padding -= Chunk.size();
		}
	}

	auto RequireArchiveEnd(FArchive& Ar) -> bool
	{
		if (Ar.IsError()) return false;
		if (Ar.GetRemainingPayloadBytes() == 0) return true;
		Ar.Fail(EArchiveFailureCode::TrailingData, "Archive contains trailing bytes.");
		return false;
	}
}
