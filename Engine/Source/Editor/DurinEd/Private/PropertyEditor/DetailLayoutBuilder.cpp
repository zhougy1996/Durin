#include "PropertyEditor/DetailLayoutBuilderImpl.h"
#include "PropertyEditor/DetailTreeTraversal.h"
#include "PropertyEditor/FixedArrayProperty.h"
#include "Profiling/Profiling.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "PropertyEditor/PropertyHandleImpl.h"
#include "PropertyEditor/ObjectPropertyNode.h"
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

	FDetailLayoutBuilderImpl::FDetailLayoutBuilderImpl(std::string_view InSearchText, std::shared_ptr<IDetailHostContext> InHostContext,
		const FDetailLayoutBuilderImpl* Parent)
		: SearchText(InSearchText)
		, RootPropertyNodes(Parent ? Parent->RootPropertyNodes : std::make_shared<PropertyEditor::FRootPropertyNodeList>())
		, OwnedHost(std::move(InHostContext))
		, HostContext(OwnedHost.get())
	{
	}

	auto CreateDetailLayoutBuilder(std::string_view SearchText, std::shared_ptr<IDetailHostContext> Host)
		-> std::shared_ptr<IDetailLayoutBuilder>
	{
		return std::make_shared<FDetailLayoutBuilderImpl>(SearchText, std::move(Host));
	}

	auto FDetailLayoutBuilderImpl::CreateChildLayout(std::shared_ptr<IDetailHostContext> Host) const
		-> std::shared_ptr<IDetailLayoutBuilder>
	{
		return std::make_shared<FDetailLayoutBuilderImpl>(std::string_view{}, std::move(Host), this);
	}

	auto FDetailCategoryImpl::SetSortOrder(int32 InOrder) -> void
	{
		SortOrder = InOrder;
		Owner.bFilterDirty = true;
	}

	auto FDetailItemNode::GetChildren() const -> FDetailTreeNodes
	{
		if (const auto* Child = std::get_if<FChildLayoutRow>(&Content)) return Child->Layout->GetRootTreeNodes();
		return {};
	}

	auto FDetailItemNode::GetWidgetRow() const -> const FDetailWidgetRow*
	{
		if (const auto* Custom = std::get_if<FCustomRow>(&Content)) return &Custom->Widget;
		if (const auto* Group = std::get_if<FFunctionGroup>(&Content)) return &Group->Widget;
		return nullptr;
	}

	auto FDetailItemNode::GetObject() const -> DObject*
	{
		if (const auto* Field = std::get_if<FDetailPropertyRow>(&Content)) return Field->Object;
		if (const auto* Custom = std::get_if<FCustomRow>(&Content)) return Custom->Owner;
		if (const auto* Child = std::get_if<FChildLayoutRow>(&Content)) return Child->Layout->GetObject();
		if (const auto* Group = std::get_if<FFunctionGroup>(&Content)) return Group->Buttons->front().Request.Target.ResolveObjectPtr();
		return nullptr;
	}

	auto FDetailItemNode::GetGroup() const -> FDetailGroup
	{
		if (const auto* Child = std::get_if<FChildLayoutRow>(&Content))
		{
			if (Child->GroupLabel.empty()) return {};
			const auto* Object = GetObject();
			return {"Child:" + (IsValid(Object) ? Object->GetName() : Child->GroupLabel), Child->GroupLabel};
		}
		return Category ? FDetailGroup{} : FDetailGroup{"General", "General"};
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
		Scoped.ChildFilter = ChildFilter;
		if (!Objects.empty())
		{
			if (std::ranges::any_of(Objects, [](const auto& Target) { return !Target.IsValid(); })) return {};
			Scoped.Objects = Objects;
		}
		Scoped.bReadOnly |= !CanEdit();
		auto Matches = [Targets = Objects, Check = Context.bReadOnly ? nullptr : Enabled, Editable = !Scoped.bReadOnly] {
			return std::ranges::all_of(Targets, [](const auto& Target) { return Target.IsValid(); })
				&& (!Check || Check() == Editable);
		};
		Scoped.IsCurrent = [Current = Context.IsCurrent, Matches] { return Current() && Matches(); };
		Scoped.IsRowCurrent = [Current = Context.IsRowCurrent ? Context.IsRowCurrent : Context.IsCurrent, Matches] {
			return Current() && Matches();
		};
		Scoped.PrepareWrite = [Current = Scoped.IsCurrent, Prepare = Context.PrepareWrite, Locked = Scoped.bReadOnly] {
			return !Locked && Prepare && Current() && Prepare() && Current();
		};
		auto Content = Build(Scoped);
		if (Content.Refresh || Enabled || !Objects.empty())
			Content.Refresh = [Current = Scoped.IsRowCurrent, Refresh = std::move(Content.Refresh)] {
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

	auto FDetailLayoutBuilderImpl::SetSearchText(std::string_view Text) -> void
	{
		if (SearchText == Text) return;
		SearchText = Text;
		bFilterDirty = true;
	}

	auto FDetailLayoutBuilderImpl::EnsureDataIsValid() const -> PropertyEditor::EPropertyDataValidationResult
	{
		return RootPropertyNodes->EnsureDataIsValid();
	}

	auto FDetailLayoutBuilderImpl::RefreshSearchData() -> bool
	{
		if (SearchText.empty()) return false;
		if ((!SearchValidator || SearchValidator()) && std::ranges::all_of(SearchDependencies,
			[](const auto* Row) { return Row->GetSearchValidator()(); })) return false;
		InvalidateSearch();
		return true;
	}

	auto FDetailLayoutBuilderImpl::InvalidateSearch() -> void
	{
		bFilterDirty = true;
		for (const auto& Row : Rows)
			if (const auto* Child = std::get_if<FChildLayoutRow>(&Row.Content)) Child->Layout->InvalidateSearch();
	}

	auto FDetailLayoutBuilderImpl::BindProperty(DObject* Owner, FName Member, std::optional<uint32> Index) const
		-> std::shared_ptr<PropertyEditor::IPropertyHandle>
	{
		using namespace PropertyEditor;
		if (!IsValid(Owner)) return std::make_shared<FPropertyHandleBase>(FPropertyNodeBinding{});
		auto& Root = RootPropertyNodes->FindOrAdd(*Owner);
		return std::make_shared<FPropertyHandleBase>(FPropertyNodeBinding{Root.FindPropertyNode(Member, Index), {}, RootPropertyNodes});
	}

	auto FDetailLayoutBuilderImpl::GetProperty(FName Member) const -> std::shared_ptr<PropertyEditor::IPropertyHandle>
	{
		return BindProperty(InspectedObject, Member);
	}

	auto FDetailLayoutBuilderImpl::GetProperty(FName Member, uint32 ArrayIndex) const -> std::shared_ptr<PropertyEditor::IPropertyHandle>
	{
		return BindProperty(InspectedObject, Member, ArrayIndex);
	}

	auto FDetailLayoutBuilderImpl::ApplyCustomization(DObject* Object, IDetailCustomization& Customization) -> void
	{
		requiref(!bCustomizationBound || InspectedObject == Object, "A details layout cannot change its inspected object.");
		bCustomizationBound = true;
		InspectedObject = Object;
		Customization.CustomizeDetails(*this);
	}

	auto FDetailLayoutBuilderImpl::AreCustomizationsCurrent() const -> bool
	{
		return !RegistryRevision || *RegistryRevision == FDetailCustomizationRegistry::Get().GetRevision();
	}

	auto FDetailLayoutBuilderImpl::ApplyRegisteredCustomizations(DObject* Object) -> void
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


	auto FDetailLayoutBuilderImpl::EditCategory(std::string_view Name, std::string_view DisplayName) -> IDetailCategoryBuilder&
	{
		return FindOrAddCategory(Name, DisplayName);
	}

	auto FDetailLayoutBuilderImpl::FindOrAddCategory(std::string_view Name, std::string_view DisplayName) -> FDetailCategoryImpl&
	{
		for (const auto& Category : Categories)
		{
			if (Category->Name != Name) continue;
			if (!DisplayName.empty())
			{
				Category->Label = DisplayName;
				bFilterDirty = true;
			}
			return *Category;
		}
		const size_t Separator = FindCategorySeparator(Name);
		const FDetailCategoryImpl* Parent = Separator == std::string_view::npos ? nullptr : &FindOrAddCategory(Name.substr(0, Separator));
		const auto Leaf = Parent ? Name.substr(Separator + 1) : Name;
		Categories.push_back(std::make_unique<FDetailCategoryImpl>(*this, Name, DisplayName.empty() ? Leaf : DisplayName, Parent));
		if (Name == "Transform") Categories.back()->SortOrder = -100;
		if (Name == "Diagnostics")
		{
			Categories.back()->SortOrder = 100;
			Categories.back()->bInitiallyCollapsed = true;
		}
		return *Categories.back();
	}

	auto FDetailLayoutBuilderImpl::HideCategory(std::string_view Name) -> void
	{
		HiddenCategories.emplace(Name);
		bFilterDirty = true;
	}

	auto FDetailLayoutBuilderImpl::IsCategoryHidden(std::string_view Name) const -> bool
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

	auto FDetailCategoryImpl::AddProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle,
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

	auto FDetailCategoryImpl::AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
		FDetailRowSearchKeywords DynamicKeywords) -> FDetailWidgetRow&
	{
		return Owner.AddCustomRow(SearchKeywords, std::move(Drawer), std::move(DynamicKeywords), this);
	}

	auto FDetailLayoutBuilderImpl::AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex,
		const FPropertyViewOptions& Options, std::string_view SearchKeywords) -> void
	{
		AddProperty(Object, Property, ArrayIndex, Options, SearchKeywords, nullptr);
	}

	auto FDetailLayoutBuilderImpl::AddProperty(DObject* Object, FProperty* Property, uint32 ArrayIndex,
		const FPropertyViewOptions& Options, std::string_view SearchKeywords, const FDetailCategoryImpl* Category) -> bool
	{
		if (!Object || !Property || ArrayIndex >= Property->GetArrayDim()) return false;
		auto RowOptions = Options;
		if (RowOptions.Label.empty()) RowOptions.Label = MakePropertyLabel(*Property, ArrayIndex);
		Rows.emplace_back(Category, SearchKeywords,
			FDetailPropertyRow{Object, Property, ArrayIndex, std::move(RowOptions), BindProperty(Object, Property->NamePrivate)});
		SuppressedDefaultRows.insert({Object, Property, ArrayIndex});
		bFilterDirty = true;
		return true;
	}

	auto FDetailLayoutBuilderImpl::AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
		FDetailRowSearchKeywords DynamicKeywords) -> FDetailWidgetRow&
	{
		return AddCustomRow(SearchKeywords, std::move(Drawer), std::move(DynamicKeywords), nullptr);
	}

	auto FDetailLayoutBuilderImpl::AddCustomRow(std::string_view SearchKeywords, FDetailRowDrawer Drawer,
		FDetailRowSearchKeywords DynamicKeywords, const FDetailCategoryImpl* Category) -> FDetailWidgetRow&
	{
		Rows.emplace_back(Category, SearchKeywords,
			FCustomRow{InspectedObject, std::move(Drawer), {}, std::move(DynamicKeywords)});
		bFilterDirty = true;
		return std::get<FCustomRow>(Rows.back().Content).Widget;
	}

	auto FDetailLayoutBuilderImpl::AddChildLayout(std::shared_ptr<IDetailLayoutBuilder> Layout, std::string_view SearchKeywords,
		std::string_view GroupLabel) -> void
	{
		auto Child = std::dynamic_pointer_cast<FDetailLayoutBuilderImpl>(std::move(Layout));
		requiref(Child && Child.get() != this && Child->RootPropertyNodes == RootPropertyNodes,
			"Construct embedded Details layouts with their parent before binding properties.");
		Rows.emplace_back(nullptr, SearchKeywords, FChildLayoutRow{std::move(Child), std::string(GroupLabel)});
		bFilterDirty = true;
	}

	auto FDetailLayoutBuilderImpl::HideProperty(FProperty* Property) -> void
	{
		if (Property) HiddenProperties.insert(Property);
	}

	auto FDetailLayoutBuilderImpl::HideProperty(const std::shared_ptr<PropertyEditor::IPropertyHandle>& Handle) -> void
	{
		const auto [Object, Property, ArrayIndex] = ResolveLayoutProperty(Handle);
		if (!Property) return;
		const uint32 First = ArrayIndex.value_or(0);
		const uint32 End = ArrayIndex ? First + 1 : Property->GetArrayDim();
		for (uint32 Index = First; Index < End; ++Index) SuppressedDefaultRows.insert({Object, Property, Index});
	}

	auto FDetailCategoryImpl::AddFunction(const DFunction& Function) -> void
	{
		Owner.AddFunction(Function, this);
	}

	auto FDetailLayoutBuilderImpl::AddFunction(const DFunction& Function) -> void
	{
		AddFunction(Function, nullptr);
	}

	auto FDetailLayoutBuilderImpl::AddFunction(const DFunction& Function, const FDetailCategoryImpl* Category) -> void
	{
		if (!InspectedObject) return;
		const FName FunctionName = Function.GetFName();
		if (!Function.HasAnyFunctionFlags(EFunctionFlags::CallInEditor) || Function.GetNumParms() != 0
			|| InspectedObject->GetClass()->FindFunctionByName(FunctionName) != &Function) return;
		if (std::ranges::contains(PlacedFunctionNames, FunctionName)) return;
		PlacedFunctionNames.push_back(FunctionName);

		const auto Existing = std::ranges::find_if(Rows, [Category](const FDetailItemNode& Row) {
			return Row.Category == Category && std::holds_alternative<FFunctionGroup>(Row.Content);
		});
		auto& Row = Existing != Rows.end() ? *Existing
			: Rows.emplace_back(Category, std::string_view{}, FFunctionGroup{});
		auto& Group = std::get<FFunctionGroup>(Row.Content);
		const FEditorFunctionRequest Request{FObjectKey(InspectedObject), FunctionName,
			Function.GetOuterDClass()->GetQualifiedName()};
		Group.Add(*InspectedObject, {Request,
			std::format("{}::{}:{}", Request.DeclaringOwner, Request.FunctionName, Request.Target.GetHash()),
			Function.GetDisplayName(), Function.GetToolTip()});
		if (!Row.SearchText.empty()) Row.SearchText += '\n';
		Row.SearchText += std::format("{} {} {} {} {}", FunctionName, Function.GetOuterDClass()->GetQualifiedName(),
			Function.GetDisplayName(), Function.GetCategory(), Function.GetToolTip());
		bFilterDirty = true;
	}

	auto FDetailLayoutBuilderImpl::DrawFunctionGroup(const FFunctionGroup& Group, FPropertyView& View,
		const FPropertyViewContext& Context) -> std::optional<FEditorFunctionRequest>
	{
		std::optional<FEditorFunctionRequest> Request;
		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(1);
		const float Right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
		const auto& Style = ImGui::GetStyle();
		for (const auto& Button : *Group.Buttons)
		{
			const float Width = ImGui::CalcTextSize(Button.Label.c_str(), nullptr, true).x + Style.FramePadding.x * 2.0f;
			if (&Button != &Group.Buttons->front() && ImGui::GetItemRectMax().x + Style.ItemSpacing.x + Width <= Right)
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

	auto FDetailLayoutBuilderImpl::AddDefaultFunctions() -> void
	{
		if (!InspectedObject) return;
		InspectedObject->GetClass()->ForEachFunction([&](const DFunction& Function) {
			if (Function.GetCategory().empty()) AddFunction(Function);
			else EditCategory(Function.GetCategory()).AddFunction(Function);
		});
	}

	auto FDetailLayoutBuilderImpl::ReplaceDefaultProperties() -> void
	{
		bReplaceDefaultProperties = true;
	}

	auto FDetailLayoutBuilderImpl::IsDefaultPropertySuppressed(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool
	{
		return HiddenProperties.contains(&Property) || SuppressedDefaultRows.contains({Object, &Property, ArrayIndex});
	}

	auto FDetailLayoutBuilderImpl::ShouldDrawDefaultProperty(const DObject* Object, const FProperty& Property, uint32 ArrayIndex) const -> bool
	{
		return !bReplaceDefaultProperties
			&& !IsCategoryHidden(Property.GetTypedMetadata().Category)
			&& !IsDefaultPropertySuppressed(Object, Property, ArrayIndex);
	}

	auto FDetailLayoutBuilderImpl::MatchesSearch(std::string_view Candidate) const -> bool
	{
		return SearchText.empty() || StringUtils::ContainsInsensitive(Candidate, SearchText);
	}

	auto FDetailLayoutBuilderImpl::MatchesPropertySearch(const FDetailPropertyRow& Row, std::string_view Keywords) const -> bool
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

	auto IDetailLayoutBuilder::IsDefaultProperty(const FProperty& Property, bool bIncludeTransient) -> bool
	{
		// Keep explicitly editable weak runtime links visible for inspection and clearing.
		return Property.HasAnyPropertyFlags(EPropertyFlags::Edit)
			&& (bIncludeTransient || !Property.HasAnyPropertyFlags(EPropertyFlags::Transient)
				|| Property.GetKind() == DurinCodeGen::EPropertyGenFlags::WeakObject);
	}

	auto FDetailLayoutBuilderImpl::AddDefaultProperties(DObject* Object, bool bIncludeTransient) -> void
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

	auto FDetailLayoutBuilderImpl::GetVisibleRowCount() const -> uint32
	{
		FilterDetailLayout();
		return VisibleRowCount;
	}

	auto FDetailLayoutBuilderImpl::MatchesRow(const FDetailItemNode& Row) const -> bool
	{
		const FDetailCategoryImpl* Category = Row.Category;
		const auto* PropertyRow = std::get_if<FDetailPropertyRow>(&Row.Content);
		return SearchText.empty()
			|| (Category && (MatchesSearch(Category->Name) || std::ranges::any_of(Category->Path,
				[this](const FDetailCategoryImpl* Ancestor) { return MatchesSearch(Ancestor->Label); })))
			|| (PropertyRow ? MatchesPropertySearch(*PropertyRow, Row.SearchText) : MatchesSearch(Row.SearchText));
	}

	auto FDetailLayoutBuilderImpl::IsRowVisible(const FDetailItemNode& Row) const -> bool
	{
		if (IsCategoryHidden(Row.Category ? std::string_view(Row.Category->Name) : std::string_view{})) return false;
		const bool bMatchesRow = MatchesRow(Row);
		Row.ChildFilter = bMatchesRow ? std::string_view{} : std::string_view(SearchText);
		if (const auto* Child = std::get_if<FChildLayoutRow>(&Row.Content))
		{
			Child->Layout->SetSearchText(Row.ChildFilter);
			return Child->Layout->GetVisibleRowCount() != 0;
		}
		if (bMatchesRow) return true;
		if (const auto* Field = std::get_if<FDetailPropertyRow>(&Row.Content))
			return PropertyEditor::MatchesChildSearch(*Field->Property, SearchText);
		const auto* Custom = std::get_if<FCustomRow>(&Row.Content);
		return Custom && Custom->DynamicKeywords && MatchesSearch(Custom->DynamicKeywords());
	}

	auto FDetailLayoutBuilderImpl::GetRootTreeNodes() const -> FDetailTreeNodes
	{
		FilterDetailLayout();
		return FilteredRootTreeNodes;
	}

	auto FDetailLayoutBuilderImpl::FilterDetailLayout() const -> void
	{
		if (!bFilterDirty) return;
		DURIN_PROFILE_CPU_ZONE_NAMED("Details.FilterAndSortRows");
		FilteredRootTreeNodes.clear();
		SearchDependencies.clear();
		VisibleRowCount = 0;
		for (const auto& Category : Categories) Category->FilteredChildren.clear();
		for (const auto& Item : Rows)
		{
			const bool Visible = IsRowVisible(Item);
			// An unmatched value may start matching without a selection or query change.
			if (!SearchText.empty() && !Item.GetChildFilter().empty())
				if (const auto* Widget = Item.GetWidgetRow(); Widget && Widget->GetSearchValidator())
					SearchDependencies.push_back(Widget);
			if (!Visible) continue;
			++VisibleRowCount;
			auto* Children = &FilteredRootTreeNodes;
			if (Item.Category)
			{
				for (const auto* Category : Item.Category->Path)
				{
					if (Category->FilteredChildren.empty()) Children->push_back(Category);
					Children = &Category->FilteredChildren;
				}
			}
			Children->push_back(&Item);
		}

		// Within a category direct items precede subcategories. Only root items compete with category priorities.
		auto Sort = [](auto& Children, bool bRoot) {
			std::stable_sort(Children.begin(), Children.end(), [bRoot](const IDetailTreeNode* A, const IDetailTreeNode* B) {
				const auto* Left = dynamic_cast<const FDetailCategoryImpl*>(A);
				const auto* Right = dynamic_cast<const FDetailCategoryImpl*>(B);
				if (Left && Right) return std::tie(Left->SortOrder, Left->Name) < std::tie(Right->SortOrder, Right->Name);
				if (Left) return bRoot && Left->SortOrder < 0;
				return Right && (!bRoot || Right->SortOrder >= 0);
			});
		};
		Sort(FilteredRootTreeNodes, true);
		for (const auto& Category : Categories) Sort(Category->FilteredChildren, false);
		bFilterDirty = false;
	}

	auto FDetailLayoutBuilderImpl::DrawRows(FPropertyView& PropertyView,
		const FPropertyViewContext& ViewContext) const -> FDetailLayoutBuilderResult
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Details.DrawRows");
		FDetailLayoutBuilderResult Result;
		Result.VisibleRowCount = GetVisibleRowCount();
		const auto DrawRow = [&]<typename T>(const T& Content) {
			if constexpr (std::same_as<T, FDetailPropertyRow>)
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
		};
		WalkDetailTree(GetRootTreeNodes(), [&](const IDetailTreeNode& Node, auto VisitChildren) {
			if (Node.GetNodeType() == EDetailNodeType::Item)
			{
				std::visit(DrawRow, static_cast<const FDetailItemNode&>(Node).Content);
				return;
			}
			if (Node.GetNodeType() == EDetailNodeType::Object)
			{
				ImGui::PushID(Node.GetObject());
				const auto Group = Node.GetGroup();
				if (Group.Label.empty()) VisitChildren();
				else
				{
					if (!SearchText.empty()) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
					if (MonaImGui::PropertyEdit::BeginGroup("##ComponentProperties", Group.Label.c_str()))
					{
						VisitChildren();
						MonaImGui::PropertyEdit::EndGroup();
					}
				}
				ImGui::PopID();
				return;
			}

			const auto& Category = static_cast<const FDetailCategoryImpl&>(Node);
			const auto Flags = Category.bInitiallyCollapsed ? ImGuiTreeNodeFlags_None : ImGuiTreeNodeFlags_DefaultOpen;
			auto* Storage = Category.Owner.SearchText.empty() ? nullptr : ImGui::GetStateStorage();
			const auto Id = Storage ? ImGui::GetID(Category.Name.c_str()) : 0;
			const int SavedOpen = Storage ? Storage->GetInt(Id, !Category.bInitiallyCollapsed) : 0;
			if (Storage) Storage->SetInt(Id, 1);
			const bool bOpen = MonaImGui::PropertyEdit::BeginGroup(Category.Name.c_str(), Category.Label.c_str(), Flags);
			if (Storage) Storage->SetInt(Id, SavedOpen);
			MonaImGui::PropertyEdit::ShowLabelTooltip(Category.Tooltip.c_str());
			if (bOpen)
			{
				VisitChildren();
				MonaImGui::PropertyEdit::EndGroup();
			}
		});
		return Result;
	}
}
