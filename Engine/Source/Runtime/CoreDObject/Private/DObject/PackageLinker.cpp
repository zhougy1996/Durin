#include "DObject/PackageLinker.h"
#include "DObject/PackageContainer.h"

namespace Durin::ObjectPackage
{
	FContainerLayout::FContainerLayout(FPropertyTypeName Type)
	{
		const auto Children = Type.GetParameters();
		Arity = static_cast<uint8>(Children.size());
		for (size_t Side = 0; Side < Children.size(); ++Side)
		{
			const auto Child = Children[Side];
			using K = EValueKind;
			const K Kind = Child.GetKind() == K::Enum ? static_cast<K>(Child.GetNumericParameter()) : Child.GetKind();
			Kinds[Side] = Kind;
			switch (Kind)
			{
			case K::Bool: case K::Byte: case K::I8: case K::U8: Widths[Side] = 1; break;
			case K::I16: case K::U16: Widths[Side] = 2; break;
			case K::I32: case K::U32: case K::F32: Widths[Side] = 4; break;
			case K::I64: case K::U64: case K::F64: Widths[Side] = 8; break;
			default: return;
			}
		}
		Stride = Widths[0] + Widths[1];
	}

	auto FContainerLayout::Count(const FSerializedValue& Value) const -> std::optional<size_t>
	{
		if (!IsPacked())
		{
			if (!Value.Bytes.empty() || !Arity || Value.Elements.size() % Arity) return {};
			return Value.Elements.size() / Arity;
		}
		if (!Value.Elements.empty() || Value.Bytes.size() % Stride) return {};
		for (size_t Side = 0; Side < Arity; ++Side)
			if (Kinds[Side] == EValueKind::Bool)
				for (size_t Pos = Offset(0, Side); Pos < Value.Bytes.size(); Pos += Stride)
					if (Value.Bytes[Pos] > std::byte{1}) return {};
		return Value.Bytes.size() / Stride;
	}

	auto FContainerLayout::At(const FSerializedValue& Value, size_t Row, size_t Side,
		FSerializedValue& Scratch) const -> const FSerializedValue&
	{
		if (!IsPacked()) return Value.Elements[Row * Arity + Side];
		const auto* Data = Value.Bytes.data() + Offset(Row, Side);
		const uint8 Width = Widths[Side];
		uint64 Bits = 0;
		for (uint8 I = 0; I < Width; ++I)
			Bits |= uint64(std::to_integer<uint8>(Data[I])) << (I * 8);
		const auto Kind = Kinds[Side];
		if (Kind == EValueKind::Bool) Scratch.Bool = Bits != 0;
		else if (Kind == EValueKind::F32 || Kind == EValueKind::F64) Scratch.FloatingBits = Bits;
		else if (Kind >= EValueKind::I8 && Kind <= EValueKind::I64)
		{
			const auto Shift = 64 - Width * 8;
			Scratch.Signed = std::bit_cast<int64>(Bits << Shift) >> Shift;
		}
		else Scratch.Unsigned = Bits;
		return Scratch;
	}

	auto FContainerLayout::StoreScalar(FByteBuffer& Bytes, size_t Row, size_t Side,
		const FSerializedValue& Scalar) const -> void
	{
		const auto Kind = Kinds[Side];
		const uint64 Bits = Kind == EValueKind::Bool ? Scalar.Bool
			: Kind == EValueKind::F32 || Kind == EValueKind::F64 ? Scalar.FloatingBits
			: Kind >= EValueKind::I8 && Kind <= EValueKind::I64 ? static_cast<uint64>(Scalar.Signed)
			: Scalar.Unsigned;
		auto* Data = Bytes.data() + Offset(Row, Side);
		for (uint8 I = 0; I < Widths[Side]; ++I)
			Data[I] = static_cast<std::byte>(Bits >> (I * 8));
	}

	auto FPackageIndex::TryFromRaw(int64 Raw, FPackageIndex& Out) -> bool
	{
		FPackageIndex Result;
		if (Raw > std::numeric_limits<int32>::max() || Raw < -int64(std::numeric_limits<int32>::max()))
			return false;
		if (Raw > 0)
		{
			Result.Kind = EKind::Export;
			Result.TableIndex = static_cast<uint32>(Raw - 1);
		}
		else if (Raw < 0)
		{
			Result.Kind = EKind::Import;
			Result.TableIndex = static_cast<uint32>(-Raw - 1);
		}
		Out = Result;
		return true;
	}

	auto FPackageIndex::TryImport(uint64 ZeroBasedIndex, FPackageIndex& Out) -> bool
	{
		if (ZeroBasedIndex >= uint64(std::numeric_limits<int32>::max())) return false;
		FPackageIndex Result;
		Result.Kind = EKind::Import;
		Result.TableIndex = static_cast<uint32>(ZeroBasedIndex);
		Out = Result;
		return true;
	}

	auto FPackageIndex::TryExport(uint64 ZeroBasedIndex, FPackageIndex& Out) -> bool
	{
		if (ZeroBasedIndex >= uint64(std::numeric_limits<int32>::max())) return false;
		FPackageIndex Result;
		Result.Kind = EKind::Export;
		Result.TableIndex = static_cast<uint32>(ZeroBasedIndex);
		Out = Result;
		return true;
	}

	auto FPackageIndex::ToRaw() const -> int64
	{
		if (Kind == EKind::Null) return 0;
		const int64 OneBased = int64(TableIndex) + 1;
		return Kind == EKind::Import ? -OneBased : OneBased;
	}

	auto FLinkerTables::TryGetName(uint64 OneBasedIndex, std::string_view& Out) const -> bool
	{
		if (OneBasedIndex == 0 || OneBasedIndex > Names.size()) return false;
		Out = Names[static_cast<size_t>(OneBasedIndex - 1)];
		return true;
	}

	auto FLinkerTables::TryGetImport(FPackageIndex Index, const FPackageImport*& Out) const -> bool
	{
		if (!Index.IsImport() || Index.GetTableIndex() >= Imports.size()) return false;
		Out = &Imports[Index.GetTableIndex()];
		return true;
	}

	auto FLinkerTables::TryGetExport(FPackageIndex Index, const FPackageExport*& Out) const -> bool
	{
		if (!Index.IsExport() || Index.GetTableIndex() >= Exports.size()) return false;
		Out = &Exports[Index.GetTableIndex()];
		return true;
	}

	auto FLinkerTables::TryResolvePath(FPackageIndex Index, std::string& Out) const -> std::expected<void, FLinkerError>
	{
		std::vector<FPackageIndex> Chain;
		FPackageIndex Current = Index;
		while (!Current.IsNull())
		{
			if (Chain.size() > Imports.size() + Exports.size())
				return std::unexpected(FLinkerError{ELinkerError::OuterCycle, Index, Current, Imports.size() + Exports.size()});
			if (std::ranges::contains(Chain, Current))
				return std::unexpected(FLinkerError{ELinkerError::OuterCycle, Index, Current, Imports.size() + Exports.size()});
			Chain.push_back(Current);
			if (Current.IsImport())
			{
				const FPackageImport* Import = nullptr;
				if (!TryGetImport(Current, Import))
					return std::unexpected(FLinkerError{ELinkerError::ImportIndexOutOfRange, Index, Current, Imports.size()});
				Current = Import->Outer;
			}
			else
			{
				const FPackageExport* Export = nullptr;
				if (!TryGetExport(Current, Export))
					return std::unexpected(FLinkerError{ELinkerError::ExportIndexOutOfRange, Index, Current, Exports.size()});
				Current = Export->Outer;
			}
		}

		std::string Result;
		for (auto It = Chain.rbegin(); It != Chain.rend(); ++It)
		{
			std::string Name;
			if (It->IsImport())
			{
				const FPackageImport& Import = Imports[It->GetTableIndex()];
				Name = Import.ObjectPath.ToString();
			}
			else Name = Exports[It->GetTableIndex()].ObjectName;
			if (Name.empty()) continue;
			if (!Result.empty()) Result.push_back('/');
			Result.append(Name);
		}
		Out = std::move(Result);
		return {};
	}

	auto ToString(const FLinkerError& Error) -> std::string
	{
		switch (Error.Code)
		{
		case ELinkerError::None: return {};
		case ELinkerError::OuterCycle: return "Package Outer topology contains a cycle.";
		case ELinkerError::ImportIndexOutOfRange: return "Package import index is out of range.";
		case ELinkerError::ExportIndexOutOfRange: return "Package export index is out of range.";
		}
		return {};
	}
}
