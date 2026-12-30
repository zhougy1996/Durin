#pragma once

#include "CoreMinimal.h"
#include "DObject/PackageFormat.h"
#include "DObject/PackageLinker.h"
#include "Serialization/SharedByteBuffer.h"

namespace Durin::ObjectPackage
{
	// One validated export view. Each reader owns its own position.
	struct FExportData
	{
		struct FField
		{
			uint32 Owner = 0, Name = 0;
			FPropertyTypeName Type;
			EPropertyProvenance Provenance{};
			bool bNative = false;
			uint32 Offset = 0;
		};

		FSharedByteBuffer Bytes;
		uint32 ExportIndex = 0;
		uint32 PropertyCount = 0;

		// Advance over a sized field or its zero-name terminator. Offset addresses the payload.
		COREDOBJECT_API auto ReadField(const FLinkerTables& Tables, uint32& Next, FField& Field) const -> bool;

		// Next advances past a leaf or to the first child of a record or container.
		// Payload borrows inline bytes from this export until the archive finishes.
		COREDOBJECT_API auto Read(const FLinkerTables& Tables, FPropertyTypeName Type, uint32& Next,
			FSerializedValue& Leaf, uint32& Count, FByteView* Payload = nullptr) const -> bool;
	};

	// Owns validated package data across worker handoff and owner-thread yields.
	// External bulk remains resource-backed. Source buffers may be released after Read.
	class FPackageLoadImage
	{
	public:
		FLinkerTables Tables;

		COREDOBJECT_API auto Read(const FSharedByteBuffer& Main, uint64 BulkSize, const FPackagePath& Path,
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
