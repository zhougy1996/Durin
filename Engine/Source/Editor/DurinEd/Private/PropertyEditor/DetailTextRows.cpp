#include "PropertyEditor/DetailTextRows.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/DetailColumns.h"
#include "Widgets/MControls.h"
#include "Misc/Clipboard.h"
#include "Misc/StringHelper.h"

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
			uint64 SearchRevision = 0;

			auto Update() -> void
			{
				if (Revision && !HasChanged) return;
				if (HasChanged && !HasChanged() && Revision) return;
				decltype(Fields) Next;
				Read([&](const char* Label, std::string_view Value) { Next.emplace_back(Label, Value); });
				if (Revision && Next == Fields) return;
				Fields = std::move(Next);
				++Revision;
			}
		};

		class MDetailTextRows final : public PropertyEditor::MDetailColumnGroup
		{
		public:
			MDetailTextRows(std::string_view InFilter, const std::shared_ptr<FDetailTextSource>& Source) : Filter(InFilter)
			{
				auto Read = [Source] {
					Source->Update();
					return Source->Revision;
				};
				RegisterAttribute("Fields", Source->HasChanged ? TAttribute<uint64>::CreateLive(Read)
					: TAttribute<uint64>::CreateLambda(Read), [this, Source](uint64 Revision) {
						ApplyFields(*Source, Revision);
					});
			}

		private:
			auto ApplyFields(const FDetailTextSource& Source, uint64 Revision) -> void
			{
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
						if (!ColumnSize) ColumnSize = std::make_shared<PropertyEditor::FDetailColumnSizeData>();
						Columns.SetLabel(std::make_shared<MEllipsisLabel>(Name), ColumnSize);
						auto Line = std::make_shared<MHorizontalBox>();
						Line->AddChild(Row.Value, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
						auto Copy = MButton::Create("Copy", [Text = Row.Value] { Clipboard::Copy(Text->GetText()); });
						Copy->SetName("CopyDetailValue");
						Copy->SetStyleRole(&FMonaStyles::Tool);
						Line->AddChild(Copy);
						Columns.Add(Line);
						Row.Surface->ReplaceContent(Columns.Grid);
						Row.Surface->Open = [Host = Menu, Copy, Text = Row.Value, Name](FVector2f Point) {
							Host.Open(Point, Copy, {
								{"Copy", [Text] { Clipboard::Copy(Text->GetText()); }},
								{"Copy Display Name", [Name] { Clipboard::Copy(Name); }}
							});
						};
						Grid->AddChild(Row.Surface, {0, Index});
					}
					else if (Row.Index != Index) Grid->SetSlot(Row.Surface, {0, Index});
					Row.Index = Index++;
					Row.Value->SetText(Value);
				}
				std::erase_if(Rows, [&](const auto& Pair) {
					if (Pair.second.Seen == Revision) return false;
					Grid->RemoveChild(Pair.second.Surface);
					return true;
				});
			}

			struct FRow
			{
				uint64 Seen = 0;
				int32 Index = 0;
				PropertyEditor::FDetailColumns Columns;
				std::shared_ptr<PropertyEditor::MDetailRow> Surface = std::make_shared<PropertyEditor::MDetailRow>();
				std::shared_ptr<MEllipsisLabel> Value = std::make_shared<MEllipsisLabel>("");
			};
			auto HasDynamicChildren() const -> bool override { return true; }
			auto UpdateChildrenAfterLayout() -> void override
			{
				const auto Width = GetArrangedGeometry().GetLocalSize().x;
				for (auto& [Name, Row] : Rows) Row.Columns.Arrange(Width);
			}
			std::string Filter;
			std::shared_ptr<MGridPanel> Grid = std::make_shared<MGridPanel>();
			std::unordered_map<std::string, FRow> Rows;
		};
	}

	auto AddDetailTextRows(IDetailCategoryBuilder& Category, std::string_view Keywords, FDetailTextReader Read,
		std::function<bool()> HasChanged) -> void
	{
		auto Source = std::make_shared<FDetailTextSource>(std::move(Read), std::move(HasChanged));
		auto& Row = Category.AddCustomRow(Keywords, [Source] {
			Source->Update();
			Source->SearchRevision = Source->Revision;
			std::string Terms;
			for (const auto& [Name, Value] : Source->Fields) Terms += Name + '\n' + Value + '\n';
			return Terms;
		});
		Row.SetSearchValidator([Source] {
			Source->Update();
			return Source->SearchRevision == Source->Revision;
		});
		Row.WholeRowContent([Source](const FDetailWidgetContext& Context) {
			return std::make_shared<MDetailTextRows>(Context.ChildFilter, Source);
		});
	}
}
