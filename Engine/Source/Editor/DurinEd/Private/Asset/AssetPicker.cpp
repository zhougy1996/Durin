#include "Asset/AssetPicker.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"
#include "Thumbnail/ThumbnailManager.h"

#include "Asset/Asset.h"
#include "Thumbnail/AssetThumbnailPool.h"
#include "DObject/Class.h"
#include "AssetRegistry/Catalog.h"
#include "Asset/AssetDragDrop.h"
#include "Misc/StringHelper.h"
#include "MonaImGui.h"
#include "MonaCoreGlobals.h"
#include "MonaUIBackend.h"
#include "Icons/FontAwesomeIcons.h"
#include "ThirdParty/ImGui/imgui_internal.h"

namespace Durin::AssetPicker
{
	namespace
	{
		auto RequestThumbnail(const FAssetCatalogEntry& Entry) -> FAssetThumbnailView
		{
			if (!Entry || !Entry.Package) return {};
			auto& Pool = GetDefaultThumbnailManager().GetSharedPool();
			return Pool.AccessTexture(*Entry.Asset, EAssetThumbnailPriority::Visible);
		}

		auto DrawThumbnail(const FAssetThumbnailView& View, ImVec2 Position, float Size) -> void
		{
			bool bDrawn = false;
			if (View.State == EAssetThumbnailState::Ready && View.Texture && View.Width && View.Height
				&& Mona::GetActiveUIBackend())
			{
				const float Scale = Size / static_cast<float>(std::max(View.Width, View.Height));
				const FVector2f Extent(View.Width * Scale, View.Height * Scale);
				ImGui::SetCursorScreenPos(ImVec2(Position.x + (Size - Extent.x) * 0.5f,
					Position.y + (Size - Extent.y) * 0.5f));
				bDrawn = Mona::GetActiveUIBackend()->DrawImage(View.Texture, Extent);
			}
			if (!bDrawn)
			{
				ImDrawList* DrawList = ImGui::GetWindowDrawList();
				DrawList->AddRectFilled(Position, ImVec2(Position.x + Size, Position.y + Size),
					ImGui::GetColorU32(ImGuiCol_FrameBg), ImGui::GetStyle().FrameRounding);
				const ImVec2 IconSize = ImGui::CalcTextSize(Icons::File);
				DrawList->AddText(ImVec2(Position.x + (Size - IconSize.x) * 0.5f,
					Position.y + (Size - IconSize.y) * 0.5f),
					ImGui::GetColorU32(ImGuiCol_TextDisabled), Icons::File);
			}
			// Submit the full preview footprint, including for placeholders. Restoring
			// a cursor after the final selectable without an item violates ImGui's
			// window-boundary contract when the popup ends.
			ImGui::SetCursorScreenPos(Position);
			ImGui::Dummy(ImVec2(Size, Size));
		}

		auto DrawAssetTooltip(std::string_view PathString,
			const FAssetCatalogEntry& Entry, const FAssetThumbnailView& View) -> void
		{
			if (!ImGui::BeginTooltip()) return;
			const float Size = MonaImGui::ScaleUI(192.0f);
			DrawThumbnail(View, ImGui::GetCursorScreenPos(), Size);
			ImGui::TextUnformatted(PathString.data(), PathString.data() + PathString.size());
			if (Entry) ImGui::TextDisabled("%s", Entry.Asset->AssetClassName.c_str());
			if (View.State == EAssetThumbnailState::Failed && !View.Diagnostic.empty())
				ImGui::TextWrapped("%s", View.Diagnostic.c_str());
			ImGui::EndTooltip();
		}

		auto Accepts(const FAssetData& Asset, const DClass* RequiredClass, EAssetClassPolicy ClassPolicy,
			std::string_view PathPrefix, decltype(FAssetPickerConfig::AcceptsAsset) AcceptsAsset) -> bool
		{
			return !Asset.IsRedirector() && MatchesPathPrefix(Asset.AssetPath.ToString(), PathPrefix)
				&& MatchesClass(FindClassByQualifiedName(Asset.AssetClassName), RequiredClass, ClassPolicy)
				&& (!AcceptsAsset || AcceptsAsset(Asset));
		}

		struct FPickerSearch : ISearch
		{
			const DClass* RequiredClass = nullptr;
			EAssetClassPolicy ClassPolicy = EAssetClassPolicy::Derived;
			std::string PathPrefix;
			decltype(FAssetPickerConfig::AcceptsAsset) AcceptsAsset = nullptr;
			std::set<FTopLevelAssetPath> Candidates;
			std::string SearchText;
			uint32 Limit = 0;
			std::vector<FTopLevelAssetPath> MatchingPaths;
			bool bTruncated = false;

			bool bFullRefresh = true;
			std::unordered_set<FTopLevelAssetPath> PendingPaths;
			FDelegateHandle QueryChanged;
			FPickerSearch()
			{
				QueryChanged = OnAssetQueryChanged().AddLambda([this](const FContentChangeBatch& Batch) { QueueChanges(Batch); });
			}
			~FPickerSearch() override { OnAssetQueryChanged().Remove(QueryChanged); }
			auto Matches() const -> std::span<const FTopLevelAssetPath> override { return MatchingPaths; }
			auto IsTruncated() const -> bool override { return bTruncated; }

			void QueueChanges(const FContentChangeBatch& Batch)
			{
				bFullRefresh |= Batch.bFullRefresh;
				if (bFullRefresh) return;
				for (const auto& Change : Batch.Changes)
				{
					for (const auto* Name : {&Change.OldAssetPath, &Change.NewAssetPath})
					{
						FTopLevelAssetPath Path;
						if (MatchesPathPrefix(*Name, PathPrefix) && FTopLevelAssetPath::TryCreate(*Name, Path))
							PendingPaths.insert(std::move(Path));
					}
				}
			}

			auto IsSelectable(const FTopLevelAssetPath& Path) const -> bool override
			{
				const auto Entry = FindAssetExact(Path);
				return Entry && Accepts(*Entry.Asset, RequiredClass, ClassPolicy, PathPrefix, AcceptsAsset);
			}

			auto Update(const FAssetPickerConfig& Config, std::string_view Text) -> bool override
			{
				bool bResetSearch = Text != SearchText || Limit != Config.MaxSearchResults;
				std::optional<FTopLevelAssetPath> FirstChangedMatch;
				if (bFullRefresh || RequiredClass != Config.RequiredClass || AcceptsAsset != Config.AcceptsAsset
					|| ClassPolicy != Config.ClassPolicy || PathPrefix != Config.PathPrefixFilter)
				{
					RequiredClass = Config.RequiredClass;
					AcceptsAsset = Config.AcceptsAsset;
					ClassPolicy = Config.ClassPolicy;
					PathPrefix = Config.PathPrefixFilter;
					const auto Snapshot = CaptureAssetQuerySnapshot();
					// The snapshot includes changes dispatched synchronously by the query.
					bFullRefresh = false;
					PendingPaths.clear();
					Candidates.clear();
					for (const auto& [Path, Asset] : Snapshot.Assets)
						if (Accepts(Asset, RequiredClass, ClassPolicy, PathPrefix, AcceptsAsset)) Candidates.insert(Path);
					bResetSearch = true;
				}
				else
				{
					// Resolving a path may deliver another batch. Leave it for the next draw.
					for (const auto& Path : std::exchange(PendingPaths, {}))
					{
						const bool bChanged = IsSelectable(Path)
							? Candidates.insert(Path).second : Candidates.erase(Path) != 0;
						if (bChanged && !bResetSearch && (!FirstChangedMatch || Path < *FirstChangedMatch)
							&& StringUtils::ContainsInsensitive(Path.ToString(), Text))
							FirstChangedMatch = Path;
					}
				}
				if (!bResetSearch && !FirstChangedMatch) return false;
				SearchText = Text;
				Limit = Config.MaxSearchResults;
				if (bResetSearch) MatchingPaths.clear();
				else MatchingPaths.erase(std::ranges::lower_bound(MatchingPaths, *FirstChangedMatch), MatchingPaths.end());
				bTruncated = false;
				// Preserve the unaffected prefix and refill up to the visible result limit.
				auto Next = MatchingPaths.empty() ? Candidates.begin() : Candidates.upper_bound(MatchingPaths.back());
				for (; Next != Candidates.end(); ++Next)
				{
					if (!StringUtils::ContainsInsensitive(Next->ToString(), Text)) continue;
					if (MatchingPaths.size() == Limit)
					{
						bTruncated = true;
						break;
					}
					MatchingPaths.push_back(*Next);
				}
				return true;
			}
		};

		struct FPickerPopup final : FPickerSearch
		{
			ImGuiID EndFrameHook = 0;
			ImGuiID ShutdownHook = 0;
			int LastDrawnFrame = -1;
		};

		// A host window can disappear without submitting its combo again.
		void ReleaseClosedPicker(ImGuiContext* Context, ImGuiContextHook* Hook)
		{
			auto* Popup = static_cast<FPickerPopup*>(Hook->UserData);
			if (Hook->Type == ImGuiContextHookType_EndFramePost && Popup->LastDrawnFrame == Context->FrameCount
				&& std::ranges::any_of(Context->OpenPopupStack, [&](const ImGuiPopupData& Open) { return Open.PopupId == Hook->Owner; }))
				return;
			ImGui::RemoveContextHook(Context, Popup->EndFrameHook);
			ImGui::RemoveContextHook(Context, Popup->ShutdownHook);
			IM_DELETE(Popup);
		}

		auto GetOpenPicker() -> FPickerPopup&
		{
			auto* Context = ImGui::GetCurrentContext();
			const ImGuiID PopupId = Context->BeginPopupStack.back().PopupId;
			for (const auto& Hook : Context->Hooks)
				if (Hook.Type == ImGuiContextHookType_EndFramePost && Hook.Callback == ReleaseClosedPicker && Hook.Owner == PopupId)
					return *static_cast<FPickerPopup*>(Hook.UserData);

			auto* Popup = IM_NEW(FPickerPopup)();
			ImGuiContextHook Hook;
			Hook.Owner = PopupId;
			Hook.UserData = Popup;
			Hook.Callback = ReleaseClosedPicker;
			Hook.Type = ImGuiContextHookType_EndFramePost;
			Popup->EndFrameHook = ImGui::AddContextHook(Context, &Hook);
			Hook.Type = ImGuiContextHookType_Shutdown;
			Popup->ShutdownHook = ImGui::AddContextHook(Context, &Hook);
			return *Popup;
		}

		// Reserves the action group using half-spacing at both edges and full spacing
		// between actions, keeping the group centered without an arbitrary trailing pad.
		auto GetTrailingActionsWidth(size_t ActionCount) -> float
		{
			if (ActionCount == 0) return 0.0f;
			const float ItemSpacing = ImGui::GetStyle().ItemSpacing.x;
			const float EdgePadding = ItemSpacing * 0.5f;
			const float InterActionSpacing = ItemSpacing;
			return EdgePadding * 2.0f
				+ static_cast<float>(ActionCount) * MonaImGui::GetCompactToolbarIconButtonWidth()
				+ static_cast<float>(ActionCount - 1) * InterActionSpacing;
		}

		template <size_t Capacity>
		auto ReadPayloadString(const std::array<char, Capacity>& Storage)
			-> std::optional<std::string_view>
		{
			const auto Terminator = std::ranges::find(Storage, '\0');
			if (Terminator == Storage.end()) return std::nullopt;
			return std::string_view(Storage.data(),
				static_cast<size_t>(std::distance(Storage.begin(), Terminator)));
		}
	}

	auto IsSelectable(const FTopLevelAssetPath& Path, const FAssetPickerConfig& Config) -> bool
	{
		const auto Entry = FindAssetExact(Path);
		return Entry && Accepts(*Entry.Asset, Config.RequiredClass, Config.ClassPolicy, Config.PathPrefixFilter, Config.AcceptsAsset);
	}

	auto MatchesPathPrefix(std::string_view AssetPath, std::string_view PathPrefix) -> bool
	{
		return PathPrefix.empty() || AssetPath.starts_with(PathPrefix);
	}

	auto MatchesClass(const DClass* Candidate, const DClass* Required, EAssetClassPolicy Policy) -> bool
	{
		if (!Candidate || !Required) return false;
		if (Policy == EAssetClassPolicy::Exact) return Candidate == Required;
		// DClass::IsChildOf is intentionally not exported across runtime modules, so follow
		// the public superclass chain here rather than coupling the picker to its implementation.
		for (const DClass* Current = Candidate; Current != nullptr; Current = Current->GetSuperClass())
		{
			if (Current == Required) return true;
		}
		return false;
	}

	auto GetAssetPathOrNone(const DObject* Object, std::string_view NoneLabel) -> std::string
	{
		return Object && Object->GetPackage() ? Object->GetObjectPath() : std::string(NoneLabel);
	}

	auto GetAssetPathOrNone(const DObject* Object, std::string_view ObjectPath, std::string_view NoneLabel) -> std::string
	{
		return ObjectPath.empty() ? GetAssetPathOrNone(Object, NoneLabel) : std::string(ObjectPath);
	}

	auto GetAssetPathDisplayName(
		std::string_view ObjectPath,
		EAssetPathDisplayMode DisplayMode) -> std::string
	{
		const size_t AssetSeparator = ObjectPath.find('.');
		if (DisplayMode == EAssetPathDisplayMode::AssetName)
		{
			const size_t NameStart = AssetSeparator == std::string_view::npos
				? ObjectPath.find_last_of('/') : AssetSeparator;
			return std::string(NameStart == std::string_view::npos
				? ObjectPath : ObjectPath.substr(NameStart + 1));
		}
		if (DisplayMode == EAssetPathDisplayMode::PackagePath)
		{
			if (AssetSeparator != std::string_view::npos)
				return std::string(ObjectPath.substr(0, AssetSeparator));
		}
		return std::string(ObjectPath);
	}

	auto CreateSearch() -> std::unique_ptr<ISearch>
	{
		return std::make_unique<FPickerSearch>();
	}

	auto LoadSelection(const FTopLevelAssetPath& Path, const FAssetPickerConfig& Config, std::string& Error) -> DObject*
	{
		std::optional<Durin::UnifiedError::FError> Failure;
		auto* Object = LoadObject<DObject>(Path, nullptr, &Failure);
		if (!Object) Error = Failure ? Failure->ToString() : "The selected asset could not be loaded.";
		else if (!MatchesClass(Object->GetClass(), Config.RequiredClass, Config.ClassPolicy))
			Error = "The loaded asset does not match the required class.";
		else return Object;
		return nullptr;
	}

	auto Draw(const FAssetPickerConfig& Config) -> FAssetPickerResult
	{
		FAssetPickerResult PickerResult;
		const bool bPathAssignment = Config.AssignmentMode == EAssetAssignmentMode::AssetPath;
		const bool bInvalidAction = Config.TrailingAction &&
			(!Config.TrailingAction->Icon || !Config.TrailingAction->ButtonId || !Config.TrailingAction->Execute);
		const bool bInvalidAdditionalAction = std::ranges::any_of(
			Config.AdditionalTrailingActions,
			[](const FAssetPickerAction& Action) {
				return !Action.Icon || !Action.ButtonId || !Action.Execute;
			});
		if (!Config.RequiredClass || !Config.ComboId || !Config.SearchId || Config.SearchText.empty() ||
			(bPathAssignment ? !Config.AssignPathSelection : !Config.AssignSelection) || Config.MaxSearchResults == 0 ||
			Config.MaxSearchResults > static_cast<uint32>(std::numeric_limits<int>::max()) || bInvalidAction || bInvalidAdditionalAction)
		{
			PickerResult.Error = "The asset picker configuration is incomplete.";
			return PickerResult;
		}

		const std::string_view NoneLabel = Config.NoneLabel ? Config.NoneLabel : "None";
		const std::string CurrentPath = GetAssetPathOrNone(Config.CurrentSelection, Config.CurrentSelectionPath, {});
		std::string Preview = CurrentPath.empty()
			? std::string(NoneLabel)
			: GetAssetPathDisplayName(CurrentPath, Config.PathDisplayMode);
		if (!Config.CurrentSelectionStatus.empty()) Preview += std::format(" [{}]", Config.CurrentSelectionStatus);
		const size_t ActionCount = (Config.TrailingAction ? 1u : 0u) + Config.AdditionalTrailingActions.size();
		if (ActionCount > 0)
		{
			ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - GetTrailingActionsWidth(ActionCount)));
		}
		else ImGui::SetNextItemWidth(-FLT_MIN);

		const ImGuiID PickerId = ImGui::GetID(Config.ComboId);
		const auto AssignObject = [&](DObject* Selection) {
			std::string Error;
			if (!Config.AssignSelection(Selection, Error))
			{
				PickerResult.Error = Error.empty() ? "The selected asset was rejected." : std::move(Error);
				return;
			}
			const std::string SelectedPath = GetAssetPathOrNone(Selection, {});
			PickerResult.bSelectionChanged = SelectedPath != CurrentPath;
		};
		const auto AssignPath = [&](std::string_view SelectionPath) {
			std::string Error;
			if (!Config.AssignPathSelection(SelectionPath, Error))
			{
				PickerResult.Error = Error.empty() ? "The selected asset path was rejected." : std::move(Error);
				return;
			}
			PickerResult.bSelectionChanged = SelectionPath != CurrentPath;
		};
		const bool bComboOpen = ImGui::BeginCombo(Config.ComboId, Preview.c_str(), ImGuiComboFlags_HeightLarge);
		const bool bPickerDisabled = (ImGui::GetItemFlags() & ImGuiItemFlags_Disabled) != 0;
		const ImVec2 PickerRectMin = ImGui::GetItemRectMin();
		const ImVec2 PickerRectMax = ImGui::GetItemRectMax();
		if (!CurrentPath.empty() && ImGui::IsItemHovered(
			ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled))
		{
			FTopLevelAssetPath Path;
			const FAssetCatalogEntry Entry = FTopLevelAssetPath::TryCreate(CurrentPath, Path)
				? FindAssetExact(Path) : FAssetCatalogEntry{};
			DrawAssetTooltip(CurrentPath, Entry, RequestThumbnail(Entry));
		}
		if (bComboOpen)
		{
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::InputTextWithHint(
				Config.SearchId,
				Config.SearchHint ? Config.SearchHint : "Search assets...",
				Config.SearchText.data(),
				Config.SearchText.size()
			);

			if (Config.bAllowNone && ImGui::Selectable(NoneLabel.data(), CurrentPath.empty()))
			{
				if (bPathAssignment) AssignPath({});
				else AssignObject(nullptr);
			}

			auto& Search = GetOpenPicker();
			Search.LastDrawnFrame = ImGui::GetFrameCount();
			Search.Update(Config, Config.SearchText.data());
			ImGuiListClipper Clipper;
			const float ThumbnailSize = std::max(MonaImGui::ScaleUI(40.0f), ImGui::GetTextLineHeight() * 2.0f);
			Clipper.Begin(static_cast<int>(Search.MatchingPaths.size()), ThumbnailSize + ImGui::GetStyle().ItemSpacing.y);
			while (Clipper.Step())
			{
				for (int Index = Clipper.DisplayStart; Index < Clipper.DisplayEnd; ++Index)
				{
					const FTopLevelAssetPath& Path = Search.MatchingPaths[Index];
					const std::string PathString = Path.ToString();
					const bool bSelected = CurrentPath == PathString;
					const std::string DisplayPath = GetAssetPathDisplayName(PathString, Config.PathDisplayMode);
					const ImVec2 RowMin = ImGui::GetCursorScreenPos();
					const float RowWidth = ImGui::GetContentRegionAvail().x;
					const bool bChosen = ImGui::Selectable(std::format("##{}", PathString).c_str(),
						bSelected, 0, ImVec2(0.0f, ThumbnailSize));
					const bool bHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal);
					if (ImGui::IsItemVisible())
					{
						const auto Entry = FindAssetExact(Path);
						const auto Thumbnail = RequestThumbnail(Entry);
						ImDrawList* DrawList = ImGui::GetWindowDrawList();
						DrawList->PushClipRect(RowMin, ImVec2(RowMin.x + RowWidth, RowMin.y + ThumbnailSize), true);
						DrawThumbnail(Thumbnail, RowMin, ThumbnailSize);
						const float TextX = RowMin.x + ThumbnailSize + ImGui::GetStyle().ItemSpacing.x;
						DrawList->AddText(ImVec2(TextX, RowMin.y), ImGui::GetColorU32(ImGuiCol_Text), DisplayPath.c_str());
						const std::string PackagePath = Path.GetPackagePath().ToString();
						DrawList->AddText(ImVec2(TextX, RowMin.y + ImGui::GetTextLineHeight()),
							ImGui::GetColorU32(ImGuiCol_TextDisabled), PackagePath.c_str());
						DrawList->PopClipRect();
						if (bHovered) DrawAssetTooltip(PathString, Entry, Thumbnail);
					}
					if (!bChosen) continue;
					if (!Search.IsSelectable(Path))
					{
						PickerResult.Error = "The selected asset is no longer available or compatible.";
						continue;
					}
					if (bPathAssignment)
					{
						AssignPath(PathString);
						continue;
					}
					if (auto* Loaded = LoadSelection(Path, Config, PickerResult.Error)) AssignObject(Loaded);
				}
			}
			if (Search.MatchingPaths.empty()) ImGui::TextDisabled("No matching assets.");
			else if (Search.bTruncated)
				ImGui::TextDisabled("Showing the first %u matches. Refine the search to see more.", Config.MaxSearchResults);
			ImGui::EndCombo();
		}

		if (!bPickerDisabled
			&& ImGui::BeginDragDropTargetCustom(ImRect(PickerRectMin, PickerRectMax), PickerId))
		{
			const ImGuiPayload* Payload = ImGui::AcceptDragDropPayload(
				AssetDragDropPayloadType,
				ImGuiDragDropFlags_AcceptBeforeDelivery
					| ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
			if (Payload)
			{
				std::string DropError;
				FTopLevelAssetPath DroppedPath;
				bool bCompatible = false;
				if (Payload->DataSize != sizeof(FAssetDragDropPayload))
					DropError = "The dragged asset payload is invalid.";
				else
				{
					const auto* AssetPayload = static_cast<const FAssetDragDropPayload*>(Payload->Data);
					const std::optional<std::string_view> Path = ReadPayloadString(AssetPayload->AssetPath);
					const std::optional<std::string_view> ClassName = ReadPayloadString(AssetPayload->AssetClassName);
					const DClass* CandidateClass = ClassName
						? FindClassByQualifiedName(*ClassName) : nullptr;
					if (!Path || !ClassName)
						DropError = "The dragged asset payload is not terminated.";
					else if (const auto PathValidation = FTopLevelAssetPath::TryCreateWithDiagnostic(*Path, DroppedPath); !PathValidation)
					{
						DropError = ToString(PathValidation.error());
					}
					else if (!MatchesPathPrefix(*Path, Config.PathPrefixFilter))
						DropError = "The dragged asset is outside the allowed path.";
					else if (!MatchesClass(CandidateClass, Config.RequiredClass, Config.ClassPolicy))
						DropError = "The dragged asset does not match the required class.";
					else bCompatible = true;
				}

				ImGui::GetWindowDrawList()->AddRect(
					PickerRectMin, PickerRectMax,
					MonaImGui::GetThemeColorU32(bCompatible
						? MonaImGui::EUIThemeColor::Success
						: MonaImGui::EUIThemeColor::Error),
					ImGui::GetStyle().FrameRounding, 0, 2.0f);
				if (!bCompatible && ImGui::IsMouseHoveringRect(PickerRectMin, PickerRectMax))
					ImGui::SetTooltip("%s", DropError.c_str());

				if (bCompatible && Payload->IsDelivery())
				{
					if (bPathAssignment) AssignPath(DroppedPath.ToString());
					else if (auto* Loaded = LoadSelection(DroppedPath, Config, PickerResult.Error)) AssignObject(Loaded);
				}
			}
			ImGui::EndDragDropTarget();
		}

		bool bFirstAction = true;
		const auto DrawAction = [&](const FAssetPickerAction& Action)
		{
			const float ItemSpacing = ImGui::GetStyle().ItemSpacing.x;
			ImGui::SameLine(0.0f, bFirstAction ? ItemSpacing * 0.5f : ItemSpacing);
			bFirstAction = false;
			ImGui::BeginDisabled(!Action.bEnabled);
			const bool bTriggered = MonaImGui::CompactToolbarIconButton(Action.Icon, Action.ButtonId);
			ImGui::EndDisabled();
			if (Action.Tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("%s", Action.Tooltip);
			if (bTriggered)
			{
				std::string Error;
				if (!Action.Execute(Error))
					PickerResult.Error = Error.empty() ? "The asset picker action failed." : std::move(Error);
				else PickerResult.bTrailingActionTriggered = true;
			}
		};
		if (Config.TrailingAction) DrawAction(*Config.TrailingAction);
		for (const FAssetPickerAction& Action : Config.AdditionalTrailingActions) DrawAction(Action);
		return PickerResult;
	}
}
