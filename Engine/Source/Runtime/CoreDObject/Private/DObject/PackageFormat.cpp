#include "DObject/AssetManagementSerialization.h"
#include "DObject/PackageContainer.h"
#include "PackageFormatInternal.h"
#include "DObject/PackageFormat.h"

#include "DObject/CanonicalMapKey.h"
#include "Serialization/BinaryFormat.h"

namespace Durin::ObjectPackage
{
	using namespace Private;
	namespace
	{
		struct FFrozenPackage
		{
			const FLinkerTables* Source = nullptr;
			std::vector<std::string> Names;
			std::vector<FCustomVersion> CustomVersions;
			std::vector<uint32> ImportOrder;
			std::vector<uint32> ExportOrder;
			std::vector<uint32> ImportRemap;
			std::vector<uint32> ExportRemap;
			std::vector<std::string> ExportPaths;
		};

		auto Fail(FPackageWriterResult* Diagnostic, EPackageWriterFailure Failure,
			EPackageWriterReason Reason, std::string Path = {},
			std::string Message = {}, std::string Subject = {}) -> bool
		{
			if (Diagnostic) *Diagnostic = {Failure, std::move(Path), Reason, std::move(Message), std::move(Subject)};
			return false;
		}

		auto AddName(std::vector<std::string>& Names, std::string_view Name,
			FPackageWriterResult* Diagnostic, std::string_view Path, bool bNullable = false) -> bool
		{
			if (Name.empty())
				return bNullable || Fail(Diagnostic, EPackageWriterFailure::InvalidInput,
					EPackageWriterReason::RequiredNameEmpty, std::string(Path));
			if (Name.size() > DastMaximumStringBytes)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::NameLimit, std::string(Path));
			if (!IsValidUtf8(Name))
				return Fail(Diagnostic, EPackageWriterFailure::InvalidUtf8,
					EPackageWriterReason::InvalidNameUtf8, std::string(Path));
			Names.emplace_back(Name);
			return true;
		}

		auto FindNameId(const FFrozenPackage& Frozen, std::string_view Name) -> uint32
		{
			if (Name.empty()) return 0;
			const auto It = std::lower_bound(Frozen.Names.begin(), Frozen.Names.end(), Name, BytewiseLess);
			return It == Frozen.Names.end() || *It != Name ? 0 : static_cast<uint32>(It - Frozen.Names.begin() + 1);
		}

		auto ResolveExportPaths(const FLinkerTables& Linker,
			std::vector<std::string>& Out, FPackageWriterResult* Diagnostic) -> bool
		{
			Out.resize(Linker.Exports.size());
			for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
			{
				FPackageIndex PackageIndex;
				if (!FPackageIndex::TryExport(Index, PackageIndex))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex,
						EPackageWriterReason::UnresolvedTablePath, "Exports[" + std::to_string(Index) + "]");
				const auto Result = Linker.TryResolvePath(PackageIndex, Out[Index]);
				if (!Result || Out[Index].empty())
					return Fail(Diagnostic,
						!Result && Result.error().Code == ELinkerError::OuterCycle
							? EPackageWriterFailure::InvalidTopology : EPackageWriterFailure::InvalidIndex,
						EPackageWriterReason::UnresolvedTablePath,
						"Exports[" + std::to_string(Index) + "]", Result ? std::string{} : ToString(Result.error()));
			}
			return true;
		}

		auto RemapIndex(const FFrozenPackage& Frozen, FPackageIndex Index, FPackageIndex& Out,
			FPackageWriterResult* Diagnostic, std::string_view Path) -> bool
		{
			if (Index.IsNull()) { Out = {}; return true; }
			if (Index.IsImport())
			{
				if (Index.GetTableIndex() >= Frozen.ImportRemap.size())
					return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex,
						EPackageWriterReason::ImportIndex, std::string(Path));
				return FPackageIndex::TryImport(Frozen.ImportRemap[Index.GetTableIndex()], Out);
			}
			if (Index.GetTableIndex() >= Frozen.ExportRemap.size())
				return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex,
					EPackageWriterReason::ExportIndex, std::string(Path));
			return FPackageIndex::TryExport(Frozen.ExportRemap[Index.GetTableIndex()], Out);
		}

		auto AlignPayload(FByteBuffer& Bytes, uint32 Alignment,
			FPackageWriterResult* Diagnostic, std::string_view Path) -> bool
		{
			const uint64 Current = Bytes.size();
			const uint64 Mask = Alignment - 1;
			if (Current > std::numeric_limits<uint64>::max() - Mask)
				return Fail(Diagnostic, EPackageWriterFailure::ArithmeticOverflow,
					EPackageWriterReason::BulkAlignmentOverflow, std::string(Path));
			const uint64 Aligned = (Current + Mask) & ~Mask;
			if (Aligned > DastMaximumBulkBytes)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::BulkPaddingLimit, std::string(Path));
			Bytes.resize(static_cast<size_t>(Aligned), std::byte{0});
			return true;
		}

		auto CollectTaggedType(FFrozenPackage& Frozen, FPropertyTypeName Type, FPackageWriterResult* Diagnostic) -> bool
		{
			if (!Type.GetQualifiedName().empty()
				&& !AddName(Frozen.Names, Type.GetQualifiedName(), Diagnostic, "Type")) return false;
			for (auto Child : Type.GetParameters())
				if (!CollectTaggedType(Frozen, Child, Diagnostic)) return false;
			return true;
		}

		auto CollectTag(FFrozenPackage& Frozen, const FPropertyTag& Tag, FPackageWriterResult* Diagnostic) -> bool
		{
			if (Tag.Type.IsEmpty())
				return Fail(Diagnostic, EPackageWriterFailure::InvalidType, EPackageWriterReason::MissingType, Tag.FieldName);
			return AddName(Frozen.Names, Tag.DeclaringType, Diagnostic, "DeclaringType")
				&& AddName(Frozen.Names, Tag.FieldName, Diagnostic, "FieldName")
				&& CollectTaggedType(Frozen, Tag.Type, Diagnostic);
		}

		auto WriteTaggedType(FBinaryWriter& Writer, const FFrozenPackage& Frozen, FPropertyTypeName Type) -> void
		{
			const auto Kind = Type.GetKind();
			const auto Count = Type.GetParameterCount();
			Writer.WriteU8(static_cast<uint8>((Count << 6) | (static_cast<uint8>(Kind) + 1)));
			if (HasTypeName(Kind)) Writer.WriteVarUInt(FindNameId(Frozen, Type.GetQualifiedName()));
			if (HasTypeNumber(Kind)) Writer.WriteVarUInt(Type.GetNumericParameter());
			for (auto Child : Type.GetParameters()) WriteTaggedType(Writer, Frozen, Child);
		}

		struct FDependencyWriter
		{
			FDependencyPath Path;
			uint64& Remaining;
			std::set<FExportDependency> Uses;
		};

		auto WriteTag(FBinaryWriter& Writer, const FFrozenPackage& Frozen, const FPropertyTag& Tag,
			FDependencyWriter& Dependencies, uint32 Depth) -> void
		{
			const uint32 Owner = FindNameId(Frozen, Tag.DeclaringType);
			const uint32 Name = FindNameId(Frozen, Tag.FieldName);
			Dependencies.Path.Field(Depth, Tag, Owner, Name);
			Writer.WriteVarUInt(Owner);
			Writer.WriteVarUInt(Name);
			WriteTaggedType(Writer, Frozen, Tag.Type);
		}

		auto CollectValueNames(FFrozenPackage& Frozen, FPropertyTypeName Type, const FSerializedValue& Value,
			uint32 Depth, FPackageWriterResult* Diagnostic) -> bool
		{
			if (Depth > DastMaximumValueDepth)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::ValueDepth);
			switch (Type.GetKind())
			{
			case EValueKind::Name:
			case EValueKind::SoftReference:
				return AddName(Frozen.Names, Value.Text, Diagnostic, "Values", Type.GetKind() == EValueKind::SoftReference);
			case EValueKind::Struct:
			{
				for (const auto& Tag : Value.Properties)
				{
					if (!CollectTag(Frozen, Tag, Diagnostic)) return false;
					if (!CollectValueNames(Frozen, Tag.Type, Tag.Value, Depth + 1, Diagnostic)) return false;
				}
				break;
			}
			case EValueKind::Array:
			case EValueKind::FixedArray:
			case EValueKind::Map:
				for (size_t Index = 0; Index < Value.Elements.size(); ++Index)
					if (!CollectValueNames(Frozen, Type.GetParameters()[Index % Type.GetParameters().size()],
						Value.Elements[Index], Depth + 1, Diagnostic)) return false;
				break;
			default: break;
			}
			return true;
		}

		auto WriteValue(FBinaryWriter& Writer, const FFrozenPackage& Frozen, FPropertyTypeName Type,
			const FSerializedValue& Value, FByteBuffer& External, FDependencyWriter& Collected,
			const std::string& Path, uint32 Depth, FPackageWriterResult* Diagnostic,
			bool bAllowBaseline = false, bool bAllowTypeDefault = false) -> bool
		{
			if ((Type.GetKind() == EValueKind::Struct && !Value.Elements.empty())
				|| (Type.GetKind() != EValueKind::Struct && !Value.Properties.empty()))
				return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::StructDescriptor, Path);
			if (uint8(Value.Baseline) > uint8(EArchiveStructBaseline::TypeDefault)
				|| (Value.Baseline != EArchiveStructBaseline::Complete && Type.GetKind() != EValueKind::Struct)
				|| (Value.Baseline == EArchiveStructBaseline::Parent && !bAllowBaseline)
				|| (Value.Baseline == EArchiveStructBaseline::TypeDefault && !bAllowTypeDefault))
				return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
					EPackageWriterReason::InvalidStructBaseline, Path);
			if (Depth > DastMaximumValueDepth)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::ValueDepth, Path);
			switch (Type.GetKind())
			{
			case EValueKind::Bool: Writer.WriteU8(Value.Bool ? 1 : 0); break;
			case EValueKind::Guid: Writer.WriteGuid(Value.Guid); break;
			case EValueKind::F64: Writer.WriteU64(CanonicalFloat64(Value.FloatingBits)); break;
			case EValueKind::I8: case EValueKind::I16: case EValueKind::I32: case EValueKind::I64:
				if (!SignedFits(Type.GetKind(), Value.Signed))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::SignedRange, Path);
				Writer.WriteVarInt(Value.Signed);
				break;
			case EValueKind::U8: case EValueKind::U16: case EValueKind::U32: case EValueKind::U64:
				if (!UnsignedFits(Type.GetKind(), Value.Unsigned))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::UnsignedRange, Path);
				Writer.WriteVarUInt(Value.Unsigned);
				break;
			case EValueKind::F32:
				if (Value.FloatingBits > std::numeric_limits<uint32>::max())
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::Float32Width, Path);
				Writer.WriteU32(CanonicalFloat32(static_cast<uint32>(Value.FloatingBits)));
				break;
			case EValueKind::Enum:
			{
				const EValueKind Storage = static_cast<EValueKind>(Type.GetNumericParameter());
				if ((Storage >= EValueKind::I8 && Storage <= EValueKind::I64 && !SignedFits(Storage, Value.Signed))
					|| (Storage >= EValueKind::U8 && Storage <= EValueKind::U64 && !UnsignedFits(Storage, Value.Unsigned)))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::EnumRange, Path);
				if (Storage >= EValueKind::I8 && Storage <= EValueKind::I64) Writer.WriteVarInt(Value.Signed);
				else Writer.WriteVarUInt(Value.Unsigned);
				break;
			}
			case EValueKind::String:
				if (Value.Text.size() > DastMaximumStringBytes || !IsValidUtf8(Value.Text))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::InvalidString, Path);
				Writer.WriteString(Value.Text);
				break;
			case EValueKind::SoftReference:
			{
				FSoftObjectPath ObjectPath;
				if (!Value.Text.empty() && !FSoftObjectPath::TryCreate(Value.Text, ObjectPath))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::InvalidSoftPath, Path);
				Writer.WriteVarUInt(FindNameId(Frozen, Value.Text));
				break;
			}
			case EValueKind::Name:
				Writer.WriteVarUInt(FindNameId(Frozen, Value.Text));
				Writer.WriteVarUInt(Value.NameNumber);
				break;
			case EValueKind::HardReference:
			{
				FPackageIndex Index;
				if (!RemapIndex(Frozen, Value.Reference, Index, Diagnostic, Path)) return false;
				if (Collected.Path.SetTarget(Index) && Collected.Uses.insert(Collected.Path.Use).second)
				{
					if (!Collected.Remaining)
						return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::TableLimit, "Dependencies");
					--Collected.Remaining;
				}
				Writer.WriteVarInt(Index.ToRaw());
				break;
			}
			case EValueKind::Intrinsic:
			{
				const auto Layout = Type.GetNumericParameter();
				const uint64 Count = Layout == 1 ? 2 : Layout == 2 ? 3
					: (Layout == 3 || Layout == 4 || Layout == 6) ? 4
					: Layout == 5 ? 10 : 0;
				if (Value.ComponentBits.size() != Count)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::IntrinsicComponentCount, Path);
				Writer.WriteVarUInt(Count);
				for (uint64 Bits : Value.ComponentBits)
					if (Layout == 6) Writer.WriteU32(CanonicalFloat32(static_cast<uint32>(Bits)));
					else Writer.WriteU64(CanonicalFloat64(Bits));
				break;
			}
			case EValueKind::Struct:
			{
				if (Value.Properties.size() > DastMaximumTableEntries)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::TableLimit, Path);
				Writer.WriteU8(uint8(Value.Baseline));
				Writer.WriteVarUInt(Value.Properties.size());
				const FPropertyTag* Previous = nullptr;
				for (const auto* Tag : SortedProperties(Value.Properties))
				{
					if (Tag->Provenance > EPropertyProvenance::Forced || Tag->DeclaringType != Type.GetQualifiedName())
						return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::StructDescriptor, Path);
					if (Previous && Previous->FieldName == Tag->FieldName)
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity, EPackageWriterReason::DuplicateStructField, Path);
					Previous = Tag;
					WriteTag(Writer, Frozen, *Tag, Collected, Depth + 1);
					Writer.WriteU8(static_cast<uint8>(Tag->Provenance) | (Tag->bNative ? 0x80 : 0));
					const bool bInherited = Value.Baseline != EArchiveStructBaseline::Complete
						&& Tag->Provenance != EPropertyProvenance::Forced;
					if (!WriteValue(Writer, Frozen, Tag->Type, Tag->Value, External, Collected, Path + "." + Tag->FieldName,
						Depth + 1, Diagnostic, bInherited, bAllowTypeDefault && bInherited)) return false;
				}
				break;
			}
			case EValueKind::FixedArray:
			case EValueKind::Array:
			case EValueKind::Map:
			{
				const FContainerLayout Layout(Type);
				const auto Count = Layout.Count(Value);
				if (!Count)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::ContainerShape, Path);
				if (Type.GetKind() == EValueKind::FixedArray && *Count != Type.GetNumericParameter())
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::FixedArrayCount, Path);
				const bool Map = Type.GetKind() == EValueKind::Map;
				if (*Count > DastMaximumContainerElements)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
						Map ? EPackageWriterReason::MapCount : EPackageWriterReason::ArrayLimit, Path);
				const auto Types = Type.GetParameters();
				FSerializedValue Scalar;
				struct FEntry { size_t Index, Offset, Size; };
				std::vector<FEntry> Entries;
				FCanonicalMapKeyWriter Keys;
				auto Token = [&](const FEntry& Entry) { return Keys.GetBytes().subspan(Entry.Offset, Entry.Size); };
				if (Map)
				{
					Entries.reserve(*Count);
					for (size_t Index = 0; Index < *Count; ++Index)
					{
						const size_t Offset = Keys.GetBytes().size();
						if (auto Result = AppendCanonicalMapKey(Types[0], Layout.At(Value, Index, 0, Scalar), Keys); !Result)
							return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::CanonicalKeyRejected, Path, ToString(Result.error()));
						Entries.push_back({Index, Offset, Keys.GetBytes().size() - Offset});
					}
					auto Less = [&](const FEntry& A, const FEntry& B) { return CompareKeyTokens(Token(A), Token(B)) < 0; };
					if (!std::ranges::is_sorted(Entries, Less)) std::ranges::sort(Entries, Less);
				}
				Writer.WriteVarUInt(*Count);
				for (size_t Position = 0; Position < *Count; ++Position)
				{
					if (Map && Position && std::ranges::equal(Token(Entries[Position - 1]), Token(Entries[Position])))
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity, EPackageWriterReason::DuplicateMapKey, Path);
					const size_t Index = Map ? Entries[Position].Index : Position;
					auto WriteChild = [&](size_t Side, const std::string& ChildPath) {
						if (!Layout.IsPacked()) Collected.Path.Element(Depth + 1, Map, Side);
						return WriteValue(Writer, Frozen, Types[Side], Layout.At(Value, Index, Side, Scalar),
							External, Collected, ChildPath, Depth + 1, Diagnostic, false, bAllowTypeDefault && (!Map || Side == 1));
					};
					if (Layout.IsPacked())
					{
						if (!WriteChild(0, Path) || (Map && !WriteChild(1, Path))) return false;
					}
					else
					{
						const auto EntryPath = Path + "[" + std::to_string(Position) + "]";
						if (Map)
						{
							if (!WriteChild(0, EntryPath + ".Key") || !WriteChild(1, EntryPath + ".Value")) return false;
						}
						else if (!WriteChild(0, EntryPath)) return false;
					}
				}
				break;
			}
			case EValueKind::Bytes:
				if (Value.Bytes.size() > DastMaximumPackageBytes)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
						EPackageWriterReason::BlobLimit, Path);
				Writer.WriteVarUInt(Value.Bytes.size()); Writer.WriteBytes(Value.Bytes);
				break;
			case EValueKind::Byte:
				if (Value.Unsigned > 255) return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
					EPackageWriterReason::ByteRange, Path);
				Writer.WriteU8(static_cast<uint8>(Value.Unsigned));
				break;
			case EValueKind::BulkData:
			{
				if (!Value.bBulkPayloadAvailable)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidBulkData, EPackageWriterReason::MissingBulkPayload, Path);
				const uint64 Size = Value.Bytes.size();
				if ((Value.BulkStorage != EBulkStorageKind::Inline && Value.BulkStorage != EBulkStorageKind::External)
					|| !Value.BulkElementSize || !Value.BulkAlignment || Value.BulkAlignment > 4096
					|| (Value.BulkAlignment & (Value.BulkAlignment - 1)) != 0
					|| Size > DastMaximumBulkBytes || Size % Value.BulkElementSize != 0)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidBulkData, EPackageWriterReason::InvalidBulkDescriptor, Path);
				Writer.WriteU8(static_cast<uint8>(Value.BulkStorage));
				Writer.WriteU64(Size);
				Writer.WriteU32(Value.BulkElementSize);
				Writer.WriteU32(Value.BulkAlignment);
				Writer.WriteHash128(FXxHash128::HashBuffer(Value.Bytes));
				if (Value.BulkStorage == EBulkStorageKind::Inline)
					Writer.WriteBytes(Value.Bytes);
				else
				{
					if (!AlignPayload(External, Value.BulkAlignment, Diagnostic, Path)) return false;
					if (Size > DastMaximumBulkBytes - External.size())
						return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::BulkSegmentLimit, Path);
					Writer.WriteU64(External.size());
					External.insert(External.end(), Value.Bytes.begin(), Value.Bytes.end());
				}
				break;
			}
			}
			return !Writer.HasError() || Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
				EPackageWriterReason::ValueSectionLimit, Path);
		}

		auto Freeze(const FLinkerTables& Linker, FFrozenPackage& Out,
			FPackageWriterResult* Diagnostic) -> bool
		{
			FFrozenPackage Frozen;
			Frozen.Source = &Linker;
			if (Linker.Imports.size() > DastMaximumTableEntries
				|| Linker.Exports.size() > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::TableLimit);

			if (!Linker.Metadata.PackagePath.IsValid()
					|| !AddName(Frozen.Names, Linker.Metadata.PackagePath.ToString(), Diagnostic,
						"Metadata.PackagePath")) return false;
				for (const FPackageMetadata::FTopLevelAsset& Asset : Linker.Metadata.TopLevelAssets)
				{
					if (!Asset.Export.IsExport() || Asset.Export.GetTableIndex() >= Linker.Exports.size()
						|| !Asset.AssetPath.IsValid()
						|| Asset.AssetPath.GetPackagePath().GetView() != Linker.Metadata.PackagePath.GetView()
						|| Asset.AssetClassName.empty() || !Asset.AssetBundleData.IsValid())
					{
						return Fail(Diagnostic, EPackageWriterFailure::InvalidTopology,
							EPackageWriterReason::InvalidTopLevelAsset, "Metadata.TopLevelAssets");
					}
					const FPackageExport& Export = Linker.Exports[Asset.Export.GetTableIndex()];
					if (!Export.Outer.IsNull() || Export.ObjectName != Asset.AssetPath.GetAssetName()
						|| Export.ClassName != Asset.AssetClassName)
					{
						return Fail(Diagnostic, EPackageWriterFailure::InvalidTopology,
							EPackageWriterReason::TopLevelExportMismatch,
							Asset.AssetPath.ToString());
					}
					if (Asset.RedirectDestination.IsPackage())
						return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
							EPackageWriterReason::InvalidSoftPath, "Metadata.TopLevelAssets.RedirectDestination");
					if (!AddName(Frozen.Names, Asset.AssetPath.ToString(), Diagnostic, "Metadata.TopLevelAssets.AssetPath")
						|| !AddName(Frozen.Names, Asset.AssetClassName, Diagnostic, "Metadata.TopLevelAssets.ClassName")
						|| !AddName(Frozen.Names, Asset.RedirectDestination.ToString(), Diagnostic,
							"Metadata.TopLevelAssets.RedirectDestination", !Asset.RedirectDestination.IsValid())) return false;
				}
				for (const FPackagePath& Path : Linker.Metadata.HardPackageDependencies)
					if (!Path.IsValid() || !AddName(Frozen.Names, Path.ToString(), Diagnostic,
						"Metadata.HardPackageDependencies")) return false;
			for (const FPackagePath& Path : Linker.Metadata.SoftPackageDependencies)
				if (!Path.IsValid() || !AddName(Frozen.Names, Path.ToString(), Diagnostic,
					"Metadata.SoftPackageDependencies")) return false;
			for (const std::string& Name : Linker.Metadata.SearchableNames)
				if (!AddName(Frozen.Names, Name, Diagnostic, "Metadata.SearchableNames")) return false;
			for (const FPackagePath& Path : Linker.Metadata.BuildPackageDependencies)
				if (!Path.IsValid() || !AddName(Frozen.Names, Path.ToString(), Diagnostic,
					"Metadata.BuildPackageDependencies")) return false;

			// Imports have no outer. Sort by their serialized bytes already in the name table.
			const size_t ImportStart = Frozen.Names.size();
			for (size_t Index = 0; Index < Linker.Imports.size(); ++Index)
			{
				const FPackageImport& Import = Linker.Imports[Index];
				if (!Import.Outer.IsNull())
				{
					std::string Ignored;
					const auto Outer = Linker.TryResolvePath(Import.Outer, Ignored);
					return Fail(Diagnostic, !Outer && Outer.error().Code != ELinkerError::OuterCycle
						? EPackageWriterFailure::InvalidIndex : EPackageWriterFailure::InvalidTopology,
						EPackageWriterReason::UnresolvedTablePath, "Imports[" + std::to_string(Index) + "]",
						Outer ? std::string{} : ToString(Outer.error()));
				}
				if (!Import.ObjectPath.IsValid() || Import.ObjectPath.IsPackage())
					return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex, EPackageWriterReason::UnresolvedTablePath,
						"Imports[" + std::to_string(Index) + "]");
				if (!AddName(Frozen.Names, Import.ObjectPath.ToString(), Diagnostic, "Imports.ObjectPath")) return false;
			}
			Frozen.ImportOrder.resize(Linker.Imports.size());
			std::iota(Frozen.ImportOrder.begin(), Frozen.ImportOrder.end(), 0u);
			const auto ImportPath = [&](uint32 Index) -> const std::string& { return Frozen.Names[ImportStart + Index]; };
			std::ranges::sort(Frozen.ImportOrder, BytewiseLess, ImportPath);
			Frozen.ImportRemap.resize(Linker.Imports.size());
			for (uint32 Index = 0; Index < Frozen.ImportOrder.size(); ++Index)
			{
				const uint32 OldIndex = Frozen.ImportOrder[Index];
				if (Index && ImportPath(Frozen.ImportOrder[Index - 1]) == ImportPath(OldIndex))
					return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
						EPackageWriterReason::DuplicateImport, ImportPath(OldIndex));
				Frozen.ImportRemap[OldIndex] = Index;
			}
			for (const FPackageImport& Import : Linker.Imports)
				if (!AddName(Frozen.Names, Import.ClassName, Diagnostic, "Imports.ClassName", true)) return false;

			if (!ResolveExportPaths(Linker, Frozen.ExportPaths, Diagnostic)) return false;
			for (const FPackageExport& Export : Linker.Exports)
				if (!AddName(Frozen.Names, Export.ObjectName, Diagnostic, "Exports.ObjectName")
					|| !AddName(Frozen.Names, Export.ClassName, Diagnostic, "Exports.ClassName")) return false;

			Frozen.ExportOrder.resize(Linker.Exports.size());
			std::iota(Frozen.ExportOrder.begin(), Frozen.ExportOrder.end(), 0u);
			std::ranges::sort(Frozen.ExportOrder, [&](uint32 Left, uint32 Right)
			{ return BytewiseLess(Frozen.ExportPaths[Left], Frozen.ExportPaths[Right]); });
			Frozen.ExportRemap.resize(Linker.Exports.size());
			for (uint32 NewIndex = 0; NewIndex < Frozen.ExportOrder.size(); ++NewIndex)
				Frozen.ExportRemap[Frozen.ExportOrder[NewIndex]] = NewIndex;
			for (size_t Index = 1; Index < Frozen.ExportOrder.size(); ++Index)
				if (Frozen.ExportPaths[Frozen.ExportOrder[Index - 1]] == Frozen.ExportPaths[Frozen.ExportOrder[Index]])
					return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
						EPackageWriterReason::DuplicateExport, Frozen.ExportPaths[Frozen.ExportOrder[Index]]);
			{
				std::unordered_set<uint32> RecordedExports;
				std::unordered_set<FTopLevelAssetPath> RecordedPaths;
				for (const FPackageMetadata::FTopLevelAsset& Asset : Linker.Metadata.TopLevelAssets)
				{
					if (!RecordedExports.insert(Asset.Export.GetTableIndex()).second
						|| !RecordedPaths.insert(Asset.AssetPath).second)
					{
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
							EPackageWriterReason::DuplicateTopLevelAsset, Asset.AssetPath.ToString());
					}
				}
				for (uint32 ExportIndex = 0; ExportIndex < Linker.Exports.size(); ++ExportIndex)
					if (Linker.Exports[ExportIndex].Outer.IsNull()
						&& !RecordedExports.contains(ExportIndex))
					{
						return Fail(Diagnostic, EPackageWriterFailure::InvalidTopology,
							EPackageWriterReason::MissingTopLevelAsset,
							Linker.Exports[ExportIndex].ObjectName);
					}
			}

			if (Linker.Metadata.CustomVersions.size() > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::CustomVersionLimit, "CustomVersions");
			Frozen.CustomVersions = Linker.Metadata.CustomVersions;
			for (const auto& Version : Frozen.CustomVersions)
				if (!Version.Guid.IsValid() || Version.Version < 0)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
						EPackageWriterReason::InvalidCustomVersion, "CustomVersions");
			std::ranges::sort(Frozen.CustomVersions, [](const FCustomVersion& A, const FCustomVersion& B)
			{ return std::tie(A.Guid.A, A.Guid.B, A.Guid.C, A.Guid.D)
				< std::tie(B.Guid.A, B.Guid.B, B.Guid.C, B.Guid.D); });
			for (size_t Index = 1; Index < Frozen.CustomVersions.size(); ++Index)
				if (Frozen.CustomVersions[Index - 1].Guid == Frozen.CustomVersions[Index].Guid)
					return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
						EPackageWriterReason::DuplicateCustomVersion, "CustomVersions");

			for (const FPackageExport& Export : Linker.Exports)
			{
				if (Export.Properties.size() > DastMaximumTableEntries)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::TableLimit);
				for (const FPropertyTag& Property : Export.Properties)
				{
					if (!CollectTag(Frozen, Property, Diagnostic)) return false;
					if (!CollectValueNames(Frozen, Property.Type, Property.Value, 0, Diagnostic)) return false;
				}
			}
			std::ranges::sort(Frozen.Names, BytewiseLess);
			Frozen.Names.erase(std::unique(Frozen.Names.begin(), Frozen.Names.end()), Frozen.Names.end());
			if (Frozen.Names.size() > DastMaximumTableEntries)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
					EPackageWriterReason::NameTableLimit);

			Out = std::move(Frozen);
			return true;
		}

		auto WriteExports(const FFrozenPackage& Frozen, FBinaryWriter& Writer, FPackageFileSummary& Summary,
			FByteBuffer& External, FPackageWriterResult* Diagnostic) -> bool
		{
			Summary.bCooked = Frozen.Source->Metadata.Summary.bCooked;
			Summary.ExportOffset = static_cast<uint32>(Writer.Tell());
			FBinaryWriter Dependencies({DastMaximumPackageBytes, DastMaximumStringBytes});
			FBinaryWriter Values({DastMaximumPackageBytes, DastMaximumStringBytes});
			uint64 Remaining = DastMaximumTableEntries;
			for (uint32 NewExport = 0; NewExport < Frozen.ExportOrder.size(); ++NewExport)
			{
				const uint32 OldExport = Frozen.ExportOrder[NewExport];
				const auto& Export = Frozen.Source->Exports[OldExport];
				Writer.WriteVarUInt(FindNameId(Frozen, Export.ObjectName));
				Writer.WriteVarUInt(FindNameId(Frozen, Export.ClassName));
				FPackageIndex Outer;
				if (!RemapIndex(Frozen, Export.Outer, Outer, Diagnostic, "Exports.Outer")) return false;
				Writer.WriteVarInt(Outer.ToRaw());
				Writer.WriteU32(static_cast<uint32>(Export.ObjectFlags & PackageLoadFlags));
				Writer.WriteU8(Export.bUseClassDefaults ? 1 : 0);
				Writer.WriteU32(static_cast<uint32>(Dependencies.Tell()));
				const auto Start = static_cast<uint32>(Values.Tell());
				Writer.WriteU32(Start);
				FDependencyWriter Collected{{Summary.bCooked, NewExport}, Remaining};
				const auto Properties = SortedProperties(Export.Properties);
				const size_t NativeCount = static_cast<size_t>(std::ranges::count_if(Properties, [](auto* Tag) { return Tag->bNative; }));
				for (bool Native : {false, true})
				{
					Values.WriteVarUInt(Native ? NativeCount : Properties.size() - NativeCount);
					for (size_t PropertyIndex = 0; PropertyIndex < Properties.size(); ++PropertyIndex)
					{
						const FPropertyTag& Property = *Properties[PropertyIndex];
						if (Property.bNative != Native) continue;
						const std::string Path = Frozen.ExportPaths[OldExport] + "."
							+ Property.DeclaringType + "." + Property.FieldName;
						if (Property.Provenance > EPropertyProvenance::Forced)
							return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::InvalidProvenance, Path);
						if (PropertyIndex != 0 && Properties[PropertyIndex - 1]->DeclaringType == Property.DeclaringType
							&& Properties[PropertyIndex - 1]->FieldName == Property.FieldName)
							return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
								EPackageWriterReason::DuplicateProperty, Path);
						WriteTag(Values, Frozen, Property, Collected, 0);
						Values.WriteU8(static_cast<uint8>(Property.Provenance));
						const bool bAllowDefaults = Export.bUseClassDefaults && Property.Provenance != EPropertyProvenance::Forced;
						if (!WriteValue(Values, Frozen, Property.Type, Property.Value, External, Collected,
							Path, 0, Diagnostic, bAllowDefaults, bAllowDefaults)) return false;
					}
					if (Values.HasError())
						return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::PackageLimit);
					if (!Native) Writer.WriteU32(static_cast<uint32>(Values.Tell() - Start));
				}
				Writer.WriteHash128(FXxHash128::HashBuffer(FByteView(Values.GetBytes()).subspan(Start)));

				const auto& Uses = Collected.Uses;
				if (Summary.bCooked)
				{
					// Current serializers only require identities. Outer is structural.
					Dependencies.WriteVarUInt(0);
					Dependencies.WriteVarUInt(Uses.size());
					Dependencies.WriteVarUInt(0);
					Dependencies.WriteVarUInt(0);
				}
				else Dependencies.WriteVarUInt(Uses.size());
				for (const auto& Use : Uses)
				{
					Dependencies.WriteVarInt(Use.Target.ToRaw());
					if (Summary.bCooked) continue;
					Dependencies.WriteVarUInt(Use.Route.size());
					for (const auto& Step : Use.Route)
					{
						Dependencies.WriteU8(static_cast<uint8>(Step.Kind));
						if (Step.Type.IsEmpty()) continue;
						Dependencies.WriteVarUInt(Step.Owner);
						Dependencies.WriteVarUInt(Step.Name);
						WriteTaggedType(Dependencies, Frozen, Step.Type);
					}
				}
			}
			if (Dependencies.HasError())
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::PackageLimit);
			Summary.DependencyOffset = static_cast<uint32>(Writer.Tell());
			Writer.WriteBytes(Dependencies.GetBytes());
			Summary.ValuesOffset = static_cast<uint32>(Writer.Tell());
			Writer.WriteBytes(Values.GetBytes());
			return true;
		}

		auto EncodePackage(const FFrozenPackage& Frozen, FByteBuffer& Main,
			FByteBuffer& External, FPackageWriterResult* Diagnostic, FPackageMetadata* Registry) -> bool
		{
			FBinaryWriter Writer({DastMaximumPackageBytes, DastMaximumStringBytes});
			Writer.WriteBytes(std::array<std::byte, FPackageFileSummary::SerializedSize>{});
			FPackageFileSummary Summary;
			Summary.ExportCount = static_cast<uint32>(Frozen.ExportOrder.size());
			Summary.PackageFlags = Frozen.Source->Metadata.Summary.PackageFlags;
			Writer.WriteVarUInt(Frozen.Names.size());
			for (const auto& Name : Frozen.Names) Writer.WriteString(Name);
			Summary.AssetRegistryDataOffset = static_cast<uint32>(Writer.Tell());

			auto WriteVersions = [&](FBinaryWriter& Destination) {
				Destination.WriteVarUInt(Frozen.CustomVersions.size());
				for (const FCustomVersion& Version : Frozen.CustomVersions)
				{
					Destination.WriteGuid(Version.Guid); Destination.WriteU32(static_cast<uint32>(Version.Version));
					// The reserved capability byte is always zero.
					Destination.WriteU8(0);
				}
			};

			const auto& Metadata = Frozen.Source->Metadata;
			if (Registry)
			{
				Registry->PackagePath = Metadata.PackagePath;
				Registry->TopLevelAssets.reserve(Metadata.TopLevelAssets.size());
			}
			{
				std::vector<const FPackageMetadata::FTopLevelAsset*> Assets;
				for (const FPackageMetadata::FTopLevelAsset& Asset : Metadata.TopLevelAssets)
					Assets.push_back(&Asset);
				std::ranges::sort(Assets, [](const auto* Left, const auto* Right) {
					// All assets share the exact package prefix. DAST orders the remaining bytes.
					return BytewiseLess(Left->AssetPath.GetAssetName(), Right->AssetPath.GetAssetName());
				});
				Writer.WriteVarUInt(Assets.size());
				for (const FPackageMetadata::FTopLevelAsset* Asset : Assets)
				{
					FPackageIndex Export;
					if (!RemapIndex(Frozen, Asset->Export, Export, Diagnostic,
						"Metadata.TopLevelAssets.Export") || !Export.IsExport()) return false;
					Writer.WriteVarUInt(static_cast<uint64>(Export.ToRaw()));
					Writer.WriteVarUInt(FindNameId(Frozen, Asset->AssetPath.ToString()));
					Writer.WriteVarUInt(FindNameId(Frozen, Asset->AssetClassName));
					Writer.WriteVarUInt(FindNameId(Frozen, Asset->RedirectDestination.ToString()));

					if (!WriteAssetManagementMetadata(Writer, Asset->PrimaryAssetId, Asset->AssetBundleData)
						|| !WriteAssetRegistryTags(Writer, Asset->TagsAndValues))
						return Fail(Diagnostic, EPackageWriterFailure::InvalidValue,
							EPackageWriterReason::InvalidTopLevelAsset, "Registry.ManagementMetadata");
					if (Registry)
					{
						auto& Saved = Registry->TopLevelAssets.emplace_back(*Asset);
						Saved.Export = Export;
						if (!Saved.PrimaryAssetId.IsValid()) Saved.PrimaryAssetId = {};
					}
				}
			}
			// Name IDs encode byte order. Keep the typed source alongside each ID so
			// the file and the optional projection share the same sort and deduplication.
			auto WriteList = [&]<typename T>(std::vector<T> FPackageMetadata::* Field)
			{
				const auto& Values = Metadata.*Field;
				using FEntry = std::pair<uint32, const T*>;
				std::vector<FEntry> Entries;
				Entries.reserve(Values.size());
				for (const T& Value : Values)
				{
					if constexpr (std::is_same_v<T, FPackagePath>)
						Entries.emplace_back(FindNameId(Frozen, Value.GetView()), &Value);
					else
						Entries.emplace_back(FindNameId(Frozen, Value), &Value);
				}
				std::ranges::sort(Entries, {}, &FEntry::first);
				const auto Tail = std::ranges::unique(Entries, {}, &FEntry::first);
				Entries.erase(Tail.begin(), Tail.end());
				Writer.WriteVarUInt(Entries.size());
				if (Registry) (Registry->*Field).reserve(Entries.size());
				for (const auto& [Id, Value] : Entries)
				{
					Writer.WriteVarUInt(Id);
					if (Registry) (Registry->*Field).push_back(*Value);
				}
			};
			WriteList(&FPackageMetadata::HardPackageDependencies);
			WriteList(&FPackageMetadata::SoftPackageDependencies);
			WriteList(&FPackageMetadata::SearchableNames);
			WriteList(&FPackageMetadata::BuildPackageDependencies);
			std::set<uint32> Classes;
			for (uint32 Index : Frozen.ExportOrder)
				Classes.insert(FindNameId(Frozen, Frozen.Source->Exports[Index].ClassName));
			Writer.WriteVarUInt(Classes.size());
			for (uint32 Id : Classes)
			{
				Writer.WriteVarUInt(Id);
				if (Registry) Registry->ExportClasses.push_back(Frozen.Names[Id - 1]);
			}
			WriteVersions(Writer);
			if (Registry) Registry->CustomVersions = Frozen.CustomVersions;
			if (Writer.Tell() > DastMaximumHeaderBytes)
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::HeaderLimit);
			Summary.ImportOffset = static_cast<uint32>(Writer.Tell());
			Writer.WriteVarUInt(Frozen.ImportOrder.size());
			for (uint32 OldIndex : Frozen.ImportOrder)
			{
				const FPackageImport& Import = Frozen.Source->Imports[OldIndex];
				Writer.WriteVarUInt(FindNameId(Frozen, Import.ObjectPath.ToString()));
				Writer.WriteVarUInt(0);
				Writer.WriteVarUInt(FindNameId(Frozen, Import.ClassName));
				Writer.WriteVarInt(0); // Imports always have a null outer.
			}
			if (!WriteExports(Frozen, Writer, Summary, External, Diagnostic)) return false;
			#if DURIN_WITH_EDITORONLY_DATA
			const auto& Thumbnails = Frozen.Source->Thumbnails;
			if (!Thumbnails.empty())
			{
				FBinaryWriter Directory({DastMaximumHeaderBytes, DastMaximumStringBytes});
				FBinaryWriter Images({DastMaximumPackageBytes, DastMaximumPackageBytes});
				Directory.WriteVarUInt(Thumbnails.size());
				for (const auto& [Name, Image] : Thumbnails)
				{
					if (!std::ranges::binary_search(Frozen.ExportOrder, Name, BytewiseLess,
						[&](uint32 Index) -> const std::string& { return Frozen.ExportPaths[Index]; })
						|| (Image.Width == 0) != Image.CompressedImageData.empty()
						|| (Image.Height == 0) != Image.CompressedImageData.empty())
						return Fail(Diagnostic, EPackageWriterFailure::InvalidInput, EPackageWriterReason::RecordLimit, Name);
					Directory.WriteString(Name);
					Directory.WriteU32(Image.Width);
					Directory.WriteU32(Image.Height);
					Directory.WriteU64(Images.Tell());
					Directory.WriteU64(Image.CompressedImageData.size());
					Directory.WriteHash128(FXxHash128::HashBuffer(Image.CompressedImageData));
					Images.WriteBytes(Image.CompressedImageData);
				}
				if (Directory.HasError() || Images.HasError())
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::SectionLimit);
				Summary.ThumbnailTableOffset = static_cast<uint32>(Writer.Tell());
				Writer.WriteBytes(Directory.GetBytes());
				Summary.ThumbnailImagesOffset = static_cast<uint32>(Writer.Tell());
				Writer.WriteBytes(Images.GetBytes());
			}
#endif
			if (Writer.HasError())
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::PackageLimit);
			Main = Writer.TakeBytes();
			if (!Summary.Finalize(Main, External))
				return Fail(Diagnostic, EPackageWriterFailure::InvalidInput, EPackageWriterReason::IncompleteEncoding);
			if (Registry) Registry->Summary = Summary;
			return true;
		}
	}

	static auto WritePackageInternal(const FLinkerTables& Linker,
		FByteBuffer& OutPackageBytes,
		FByteBuffer& OutBulkBytes, FPackageMetadata* OutRegistry,
		FPackageWriterResult* OutDiagnostic) -> bool
	{
		if (OutDiagnostic) OutDiagnostic->Reset();
		if (&OutPackageBytes == &OutBulkBytes)
			return Fail(OutDiagnostic, EPackageWriterFailure::AliasedOutput,
				EPackageWriterReason::AliasedOutput);
		FFrozenPackage Frozen;
		if (!Freeze(Linker, Frozen, OutDiagnostic)) return false;
		FByteBuffer PackageBytes, BulkBytes;
		FPackageMetadata Registry;
		if (!EncodePackage(Frozen, PackageBytes, BulkBytes, OutDiagnostic,
			OutRegistry ? &Registry : nullptr)) return false;
		if (OutRegistry) *OutRegistry = std::move(Registry);
		OutPackageBytes = std::move(PackageBytes);
		OutBulkBytes = std::move(BulkBytes);
		return true;
	}

	auto WritePackage(const FLinkerTables& Linker, FByteBuffer& OutPackageBytes,
		FByteBuffer& OutBulkBytes, FPackageMetadata* OutRegistry) -> FPackageWriterResult
	{
		FPackageWriterResult Result;
		if (!WritePackageInternal(Linker, OutPackageBytes, OutBulkBytes, OutRegistry, &Result) && Result.Succeeded())
			Result = {EPackageWriterFailure::InvalidValue, {}, EPackageWriterReason::IncompleteEncoding};
		return Result;
	}
}
