#pragma once

#include "Serialization/Archive.h"
#include "Serialization/BinaryEncoding.h"

namespace Durin
{
	inline constexpr uint64 MaximumBinaryStringBytes = 1024ull * 1024ull;

	struct FMemoryArchiveLimits
	{
		uint64 MaximumTotalBytes = std::numeric_limits<uint64>::max();
		uint64 MaximumFieldBytes = std::numeric_limits<uint64>::max();
		uint64 MaximumStringBytes = std::numeric_limits<uint64>::max();
	};

	// Seeking changes the cursor, never the extent. Backing storage must outlive the archive.
	class FMemoryArchive : public FArchive
	{
	public:
		auto Tell() const -> uint64 final { return Offset; }
		CORE_API auto Seek(uint64 Position) -> void final;
		CORE_API auto CheckPayloadSize(uint64 Size, bool bString) -> void override;
		virtual auto TotalSize() const -> uint64 override = 0;
	protected:
		CORE_API FMemoryArchive(EArchiveDirection Direction, EArchivePurpose Purpose,
			FArchiveState Context, FArchiveVersionContext Versions, FMemoryArchiveLimits Limits, uint64 Size);
		FMemoryArchiveLimits Limits;
		uint64 Offset = 0;
	};

	enum class EMemoryWriteMode : uint8 { Overwrite, Append };

	class FMemoryWriter final : public FMemoryArchive
	{
	public:
		CORE_API explicit FMemoryWriter(FByteBuffer& Bytes, FMemoryArchiveLimits Limits = {},
			EMemoryWriteMode Mode = EMemoryWriteMode::Overwrite);
		CORE_API FMemoryWriter(FByteBuffer& Bytes, EArchivePurpose Purpose,
			FArchiveState Context = {}, FArchiveVersionContext Versions = {},
			EMemoryWriteMode Mode = EMemoryWriteMode::Overwrite);
		auto TotalSize() const -> uint64 override { return Bytes.size(); }
		CORE_API auto SerializeRawBytes(FMutableByteView Data) -> void override;
		CORE_API auto Reserve(uint64 Capacity) -> void;
		CORE_API auto Truncate(uint64 Size) -> void;
		CORE_API auto WriteZeros(uint64 Size) -> void override;

		template<CBinaryInteger T>
		auto WriteInteger(T Value, EBinaryByteOrder Order = EBinaryByteOrder::LittleEndian) -> void
		{
			WriteBytes(EncodeBinaryInteger(Value, Order));
		}

		template<std::floating_point T>
		auto WriteFloat(T Value) -> void
		{
			WriteInteger(std::bit_cast<std::conditional_t<sizeof(T) == 4, uint32, uint64>>(Value));
		}

		CORE_API auto WriteVarUInt(uint64 Value) -> void;
		auto WriteVarInt(int64 Value) -> void { WriteVarUInt(EncodeZigZag(Value)); }
		CORE_API auto WriteString(std::string_view Value) -> void;
		CORE_API auto WriteGuid(const FGuid& Value) -> void;
		CORE_API auto WriteHash128(const FXxHash128& Value) -> void;

	private:
		CORE_API auto CheckPayloadSize(uint64 Size, bool bString) -> void override;
		auto CanWrite(uint64 Size, uint64 FieldSize) -> bool;
		FByteBuffer& Bytes;
	};

	class FMemoryReader final : public FMemoryArchive
	{
	public:
		CORE_API explicit FMemoryReader(FByteView Bytes, FMemoryArchiveLimits Limits = {});
		CORE_API FMemoryReader(FByteView Bytes, EArchivePurpose Purpose,
			FArchiveState Context = {}, FArchiveVersionContext Versions = {});
		auto TotalSize() const -> uint64 override { return Bytes.size(); }
		auto GetRemainingPayloadBytes() const -> uint64 override { return TotalSize() - Offset; }
		auto IsAtEnd() const -> bool { return !IsError() && Offset == TotalSize(); }
		CORE_API auto SerializeRawBytes(FMutableByteView Data) -> void override;
		CORE_API auto ReadRegion(uint64 Size, FByteView& Region) -> bool override;
		CORE_API auto ReadRegion(uint64 Size, FByteView& Region, uint64 Maximum) -> bool;
		CORE_API auto ReadBuffer(FByteBuffer& Value, uint64 Size, uint64 Maximum) -> bool;

		template<CBinaryInteger T>
		auto ReadInteger(T& Value, EBinaryByteOrder Order = EBinaryByteOrder::LittleEndian) -> bool
		{
			FByteView Raw;
			if (!ReadRegion(sizeof(T), Raw)) return false;
			Value = DecodeBinaryInteger<T>(Raw.first<sizeof(T)>(), Order);
			return true;
		}

		template<std::floating_point T>
		auto ReadFloat(T& Value) -> bool
		{
			std::conditional_t<sizeof(T) == 4, uint32, uint64> Bits;
			if (!ReadInteger(Bits)) return false;
			Value = std::bit_cast<T>(Bits);
			return true;
		}

		CORE_API auto ReadVarUInt(uint64& Value) -> bool;
		CORE_API auto ReadVarInt(int64& Value) -> bool;
		CORE_API auto ReadString(std::string& Value, uint64 Maximum = MaximumBinaryStringBytes) -> bool;
		CORE_API auto ReadGuid(FGuid& Value) -> bool;
		CORE_API auto ReadHash128(FXxHash128& Value) -> bool;
	private:
		FByteView Bytes;
	};
}
