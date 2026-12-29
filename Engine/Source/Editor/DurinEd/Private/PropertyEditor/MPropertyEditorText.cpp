#include "PropertyEditor/PropertyEditorFactory.h"

namespace Durin::PropertyEditor
{
	namespace
	{
		template<typename T>
		auto MakeTextField(const std::shared_ptr<const TPropertyRead<T>>& State, bool Multiple, MEditableText::FCommit Commit)
			-> std::shared_ptr<MWidget>
		{
			auto Text = TAttribute<std::string>::CreateLambda([State]() -> std::string {
				if (State->IsMixed()) return {};
				if constexpr (std::is_same_v<T, FName>) return State->Value.ToString();
				else return State->Value;
			});
			auto Control = std::make_shared<MEditableText>(std::move(Text), std::move(Commit));
			if (!Multiple) return Control;

			auto Line = std::make_shared<MVerticalBox>();
			auto Mixed = std::make_shared<MEllipsisLabel>("Multiple Values", &FMonaStyles::Caption);
			Mixed->SetCollapsed(TAttribute<bool>::CreateLambda([State] { return !State->IsMixed(); }));
			Line->AddChild(Mixed);
			Line->AddChild(Control);
			return Line;
		}
	}

	auto FPropertyEditorFactory::MakeText(const TEditor<FNamePropertyEdit>& Editor) const -> std::shared_ptr<MWidget>
	{
		return MakeTextField(Editor.Observe(Rows), Editor.Binding->GetHandle()->GetNumPerObjectValues() > 1,
			[Apply = Submit(Editor.Binding)](const std::string& Text, EMonaTextCommit) {
				return Text.size() < FName::MaxSize && Apply(FName(Text));
			});
	}

	auto FPropertyEditorFactory::MakeText(const TEditor<FStringPropertyEdit>& Editor) const -> std::shared_ptr<MWidget>
	{
		return MakeTextField(Editor.Observe(Rows), Editor.Binding->GetHandle()->GetNumPerObjectValues() > 1,
			[Apply = Submit(Editor.Binding)](const std::string& Text, EMonaTextCommit) { return Apply(Text); });
	}
}
