#include "PropertyEditor/DetailTextRows.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "PropertyEditor/DetailColumns.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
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
				Fields.Assign(*this, TAttribute<uint64>::CreateLambda(Read), [this, Source](uint64 Revision) {
					ApplyFields(*Source, Revision);
				});
			}

		private:
			TMonaAttribute<uint64, EMonaInvalidateWidgetReason::None> Fields;
			auto ApplyFields(const FDetailTextSource& Source, uint64 Revision) -> void
			{
				if (!Grid->GetParent())
				{
					Grid->SetColumnFill(0, 1);
					AddSlot({.Content = Grid});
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
						if (!ColumnSize) ColumnSize = std::make_shared<PropertyEditor::FDetailColumnSizeData>();
						auto Columns = std::make_shared<PropertyEditor::MDetailColumns>(ColumnSize);
						auto Line = MNew<MHorizontalBox>({});
						Line->AddSlot({.Content = Row.Value, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
						auto Copy = MNew<MButton>({.Caption = "Copy", .OnClick = [Text = Row.Value] { Clipboard::Copy(Text->GetText()); }});
						Copy->SetName("CopyDetailValue");
						Copy->SetStyleName("Tool");
						Line->AddSlot({.Content = Copy});
						Columns->SetCells(MNew<MEllipsisLabel>({.Text = Name}), Line, GroupDepth);
						Row.Surface->ReplaceContent(Columns);
						Row.Surface->Open = [Host = Menu, Copy, Text = Row.Value, Name](FVector2f Point) {
							Host.Open(Point, Copy, {
								{"Copy", [Text] { Clipboard::Copy(Text->GetText()); }},
								{"Copy Display Name", [Name] { Clipboard::Copy(Name); }}
							});
						};
						Grid->AddSlot({.Content = Row.Surface, .Placement = {0, Index}});
					}
					else if (Row.Index != Index) Grid->SetSlot({.Content = Row.Surface, .Placement = {0, Index}});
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
				std::shared_ptr<PropertyEditor::MDetailRow> Surface = std::make_shared<PropertyEditor::MDetailRow>();
				std::shared_ptr<MEllipsisLabel> Value = MNew<MEllipsisLabel>({.Text = ""});
			};
			std::string Filter;
			std::shared_ptr<MGridPanel> Grid = MNew<MGridPanel>({});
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
