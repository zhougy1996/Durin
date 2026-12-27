#include "DObject/OverridableManager.h"
#include "DObject/Archive.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"

#include "ArchiveFields.h"
#include "DObject/Object.h"

namespace Durin
{
	FOverriddenPropertyRestoreContext::FOverriddenPropertyRestoreContext(DObject& Object, const FObjectArchive& Archive)
		: Target(&Object)
	{
		using R = EOverrideRestoreFallbackReason;
		if (!Archive.IsLoading() || Archive.GetPurpose() != EArchivePurpose::AuthoredPackage || Archive.IsFilterEditorOnly())
		{ Reason = R::FilteredContext; return; }
		if (!Object.GetClass() || !Object.GetClass()->UsesDefaultObjectSerializer(Object))
		{ Reason = R::CustomObjectSerializer; return; }
		if (Target.IsNull() || Object.IsTemplateObject()) { Reason = R::UnprovenMetadata; return; }
		std::unordered_set<DStructBase*> Visited;
		std::function<void(FProperty*, uint32)> VisitProperty;
		std::function<void(DStructBase*, uint32)> VisitType = [&](DStructBase* Type, uint32 Depth) {
			if (Depth > ArchiveMaxDepth || Visited.size() >= ArchiveMaxFields)
			{ Reason = R::UnprovenMetadata; return; }
			if (Reason != R::None || !Type || !Visited.insert(Type).second) return;
			const FObjectKey Key(Type);
			if (Key.IsNull()) { Reason = R::UnprovenMetadata; return; }
			const auto* Class = Cast<DClass>(Type);
			const auto* StructType = Cast<DStruct>(Type);
			if (!Class && !StructType) { Reason = R::UnprovenMetadata; return; }
			Types.emplace_back(Class ? Class->GetQualifiedName() : StructType->GetQualifiedName(), Key);
			if (auto* Struct = Cast<DStruct>(Type))
			{
				if (Struct->HasSerializer()) { Reason = R::CustomStructSerializer; return; }
				if (Struct->HasPostDeserialize()) { Reason = R::PostDeserialize; return; }
				if (!Struct->HasCompleteAuthoredFields()) { Reason = R::IncompleteAuthoredFields; return; }
			}
			Type->ForEachProperty([&](FProperty* Field) {
				if (Field && !Field->HasAnyPropertyFlags(EPropertyFlags::Transient | EPropertyFlags::Deprecated)) VisitProperty(Field, Depth + 1);
			}, EPropertyScope::DeclaredOnly);
		};
		VisitProperty = [&](FProperty* Property, uint32 Depth) {
			if (Reason != R::None) return;
			if (Depth > ArchiveMaxDepth) { Reason = R::UnprovenMetadata; return; }
			if (!Property) { Reason = R::UnsupportedPath; return; }
			switch (Property->GetKind())
			{
			case DurinCodeGen::EPropertyGenFlags::Struct:
				VisitType(static_cast<FStructProperty*>(Property)->GetStruct(), Depth + 1); break;
			case DurinCodeGen::EPropertyGenFlags::Array:
				VisitProperty(static_cast<FArrayProperty*>(Property)->GetInner(), Depth + 1); break;
			case DurinCodeGen::EPropertyGenFlags::Map:
				VisitProperty(static_cast<FMapProperty*>(Property)->GetKeyProp(), Depth + 1);
				VisitProperty(static_cast<FMapProperty*>(Property)->GetValueProp(), Depth + 1); break;
			default: break;
			}
		};
		for (auto* Class = Object.GetClass(); Class && Reason == R::None; Class = Class->GetSuperClass()) VisitType(Class, 0);
	}

	namespace
	{
		using EPathError = EAuthoredOverrideFailureReason;

		auto ValidatePathTokens(const FAuthoredOverridePath& Path,
			FAuthoredOverrideDiagnostic& Diagnostic) -> bool
		{
			if (Path.empty())
			{
				Diagnostic.Reason = EAuthoredOverrideFailureReason::EmptyPath;
				return false;
			}
			if (Path.size() > ArchiveMaxDepth)
			{
				Diagnostic.Reason = EAuthoredOverrideFailureReason::DepthLimit;
				return false;
			}
			size_t EncodedLength = 0;
			auto NameLength = [](const FName& Name) {
				return Name.HasNumber() ? Name.ToString().size() : Name.GetPlainNameView().size();
			};
			for (size_t Index = 0; Index < Path.size(); ++Index)
			{
				const auto& Token = Path[Index];
				EncodedLength += NameLength(Token.DeclaringType) + NameLength(Token.FieldName)
					+ Token.MapKeyToken.size() + sizeof(Token.Index) + 1;
				const bool bValidField = Token.Kind == EAuthoredOverridePathTokenKind::Field
					&& !Token.DeclaringType.IsNone() && !Token.FieldName.IsNone()
					&& Token.Index == 0 && Token.MapKeyToken.empty();
				const bool bValidIndex = (Token.Kind == EAuthoredOverridePathTokenKind::FixedArrayElement
					|| Token.Kind == EAuthoredOverridePathTokenKind::ArrayElement)
					&& Token.DeclaringType.IsNone() && Token.FieldName.IsNone() && Token.MapKeyToken.empty();
				const bool bValidMap = Token.Kind == EAuthoredOverridePathTokenKind::MapValue
					&& Token.DeclaringType.IsNone() && Token.FieldName.IsNone()
					&& Token.Index == 0 && !Token.MapKeyToken.empty();
				if ((!bValidField && !bValidIndex && !bValidMap) || (Index == 0 && !bValidField))
				{
					Diagnostic.Reason = EAuthoredOverrideFailureReason::InvalidToken;
					return false;
				}
			}
			if (EncodedLength > ArchiveMaxPathLength)
			{
				Diagnostic.Reason = EAuthoredOverrideFailureReason::PathLimit;
				return false;
			}
			return true;
		}

		auto ResolveMapValue(const FMapProperty& Map, const FByteBuffer& Token, uint32 ArrayIndex,
			const void*& Container) -> EPathError
		{
			struct FLookup
			{
				FProperty* Key;
				const FByteBuffer& Token;
				FByteBuffer Scratch;
				const void* Match = nullptr;
				EPathError Error = EPathError::None;
			} Lookup{Map.GetKeyProp(), Token, {}};
			const auto Visit = [](void* Context, const void* Key, const void* Value) {
				auto& Search = *static_cast<FLookup*>(Context);
				if (!BuildCanonicalMapKeyToken(Search.Key, Key, 0, Search.Scratch))
					Search.Error = EPathError::MapKeyUnavailable;
				else if (Search.Scratch == Search.Token)
				{
					if (Search.Match) Search.Error = EPathError::SchemaMismatch;
					Search.Match = Value;
				}
				return Search.Error == EPathError::None;
			};
			const auto Result = Map.VisitEntries(Container, Visit, &Lookup, ArrayIndex);
			if (Lookup.Error != EPathError::None) return Lookup.Error;
			if (Result != EContainerOpResult::Success) return EPathError::MapKeyUnavailable;
			if (!Lookup.Match) return EPathError::MapKeyNotFound;
			Container = Lookup.Match;
			return EPathError::None;
		}

		// Selectors are validated against live storage before replacement paths
		// are reduced to the owning container. No serializer is invoked here.
		auto ResolveOverridePath(DObject& Object, const FAuthoredOverridePath& Path) -> EPathError
		{
			using K = DurinCodeGen::EPropertyGenFlags;
			using T = EAuthoredOverridePathTokenKind;
			const void* Container = &Object;
			FProperty* Field = nullptr;
			uint32 ArrayIndex = 0;
			bool bFixed = false;
			for (const auto& Token : Path)
			{
				if (bFixed)
				{
					if (Token.Kind != T::FixedArrayElement) return EPathError::TypeMismatch;
					if (Token.Index >= Field->GetArrayDim()) return EPathError::IndexOutOfRange;
					ArrayIndex = static_cast<uint32>(Token.Index);
					bFixed = false;
					continue;
				}
				switch (Token.Kind)
				{
				case T::Field:
				{
					DStructBase* Type = Object.GetClass();
					if (Field)
					{
						if (Field->GetKind() != K::Struct) return EPathError::TypeMismatch;
						auto* Struct = static_cast<FStructProperty*>(Field)->GetStruct();
						if (!Struct || Struct->HasSerializer() || !Struct->HasCompleteAuthoredFields())
							return EPathError::SchemaMismatch;
						if (!Struct->GetQualifiedName().Equals(Token.DeclaringType, ENameCase::CaseSensitive))
							return EPathError::FieldNotFound;
						Type = Struct;
						Container = Field->GetValuePtr(Container, ArrayIndex);
					}
					else
					{
						auto* Class = Object.GetClass();
						while (Class && !Class->GetQualifiedName().Equals(Token.DeclaringType, ENameCase::CaseSensitive))
							Class = Class->GetSuperClass();
						if (!Class) return EPathError::FieldNotFound;
						Type = Class;
					}
					Field = Type->FindPropertyByName(Token.FieldName, EPropertyScope::DeclaredOnly);
					if (!Field || Field->IsDeprecated() || !Field->NamePrivate.Equals(Token.FieldName, ENameCase::CaseSensitive)
						|| Field->HasAnyPropertyFlags(EPropertyFlags::Transient | EPropertyFlags::Deprecated))
						return EPathError::FieldNotFound;
					bFixed = Field->GetArrayDim() > 1;
					break;
				}
				case T::FixedArrayElement:
					return EPathError::TypeMismatch;
				case T::ArrayElement:
				{
					if (Field->GetKind() != K::Array) return EPathError::TypeMismatch;
					auto* Array = static_cast<FArrayProperty*>(Field);
					uint64 Count = 0;
					if (Array->GetNum(Container, Count, ArrayIndex) != EContainerOpResult::Success)
						return EPathError::ArchiveFailure;
					if (Token.Index >= Count) return EPathError::IndexOutOfRange;
					if (Array->GetElement(Container, Token.Index, &Container, ArrayIndex) != EContainerOpResult::Success)
						return EPathError::ArchiveFailure;
					Field = Array->GetInner();
					break;
				}
				case T::MapValue:
				{
					if (Field->GetKind() != K::Map) return EPathError::TypeMismatch;
					auto* Map = static_cast<FMapProperty*>(Field);
					const auto Result = ResolveMapValue(*Map, Token.MapKeyToken, ArrayIndex, Container);
					if (Result != EPathError::None) return Result;
					Field = Map->GetValueProp();
					break;
				}
				}
				if (!Field || !Container) return EPathError::SchemaMismatch;
				ArrayIndex = 0;
			}
			return EPathError::None;
		}

		auto ReplacementEnd(const FAuthoredOverridePath& Path)
		{
			return std::ranges::find_if(Path, [](const auto& Token) {
				return Token.Kind != EAuthoredOverridePathTokenKind::Field;
			});
		}

		auto PathLess(const FAuthoredOverrideEntry& Left, const FAuthoredOverrideEntry& Right) -> bool
		{
			return CompareAuthoredOverridePaths(Left.Path, Right.Path) < 0;
		}

		auto CoalesceSortedReplacements(std::vector<FAuthoredOverrideEntry>& Entries) -> void
		{
			size_t Count = 0;
			for (size_t Index = 0; Index < Entries.size(); ++Index)
			{
				// Valid paths beneath a container are contiguous in path order.
				auto& Path = Entries[Index].Path;
				if (Count && IsAuthoredOverridePathPrefix(Entries[Count - 1].Path, Path)) continue;
				Path.erase(ReplacementEnd(Path), Path.end());
				if (Count != Index) Entries[Count] = std::move(Entries[Index]);
				++Count;
			}
			Entries.resize(Count);
		}

		auto CompareToken(const FAuthoredOverridePathToken& Left,
			const FAuthoredOverridePathToken& Right) -> std::strong_ordering
		{
			if (Left.Kind != Right.Kind) return Left.Kind < Right.Kind
				? std::strong_ordering::less : std::strong_ordering::greater;
			const Private::FArchiveFieldKey LeftKey{Left.DeclaringType, Left.FieldName};
			const Private::FArchiveFieldKey RightKey{Right.DeclaringType, Right.FieldName};
			if (const auto Order = LeftKey <=> RightKey; Order != 0) return Order;
			if (Left.Index != Right.Index) return Left.Index < Right.Index
				? std::strong_ordering::less : std::strong_ordering::greater;
			return Left.MapKeyToken <=> Right.MapKeyToken;
		}

		auto TokenEqual(const FAuthoredOverridePathToken& Left,
			const FAuthoredOverridePathToken& Right) -> bool
		{
			return CompareToken(Left, Right) == 0;
		}

		auto FindEntry(std::vector<FAuthoredOverrideEntry>& Entries,
			const FAuthoredOverridePath& Path)
		{
			return std::lower_bound(Entries.begin(), Entries.end(), Path,
				[](const FAuthoredOverrideEntry& Entry, const FAuthoredOverridePath& Candidate) {
					return CompareAuthoredOverridePaths(Entry.Path, Candidate) < 0;
				});
		}
	}

	auto FAuthoredOverridePathToken::Field(FName DeclaringType, FName FieldName)
		-> FAuthoredOverridePathToken
	{
		return {.Kind = EAuthoredOverridePathTokenKind::Field,
			.DeclaringType = DeclaringType, .FieldName = FieldName};
	}

	auto FAuthoredOverridePathToken::FixedArrayElement(uint64 Index) -> FAuthoredOverridePathToken
	{
		return {.Kind = EAuthoredOverridePathTokenKind::FixedArrayElement, .Index = Index};
	}

	auto FAuthoredOverridePathToken::ArrayElement(uint64 Index) -> FAuthoredOverridePathToken
	{
		return {.Kind = EAuthoredOverridePathTokenKind::ArrayElement, .Index = Index};
	}

	auto FAuthoredOverridePathToken::MapValue(FByteBuffer CanonicalKeyToken)
		-> FAuthoredOverridePathToken
	{
		return {.Kind = EAuthoredOverridePathTokenKind::MapValue,
			.MapKeyToken = std::move(CanonicalKeyToken)};
	}

	auto CompareAuthoredOverridePaths(const FAuthoredOverridePath& Left,
		const FAuthoredOverridePath& Right) -> std::strong_ordering
	{
		const size_t Shared = std::min(Left.size(), Right.size());
		for (size_t Index = 0; Index < Shared; ++Index)
			if (const auto Order = CompareToken(Left[Index], Right[Index]); Order != 0) return Order;
		return Left.size() <=> Right.size();
	}

	auto IsAuthoredOverridePathPrefix(const FAuthoredOverridePath& Prefix,
		const FAuthoredOverridePath& Path) -> bool
	{
		if (Prefix.size() > Path.size()) return false;
		for (size_t Index = 0; Index < Prefix.size(); ++Index)
			if (!TokenEqual(Prefix[Index], Path[Index])) return false;
		return true;
	}

	auto ValidateAuthoredOverridePath(DObject* Object, const FAuthoredOverridePath& Path,
		FAuthoredOverrideDiagnostic* OutDiagnostic) -> bool
	{
		FAuthoredOverrideDiagnostic Diagnostic;
		if (!Object || !Object->GetClass()) Diagnostic.Reason = EPathError::InvalidObject;
		else if (Object->IsTemplateObject()) Diagnostic.Reason = EPathError::TemplateObject;
		else if (ValidatePathTokens(Path, Diagnostic)) Diagnostic.Reason = ResolveOverridePath(*Object, Path);
		if (OutDiagnostic) *OutDiagnostic = Diagnostic;
		return Diagnostic.Reason == EPathError::None;
	}

	auto FOverridableManager::OverrideProperty(DObject& Object, const FAuthoredOverridePath& Path,
		EAuthoredOverrideProvenance Provenance, FAuthoredOverrideDiagnostic* OutDiagnostic) -> bool
	{
		if (Provenance != EAuthoredOverrideProvenance::Forced)
		{
			if (OutDiagnostic) *OutDiagnostic = {
				.Reason = EAuthoredOverrideFailureReason::InvalidProvenance};
			return false;
		}
		if (!ValidateAuthoredOverridePath(&Object, Path, OutDiagnostic)) return false;
		for (;;)
		{
			auto Current = std::atomic_load_explicit(&Object.OverriddenProperties, std::memory_order_acquire);
			auto Next = Current ? std::make_shared<FOverriddenPropertySet>(*Current)
				: std::make_shared<FOverriddenPropertySet>();
			auto It = FindEntry(Next->Entries, Path);
			Next->Entries.insert(It, {Path, Provenance});
			CoalesceSortedReplacements(Next->Entries);
			std::shared_ptr<const FOverriddenPropertySet> Published = std::move(Next);
			if (std::atomic_compare_exchange_weak_explicit(&Object.OverriddenProperties, &Current, Published,
				std::memory_order_release, std::memory_order_acquire))
			{
				if (OutDiagnostic) OutDiagnostic->Reset();
				return true;
			}
		}
	}

	namespace
	{
		auto ValidateReplacements(DObject& Object, std::vector<FAuthoredOverrideEntry>& Entries,
			FAuthoredOverrideDiagnostic* OutDiagnostic) -> bool
		{
			for (const auto& Entry : Entries)
			{
				if (Entry.Provenance != EAuthoredOverrideProvenance::Forced)
				{
					if (OutDiagnostic) *OutDiagnostic = {.Reason = EAuthoredOverrideFailureReason::InvalidProvenance};
					return false;
				}
				if (!ValidateAuthoredOverridePath(&Object, Entry.Path, OutDiagnostic)) return false;
			}
			std::ranges::sort(Entries, PathLess);
			for (size_t Index = 1; Index < Entries.size(); ++Index)
			{
				if (CompareAuthoredOverridePaths(Entries[Index - 1].Path, Entries[Index].Path) != 0) continue;
				if (OutDiagnostic) *OutDiagnostic = {.Reason = EPathError::DuplicatePath};
				return false;
			}
			return true;
		}
	}

	auto FOverridableManager::RestoreOverriddenPropertyOperation(DObject& Object, std::span<const FAuthoredOverrideEntry> Entries,
		FAuthoredOverrideDiagnostic* OutDiagnostic) -> bool
	{
		std::vector<FAuthoredOverrideEntry> Sorted(Entries.begin(), Entries.end());
		if (!ValidateReplacements(Object, Sorted, OutDiagnostic)) return false;
		Publish(Object, std::move(Sorted));
		if (OutDiagnostic) OutDiagnostic->Reset();
		return true;
	}

	auto FOverridableManager::Publish(DObject& Object, std::vector<FAuthoredOverrideEntry> Entries) -> void
	{
		CoalesceSortedReplacements(Entries);
		std::shared_ptr<const FOverriddenPropertySet> Published;
		if (!Entries.empty())
		{
			auto Set = std::make_shared<FOverriddenPropertySet>();
			Set->Entries = std::move(Entries);
			Published = std::move(Set);
		}
		std::atomic_store_explicit(&Object.OverriddenProperties, std::move(Published), std::memory_order_release);
	}

	auto FOverridableManager::RestoreOverriddenPropertyOperation(
		std::unique_ptr<FOverriddenPropertyRestoreContext> Context, FAuthoredOverrideDiagnostic* OutDiagnostic) -> bool
	{
		auto Fail = [&](EAuthoredOverrideFailureReason Reason) {
			if (OutDiagnostic) *OutDiagnostic = {.Reason = Reason};
			return false;
		};
		if (!Context || !Context->IsEligible()) return Fail(EAuthoredOverrideFailureReason::ArchiveFailure);
		auto* Object = Context->Target.ResolveObjectPtr();
		if (!Object) return Fail(EAuthoredOverrideFailureReason::InvalidObject);
		if (Context->Reason == EOverrideRestoreFallbackReason::None)
		{
			if (Object->IsTemplateObject()) return Fail(EAuthoredOverrideFailureReason::InvalidObject);
			if (!Object->GetClass() || !Object->GetClass()->UsesDefaultObjectSerializer(*Object))
				return Fail(EAuthoredOverrideFailureReason::SchemaMismatch);
			for (const auto& [Name, Key] : Context->Types)
			{
				DStructBase* Current = FindClassByQualifiedName(Name);
				if (!Current) Current = FindStructByQualifiedName(Name);
				if (!Current || Key.ResolveObjectPtr() != Current) return Fail(EAuthoredOverrideFailureReason::SchemaMismatch);
			}
			std::ranges::sort(Context->Candidates, PathLess);
		}
		else if (!ValidateReplacements(*Object, Context->Candidates, OutDiagnostic)) return false;
		Publish(*Object, std::move(Context->Candidates));
		if (OutDiagnostic) OutDiagnostic->Reset();
		return true;
	}

	auto FOverridableManager::ClearOverriddenProperty(DObject& Object, const FAuthoredOverridePath& Path) -> bool
	{
		if (Path.empty()) return false;
		const FAuthoredOverridePath Boundary(Path.begin(), ReplacementEnd(Path));
		for (;;)
		{
			auto Current = std::atomic_load_explicit(&Object.OverriddenProperties, std::memory_order_acquire);
			if (!Current) return false;
			auto Next = std::make_shared<FOverriddenPropertySet>(*Current);
			auto It = FindEntry(Next->Entries, Boundary);
			if (It == Next->Entries.end() || CompareAuthoredOverridePaths(It->Path, Boundary) != 0) return false;
			Next->Entries.erase(It);
			std::shared_ptr<const FOverriddenPropertySet> Published = Next->Entries.empty()
				? std::shared_ptr<const FOverriddenPropertySet>{} : std::move(Next);
			if (std::atomic_compare_exchange_weak_explicit(&Object.OverriddenProperties, &Current, Published,
				std::memory_order_release, std::memory_order_acquire)) return true;
		}
	}

	auto FOverridableManager::ClearOverriddenPropertySubtree(DObject& Object, const FAuthoredOverridePath& Path) -> uint64
	{
		if (Path.empty()) return 0;
		const FAuthoredOverridePath Boundary(Path.begin(), ReplacementEnd(Path));
		if (Boundary.empty()) return 0;
		for (;;)
		{
			auto Current = std::atomic_load_explicit(&Object.OverriddenProperties, std::memory_order_acquire);
			if (!Current) return 0;
			auto Next = std::make_shared<FOverriddenPropertySet>(*Current);
			const size_t Before = Next->Entries.size();
			std::erase_if(Next->Entries, [&](const FAuthoredOverrideEntry& Entry) {
				return IsAuthoredOverridePathPrefix(Boundary, Entry.Path);
			});
			const uint64 Removed = static_cast<uint64>(Before - Next->Entries.size());
			if (Removed == 0) return 0;
			std::shared_ptr<const FOverriddenPropertySet> Published = Next->Entries.empty()
				? std::shared_ptr<const FOverriddenPropertySet>{} : std::move(Next);
			if (std::atomic_compare_exchange_weak_explicit(&Object.OverriddenProperties, &Current, Published,
				std::memory_order_release, std::memory_order_acquire)) return Removed;
		}
	}

	auto FOverridableManager::ResetOverriddenProperties(DObject& Object) -> void
	{
		std::atomic_store_explicit(&Object.OverriddenProperties,
			std::shared_ptr<const FOverriddenPropertySet>{}, std::memory_order_release);
	}

	auto FOverridableManager::GetOverriddenProperties(const DObject& Object) -> std::shared_ptr<const FOverriddenPropertySet>
	{
		return std::atomic_load_explicit(&Object.OverriddenProperties, std::memory_order_acquire);
	}

	auto FOverridableManager::CopyOverriddenProperties(DObject& Object, const DObject& Source,
		FAuthoredOverrideDiagnostic* OutDiagnostic, EDuplicateMode Mode) -> bool
	{
		const auto State = GetOverriddenProperties(Source);
		if (Mode == EDuplicateMode::PIE && Object.GetClass() && Object.GetClass() == Source.GetClass()
			&& !Object.IsTemplateObject() && (!State || std::ranges::all_of(State->GetEntries(), [&](const auto& Entry) {
				return ValidateAuthoredOverridePath(&Object, Entry.Path);
			})))
		{
			// The set contains no object pointers. Each object's next edit publishes its own replacement.
			std::atomic_store_explicit(&Object.OverriddenProperties, State, std::memory_order_release);
			if (OutDiagnostic) OutDiagnostic->Reset();
			return true;
		}
		return RestoreOverriddenPropertyOperation(Object, State ? std::span(State->GetEntries()) : std::span<const FAuthoredOverrideEntry>{}, OutDiagnostic);
	}

	auto FOverriddenPropertySet::GetOverriddenPropertyOperation(const FAuthoredOverridePath& Path) const -> FOverriddenPropertyQuery
	{
		FOverriddenPropertyQuery Result;
		for (const auto& Entry : Entries)
		{
			if (IsAuthoredOverridePathPrefix(Entry.Path, Path))
				return {EOverriddenPropertyOperation::Replace, Entry.Path.size() < Path.size(), false,
					static_cast<uint32>(Entry.Path.size()), Entry.Provenance};
			Result.bHasOverriddenDescendants |= IsAuthoredOverridePathPrefix(Path, Entry.Path);
		}
		return Result;
	}

	auto FOverridableManager::GetOverriddenPropertyOperation(DObject& Object, const FAuthoredOverridePath& Path)
		-> std::expected<FOverriddenPropertyQuery, FAuthoredOverrideDiagnostic>
	{
		FAuthoredOverrideDiagnostic Diagnostic;
		if (!Path.empty() && !ValidateAuthoredOverridePath(&Object, Path, &Diagnostic)) return std::unexpected(Diagnostic);
		const auto State = GetOverriddenProperties(Object);
		return State ? State->GetOverriddenPropertyOperation(Path) : FOverriddenPropertyQuery{};
	}

	auto FOverridableManager::GetOverriddenPropertyOperation(DObject& Object, const FPropertyVisitorPath& Path)
		-> std::expected<FOverriddenPropertyQuery, FAuthoredOverrideDiagnostic>
	{
		auto Durable = Path.ToDurablePath();
		if (!Durable) return std::unexpected(FAuthoredOverrideDiagnostic{.Reason = Durable.error()});
		return GetOverriddenPropertyOperation(Object, *Durable);
	}

	auto FOverridableManager::GetOverriddenPropertyEntries(const DObject& Object) -> std::vector<FAuthoredOverrideEntry>
	{
		const auto State = GetOverriddenProperties(Object);
		return State ? State->GetEntries() : std::vector<FAuthoredOverrideEntry>{};
	}
}
