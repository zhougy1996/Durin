#include "DObject/AssetManagementSerialization.h"
#include "DObject/PackageContainer.h"
#include "PackageFormatInternal.h"
#include "DObject/PackageFormat.h"
#include "Misc/StringConvert.h"

#include "DObject/CanonicalMapKey.h"
#include "Serialization/MemoryArchive.h"

namespace Durin::ObjectPackage
{
	using namespace Private;

	// Only edited tables arrive with existing local indices.
	struct Private::FDetachedOrder
	{
		std::vector<uint32> ImportOrder;
		std::vector<uint32> ExportOrder;
		std::vector<uint32> ImportRemap;
		std::vector<uint32> ExportRemap;
	};

	namespace
	{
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
			if (!StringUtils::IsValidUtf8(Name))
				return Fail(Diagnostic, EPackageWriterFailure::InvalidUtf8,
					EPackageWriterReason::InvalidNameUtf8, std::string(Path));
			Names.emplace_back(Name);
			return true;
		}

		auto FindNameId(const FLinkerSave& Frozen, std::string_view Name) -> uint32
		{
			if (Name.empty()) return 0;
			const auto It = std::lower_bound(Frozen.Names.begin(), Frozen.Names.end(), Name, BytewiseLess);
			if (It != Frozen.Names.end() && *It == Name) return static_cast<uint32>(It - Frozen.Names.begin() + 1);
			if (Frozen.Main) Frozen.Main->Fail(EArchiveFailureCode::InvalidData, "Name was not harvested.");
			return 0;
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

		auto TranslateIndex(const FDetachedOrder& Order, FPackageIndex Index, FPackageIndex& Out,
			FPackageWriterResult* Diagnostic, std::string_view Path) -> bool
		{
			if (Index.IsNull()) { Out = {}; return true; }
			if (Index.IsImport())
			{
				if (Index.GetTableIndex() >= Order.ImportRemap.size())
					return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex,
						EPackageWriterReason::ImportIndex, std::string(Path));
				return FPackageIndex::TryImport(Order.ImportRemap[Index.GetTableIndex()], Out);
			}
			if (Index.GetTableIndex() >= Order.ExportRemap.size())
				return Fail(Diagnostic, EPackageWriterFailure::InvalidIndex,
					EPackageWriterReason::ExportIndex, std::string(Path));
			return FPackageIndex::TryExport(Order.ExportRemap[Index.GetTableIndex()], Out);
		}

		auto CollectTaggedType(FLinkerSave& Frozen, FPropertyTypeName Type, FPackageWriterResult* Diagnostic) -> bool
		{
			if (!Type.GetQualifiedName().empty()
				&& !AddName(Frozen.Names, Type.GetQualifiedName(), Diagnostic, "Type")) return false;
			for (auto Child : Type.GetParameters())
				if (!CollectTaggedType(Frozen, Child, Diagnostic)) return false;
			return true;
		}

		auto CollectTag(FLinkerSave& Frozen, const FPropertyTag& Tag, FPackageWriterResult* Diagnostic) -> bool
		{
			if (Tag.Type.IsEmpty())
				return Fail(Diagnostic, EPackageWriterFailure::InvalidType, EPackageWriterReason::MissingType, Tag.FieldName);
			return AddName(Frozen.Names, Tag.DeclaringType, Diagnostic, "DeclaringType")
				&& AddName(Frozen.Names, Tag.FieldName, Diagnostic, "FieldName")
				&& CollectTaggedType(Frozen, Tag.Type, Diagnostic);
		}

		auto WriteTaggedType(FMemoryWriter& Writer, const FLinkerSave& Frozen, FPropertyTypeName Type) -> void
		{
			const auto Kind = Type.GetKind();
			const auto Count = Type.GetParameterCount();
			Writer.WriteInteger<uint8>(static_cast<uint8>((Count << 6) | (static_cast<uint8>(Kind) + 1)));
			if (HasTypeName(Kind)) Writer.WriteVarUInt(FindNameId(Frozen, Type.GetQualifiedName()));
			if (HasTypeNumber(Kind)) Writer.WriteVarUInt(Type.GetNumericParameter());
			for (auto Child : Type.GetParameters()) WriteTaggedType(Writer, Frozen, Child);
		}

		auto PatchSize(FMemoryWriter& Writer, uint64 Position) -> void
		{
			const uint64 End = Writer.Tell();
			Writer.Seek(Position);
			Writer.WriteInteger<uint32>(static_cast<uint32>(End - Position - sizeof(uint32)));
			Writer.Seek(End);
		}

		auto WriteField(FMemoryWriter& Writer, FLinkerSave& Frozen, const FPropertyTag& Tag,
			FMemoryWriter& External, const std::string& Path, uint32 Depth, FPackageWriterResult* Diagnostic,
			bool bDefaults, bool bAllowTypeDefault) -> bool;

		auto CollectValueNames(FLinkerSave& Frozen, FPropertyTypeName Type, const FSerializedValue& Value,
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

		auto WriteValue(FMemoryWriter& Writer, FLinkerSave& Frozen, FPropertyTypeName Type,
			const FSerializedValue& Value, FMemoryWriter& External,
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
			case EValueKind::Bool: Writer.WriteInteger<uint8>(Value.Bool ? 1 : 0); break;
			case EValueKind::Guid: Writer.WriteGuid(Value.Guid); break;
			case EValueKind::F64: Writer.WriteInteger<uint64>(CanonicalFloat64(Value.FloatingBits)); break;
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
				Writer.WriteInteger<uint32>(CanonicalFloat32(static_cast<uint32>(Value.FloatingBits)));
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
				if (Value.Text.size() > DastMaximumStringBytes || !StringUtils::IsValidUtf8(Value.Text))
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
				if (Value.Text.size() >= FName::MaxSize || Value.Text.contains('\0') || Value.NameNumber > INT32_MAX)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::InvalidString, Path);
				Writer.WriteVarUInt(FindNameId(Frozen, Value.Text));
				Writer.WriteVarUInt(Value.NameNumber);
				break;
			case EValueKind::HardReference:
			{
				auto Index = Value.Reference;
				if (Frozen.Detached && !TranslateIndex(*Frozen.Detached, Value.Reference, Index, Diagnostic, Path)) return false;
				if (Index.IsImport() && Frozen.Source->Metadata.Summary.bCooked)
					Frozen.CookImports.insert(Frozen.Source->Imports[Value.Reference.GetTableIndex()].ObjectPath.GetPackagePath());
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
					if (Layout == 6) Writer.WriteInteger<uint32>(CanonicalFloat32(static_cast<uint32>(Bits)));
					else Writer.WriteInteger<uint64>(CanonicalFloat64(Bits));
				break;
			}
			case EValueKind::Struct:
			{
				if (Value.Properties.size() > DastMaximumTableEntries)
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::TableLimit, Path);
				Writer.WriteInteger(uint8(Value.Baseline));
				std::set<std::string_view> Fields;
				for (const auto& Tag : Value.Properties)
				{
					if (Tag.DeclaringType != Type.GetQualifiedName())
						return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::StructDescriptor, Path);
					if (!Fields.insert(Tag.FieldName).second)
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity, EPackageWriterReason::DuplicateStructField, Path);
					if (!WriteField(Writer, Frozen, Tag, External, Path + "." + Tag.FieldName, Depth + 1,
						Diagnostic, Value.Baseline != EArchiveStructBaseline::Complete, bAllowTypeDefault)) return false;
				}
				Writer.WriteVarUInt(0);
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
						return WriteValue(Writer, Frozen, Types[Side], Layout.At(Value, Index, Side, Scalar),
							External, ChildPath, Depth + 1, Diagnostic, false, bAllowTypeDefault && (!Map || Side == 1));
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
				Writer.WriteInteger(static_cast<uint8>(Value.Unsigned));
				break;
			case EValueKind::BulkData:
			{
				if (!Value.bBulkPayloadAvailable)
					return Fail(Diagnostic, EPackageWriterFailure::InvalidBulkData, EPackageWriterReason::MissingBulkPayload, Path);
				if (!Frozen.WriteBulk(Value, Value.Bytes, FXxHash128::HashBuffer(Value.Bytes), Path)) return false;
				break;
			}
			}
			return !Writer.IsError() || Fail(Diagnostic, EPackageWriterFailure::LimitExceeded,
				EPackageWriterReason::ValueSectionLimit, Path);
		}

		auto WriteField(FMemoryWriter& Writer, FLinkerSave& Frozen, const FPropertyTag& Tag,
			FMemoryWriter& External, const std::string& Path, uint32 Depth, FPackageWriterResult* Diagnostic,
			bool bDefaults, bool bAllowTypeDefault) -> bool
		{
			if (Tag.Provenance > EPropertyProvenance::Forced)
				return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::InvalidProvenance, Path);
			uint64 Position;
			if (!Frozen.BeginField(Tag, Position)) return false;
			const bool bInherited = bDefaults && Tag.Provenance != EPropertyProvenance::Forced;
			if (!WriteValue(Writer, Frozen, Tag.Type, Tag.Value, External, Path, Depth, Diagnostic,
				bInherited, bAllowTypeDefault && bInherited)) return false;
			Frozen.EndField(Position);
			return !Writer.IsError() || Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::PackageLimit);
		}

		auto Freeze(const FLinkerTables& Linker, FLinkerSave& Frozen,
			FPackageWriterResult* Diagnostic) -> bool
		{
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
			if (Frozen.Detached)
			{
				auto& Order = *Frozen.Detached;
				Order.ImportOrder.resize(Linker.Imports.size());
				std::iota(Order.ImportOrder.begin(), Order.ImportOrder.end(), 0u);
				const auto ImportPath = [&](uint32 Index) -> const std::string& { return Frozen.Names[ImportStart + Index]; };
				std::ranges::sort(Order.ImportOrder, BytewiseLess, ImportPath);
				Order.ImportRemap.resize(Linker.Imports.size());
				for (uint32 Index = 0; Index < Order.ImportOrder.size(); ++Index)
				{
					const uint32 OldIndex = Order.ImportOrder[Index];
					if (Index && ImportPath(Order.ImportOrder[Index - 1]) == ImportPath(OldIndex))
						return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity,
							EPackageWriterReason::DuplicateImport, ImportPath(OldIndex));
					Order.ImportRemap[OldIndex] = Index;
				}
			}
			for (const FPackageImport& Import : Linker.Imports)
				if (!AddName(Frozen.Names, Import.ClassName, Diagnostic, "Imports.ClassName", true)) return false;

			for (const FPackageExport& Export : Linker.Exports)
				if (!AddName(Frozen.Names, Export.ObjectName, Diagnostic, "Exports.ObjectName")
					|| !AddName(Frozen.Names, Export.ClassName, Diagnostic, "Exports.ClassName")) return false;

			if (Frozen.Detached)
			{
				auto& Order = *Frozen.Detached;
				std::vector<std::string> Paths;
				if (!ResolveExportPaths(Linker, Paths, Diagnostic)) return false;
				Order.ExportOrder.resize(Linker.Exports.size());
				std::iota(Order.ExportOrder.begin(), Order.ExportOrder.end(), 0u);
				std::ranges::sort(Order.ExportOrder, [&](uint32 Left, uint32 Right)
				{ return BytewiseLess(Paths[Left], Paths[Right]); });
				Order.ExportRemap.resize(Linker.Exports.size());
				Frozen.ExportPaths.reserve(Paths.size());
				for (uint32 Source : Order.ExportOrder)
				{
					Order.ExportRemap[Source] = static_cast<uint32>(Frozen.ExportPaths.size());
					Frozen.ExportPaths.push_back(std::move(Paths[Source]));
				}
			}
			if (auto It = std::ranges::adjacent_find(Frozen.ExportPaths); It != Frozen.ExportPaths.end())
				return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity, EPackageWriterReason::DuplicateExport, *It);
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

			return true;
		}

		auto WriteExports(FLinkerSave& Frozen, FMemoryWriter& Writer, FPackageFileSummary& Summary,
			FMemoryWriter& External, FPackageWriterResult* Diagnostic) -> bool
		{
			Frozen.Main = &Writer;
			Frozen.Bulk = &External;
			Summary.bCooked = Frozen.Source->Metadata.Summary.bCooked;
			Summary.ExportOffset = static_cast<uint32>(Writer.Tell());
			std::vector<uint32> Patches;
			Patches.reserve(Frozen.Source->Exports.size());
			for (uint32 NewExport = 0; NewExport < Frozen.Source->Exports.size(); ++NewExport)
			{
				const uint32 OldExport = Frozen.Detached ? Frozen.Detached->ExportOrder[NewExport] : NewExport;
				const auto& Export = Frozen.Source->Exports[OldExport];
				Writer.WriteVarUInt(FindNameId(Frozen, Export.ObjectName));
				Writer.WriteVarUInt(FindNameId(Frozen, Export.ClassName));
				auto Outer = Export.Outer;
				if (Frozen.Detached && !TranslateIndex(*Frozen.Detached, Export.Outer, Outer, Diagnostic, "Exports.Outer")) return false;
				Writer.WriteVarInt(Outer.ToRaw());
				Writer.WriteInteger(static_cast<uint32>(Export.ObjectFlags & PackageLoadFlags));
				Writer.WriteInteger<uint8>(Export.bUseClassDefaults ? 1 : 0);
				Patches.push_back(static_cast<uint32>(Writer.Tell()));
				Writer.WriteZeros(2 * sizeof(uint32));
			}
			Summary.ValuesOffset = static_cast<uint32>(Writer.Tell());
			for (uint32 I = 0; I < Frozen.Source->Exports.size(); ++I)
			{
				const auto Start = Writer.Tell();
				if (Frozen.SerializeExport)
				{
					if (!Frozen.SerializeExport(I)) return false;
				}
				else
				{
					const auto& Export = Frozen.Source->Exports[Frozen.Detached->ExportOrder[I]];
					std::set<std::pair<std::string_view, std::string_view>> Fields;
					for (const auto& Tag : Export.Properties)
					{
						const auto Path = Frozen.ExportPaths[I] + "." + Tag.DeclaringType + "." + Tag.FieldName;
						if (!Fields.emplace(Tag.DeclaringType, Tag.FieldName).second)
							return Fail(Diagnostic, EPackageWriterFailure::DuplicateIdentity, EPackageWriterReason::DuplicateProperty, Path);
						if (!WriteField(Writer, Frozen, Tag, External, Path, 0, Diagnostic,
							Export.bUseClassDefaults, Export.bUseClassDefaults)) return false;
					}
				}
				Writer.WriteVarUInt(0);
				const auto End = Writer.Tell();
				Writer.Seek(Patches[I]);
				Writer.WriteInteger(static_cast<uint32>(Start));
				Writer.WriteInteger(static_cast<uint32>(End - Start));
				Writer.Seek(End);
			}
			if (Summary.bCooked)
			{
				const auto& Hard = Frozen.Source->Metadata.HardPackageDependencies;
				if (Frozen.CookImports != std::set<FPackagePath>(Hard.begin(), Hard.end()))
					return Fail(Diagnostic, EPackageWriterFailure::InvalidValue, EPackageWriterReason::InvalidTopLevelAsset, "Registry.HardPackageDependencies");
			}
			return !Writer.IsError() || Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::PackageLimit);
		}

		auto EncodePackage(FLinkerSave& Frozen, FByteBuffer& Main,
			FByteBuffer& External, FPackageWriterResult* Diagnostic, FPackageMetadata* Registry) -> bool
		{
			FByteBuffer WriterStorage;
			FMemoryWriter Writer(WriterStorage, {.MaximumTotalBytes = DastMaximumPackageBytes, .MaximumStringBytes = DastMaximumStringBytes});
			Writer.WriteZeros(FPackageFileSummary::SerializedSize);
			FPackageFileSummary Summary;
			Summary.ExportCount = static_cast<uint32>(Frozen.Source->Exports.size());
			Summary.PackageFlags = Frozen.Source->Metadata.Summary.PackageFlags;
			Writer.WriteVarUInt(Frozen.Names.size());
			for (const auto& Name : Frozen.Names) Writer.WriteString(Name);
			Summary.AssetRegistryDataOffset = static_cast<uint32>(Writer.Tell());

			auto WriteVersions = [&](FMemoryWriter& Destination) {
				Destination.WriteVarUInt(Frozen.CustomVersions.size());
				for (const FCustomVersion& Version : Frozen.CustomVersions)
				{
					Destination.WriteGuid(Version.Guid); Destination.WriteInteger(static_cast<uint32>(Version.Version));
					// The reserved capability byte is always zero.
					Destination.WriteInteger<uint8>(0);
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
					auto Export = Asset->Export;
					if (Frozen.Detached && !TranslateIndex(*Frozen.Detached, Asset->Export, Export, Diagnostic,
						"Metadata.TopLevelAssets.Export")) return false;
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
			for (const auto& Export : Frozen.Source->Exports)
				Classes.insert(FindNameId(Frozen, Export.ClassName));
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
			Writer.WriteVarUInt(Frozen.Source->Imports.size());
			for (uint32 I = 0; I < Frozen.Source->Imports.size(); ++I)
			{
				const uint32 OldIndex = Frozen.Detached ? Frozen.Detached->ImportOrder[I] : I;
				const FPackageImport& Import = Frozen.Source->Imports[OldIndex];
				Writer.WriteVarUInt(FindNameId(Frozen, Import.ObjectPath.ToString()));
				Writer.WriteVarUInt(FindNameId(Frozen, Import.ClassName));
			}
			FMemoryWriter BulkWriter(External, {.MaximumTotalBytes = DastMaximumBulkBytes});
			if (!WriteExports(Frozen, Writer, Summary, BulkWriter, Diagnostic)) return false;
			#if DURIN_WITH_EDITORONLY_DATA
			const auto& Thumbnails = Frozen.Source->Thumbnails;
			if (!Thumbnails.empty())
			{
				FByteBuffer DirectoryStorage;
				FMemoryWriter Directory(DirectoryStorage, {.MaximumTotalBytes = DastMaximumHeaderBytes, .MaximumStringBytes = DastMaximumStringBytes});
				FByteBuffer ImagesStorage;
				FMemoryWriter Images(ImagesStorage, {DastMaximumPackageBytes, DastMaximumPackageBytes});
				Directory.WriteVarUInt(Thumbnails.size());
				for (const auto& [Name, Image] : Thumbnails)
				{
					if (!std::ranges::binary_search(Frozen.ExportPaths, Name, BytewiseLess)
						|| (Image.Width == 0) != Image.CompressedImageData.empty()
						|| (Image.Height == 0) != Image.CompressedImageData.empty())
						return Fail(Diagnostic, EPackageWriterFailure::InvalidInput, EPackageWriterReason::RecordLimit, Name);
					Directory.WriteString(Name);
					Directory.WriteInteger<uint32>(Image.Width);
					Directory.WriteInteger<uint32>(Image.Height);
					Directory.WriteInteger<uint64>(Images.Tell());
					Directory.WriteInteger<uint64>(Image.CompressedImageData.size());
					Directory.WriteHash128(FXxHash128::HashBuffer(Image.CompressedImageData));
					Images.WriteBytes(Image.CompressedImageData);
				}
				if (Directory.IsError() || Images.IsError())
					return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::SectionLimit);
				Summary.ThumbnailTableOffset = static_cast<uint32>(Writer.Tell());
				Writer.WriteBytes(DirectoryStorage);
				Summary.ThumbnailImagesOffset = static_cast<uint32>(Writer.Tell());
				Writer.WriteBytes(ImagesStorage);
			}
#endif
			if (Writer.IsError())
				return Fail(Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::PackageLimit);
			Main = std::move(WriterStorage);
			if (!Summary.Finalize(Main, External))
				return Fail(Diagnostic, EPackageWriterFailure::InvalidInput, EPackageWriterReason::IncompleteEncoding);
			if (Registry) Registry->Summary = Summary;
			return true;
		}
	}

	auto Private::FLinkerSave::BeginField(const FPropertyTag& Tag, uint64& Position) -> bool
	{
		if (!Main) return CollectTag(*this, Tag, &Diagnostic);
		auto& Writer = *Main;
		Writer.WriteVarUInt(FindNameId(*this, Tag.FieldName));
		Writer.WriteVarUInt(FindNameId(*this, Tag.DeclaringType));
		WriteTaggedType(Writer, *this, Tag.Type);
		Writer.WriteInteger<uint8>(static_cast<uint8>(Tag.Provenance) | (Tag.bNative ? 0x80 : 0));
		Position = Writer.Tell();
		Writer.WriteZeros(sizeof(uint32));
		return !Writer.IsError();
	}

	auto Private::FLinkerSave::EndField(uint64 Position) -> void
	{
		if (Main) PatchSize(*Main, Position);
	}

	auto Private::FLinkerSave::WriteBulk(const FSerializedValue& Value, FByteView Payload, FXxHash128 Hash,
		const std::string& Path) -> bool
	{
		const uint64 Size = Payload.size();
		if ((Value.BulkStorage != EBulkStorageKind::Inline && Value.BulkStorage != EBulkStorageKind::External)
			|| !Value.BulkElementSize || !Value.BulkAlignment || Value.BulkAlignment > 4096
			|| (Value.BulkAlignment & (Value.BulkAlignment - 1)) != 0
			|| Size > DastMaximumBulkBytes || Size % Value.BulkElementSize != 0)
			return Fail(&Diagnostic, EPackageWriterFailure::InvalidBulkData, EPackageWriterReason::InvalidBulkDescriptor, Path);
		Main->WriteInteger(static_cast<uint8>(Value.BulkStorage));
		Main->WriteInteger<uint64>(Size);
		Main->WriteInteger<uint32>(Value.BulkElementSize);
		Main->WriteInteger<uint32>(Value.BulkAlignment);
		Main->WriteHash128(Hash);
		if (Value.BulkStorage == EBulkStorageKind::Inline)
			Main->WriteBytes(Payload);
		else
		{
			SerializeAlignment(*Bulk, Value.BulkAlignment);
			if (Bulk->IsError())
				return Fail(&Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::BulkPaddingLimit, Path);
			Main->WriteInteger(Bulk->Tell());
			Bulk->WriteBytes(Payload);
			if (Bulk->IsError())
				return Fail(&Diagnostic, EPackageWriterFailure::LimitExceeded, EPackageWriterReason::BulkSegmentLimit, Path);
		}
		return !Main->IsError();
	}

	auto Private::FLinkerSave::TransferLeaf(FPropertyTypeName Type, const FSerializedValue& Value) -> bool
	{
		if (!Main) return CollectValueNames(*this, Type, Value, 0, &Diagnostic);
		return WriteValue(*Main, *this, Type, Value, *Bulk, "Values", 0, &Diagnostic);
	}

	auto Private::FLinkerSave::Save(const FLinkerTables& Tables, FByteBuffer& Bytes, FByteBuffer& External,
		FPackageMetadata* Registry) -> FPackageWriterResult
	{
		if (&Bytes == &External)
			return {EPackageWriterFailure::AliasedOutput, {}, EPackageWriterReason::AliasedOutput};
		FByteBuffer PackageBytes, BulkBytes;
		FPackageMetadata Metadata;
		if (!Freeze(Tables, *this, &Diagnostic)
			|| !EncodePackage(*this, PackageBytes, BulkBytes, &Diagnostic, Registry ? &Metadata : nullptr))
		{
			if (Diagnostic.Succeeded())
				Diagnostic = {EPackageWriterFailure::InvalidValue, {}, EPackageWriterReason::IncompleteEncoding};
			return std::move(Diagnostic);
		}
		if (Registry) *Registry = std::move(Metadata);
		Bytes = std::move(PackageBytes);
		External = std::move(BulkBytes);
		return {};
	}

	auto WritePackage(const FLinkerTables& Linker, FByteBuffer& OutPackageBytes,
		FByteBuffer& OutBulkBytes, FPackageMetadata* OutRegistry) -> FPackageWriterResult
	{
		FDetachedOrder Order;
		FLinkerSave Writer;
		Writer.Detached = &Order;
		return Writer.Save(Linker, OutPackageBytes, OutBulkBytes, OutRegistry);
	}
}
