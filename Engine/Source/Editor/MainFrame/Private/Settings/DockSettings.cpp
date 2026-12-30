#include "Workspace/DockSettings.h"

#include "Docking/TabManager.h"
#include "Docking/GlobalTabManager.h"
#include "Logging/LogMacros.h"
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
			Out << ' ' << std::quoted(Key.Scope);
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
				<< "MonaDock 2 " << Profile.Scope << ' ' << Profile.Version << '\n'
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
			bool Scoped = false;
			size_t Remaining = MaxTabs;
			size_t Nodes = 2 * MaxTabs;

			auto ReadKey(FKey& Key) -> bool
			{
				Key.Scope = Profile.Scope;
				if (Scoped && (!(In >> std::quoted(Key.Scope)) || Key.Scope.size() > 128)) return false;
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
					|| Format != (Scoped ? 2 : Schema) || Scope != Profile.Scope || Version != Profile.Version
					|| !ReadCount(Result.Hidden, false)) return false;
				for (auto& Key : Result.Hidden) if (!ReadKey(Key)) return false;
				size_t Count;
				if (!(In >> Count) || !Count || Count > MaxAreas) return false;
				Result.Areas.clear();
				Result.Areas.resize(Count);
				for (auto& Area : Result.Areas)
				{
					auto& B = Area.Bounds;
					if (&Area != &Result.Areas.front()
						&& !(In >> std::quoted(B.Display) >> B.X >> B.Y >> B.Width >> B.Height)) return false;
					if (!ReadNode(Area.Root, 1)) return false;
				}
				return Scoped || ((In >> std::ws).eof() && !In.bad());
			}
		};
	}

	const FKey LevelKey{"Host", LevelEditor::LevelRootKey};
	const FKey BrowserKey{"Host", "Content Browser"};

	namespace
	{
		const FPanel BrowserPanel{.Id = BrowserKey.Panel, .Role = ETabRole::Nomad};

		auto LegacyHostProfile() -> FProfile
		{
			FProfile Host{LevelKey.Scope, 1, {{LevelKey.Panel, true}, {BrowserKey.Panel}}, Stack(LevelKey)};
			Host.MainTab = LevelKey;
			return Host;
		}
	}

	auto MakeHostDockProfile() -> FProfile
	{
		FProfile Host{LevelKey.Scope, 1, {{.Id = LevelKey.Panel, .bRequired = true, .Role = ETabRole::Major},
			BrowserPanel}, Stack(LevelKey)};
		Host.MainTab = LevelKey;
		Host.GlobalScope = Host.Scope;
		return Host;
	}

	auto MakeLevelDockProfile() -> FProfile
	{
		auto Level = LevelEditor::MakeDockProfile();
		Level.GlobalScope = LevelKey.Scope;
		Level.Panels.push_back(BrowserPanel);
		return Level;
	}

	namespace
	{
		auto ReadProfile(const FFilePath& File, const FProfile& Profile, FLayout& Layout, bool& Present) -> bool
		{
			auto Bytes = FFileHelper::LoadFileToArray(File, {.MaximumBytes = MaxBytes});
			if (!Bytes) return Bytes.error().NativeError == std::errc::no_such_file_or_directory;
			Present = true;
			std::istringstream Input(std::string(reinterpret_cast<const char*>(Bytes->data()), Bytes->size()));
			Input.imbue(std::locale::classic());
			return FReader{Input, Profile}.Read(Layout);
		}

		auto ImportProfile(const FFilePath& File, const FProfile& Profile, const FEnvironment& Env,
			FLayout& Layout, bool& Imported) -> bool
		{
			bool Present = false;
			FLayout Saved;
			if (!ReadProfile(File, Profile, Saved, Present)) return false;
			if (!Present) return true;
			if (!PrepareRestore(Profile, Env, Saved)) return false;
			Imported = true;
			Layout = std::move(Saved);
			return true;
		}

		auto ImportBrowser(FLayout& Host, FLayout& Level, const FEnvironment& Env) -> void
		{
			auto& Old = Host.Areas.front().Root;
			// A schema-1 well (including background tabs) is already legal.
			if (Old.Kind == EKind::Stack) return;
			const bool Before = Contains(Old.Children.front(), BrowserKey);
			const double Length = Old.Kind == EKind::Vertical ? Env.Height : Env.Width;
			auto& Root = Level.Areas.front().Root;
			if (Length * std::min(Old.First, 1 - Old.First) >= MinPaneSize)
			{
				Old.Children[Before ? 1 : 0] = std::move(Root);
				Root = std::move(Old);
			}
			else
			{
				auto* Leaf = &Root;
				const FKey Viewport{LevelEditor::LevelRootKey, "Viewport"};
				while (Leaf->Kind != EKind::Stack)
					Leaf = &Leaf->Children[Contains(Leaf->Children[0], Viewport) ? 0 : 1];
				Leaf->Tabs.push_back(BrowserKey);
			}
			Old = Stack(LevelKey);
		}

		auto BackupRejected(FFilePath File) -> bool
		{
			auto Backup = File;
			Backup += ".rejected";
			return FFileHelper::CopyFileAtomically(File, Backup).has_value();
		}
	}

	auto LoadDockWorkspace(const FFilePath& Directory, FGlobalTabManager& Session, const FEnvironment& Env) -> bool
	{
		const auto& Host = Session.GetRoot();
		auto Level = Session.FindChild(LevelKey);
		if (!Level || Host->GetPrimaryArea() || Level->GetPrimaryArea() || !Host->GetProfile().IsGlobal()
			|| !Host->CaptureProvider(BrowserKey) || !Level->CaptureProvider(BrowserKey)) return false;
		const auto& Global = Host->GetProfile();
		const auto& Local = Level->GetProfile();
		const auto File = Directory / "Workspace.dock";
		const auto OldHost = Directory / "HostBrowser.dock";
		const auto OldLevel = Directory / "Level.dock";
		FLayout RootLayout{{{Global.DefaultRoot}}}, ChildLayout{{{Local.DefaultRoot}}};
		bool RejectWorkspace = false, RejectHost = false, RejectLevel = false, Imported = false;
		auto Bytes = FFileHelper::LoadFileToArray(File, {.MaximumBytes = 2 * MaxBytes});
		if (Bytes)
		{
			std::istringstream Input(std::string(reinterpret_cast<const char*>(Bytes->data()), Bytes->size()));
			Input.imbue(std::locale::classic());
			std::string Magic;
			uint32 Version;
			RejectWorkspace = !(Input >> Magic >> Version) || Magic != "MonaWorkspace" || Version != 1
				|| !FReader{Input, Global, true}.Read(RootLayout) || !FReader{Input, Local, true}.Read(ChildLayout)
				|| !(Input >> std::ws).eof() || Input.bad();
		}
		else if (Bytes.error().NativeError == std::errc::no_such_file_or_directory)
		{
			RejectHost = !ImportProfile(OldHost, LegacyHostProfile(), Env, RootLayout, Imported);
			RejectLevel = !ImportProfile(OldLevel, LevelEditor::MakeDockProfile(), Env, ChildLayout, Imported);
			ImportBrowser(RootLayout, ChildLayout, Env);
		}
		else RejectWorkspace = true;

		if (!RejectWorkspace && !Session.RestoreWorkspace(Env, std::move(RootLayout), std::move(ChildLayout)))
		{
			if (Imported) return false;
			RejectWorkspace = true;
		}
		if (RejectWorkspace && !Session.RestoreWorkspace(Env, {{{Global.DefaultRoot}}}, {{{Local.DefaultRoot}}})) return false;
		if (RejectWorkspace || RejectHost || RejectLevel)
			DURIN_WARN("Protecting rejected workspace layout until explicit reset.");
		if (!Session.SetOnPersistWorkspace([File, OldHost, OldLevel, RejectWorkspace, RejectHost, RejectLevel](
			FGlobalTabManager::FSnapshot Root, FGlobalTabManager::FSnapshot Main) mutable {
			if (((RejectWorkspace || RejectHost) && !Root.bReset) || (RejectLevel && !Main.bReset)) return false;
			std::string Text = "MonaWorkspace 1\n";
			for (const auto& Part : {Root, Main})
			{
				const auto Block = Encode(Part.Profile, Part.Layout);
				if (Block.empty() || Block.size() > MaxBytes) return false;
				Text += Block;
			}
			if (Text.size() > 2 * MaxBytes || (RejectWorkspace && !BackupRejected(File))
				|| (RejectHost && !BackupRejected(OldHost)) || (RejectLevel && !BackupRejected(OldLevel))) return false;
			if (!FFileHelper::SaveArrayToFileAtomically(std::as_bytes(std::span(Text)), File)) return false;
			RejectWorkspace = RejectHost = RejectLevel = false;
			return true;
		})) return false;
		if (Imported && !RejectHost && !RejectLevel) Host->RequestSavePersistentLayout();
		return true;
	}
}
