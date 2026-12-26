#include "PropertyEditor/DetailTextRows.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/DetailColumns.h"
#include "Widgets/MControls.h"
#include "Misc/Clipboard.h"
#include "Misc/StringHelper.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiPropertyTable.h"

namespace Durin
{
	namespace
	{
		struct FDetailTextSource
		{
			FDetailTextReader Read;
			std::function<bool()> HasChanged;
			std::vector<std::pair<std::string, std::string>> Fields;
			uint64 Revision = 0;

			auto Update() -> void
			{
				if (HasChanged && !HasChanged() && Revision) return;
				decltype(Fields) Next;
				Read([&](const char* Label, std::string_view Value) { Next.emplace_back(Label, Value); });
				if (Revision && Next == Fields) return;
				Fields = std::move(Next);
				++Revision;
			}
		};

		class MDetailTextRows final : public MVerticalBox
		{
		public:
			explicit MDetailTextRows(std::string_view InFilter) : Filter(InFilter) {}

			auto Refresh(FDetailTextSource& Source) -> bool
			{
				for (auto Parent = GetParent(); Parent; Parent = Parent->GetParent())
					if (Parent->IsCollapsed()) return true;
				Source.Update();
				if (Revision == Source.Revision) return true;
				Revision = Source.Revision;
				if (!Grid->GetParent())
				{
					Grid->SetColumnFill(0, 1);
					AddChild(Grid);
				}
				int32 Index = 0;
				for (const auto& [Name, Value] : Source.Fields)
				{
					if (!Filter.empty() && !StringUtils::ContainsInsensitive(Name, Filter)
						&& !StringUtils::ContainsInsensitive(Value, Filter)) continue;
					auto [It, Inserted] = Rows.try_emplace(Name);
					auto& Row = It->second;
					Row.Seen = Revision;
					if (Inserted)
					{
						auto& Columns = Row.Columns;
						Columns.Label = std::make_shared<MEllipsisLabel>(Name);
						Columns.Grid->AddChild(Columns.Label);
						auto Line = std::make_shared<MHorizontalBox>();
						Line->AddChild(Row.Value, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
						auto Copy = MButton::Create("Copy", [Text = Row.Value] { Clipboard::Copy(Text->GetText()); });
						Copy->SetName("CopyDetailValue");
						Copy->SetStyleRole(&FMonaStyles::Tool);
						Line->AddChild(Copy);
						Columns.Add(Line);
						Grid->AddChild(Columns.Grid, {0, Index});
					}
					else if (Row.Index != Index) Grid->SetSlot(Row.Columns.Grid, {0, Index});
					Row.Index = Index++;
					Row.Value->SetText(Value);
				}
				std::erase_if(Rows, [&](const auto& Pair) {
					if (Pair.second.Seen == Revision) return false;
					Grid->RemoveChild(Pair.second.Columns.Grid);
					return true;
				});
				return true;
			}

		private:
			struct FRow
			{
				uint64 Seen = 0;
				int32 Index = 0;
				PropertyEditor::FDetailColumns Columns;
				std::shared_ptr<MEllipsisLabel> Value = std::make_shared<MEllipsisLabel>("");
			};
			auto HasDynamicChildren() const -> bool override { return true; }
			auto UpdateChildrenAfterLayout() -> void override
			{
				const auto Width = GetArrangedGeometry().GetLocalSize().x;
				for (auto& [Name, Row] : Rows) Row.Columns.Arrange(Width);
			}
			std::string Filter;
			uint64 Revision = 0;
			std::shared_ptr<MGridPanel> Grid = std::make_shared<MGridPanel>();
			std::unordered_map<std::string, FRow> Rows;
		};
	}

	auto AddDetailTextRows(IDetailCategoryBuilder& Category, std::string_view Keywords, FDetailTextReader Read,
		std::function<bool()> HasChanged) -> void
	{
		auto Source = std::make_shared<FDetailTextSource>(std::move(Read), std::move(HasChanged));
		auto& Row = Category.AddCustomRow(Keywords, [Source](auto&, const auto&) {
			Source->Update();
			for (const auto& [Label, Value] : Source->Fields)
			{
				MonaImGui::PropertyEdit::BeginRow(Label.c_str(), true);
				ImGui::TextUnformatted(Value.data(), Value.data() + Value.size());
				MonaImGui::PropertyEdit::EndRow(true);
			}
			return false;
		}, [Source] {
			Source->Update();
			std::string Terms;
			for (const auto& [Name, Value] : Source->Fields) Terms += Name + '\n' + Value + '\n';
			return Terms;
		});
		Row.SetSearchValidator([Source] {
			const auto Previous = Source->Revision;
			Source->Update();
			return Previous == Source->Revision;
		});
		Row.WholeRowContent([Source](const FDetailWidgetContext& Context) {
			auto Rows = std::make_shared<MDetailTextRows>(Context.ChildFilter);
			return FDetailWidgetContent{Rows, [Source, Rows] { return Rows->Refresh(*Source); }};
		});
	}
}
