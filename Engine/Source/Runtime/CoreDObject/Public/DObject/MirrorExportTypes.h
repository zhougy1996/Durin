#pragma once

#include "CoreMinimal.h"

// Mirror export types
// For use in generating code for other modules that need to reference core DObject types
#ifdef _DHT_PARSER

namespace Durin
{
	// Mirrors the root object type for dependency export parsing.
	DCLASS(ExportOnly)
	class DObject
	{
	};

	// Mirrors the base reflected metadata type for dependency export parsing.
	DCLASS(ExportOnly)
	class DType : public DObject
	{
	};

	// Mirrors metadata with fields and memory layout for dependency export parsing.
	DCLASS(ExportOnly)
	class DStructBase : public DType
	{
	};

	// Mirrors reflected object-class metadata for dependency export parsing.
	DCLASS(ExportOnly)
	class DClass : public DStructBase
	{
	};

	// Mirrors reflected value-struct metadata for dependency export parsing.
	DCLASS(ExportOnly)
	class DStruct : public DStructBase
	{
	};

	DCLASS(ExportOnly)
	class DFunction : public DStructBase
	{
	};

	// Mirrors reflected enum metadata for dependency export parsing.
	DCLASS(ExportOnly)
	class DEnum : public DType
	{
	};
}

#endif
