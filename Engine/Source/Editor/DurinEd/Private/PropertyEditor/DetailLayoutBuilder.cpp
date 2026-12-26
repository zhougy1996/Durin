#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/FixedArrayProperty.h"
#include "Profiling/Profiling.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyEditor/StructPropertyChildren.h"
#include "DObject/Class.h"

#include "DObject/Property.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/MathStructs.h"
#include "Misc/StringHelper.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiPropertyTable.h"
#include "Widgets/MControls.h"

namespace Durin
{
	namespace
	{
		auto FindCategorySeparator(std::string_view Name) -> size_t
		{
			if (Name.starts_with('|') || Name.ends_with('|') || Name.contains("||")) return std::string_view::npos;
			return Name.rfind('|');
		}

		auto ResolveLayoutProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle)
			-> PropertyEditor::FPropertyHandleBase::FLayoutProperty
		{
			const auto* ReflectedHandle = dynamic_cast<const PropertyEditor::FPropertyHandleBase*>(Handle.get());
			return ReflectedHandle ? ReflectedHandle->GetLayoutProperty() : PropertyEditor::FPropertyHandleBase::FLayoutProperty{};
		}
	}

	FDetailLayoutBuilder::FDetailLayoutBuilder(std::string_view InSearchText, IDetailHostContext* InHostContext)
		: SearchText(InSearchText), HostContext(InHostContext)
	{
	}

	auto FDetailWidgetContent::Text(std::function<std::string()> Read) -> FDetailWidgetContent
	{
		auto Label = std::make_shared<MLabel>(Read());
		return {Label, [Label, Read = std::move(Read)] {
			Label->SetText(Read());
			return true;
		}};
	}

	auto FDetailWidgetContent::ObjectText(const FDetailWidgetContext& Context,
		std::function<std::string(DObject&)> Read) -> FDetailWidgetContent
	{
		return Text([Objects = Context.Objects, Read = std::move(Read)] {
			std::string Output;
			for (const auto& Weak : Objects)
			{
				auto* Object = Weak.Get();
				if (!Object) continue;
				if (!Output.empty()) Output += '\n';
				if (Objects.size() > 1)
				{
					if (auto* Outer = Object->GetOuter()) Output += Outer->GetName() + ".";
					Output += Object->GetName() + "  ";
				}
				Output += Read(*Object);
			}
			return Output;
		});
	}

	auto FDetailWidgetContent::Button(const FDetailWidgetContext& Context, std::string Label,
		std::function<void()> Execute) -> FDetailWidgetContent
	{
		if (Context.bReadOnly) return {std::make_shared<MLabel>(Label + " (read only)")};
		auto Button = MButton::Create(Label, [Prepare = Context.PrepareWrite, Execute = std::move(Execute)] {
			if (Prepare && Prepare()) Execute();
		});
		Button->SetName(FName(Label));
		return {Button};
	}

	auto FDetailWidgetRow::Combine(std::span<const FDetailWidgetRow* const> Rows) -> FDetailWidgetRow
	{
		if (Rows.empty()) return {};
		FDetailWidgetRow Result;
		std::vector<std::function<bool()>> Checks;
		std::unordered_set<DObject*> Seen;
		for (const auto* Row : Rows)
		{
			if (!Row || !Row->MultiBuild || Row->Objects.size() != 1) return {};
			auto* Object = Row->Objects.front().Get();
			if (!Object || !Seen.insert(Object).second) return {};
			if (!Result.Objects.empty() && Object->GetClass() != Result.Objects.front().Get()->GetClass()) return {};
			Result.Objects.emplace_back(Object);
			if (Row->Enabled) Checks.push_back(Row->Enabled);
		}
		if (!Checks.empty())
			Result.Enabled = [Checks = std::move(Checks)] {
				return std::ranges::all_of(Checks, [](const auto& Check) { return Check(); });
			};
		Result.Label = Rows.front()->Label;
		Result.Build = Rows.front()->MultiBuild;
		return Result;
	}

	auto FDetailWidgetRow::Create(const FDetailWidgetContext& Context) const -> FDetailWidgetContent
	{
		if (!Build || !Context.IsCurrent || !Context.IsCurrent()) return {};
		auto Scoped = Context;
		if (!Objects.empty())
		{
			Scoped.Objects = Objects;
			Scoped.IsCurrent = [Current = Context.IsCurrent, Targets = Objects] {
				return Current() && std::ranges::all_of(Targets, [](const auto& Target) { return Target.IsValid(); });
			};
			if (!Scoped.IsCurrent()) return {};
		}
		Scoped.bReadOnly |= !CanEdit();
		if (Enabled && !Context.bReadOnly)
			Scoped.IsCurrent = [Current = Scoped.IsCurrent, Check = Enabled, Editable = !Scoped.bReadOnly] {
				return Current() && Check() == Editable;
			};
		Scoped.PrepareWrite = [Current = Scoped.IsCurrent, Prepare = Context.PrepareWrite, Locked = Scoped.bReadOnly] {
			return !Locked && Prepare && Current() && Prepare() && Current();
		};
		auto Content = Build(Scoped);
		if (Content.Refresh || Enabled || !Objects.empty())
			Content.Refresh = [Current = Scoped.IsCurrent, Refresh = std::move(Content.Refresh)] {
				return Current() && (!Refresh || Refresh());
			};
		if (Content.Widget && !Label.empty())
		{
			auto Line = std::make_shared<MHorizontalBox>();
			Line->AddChild(std::make_shared<MLabel>(Label));
			Line->AddChild(Content.Widget, FMonaBoxSize::Fill());
			Content.Widget = Line;
		}
		return Content;
	}

	auto FDetailLayoutBuilder::SetSearchText(std::string_view Text) -> void
	{
		if (SearchText == Text) return;
		SearchText = Text;
		bVisibleRowsDirty = true;
	}

	auto FDetailLayoutBuilder::RefreshSearchData() -> bool
	{
		if (SearchText.empty() || !SearchValidator || SearchValidator()) return false;
		InvalidateSearch();
		return true;
	}

	auto FDetailLayoutBuilder::InvalidateSearch() -> void
	{
		bVisibleRowsDirty = true;
		for (const auto& Row : Rows)
			if (const auto* Child = std::get_if<FChildLayoutRow>(&Row.Content)) Child->Layout->InvalidateSearch();
	}

	auto FDetailLayoutBuilder::GetProperty(FName Member) const -> std::shared_ptr<PropertyEditor::IPropertyHandle>
	{
		if (!IsValid(InspectedObject)) return PropertyEditor::MakePropertyHandle(FPropertyEditTarget{});
		return PropertyEditor::MakePropertyHandle(*InspectedObject, Member);
	}

	auto FDetailLayoutBuilder::GetProperty(FName Member, uint32 ArrayIndex) const -> std::shared_ptr<PropertyEditor::IPropertyHandle>
	{
		if (!IsValid(InspectedObject)) return PropertyEditor::MakePropertyHandle(FPropertyEditTarget{});
		return PropertyEditor::MakePropertyHandle(*InspectedObject, Member, ArrayIndex);
	}

	auto FDetailLayoutBuilder::ApplyCustomization(DObject* Object, IDetailCustomization& Customization) -> void
	{
		requiref(!bCustomizationBound || InspectedObject == Object, "A details layout cannot change its inspected object.");
		bCustomizationBound = true;
		InspectedObject = Object;
		Customization.CustomizeDetails(*this);
	}

	auto FDetailLayoutBuilder::AreCustomizationsCurrent() const -> bool
	{
		return !RegistryRevision || *RegistryRevision == FDetailCustomizationRegistry::Get().GetRevision();
	}

	auto FDetailLayoutBuilder::ApplyRegisteredCustomizations(DObject* Object) -> void
	{
		requiref(!bCustomizationBound || InspectedObject == Object, "A details layout cannot change its inspected object.");
		bCustomizationBound = true;
		InspectedObject = Object;
		if (!Object) return;
		const auto& Registry = FDetailCustomizationRegistry::Get();
		RegistryRevision = Registry.GetRevision();
		const auto Customizations = Registry.FindDetailCustomizations(Object->GetClass());
		for (const auto& Customization : Customizations)
			ApplyCustomization(Object, *Customization);
		for (const auto& Customization : Customizations)
			Customization->FinalizeDetails(*this);
	}


	auto FDetailLayoutBuilder::EditCategory(std::string_view Name, std::string_view DisplayName) -> IDetailCategoryBuilder&
	{
		return FindOrAddCategory(Name, DisplayName);
	}

	auto FDetailLayoutBuilder::FindOrAddCategory(std::string_view Name, std::string_view DisplayName) -> FCategory&
	{
		for (const auto& Category : Categories)
		{
			if (Category->Name != Name) continue;
			if (!DisplayName.empty())
			{
				Category->Label = DisplayName;
				bVisibleRowsDirty = true;
			}
			return *Category;
		}
		const size_t Separator = FindCategorySeparator(Name);
		const FCategory* Parent = Separator == std::string_view::npos ? nullptr : &FindOrAddCategory(Name.substr(0, Separator));
		const auto Leaf = Parent ? Name.substr(Separator + 1) : Name;
		Categories.push_back(std::make_unique<FCategory>(*this, Name, DisplayName.empty() ? Leaf : DisplayName, Parent));
		if (Name == "Transform") Categories.back()->SortOrder = -100;
		if (Name == "Diagnostics")
		{
			Categories.back()->SortOrder = 100;
			Categories.back()->bInitiallyCollapsed = true;
		}
		return *Categories.back();
	}

	auto FDetailLayoutBuilder::HideCategory(std::string_view Name) -> void
	{
		HiddenCategories.emplace(Name);
		bVisibleRowsDirty = true;
	}

	auto FDetailLayoutBuilder::IsCategoryHidden(std::string_view Name) const -> bool
	{
		if (HiddenCategories.empty()) return false;
		if (HiddenCategories.contains(std::string(Name))) return true;
		for (size_t Separator = FindCategorySeparator(Name); Separator != std::string_view::npos; Separator = Name.rfind('|'))
		{
			Name = Name.substr(0, Separator);
			if (HiddenCategories.contains(std::string(Name))) return true;
		}
		return false;
	}

	auto FDetailLayoutBuilder::FCategory::AddProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
		const FPropertyViewOptions& Options, std::string_view SearchKeywords) -> bool
	{
		const auto [Object, Property, ArrayIndex] = ResolveLayoutProperty(Handle);
		if (!Property) return false;
		bool bAdded = false;
		PropertyEditor::ForEachLayoutIndex(*Property, ArrayIndex, [&](uint32 Index) {
			bAdded |= Owner.AddProperty(Object, Property, Index, Options, SearchKeywords, this);
		});
		return bAdded;
	}

	auto IDetailCategoryBuilder::AddExternalObjectProperty(DObject& Object, FName Member,
		const FPropertyViewOptions& Options) -> bool
	{
		if (!IsValid(&Object)) return false;
		const auto Handle = PropertyEditor::MakePropertyHandle(Object, Member);
		return AddProperty(Handle, Options, std::format("{} {}", Object.GetName(), Object.GetClass()->GetQualifiedName()));
	}

	auto FDetailLayoutBuilder::FCategory::AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
		FDetailRowSearchKeywords DynamicKeywords) -> FDetailWidgetRow&
	{
		return Owner.AddCustomRow(SearchKeywords, std::move(Drawer), std::move(DynamicKeywords), this);
	}

	auto FDetailLayoutBuilder::AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex,
		const FPropertyViewOptions& Options, std::string_view SearchKeywords) -> void
	{
		AddProperty(Object, Property, ArrayIndex, Options, SearchKeywords, nullptr);
	}

	auto FDetailLayoutBuilder::AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex,
		const FPropertyViewOptions& Options, std::string_view SearchKeywords, const FCategory* Category) -> bool
	{
		if (!Object || !Property || ArrayIndex >= Property->GetArrayDim()) return false;
		auto RowOptions = Options;
		if (RowOptions.Label.empty()) RowOptions.Label = MakePropertyLabel(*Property, ArrayIndex);
		Rows.push_back({.Category = Category, .SearchText = std::string(SearchKeywords),
			.Content = FPropertyRow{Object, Property, ArrayIndex, std::move(RowOptions)}});
		SuppressedDefaultRows.insert({Object, Property, ArrayIndex});
		bVisibleRowsDirty = true;
		return true;
	}

	auto FDetailLayoutBuilder::AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
		FDetailRowSearchKeywords DynamicKeywords) -> FDetailWidgetRow&
	{
		return AddCustomRow(SearchKeywords, std::move(Drawer), std::move(DynamicKeywords), nullptr);
	}

	auto FDetailLayoutBuilder::AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
		FDetailRowSearchKeywords DynamicKeywords, const FCategory* Category) -> FDetailWidgetRow&
	{
		Rows.push_back({.Category = Category, .SearchText = std::string(SearchKeywords),
			.Content = FCustomRow{std::move(Drawer), {}, std::move(DynamicKeywords)}});
		bVisibleRowsDirty = true;
		return std::get<FCustomRow>(Rows.back().Content).Widget;
	}

	auto FDetailLayoutBuilder::AddChildLayout(std::shared_ptr<FDetailLayoutBuilder> Child, std::string_view SearchKeywords,
		std::string_view GroupLabel) -> void
	{
		Rows.push_back({.SearchText = std::string(SearchKeywords),
			.Content = FChildLayoutRow{Child->GetObject(), std::move(Child), std::string(GroupLabel)}});
		bVisibleRowsDirty = true;
	}

	auto FDetailLayoutBuilder::HideProperty(FProperty* Property) -> void
	{
		if (Property) HiddenProperties.insert(Property);
	}

	auto FDetailLayoutBuilder::HideProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle) -> void
	{
		const auto [Object, Property, ArrayIndex] = ResolveLayoutProperty(Handle);
		if (!Property) return;
		const uint32 First = ArrayIndex.value_or(0);
		const uint32 End = ArrayIndex ? First + 1 : Property->GetArrayDim();
		for (uint32 Index = First; Index < End; ++Index) SuppressedDefaultRows.insert({Object, Property, Index});
	}

	auto FDetailLayoutBuilder::FCategory::AddFunction(const DFunction& Function) -> void
	{
		Owner.AddFunction(Function, this);
	}

	auto FDetailLayoutBuilder::AddFunction(const DFunction& Function) -> void
	{
		AddFunction(Function, nullptr);
	}

	auto FDetailLayoutBuilder::AddFunction(const DFunction& Function, const FCategory* Category) -> void
	{
		if (!InspectedObject) return;
		const FName FunctionName = Function.GetFName();
		if (!Function.HasAnyFunctionFlags(EFunctionFlags::CallInEditor) || Function.GetNumParms() != 0
			|| InspectedObject->GetClass()->FindFunctionByName(FunctionName) != &Function) return;
		if (std::ranges::contains(PlacedFunctionNames, FunctionName)) return;
		PlacedFunctionNames.push_back(FunctionName);

		const auto Existing = std::ranges::find_if(Rows, [Category](const FRow& Row) {
			return Row.Category == Category && std::holds_alternative<FFunctionGroup>(Row.Content);
		});
		auto& Row = Existing != Rows.end() ? *Existing
			: Rows.emplace_back(FRow{.Category = Category, .Content = FFunctionGroup{}});
		auto& Group = std::get<FFunctionGroup>(Row.Content);
		const FEditorFunctionRequest Request{FObjectKey(InspectedObject), FunctionName,
			Function.GetOuterDClass()->GetQualifiedName()};
		Group.Buttons.push_back({Request,
			std::format("{}::{}:{}", Request.DeclaringOwner, Request.FunctionName, Request.Target.GetHash()),
			Function.GetDisplayName() + "###FunctionAction", Function.GetToolTip()});
		if (!Row.SearchText.empty()) Row.SearchText += '\n';
		Row.SearchText += std::format("{} {} {} {} {}", FunctionName, Function.GetOuterDClass()->GetQualifiedName(),
			Function.GetDisplayName(), Function.GetCategory(), Function.GetToolTip());
		bVisibleRowsDirty = true;
	}

	auto FDetailLayoutBuilder::DrawFunctionGroup(const FFunctionGroup& Group, FPropertyView& View,
		const FPropertyViewContext& Context) -> std::optional<FEditorFunctionRequest>
	{
		std::optional<FEditorFunctionRequest> Request;
		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(1);
		const float Right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
		const auto& Style = ImGui::GetStyle();
		for (const auto& Button : Group.Buttons)
		{
			const float Width = ImGui::CalcTextSize(Button.Label.c_str(), nullptr, true).x + Style.FramePadding.x * 2.0f;
			if (&Button != &Group.Buttons.front() && ImGui::GetItemRectMax().x + Style.ItemSpacing.x + Width <= Right)
				ImGui::SameLine();
			auto Error = CanExecuteEditorFunction(Context, Button.Request);
			if (Error == EEditorFunctionError::BusyTransactor && View.IsEditing()) Error = EEditorFunctionError::None;
			ImGui::PushID(Button.Id.c_str());
			ImGui::BeginDisabled(Error != EEditorFunctionError::None);
			if (ImGui::Button(Button.Label.c_str())) Request = Button.Request;
			ImGui::EndDisabled();
			const auto Tooltip = Error == EEditorFunctionError::None
				? std::string_view(Button.Tooltip) : DescribeEditorFunctionError(Error);
			if (!Tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal
				| ImGuiHoveredFlags_NoSharedDelay | ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("%.*s", static_cast<int>(Tooltip.size()), Tooltip.data());
			ImGui::PopID();
		}
		return Request;
	}

	auto FDetailLayoutBuilder::AddDefaultFunctions() -> void
	{
		if (!InspectedObject) return;
		InspectedObject->GetClass()->ForEachFunction([&](const DFunction& Function) {
			if (Function.GetCategory().empty()) AddFunction(Function);
			else EditCategory(Function.GetCategory()).AddFunction(Function);
		});
	}

	auto FDetailLayoutBuilder::ReplaceDefaultProperties() -> void
	{
		bReplaceDefaultProperties = true;
	}

	auto FDetailLayoutBuilder::IsDefaultPropertySuppressed(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool
	{
		return HiddenProperties.contains(&Property) || SuppressedDefaultRows.contains({Object, &Property, ArrayIndex});
	}

	auto FDetailLayoutBuilder::ShouldDrawDefaultProperty(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool
	{
		return !bReplaceDefaultProperties
			&& !IsCategoryHidden(Property.GetTypedMetadata().Category)
			&& !IsDefaultPropertySuppressed(Object, Property, ArrayIndex);
	}

	auto FDetailLayoutBuilder::MatchesSearch(std::string_view Candidate) const -> bool
	{
		return SearchText.empty() || StringUtils::ContainsInsensitive(Candidate, SearchText);
	}

	auto FDetailLayoutBuilder::MatchesPropertySearch(const FPropertyRow& Row, std::string_view Keywords) const -> bool
	{
		const auto& Property = *Row.Property;
		const auto& Metadata = Property.GetTypedMetadata();
		const bool bTransform = Property.GetKind() == DurinCodeGen::EPropertyGenFlags::Struct
			&& static_cast<const FStructProperty&>(Property).GetStruct() == Z_Construct_DStruct_FTransform();
		const std::string_view TransformFields = bTransform ? "Location Rotation Scale" : "";
		std::string FormattedName;
		std::string_view Name = Property.NamePrivate.GetPlainNameView();
		if (Property.GetArrayDim() > 1 || Property.NamePrivate.HasNumber())
		{
			FormattedName = Property.GetArrayDim() > 1
				? std::format("{}[{}]", Property.NamePrivate, Row.ArrayIndex) : Property.NamePrivate.ToString();
			Name = FormattedName;
		}
		const std::array<std::string_view, 6> Fields{
			Name, Row.Options.Label, Keywords, Metadata.Category, Metadata.ToolTip, TransformFields};
		if (std::ranges::any_of(Fields, [this](std::string_view Field) { return MatchesSearch(Field); })) return true;
		if (!SearchText.contains(' ')) return false;

		// Preserve matches across the original space-separated field boundaries without building an owned string.
		const std::array<std::string_view, 11> SeparatedFields{
			Name, " ", Row.Options.Label, " ", Keywords, " ", Metadata.Category, " ", Metadata.ToolTip, " ", TransformFields};
		auto Joined = SeparatedFields | std::views::join;
		return !std::ranges::search(Joined, SearchText, std::ranges::equal_to{},
			StringUtils::ToLowerAscii, StringUtils::ToLowerAscii).empty();
	}

	auto FDetailLayoutBuilder::IsDefaultProperty(const FProperty& Property, bool bIncludeTransient) -> bool
	{
		// Keep explicitly editable weak runtime links visible for inspection and clearing.
		return Property.HasAnyPropertyFlags(EPropertyFlags::Edit)
			&& (bIncludeTransient || !Property.HasAnyPropertyFlags(EPropertyFlags::Transient)
				|| Property.GetKind() == DurinCodeGen::EPropertyGenFlags::WeakObject);
	}

	auto FDetailLayoutBuilder::AddDefaultProperties(DObject* Object, bool bIncludeTransient) -> void
	{
		if (!Object || bReplaceDefaultProperties) return;
		Object->GetClass()->ForEachProperty([&](FProperty* Property) {
			if (!Property || !IsDefaultProperty(*Property, bIncludeTransient)) return;
			const auto& Category = Property->GetTypedMetadata().Category;
			PropertyEditor::ForEachLayoutIndex(*Property, std::nullopt, [&](uint32 Index) {
				if (!ShouldDrawDefaultProperty(Object, *Property, Index)) return;
				const auto* TargetCategory = Category.empty() ? nullptr : &FindOrAddCategory(Category);
				AddProperty(Object, Property, Index, {.bShowTransformHeader = Category != "Transform"}, {}, TargetCategory);
			});
		});
	}

	auto FDetailLayoutBuilder::GetVisibleRowCount() const -> uint32
	{
		PrepareVisibleRows();
		return static_cast<uint32>(VisibleRows.size());
	}

	auto FDetailLayoutBuilder::MatchesRow(const FRow& Row) const -> bool
	{
		const FCategory* Category = Row.Category;
		const auto* PropertyRow = std::get_if<FPropertyRow>(&Row.Content);
		return SearchText.empty()
			|| (Category && (MatchesSearch(Category->Name) || std::ranges::any_of(Category->Path,
				[this](const FCategory* Ancestor) { return MatchesSearch(Ancestor->Label); })))
			|| (PropertyRow ? MatchesPropertySearch(*PropertyRow, Row.SearchText) : MatchesSearch(Row.SearchText));
	}

	auto FDetailLayoutBuilder::IsRowVisible(const FRow& Row) const -> bool
	{
		if (IsCategoryHidden(Row.Category ? std::string_view(Row.Category->Name) : std::string_view{})) return false;
		const bool bMatchesRow = MatchesRow(Row);
		if (const auto* Child = std::get_if<FChildLayoutRow>(&Row.Content))
		{
			Child->Layout->SetSearchText(bMatchesRow ? std::string_view{} : SearchText);
			return Child->Layout->GetVisibleRowCount() != 0;
		}
		if (bMatchesRow) return true;
		if (const auto* Field = std::get_if<FPropertyRow>(&Row.Content))
			return PropertyEditor::MatchesChildSearch(*Field->Property, SearchText);
		const auto* Custom = std::get_if<FCustomRow>(&Row.Content);
		return Custom && Custom->DynamicKeywords && MatchesSearch(Custom->DynamicKeywords());
	}

	auto FDetailLayoutBuilder::PrepareVisibleRows() const -> void
	{
		if (!bVisibleRowsDirty) return;
		DURIN_PROFILE_CPU_ZONE_NAMED("Details.FilterAndSortRows");
		VisibleRows.clear();
		VisibleRows.reserve(Rows.size());
		for (const FRow& Row : Rows) if (IsRowVisible(Row)) VisibleRows.push_back(&Row);
		std::stable_sort(VisibleRows.begin(), VisibleRows.end(), [](const FRow* Left, const FRow* Right) {
			const auto LessCategory = [](const FCategory* A, const FCategory* B) {
				const int32 AOrder = A ? A->SortOrder : 0;
				const int32 BOrder = B ? B->SortOrder : 0;
				if (AOrder != BOrder) return AOrder < BOrder;
				if (!A || !B) return !A && B;
				return A->Name < B->Name;
			};
			if (!Left->Category || !Right->Category)
				return LessCategory(Left->Category ? Left->Category->Path.front() : nullptr,
					Right->Category ? Right->Category->Path.front() : nullptr);
			return std::ranges::lexicographical_compare(Left->Category->Path, Right->Category->Path, LessCategory);
		});
		for (size_t Index = 0; Index < VisibleRows.size(); ++Index)
			if (const auto* Category = VisibleRows[Index]->Category)
				for (const auto* Ancestor : Category->Path) Ancestor->VisibleRowEnd = Index + 1;
		bVisibleRowsDirty = false;
	}

	auto FDetailLayoutBuilder::VisitVisibleRows(const std::function<void(const FVisibleProperty&)>& Visit,
		const std::function<void(DObject&, const FDetailWidgetRow&, std::span<const FDetailGroup>)>& VisitCustom) const -> void
	{
		std::vector<FDetailGroup> Path;
		auto Walk = [&](const auto& Recurse, const FDetailLayoutBuilder& Layout) -> void {
			Layout.PrepareVisibleRows();
			const auto Prefix = Path.size();
			for (const auto* Row : Layout.VisibleRows)
			{
				if (Row->Category)
					for (const auto* Category : Row->Category->Path)
						Path.push_back({"Category:" + Category->Name, Category->Label, Category->bInitiallyCollapsed});
				if (const auto* Field = std::get_if<FPropertyRow>(&Row->Content))
				{
					if (!Row->Category) Path.push_back({"General", "General"});
					const auto Filter = Layout.MatchesRow(*Row) ? std::string_view{} : std::string_view(Layout.SearchText);
					Visit({*Field->Object, *Field->Property, Field->ArrayIndex, Field->Options, Path, Filter});
				}
				else if (const auto* Custom = std::get_if<FCustomRow>(&Row->Content))
				{
					if (VisitCustom && Custom->Widget.HasContent() && IsValid(Layout.InspectedObject))
					{
						if (!Row->Category) Path.push_back({"General", "General"});
						VisitCustom(*Layout.InspectedObject, Custom->Widget, Path);
					}
				}
				else if (const auto* Child = std::get_if<FChildLayoutRow>(&Row->Content))
				{
					if (!Child->GroupLabel.empty())
					{
						const auto Name = Child->Object ? Child->Object->GetName() : Child->GroupLabel;
						Path.push_back({"Child:" + Name, Child->GroupLabel});
					}
					Recurse(Recurse, *Child->Layout);
				}
				Path.resize(Prefix);
			}
		};
		Walk(Walk, *this);
	}

	auto FDetailLayoutBuilder::DrawRows(FPropertyView& PropertyView,
		const FPropertyViewContext& ViewContext) const -> FDetailLayoutBuilderResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Details.DrawRows");
		FDetailLayoutBuilderResult Result;
		PrepareVisibleRows();
		Result.VisibleRowCount = static_cast<uint32>(VisibleRows.size());
		const auto DrawRow = [&]<typename T>(const T& Content) {
			if constexpr (std::same_as<T, FPropertyRow>)
				Result.bChanged |= PropertyView.EditProperty(ViewContext, Content.Object, Content.Property, Content.ArrayIndex, Content.Options);
			else if constexpr (std::same_as<T, FCustomRow>)
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Details.CustomRow");
				if (!Content.Draw) return;
				if (Content.Widget.CanEdit() || ViewContext.bReadOnly) Result.bChanged |= Content.Draw(PropertyView, ViewContext);
				else
				{
					auto Disabled = ViewContext;
					Disabled.bReadOnly = true;
					Result.bChanged |= Content.Draw(PropertyView, Disabled);
				}
			}
			else if constexpr (std::same_as<T, FFunctionGroup>)
			{
				if (auto Request = DrawFunctionGroup(Content, PropertyView, ViewContext))
					Result.FunctionRequest = std::move(Request);
			}
			else
			{
				static_assert(std::same_as<T, FChildLayoutRow>);
				ImGui::PushID(Content.Object);
				const bool bHasGroup = !Content.GroupLabel.empty();
				if (bHasGroup && !SearchText.empty()) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
				if (!bHasGroup || MonaImGui::PropertyEdit::BeginGroup("##ComponentProperties", Content.GroupLabel.c_str()))
				{
					auto Child = Content.Layout->DrawRows(PropertyView, ViewContext);
					Result.bChanged |= Child.bChanged;
					if (Child.FunctionRequest) Result.FunctionRequest = std::move(Child.FunctionRequest);
					if (bHasGroup) MonaImGui::PropertyEdit::EndGroup();
				}
				ImGui::PopID();
			}
		};
		const auto DrawCategoryRows = [&](const auto& Draw, size_t Index, size_t End, size_t Depth) -> void {
			while (Index < End)
			{
				const auto& Row = *VisibleRows[Index];
				if (!Row.Category || Row.Category->Path.size() == Depth)
				{
					std::visit(DrawRow, Row.Content);
					++Index;
					continue;
				}
				const auto& Category = *Row.Category->Path[Depth];
				const auto Flags = Category.bInitiallyCollapsed ? ImGuiTreeNodeFlags_None : ImGuiTreeNodeFlags_DefaultOpen;
				const bool bSearching = !SearchText.empty();
			auto* Storage = bSearching ? ImGui::GetStateStorage() : nullptr;
			const auto Id = Storage ? ImGui::GetID(Category.Name.c_str()) : 0;
			const int SavedOpen = Storage ? Storage->GetInt(Id, !Category.bInitiallyCollapsed) : 0;
			// BeginGroup advances the table row before drawing the tree node.
			if (Storage) Storage->SetInt(Id, 1);
				const bool bOpen = MonaImGui::PropertyEdit::BeginGroup(Category.Name.c_str(), Category.Label.c_str(), Flags);
			if (Storage) Storage->SetInt(Id, SavedOpen);
				MonaImGui::PropertyEdit::ShowLabelTooltip(Category.Tooltip.c_str());
				if (bOpen)
				{
					Draw(Draw, Index, Category.VisibleRowEnd, Depth + 1);
					MonaImGui::PropertyEdit::EndGroup();
				}
				Index = Category.VisibleRowEnd;
			}
		};
		DrawCategoryRows(DrawCategoryRows, 0, VisibleRows.size(), 0);
		return Result;
	}

}
