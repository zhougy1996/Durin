#pragma once

#include "CoreMinimal.h"

#include "DObject/Archive.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"

namespace Durin::PackagePrivate
{
	// Both wrappers use a package index. The receiving property determines GC ownership.
	inline auto GetSerializedKind(const FProperty& Property) -> DurinCodeGen::EPropertyGenFlags
	{
		using K = DurinCodeGen::EPropertyGenFlags;
		return Property.GetKind() == K::WeakObject ? K::Object : Property.GetKind();
	}

	inline auto GetSerializedTypeSignature(FProperty* Property) -> std::string
	{
		if (!Property) return "Invalid";
		const auto Kind = GetSerializedKind(*Property);
		if (Kind == DurinCodeGen::EPropertyGenFlags::Array)
			return std::format("Array<{}>", GetSerializedTypeSignature(
				static_cast<FArrayProperty*>(Property)->GetInner()));
		if (Kind == DurinCodeGen::EPropertyGenFlags::Map)
		{
			auto* Map = static_cast<FMapProperty*>(Property);
			return std::format("Map<{},{}>", GetSerializedTypeSignature(Map->GetKeyProp()),
				GetSerializedTypeSignature(Map->GetValueProp()));
		}
		if (Kind == DurinCodeGen::EPropertyGenFlags::Object)
			return std::format("Object:{}:{}", Property->GetReferencedClass()
				? Property->GetReferencedClass()->GetQualifiedName().ToString() : "DObject",
				Property->GetKind() == DurinCodeGen::EPropertyGenFlags::WeakObject || Property->IsObjectPtrWrapper());
		if (Kind == DurinCodeGen::EPropertyGenFlags::SoftObject)
		{
			auto* SoftObject = static_cast<FSoftObjectProperty*>(Property);
			return std::format("SoftObject:{}:v1", SoftObject->GetExpectedClass()
				? SoftObject->GetExpectedClass()->GetQualifiedName().ToString() : "DObject");
		}
		if (Kind == DurinCodeGen::EPropertyGenFlags::Enum)
		{
			auto* Enum = static_cast<FEnumProperty*>(Property);
			return std::format("Enum:{}:{}", Enum->GetEnum()
				? Enum->GetEnum()->GetQualifiedName().ToString() : "", Property->GetElementSize());
		}
		if (Kind == DurinCodeGen::EPropertyGenFlags::Struct)
		{
			auto* Struct = static_cast<FStructProperty*>(Property);
			return std::format("Struct<{}>", Struct->GetStruct()
				? Struct->GetStruct()->GetQualifiedName().ToString() : "");
		}
		if (Kind == DurinCodeGen::EPropertyGenFlags::String
			|| Kind == DurinCodeGen::EPropertyGenFlags::Name
			|| Kind == DurinCodeGen::EPropertyGenFlags::Guid
			|| Kind == DurinCodeGen::EPropertyGenFlags::Byte
			|| Kind == DurinCodeGen::EPropertyGenFlags::Blob
			|| Kind == DurinCodeGen::EPropertyGenFlags::BulkData)
			return std::format("{}:v1", static_cast<uint32>(Kind));
		return std::format("{}:{}", static_cast<uint32>(Kind), Property->GetElementSize());
	}

	inline auto UnwrapFixed(const FArchiveLogicalTypeDescriptor& Type)
		-> const FArchiveLogicalTypeDescriptor&
	{
		return Type.Kind == FArchiveLogicalTypeDescriptor::EKind::FixedArray && Type.ElementType
			? *Type.ElementType : Type;
	}

	inline auto GetNativeKind(const FArchiveLogicalTypeDescriptor& Input)
		-> DurinCodeGen::EPropertyGenFlags
	{
		const auto& Type = UnwrapFixed(Input);
		using EKind = FArchiveLogicalTypeDescriptor::EKind;
		switch (Type.Kind)
		{
		case EKind::Scalar:
			if (Type.bFloating) return Type.BitWidth == 32
				? DurinCodeGen::EPropertyGenFlags::Float : DurinCodeGen::EPropertyGenFlags::Double;
			if (Type.bSigned)
			{
				switch (Type.BitWidth) { case 8: return DurinCodeGen::EPropertyGenFlags::Int8;
				case 16: return DurinCodeGen::EPropertyGenFlags::Int16;
				case 32: return DurinCodeGen::EPropertyGenFlags::Int32;
				default: return DurinCodeGen::EPropertyGenFlags::Int64; }
			}
			switch (Type.BitWidth) { case 8: return DurinCodeGen::EPropertyGenFlags::UInt8;
			case 16: return DurinCodeGen::EPropertyGenFlags::UInt16;
			case 32: return DurinCodeGen::EPropertyGenFlags::UInt32;
			default: return DurinCodeGen::EPropertyGenFlags::UInt64; }
		case EKind::Enum: return DurinCodeGen::EPropertyGenFlags::Enum;
		case EKind::String: return DurinCodeGen::EPropertyGenFlags::String;
		case EKind::Name: return DurinCodeGen::EPropertyGenFlags::Name;
		case EKind::Guid: return DurinCodeGen::EPropertyGenFlags::Guid;
		case EKind::WeakObject:
		case EKind::Object: return DurinCodeGen::EPropertyGenFlags::Object;
		case EKind::SoftObject: return DurinCodeGen::EPropertyGenFlags::SoftObject;
		case EKind::Struct: return DurinCodeGen::EPropertyGenFlags::Struct;
		case EKind::Array: return DurinCodeGen::EPropertyGenFlags::Array;
		case EKind::Map: return DurinCodeGen::EPropertyGenFlags::Map;
		case EKind::Bytes: return DurinCodeGen::EPropertyGenFlags::Blob;
		case EKind::BulkData: return DurinCodeGen::EPropertyGenFlags::BulkData;
		case EKind::FixedArray: break;
		}
		return DurinCodeGen::EPropertyGenFlags::None;
	}
}
