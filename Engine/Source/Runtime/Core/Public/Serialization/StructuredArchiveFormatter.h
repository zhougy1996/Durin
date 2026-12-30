#pragma once

#include "Serialization/Archive.h"

namespace Durin
{
	// Borrow rows in archive traversal order for one synchronous transfer. No reflection or key storage crosses this boundary.
	struct FNumericMapRows
	{
		size_t Count;
		size_t KeySize;
		size_t ValueSize;
		const void* Source;
		struct FRow { FByteView Key; FByteView Value; };
		auto (*At)(const void*, size_t) -> FRow;
	};

	// A formatter shares the archive's direction, versions, limits and sticky failure.
	class FStructuredArchiveFormatter
	{
	public:
		explicit FStructuredArchiveFormatter(FArchive& InArchive) : Archive(InArchive) {}
		virtual ~FStructuredArchiveFormatter() = default;
		auto GetArchive() const -> FArchive& { return Archive; }

		virtual auto EnterRecord() -> void {}
		virtual auto EnterField(std::string_view Name) -> void = 0;
		virtual auto TryEnterField(std::string_view Name, bool Present) -> bool = 0;
		virtual auto EnterArray(uint64& Count) -> void = 0;
		virtual auto EnterFixedArray(uint64) -> void {}
		virtual auto TryWriteNumericArray(FByteView) -> bool { return false; }
		virtual auto TryWriteNumericMap(const FNumericMapRows&) -> bool { return false; }

		virtual auto Serialize(DObject*& Value) -> void { Archive.SerializeObjectReference(Value); }
		virtual auto Serialize(FWeakObjectPtr& Value) -> void { Archive.SerializeWeakObjectReference(Value); }
		virtual auto Serialize(FSoftObjectPath& Value) -> void { Archive.SerializeSoftObjectValue(Value); }
		virtual auto Serialize(bool& Value) -> void = 0;
		virtual auto Serialize(int8& Value) -> void = 0;
		virtual auto Serialize(int16& Value) -> void = 0;
		virtual auto Serialize(int32& Value) -> void = 0;
		virtual auto Serialize(int64& Value) -> void = 0;
		virtual auto Serialize(uint8& Value) -> void = 0;
		virtual auto Serialize(uint16& Value) -> void = 0;
		virtual auto Serialize(uint32& Value) -> void = 0;
		virtual auto Serialize(uint64& Value) -> void = 0;
		virtual auto Serialize(float& Value) -> void = 0;
		virtual auto Serialize(double& Value) -> void = 0;
		virtual auto Serialize(FName& Value) -> void = 0;
		virtual auto Serialize(FGuid& Value) -> void = 0;
		virtual auto SerializeString(std::string& Value, uint64 MaximumBytes) -> void = 0;
		virtual auto SerializeBytes(FByteBuffer& Value, uint64 MaximumBytes) -> void = 0;

	protected:
		FArchive& Archive;
	};
}
