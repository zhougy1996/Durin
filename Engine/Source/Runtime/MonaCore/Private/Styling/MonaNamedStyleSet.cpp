#include "Styling/MonaNamedStyleSet.h"

namespace Durin
{
	auto FMonaNamedStyleSet::FindEntry(FName Key) const -> const FEntry*
	{
		for (auto* Set = this; Set; Set = Set->Parent.get())
			if (const auto It = Set->Entries.find(Key); It != Set->Entries.end())
				return &It->second;
		return nullptr;
	}

	auto FMonaNamedStyleSet::Lookup(FName Key, FName Type, std::type_index NativeType, bool Required) const -> const void*
	{
		const auto* Entry = FindEntry(Key);
		if (Entry && Entry->Matches(Type, NativeType)) return Entry->Value.get();
		if (!Entry && !Required) return nullptr;
		{
			std::lock_guard Guard(DiagnosticLock);
			if (!Reported[Key].insert(Type).second) return nullptr;
		}
		DURIN_WARN("Style set '{}' {} entry '{}' for type '{}'", Name.ToString(),
			Entry ? "has an incompatible" : "has no", Key.ToString(), Type.ToString());
		return nullptr;
	}

	auto FMonaNamedStyleSet::GetResources() const -> FImages
	{
		FImages Result;
		std::unordered_set<FName> SeenKeys;
		std::unordered_set<const FMonaImageData*> SeenImages;
		for (auto* Set = this; Set; Set = Set->Parent.get())
		{
			for (const auto& [Key, Entry] : Set->Entries)
			{
				if (!SeenKeys.insert(Key).second) continue;
				for (const auto& Image : Entry.Images)
					if (SeenImages.insert(Image.get()).second) Result.push_back(Image);
			}
		}
		return Result;
	}

	FMonaStyleSetBuilder::FMonaStyleSetBuilder(FName Name, FMonaNamedStyleSet::FRevision Parent)
	{
		if (Name.IsNone()) return;
		for (auto* Set = Parent.get(); Set; Set = Set->Parent.get())
			if (Set->Name == Name) return;
		Draft.reset(new FMonaNamedStyleSet(Name, std::move(Parent)));
	}

	auto FMonaStyleSetBuilder::Insert(FName Key, FMonaNamedStyleSet::FEntry Entry, bool Fallback) -> bool
	{
		if (!Draft || Key.IsNone() || Entry.Type.IsNone()) return false;
		if (const auto& Parent = Draft->Parent)
		{
			const auto* Inherited = Parent->FindEntry(Key);
			if (Inherited && !Inherited->Matches(Entry.Type, Entry.NativeType)) return false;
		}
		if (!Draft->Entries.try_emplace(Key, std::move(Entry)).second) return false;
		if (Fallback) Draft->FallbackKeys.push_back(Key);
		return true;
	}

	auto FMonaStyleSetBuilder::Build() -> FMonaNamedStyleSet::FRevision
	{
		return std::move(Draft);
	}
}
