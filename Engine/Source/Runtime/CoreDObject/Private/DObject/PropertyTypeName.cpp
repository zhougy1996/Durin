#include "DObject/PropertyTypeName.h"

#include "DObject/PackageFormat.h"
#include "Misc/StringConvert.h"

namespace Durin::ObjectPackage
{
	namespace
	{
		struct FEntry
		{
			EValueKind Kind;
			std::string QualifiedName;
			uint64 Parameter;
			std::vector<FPropertyTypeName> Children;
			uint32 Depth;
			uint32 NodeCount;
		};

		struct FPropertyTypeNameTable
		{
			static constexpr uint32 BlockSize = 1u << 13;
			static constexpr uint32 BlockCount = 1u << 13;
			std::shared_mutex Mutex;
			std::unordered_multimap<size_t, uint32> Indices;
			std::atomic<FEntry*> Blocks[BlockCount]{};
			uint32 NextIndex = 1;

			~FPropertyTypeNameTable()
			{
				for (auto& Block : Blocks) delete[] Block.load(std::memory_order_relaxed);
			}

			auto ResolveByIndex(uint32 Index) const -> const FEntry&
			{
				check(Index != 0);
				return Blocks[Index / BlockSize].load(std::memory_order_acquire)[Index % BlockSize];
			}

			// Called with the write lock. Existing handles never observe a partially filled slot.
			auto Store(size_t Hash, FEntry&& Entry) -> uint32
			{
				if (NextIndex == BlockSize * BlockCount) return 0;
				auto& Slot = Blocks[NextIndex / BlockSize];
				FEntry* Block = Slot.load(std::memory_order_relaxed);
				if (!Block)
				{
					Block = new FEntry[BlockSize];
					Slot.store(Block, std::memory_order_release);
				}
				Block[NextIndex % BlockSize] = std::move(Entry);
				Indices.emplace(Hash, NextIndex);
				return NextIndex++;
			}
		};

		auto TypeTable() -> FPropertyTypeNameTable&
		{
			static FPropertyTypeNameTable Table;
			return Table;
		}
	}

	auto FPropertyTypeName::TryIntern(EValueKind Kind, std::string_view QualifiedName, uint64 Parameter,
		std::span<const FPropertyTypeName> Children) -> FPropertyTypeName
	{
		if (Kind > EValueKind::BulkData || QualifiedName.size() > DastMaximumStringBytes
			|| !StringUtils::IsValidUtf8WithoutNulls(QualifiedName)) return {};
		switch (Kind)
		{
		case EValueKind::Struct:
			if (QualifiedName.empty() || !Children.empty() || Parameter > std::numeric_limits<uint32>::max()) return {};
			break;
		case EValueKind::Enum:
			if (QualifiedName.empty() || !Children.empty() || Parameter < uint64(EValueKind::I8) || Parameter > uint64(EValueKind::U64)) return {};
			break;
		case EValueKind::HardReference:
		case EValueKind::SoftReference:
			if (!Children.empty() || Parameter != 0) return {};
			break;
		case EValueKind::Intrinsic:
			if (!QualifiedName.empty() || !Children.empty() || Parameter < 1 || Parameter > 6) return {};
			break;
		case EValueKind::FixedArray:
			if (!QualifiedName.empty() || Children.size() != 1 || Parameter == 0 || Parameter > DastMaximumContainerElements) return {};
			break;
		default:
			const size_t Arity = Kind == EValueKind::Array ? 1 : Kind == EValueKind::Map ? 2 : 0;
			if (!QualifiedName.empty() || Parameter != 0 || Children.size() != Arity) return {};
		}

		size_t Hash = std::hash<std::string_view>{}(QualifiedName);
		auto Combine = [&](size_t Part) { Hash ^= Part + 0x9e3779b9u + (Hash << 6) + (Hash >> 2); };
		Combine(static_cast<size_t>(Kind));
		Combine(std::hash<uint64>{}(Parameter));
		for (const auto Child : Children)
		{
			if (Child.IsEmpty()) return {};
			Combine(Child.Index);
		}

		auto& Table = TypeTable();
		auto Find = [&]() -> uint32
		{
			const auto [First, Last] = Table.Indices.equal_range(Hash);
			for (auto It = First; It != Last; ++It)
			{
				const FEntry& Entry = Table.ResolveByIndex(It->second);
				if (Entry.Kind == Kind && Entry.Parameter == Parameter && Entry.QualifiedName == QualifiedName
					&& std::ranges::equal(Entry.Children, Children)) return It->second;
			}
			return 0;
		};

		FPropertyTypeName Result;
		{
			std::shared_lock Lock(Table.Mutex);
			Result.Index = Find();
			if (Result.Index) return Result;
		}
		std::unique_lock Lock(Table.Mutex);
		Result.Index = Find();
		if (Result.Index) return Result;

		// Count expanded occurrences even when a map repeats the same child handle.
		uint32 Depth = 0;
		uint32 NodeCount = 1;
		for (const auto Child : Children)
		{
			const auto& Entry = Table.ResolveByIndex(Child.Index);
			Depth = std::max(Depth, Entry.Depth + 1);
			NodeCount += Entry.NodeCount;
			if (Depth > DastMaximumValueDepth || NodeCount > DastMaximumTableEntries) return {};
		}
		Result.Index = Table.Store(Hash, {Kind, std::string(QualifiedName), Parameter,
			{Children.begin(), Children.end()}, Depth, NodeCount});
		return Result;
	}

	auto FPropertyTypeName::GetKind() const -> EValueKind
	{
		return TypeTable().ResolveByIndex(Index).Kind;
	}

	auto FPropertyTypeName::GetQualifiedName() const -> const std::string&
	{
		static const std::string Empty;
		if (IsEmpty()) return Empty;
		return TypeTable().ResolveByIndex(Index).QualifiedName;
	}

	auto FPropertyTypeName::GetNumericParameter() const -> uint64
	{
		return IsEmpty() ? 0 : TypeTable().ResolveByIndex(Index).Parameter;
	}

	auto FPropertyTypeName::GetParameterCount() const -> int32
	{
		return static_cast<int32>(GetParameters().size());
	}

	auto FPropertyTypeName::GetParameters() const -> std::span<const FPropertyTypeName>
	{
		if (IsEmpty()) return {};
		return TypeTable().ResolveByIndex(Index).Children;
	}

	auto FPropertyTypeName::GetParameter(int32 ParamIndex) const -> FPropertyTypeName
	{
		const auto Parameters = GetParameters();
		return static_cast<size_t>(ParamIndex) < Parameters.size() ? Parameters[ParamIndex] : FPropertyTypeName{};
	}

	auto FPropertyTypeName::operator<=>(FPropertyTypeName Other) const -> std::strong_ordering
	{
		if (*this == Other) return std::strong_ordering::equal;
		if (IsEmpty() || Other.IsEmpty()) return Other.IsEmpty() <=> IsEmpty();
		const auto& A = TypeTable().ResolveByIndex(Index);
		const auto& B = TypeTable().ResolveByIndex(Other.Index);
		if (auto Order = A.Kind <=> B.Kind; Order != 0) return Order;
		if (auto Order = A.QualifiedName <=> B.QualifiedName; Order != 0) return Order;
		if (auto Order = A.Parameter <=> B.Parameter; Order != 0) return Order;
		return A.Children <=> B.Children;
	}
}
