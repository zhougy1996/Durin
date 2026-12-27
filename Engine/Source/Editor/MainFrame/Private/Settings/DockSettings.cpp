#include "Workspace/DockSettings.h"

#include "Misc/FileHelper.h"
#include "Workspace/LevelDockProfile.h"
#include <iomanip>
#include <locale>

namespace Durin::MainFrame
{
	namespace
	{
		using namespace Dock;

		constexpr uint32 Schema = 1;
		constexpr size_t MaxBytes = 512 * 1024;

		auto WriteKey(std::ostream& Out, const FKey& Key) -> void
		{
			Out << ' ' << std::quoted(Key.Panel) << ' ' << std::quoted(Key.Instance);
		}

		auto WriteNode(std::ostream& Out, const FNode& Node) -> void
		{
			if (Node.Kind == EKind::Stack)
			{
				Out << "Stack " << Node.Tabs.size();
				WriteKey(Out, Node.Selected);
				for (const auto& Key : Node.Tabs) WriteKey(Out, Key);
				Out << '\n';
				return;
			}
			Out << (Node.Kind == EKind::Horizontal ? "Horizontal " : "Vertical ") << Node.First << '\n';
			for (const auto& Child : Node.Children) WriteNode(Out, Child);
		}

		auto Encode(const FProfile& Profile, const FLayout& Layout) -> std::string
		{
			std::ostringstream Out;
			Out.imbue(std::locale::classic());
			Out << std::setprecision(std::numeric_limits<double>::max_digits10)
				<< "MonaDock " << Schema << ' ' << Profile.Scope << ' ' << Profile.Version << '\n'
				<< Layout.Hidden.size();
			for (const auto& Key : Layout.Hidden) WriteKey(Out, Key);
			Out << '\n' << Layout.Areas.size() << '\n';
			for (const auto& Area : Layout.Areas)
			{
				if (&Area != &Layout.Areas.front())
				{
					const auto& B = Area.Bounds;
					Out << std::quoted(B.Display) << ' ' << B.X << ' ' << B.Y << ' '
						<< B.Width << ' ' << B.Height << '\n';
				}
				WriteNode(Out, Area.Root);
			}
			return Out ? std::move(Out).str() : std::string{};
		}

		struct FReader
		{
			std::istream& In;
			const FProfile& Profile;
			size_t Remaining = MaxTabs;
			size_t Nodes = 2 * MaxTabs;

			auto ReadKey(FKey& Key) -> bool
			{
				Key.Scope = Profile.Scope;
				return (In >> std::quoted(Key.Panel) >> std::quoted(Key.Instance))
					&& Key.Panel.size() <= 128 && Key.Instance.size() <= 128;
			}

			auto ReadCount(std::vector<FKey>& Keys, bool bStack) -> bool
			{
				size_t Count;
				if (!(In >> Count) || Count > Remaining || (bStack && !Count)) return false;
				Remaining -= Count;
				Keys.resize(Count);
				return true;
			}

			auto ReadNode(FNode& Node, size_t Depth) -> bool
			{
				std::string Kind;
				if (!Nodes || Depth > MaxDepth || !(In >> Kind)) return false;
				--Nodes;
				if (Kind == "Stack")
				{
					if (!ReadCount(Node.Tabs, true) || !ReadKey(Node.Selected)) return false;
					for (auto& Key : Node.Tabs) if (!ReadKey(Key)) return false;
					return true;
				}
				if (Kind != "Horizontal" && Kind != "Vertical") return false;
				Node.Kind = Kind == "Horizontal" ? EKind::Horizontal : EKind::Vertical;
				if (!(In >> Node.First)) return false;
				Node.Children.resize(2);
				return ReadNode(Node.Children[0], Depth + 1) && ReadNode(Node.Children[1], Depth + 1);
			}

			auto Read(FLayout& Result) -> bool
			{
				std::string Magic, Scope;
				uint32 Format, Version;
				if (!(In >> Magic >> Format >> Scope >> Version) || Magic != "MonaDock"
					|| Format != Schema || Scope != Profile.Scope || Version != Profile.Version
					|| !ReadCount(Result.Hidden, false)) return false;
				for (auto& Key : Result.Hidden) if (!ReadKey(Key)) return false;
				size_t Count;
				if (!(In >> Count) || !Count || Count > MaxAreas) return false;
				Result.Areas.resize(Count);
				for (auto& Area : Result.Areas)
				{
					auto& B = Area.Bounds;
					if (&Area != &Result.Areas.front()
						&& !(In >> std::quoted(B.Display) >> B.X >> B.Y >> B.Width >> B.Height)) return false;
					if (!ReadNode(Area.Root, 1)) return false;
				}
				return (In >> std::ws).eof() && !In.bad();
			}
		};
	}

	auto FHostDockPolicy::MakeProfile() const -> Dock::FProfile
	{
		Dock::FProfile Profile{"Host", 1, {{LevelEditor::LevelRootKey, true}}, Dock::Stack({"Host", LevelEditor::LevelRootKey})};
		if (Retained) Profile.Panels.push_back({"Content Browser"});
		return Profile;
	}

	FDockSettings::FDockSettings(FFilePath InFile, Dock::FProfile InProfile, const Dock::FEnvironment& Env)
		: File(std::move(InFile)), Profile(std::move(InProfile))
	{
		const auto Bytes = FFileHelper::LoadFileToArray(File, {.MaximumBytes = MaxBytes});
		if (Bytes)
		{
			std::istringstream Input(std::string(reinterpret_cast<const char*>(Bytes->data()), Bytes->size()));
			Input.imbue(std::locale::classic());
			FLayout Saved;
			if (FReader{Input, Profile}.Read(Saved))
			{
				if (auto Loaded = Restore(Profile, Env, std::move(Saved)))
				{
					Layout = std::move(*Loaded);
					return;
				}
			}
		}
		bProtected = Bytes || Bytes.error().NativeError != std::errc::no_such_file_or_directory;
		Layout = Propose(Profile, Env, {}, {EAction::Reset}).value();
	}

	auto FDockSettings::SelectForStartup(const Dock::FEnvironment& Env, const Dock::FKey& Key) -> bool
	{
		auto Selected = Propose(Profile, Env, Layout, {EAction::Open, Key});
		if (!Selected) return false;
		Layout = std::move(*Selected);
		return true;
	}

	auto FDockSettings::Preview(const FEnvironment& Env, const FEdit& Edit) const -> std::optional<FLayout>
	{
		if (bProtected && Edit.Action != EAction::Reset) return {};
		const bool OpenFirst = Edit.Action == EAction::Float || (Profile.Scope == "Host" && Edit.Action == EAction::Split);
		if (OpenFirst && std::ranges::none_of(Layout.Areas,
			[&](const FArea& Area) { return Contains(Area.Root, Edit.Key); }))
		{
			auto Opened = Propose(Profile, Env, Layout, {EAction::Open, Edit.Key, Edit.Target});
			if (!Opened) return {};
			return Propose(Profile, Env, *Opened, Edit);
		}
		return Propose(Profile, Env, Layout, Edit);
	}

	auto FDockSettings::Commit(const Dock::FEnvironment& Env, const Dock::FEdit& Edit) -> bool
	{
		auto Candidate = Preview(Env, Edit);
		if (!Candidate) return false;
		const auto Text = Encode(Profile, *Candidate);
		if (Text.empty() || Text.size() > MaxBytes) return false;
		if (bProtected)
		{
			auto Backup = File;
			Backup += ".rejected";
			if (!FFileHelper::CopyFileAtomically(File, Backup)) return false;
		}
		if (!FFileHelper::SaveArrayToFileAtomically(std::as_bytes(std::span(Text)), File)) return false;
		Layout = std::move(*Candidate);
		bProtected = false;
		return true;
	}
}
