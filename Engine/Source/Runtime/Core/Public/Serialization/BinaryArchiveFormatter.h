#pragma once

#include "Serialization/StructuredArchiveFormatter.h"

namespace Durin
{
	// Positional records have no field headers. Optional fields carry a presence flag
	// encoded with the archive's canonical bool codec.
	class FBinaryArchiveFormatter : public FStructuredArchiveFormatter
	{
	public:
		using FStructuredArchiveFormatter::FStructuredArchiveFormatter;

		auto EnterField(std::string_view) -> void override {}
		auto TryEnterField(std::string_view, bool Present) -> bool override
		{
			Archive << Present;
			return Present;
		}
		auto EnterArray(uint64& Count) -> void override { Archive << Count; }

		auto Serialize(DObject*&) -> void override { UnsupportedReference(); }
		auto Serialize(FWeakObjectPtr&) -> void override { UnsupportedReference(); }
		auto Serialize(FSoftObjectPath&) -> void override { UnsupportedReference(); }
		auto Serialize(bool& Value) -> void override { Archive << Value; }
		auto Serialize(int8& Value) -> void override { Archive << Value; }
		auto Serialize(int16& Value) -> void override { Archive << Value; }
		auto Serialize(int32& Value) -> void override { Archive << Value; }
		auto Serialize(int64& Value) -> void override { Archive << Value; }
		auto Serialize(uint8& Value) -> void override { Archive << Value; }
		auto Serialize(uint16& Value) -> void override { Archive << Value; }
		auto Serialize(uint32& Value) -> void override { Archive << Value; }
		auto Serialize(uint64& Value) -> void override { Archive << Value; }
		auto Serialize(float& Value) -> void override { Archive << Value; }
		auto Serialize(double& Value) -> void override { Archive << Value; }
		auto Serialize(FName& Value) -> void override { Archive << Value; }
		auto Serialize(FGuid& Value) -> void override { Archive << Value; }
		auto SerializeString(std::string& Value, uint64 MaximumBytes) -> void override
		{
			SerializeBoundedString(Archive, Value, MaximumBytes);
		}
		auto SerializeBytes(FByteBuffer& Value, uint64 MaximumBytes) -> void override
		{
			SerializeByteBuffer(Archive, Value, MaximumBytes);
		}

	private:
		auto UnsupportedReference() -> void
		{
			Archive.Fail(EArchiveFailureCode::UnsupportedCapability, "An object reference requires an object formatter.");
		}
	};
}
