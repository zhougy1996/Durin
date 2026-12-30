#pragma once

#include "CoreMinimal.h"
#include "DObject/PackageFormat.h"
#include "DObject/PackageLinker.h"

namespace Durin::ObjectPackage
{
	// Tags and nonempty records follow v19 wire order. Each record identifies
	// its containing tag, including records nested in arrays and maps.
	struct FExportData
	{
		struct FField
		{
			uint32 Owner, Name;
			FPropertyTypeName Type;
			uint32 Offset;
		};
		struct FRecord
		{
			uint32 Offset, End, Count, ParentField;
			bool bMapKey;
		};

		FByteBuffer Bytes;
		std::vector<FField> Fields;
		std::vector<FRecord> Records;
		uint32 NativeOffset = 0;
		uint32 PropertyCount = 0;

		// The provenance byte immediately precedes the validated value. Root
		// ownership follows the export split, nested ownership uses its high bit.
		auto FieldFlags(const FField& Field, bool bRoot) const -> std::pair<EPropertyProvenance, bool>
		{
			const auto Flags = static_cast<uint8>(Bytes[Field.Offset - 1]);
			return {static_cast<EPropertyProvenance>(Flags & 0x7f), bRoot ? Field.Offset >= NativeOffset : (Flags & 0x80) != 0};
		}

		// Read one leaf or container header. Struct members are independently
		// addressable. Next points past the record or at the first array/map item.
		// Only the selected leaf members are valid. Payload borrows inline bytes
		// from this export until the archive finishes.
		COREDOBJECT_API auto Read(const FLinkerTables& Tables, FPropertyTypeName Type, uint32& Next,
			FSerializedValue& Leaf, uint32& Count, FByteView* Payload = nullptr) const -> bool;
	};

	// Owns validated package data across worker handoff and owner-thread yields.
	// External bulk remains resource-backed. Source buffers may be released after Read.
	class FPackageLoadImage
	{
	public:
		FLinkerTables Tables;

		COREDOBJECT_API auto Read(FByteView Main, uint64 BulkSize, const FPackagePath& Path,
			std::vector<FPackageBulkDataEntry>* Entries = nullptr, uint64* Retained = nullptr) -> FPackageReaderResult;

		// Only verified import uses cross the handoff. Cooked uses have no route.
		auto TakeImports(size_t Index) -> std::vector<FExportDependency> { return std::move(Payloads[Index].Imports); }
		auto GetPropertyCount(size_t Index) const -> uint32 { return Payloads[Index].Data.PropertyCount; }

		auto TakeExport(size_t Index) -> FExportData { return std::move(Payloads[Index].Data); }

		struct FPayload
		{
			FExportData Data;
			std::vector<FExportDependency> Imports;
		};

	private:
		std::vector<FPayload> Payloads;
	};
}
