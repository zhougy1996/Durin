#pragma once

#include "Misc/CoreStd.h"

#include "Misc/CoreTypes.h"

namespace Durin
{
	enum class EBinaryByteOrder : uint8 { LittleEndian, BigEndian };

	template<typename T>
	concept CBinaryInteger = std::is_integral_v<T> && !std::is_same_v<std::remove_cv_t<T>, bool>;

	// Fixed-width bytes without an Archive or allocation; signed integers use modulo representation.
	template<CBinaryInteger T>
	constexpr auto EncodeBinaryInteger(T Value, EBinaryByteOrder Order = EBinaryByteOrder::LittleEndian)
		-> std::array<std::byte, sizeof(T)>
	{
		const auto Encoded = static_cast<std::make_unsigned_t<T>>(Value);
		std::array<std::byte, sizeof(T)> Bytes{};
		for (size_t Index = 0; Index < sizeof(T); ++Index)
		{
			const size_t Shift = Order == EBinaryByteOrder::LittleEndian ? Index : sizeof(T) - Index - 1;
			Bytes[Index] = static_cast<std::byte>(Encoded >> (Shift * 8));
		}
		return Bytes;
	}

	// The caller bounds the field before publishing a value or moving its cursor.
	template<CBinaryInteger T>
	constexpr auto DecodeBinaryInteger(std::span<const std::byte, sizeof(T)> Bytes,
		EBinaryByteOrder Order = EBinaryByteOrder::LittleEndian) -> T
	{
		using U = std::make_unsigned_t<T>;
		U Bits = 0;
		for (size_t Index = 0; Index < sizeof(T); ++Index)
		{
			const size_t Shift = Order == EBinaryByteOrder::LittleEndian ? Index : sizeof(T) - Index - 1;
			Bits |= static_cast<U>(std::to_integer<uint8>(Bytes[Index])) << (Shift * 8);
		}
		return std::bit_cast<T>(Bits);
	}

	constexpr auto EncodeZigZag(int64 Value) -> uint64
	{
		return (static_cast<uint64>(Value) << 1) ^ (0 - static_cast<uint64>(Value < 0));
	}

	constexpr auto DecodeZigZag(uint64 Value) -> int64
	{
		return std::bit_cast<int64>((Value >> 1) ^ (uint64{0} - (Value & 1)));
	}

	inline constexpr size_t MaxVarUIntBytes = 10;

	constexpr auto EncodeVarUInt(uint64 Value, std::span<std::byte, MaxVarUIntBytes> Out) -> size_t
	{
		size_t Size = 0;
		do
		{
			uint8 Byte = static_cast<uint8>(Value & 0x7f);
			Value >>= 7;
			if (Value) Byte |= 0x80;
			Out[Size++] = static_cast<std::byte>(Byte);
		} while (Value);
		return Size;
	}

	// Return zero for truncated, overflowing or non-shortest encodings.
	constexpr auto DecodeVarUInt(std::span<const std::byte> Bytes, uint64& Value) -> size_t
	{
		uint64 Decoded = 0;
		for (size_t Index = 0; Index < Bytes.size() && Index < MaxVarUIntBytes; ++Index)
		{
			const auto Byte = std::to_integer<uint8>(Bytes[Index]);
			if (Index == MaxVarUIntBytes - 1 && (Byte & 0xfe)) return 0;
			Decoded |= static_cast<uint64>(Byte & 0x7f) << (Index * 7);
			if (!(Byte & 0x80))
			{
				if (Index && !Byte) return 0;
				Value = Decoded;
				return Index + 1;
			}
		}
		return 0;
	}

	template<CBinaryInteger T>
	[[nodiscard]] auto ReadLittleEndianAt(std::span<const std::byte> Bytes, uint64 Offset, T& OutValue) -> bool
	{
		if (Offset > Bytes.size() || sizeof(T) > Bytes.size() - Offset) return false;
		OutValue = DecodeBinaryInteger<T>(Bytes.subspan(static_cast<size_t>(Offset)).first<sizeof(T)>());
		return true;
	}
}
