#include "PropertyEditor/DetailFilters.h"
#include "PropertyEditor/DetailRowBindings.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		// All inspectors in the editor share favorites, while their filter modes are independent.
		struct FDetailFavorites
		{
			const std::string File = FPaths::LaunchConfigsDir() + "DetailsFavorites.txt";
			std::set<std::string> Keys;
			uint64 Revision = 0;
			bool Readable = true;

			FDetailFavorites()
			{
				std::error_code Error;
				if (!std::filesystem::exists(File, Error))
				{
					Readable = !Error;
					return;
				}
				const auto Text = FFileHelper::LoadFileToString(File);
				Readable = Text.has_value();
				if (!Text) return;
				for (auto Line : *Text | std::views::split('\n'))
					if (!Line.empty()) Keys.emplace(Line.begin(), Line.end());
			}

			auto Set(const std::string& Key, bool Add) -> bool
			{
				if (!Readable) return false;
				if (Keys.contains(Key) == Add) return true;
				auto Next = Keys;
				if (Add) Next.insert(Key);
				else Next.erase(Key);
				std::string Text;
				for (const auto& Path : Next) Text += Path + '\n';
				if (!FFileHelper::SaveArrayToFileAtomically(std::as_bytes(std::span(Text)), File)) return false;
				Keys = std::move(Next);
				++Revision;
				return true;
			}
		};

		auto FavoritesStore() -> FDetailFavorites&
		{
			static FDetailFavorites Store;
			return Store;
		}
	}

	FDetailFilterTarget::FDetailFilterTarget(const FDetailPropertyBinding& Row, bool Inline)
	{
		// Treat one vector or rotator as one property, even when search projects a single axis.
		Handle = std::dynamic_pointer_cast<FPropertyHandleBase>(Inline ? Row.StructHandle : Row.GetHandle());
		if (!Handle) return;
		const auto& First = static_cast<const FPropertyHandleBase&>(Handle->GetFirstHandle());
		const auto Node = First.GetPropertyNode();
		if (!Node || !Node->GetObject()) return;
		Key = Node->GetObject()->GetClass()->GetQualifiedName().ToString();
		for (const auto& Segment : Node->GetPath().Path)
		{
			if (Segment.Property->GetMetaData("AdvancedDisplay") == "true") Advanced = true;
			Key += "." + Segment.Property->NamePrivate.ToString();
			if (Segment.Selector == EPropertyPathSelector::StaticArrayIndex)
				Key += std::format("[{}]", Segment.Index);
			else if (Segment.Selector != EPropertyPathSelector::None)
			{
				// A dynamic index could silently start pointing to another item.
				Key.clear();
				break;
			}
		}
		if (std::holds_alternative<std::shared_ptr<FCollectionPropertyEdit>>(Row.Binding)) Key.clear();
	}

	auto FDetailFilterTarget::GetHandle() const -> std::shared_ptr<IPropertyHandle>
	{
		return Handle;
	}

	auto FDetailFilterTarget::MatchesModified(FDetailBindingSet& Rows, std::function<void()> OnChanged) const -> bool
	{
		if (!Handle) return false;
		const bool Modified = Handle->DiffersFromDefault();
		// An excluded row must be able to reappear after an edit or undo.
		Rows.Bind(Handle, [Compared = Handle, Modified, OnChanged = std::move(OnChanged)](bool) {
			if (Compared->DiffersFromDefault() != Modified) OnChanged();
			return true;
		});
		return Modified;
	}

	auto FDetailFilterTarget::IsFavorite() const -> bool
	{
		return !Key.empty() && FavoritesStore().Keys.contains(Key);
	}

	auto FDetailFilterTarget::FavoriteAction(const FDetailWidgetContext& Context) const -> FDetailMenuItem
	{
		if (Key.empty()) return {};
		const bool Add = !IsFavorite();
		return {Add ? "Add to Favorites" : "Remove from Favorites",
			[Path = Key, Add, Current = Context.IsCurrent, Report = Context.ReportError] {
				if (Current() && !FavoritesStore().Set(Path, Add)) Report("Could not save Details favorites.");
			}};
	}

	auto FDetailFilters::NeedsRefresh() const -> bool
	{
		return Dirty || FavoritesRevision != FavoritesStore().Revision;
	}

	auto FDetailFilters::BeginProjection() -> void
	{
		Dirty = false;
		FavoritesRevision = FavoritesStore().Revision;
	}
}
