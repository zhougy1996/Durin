#include "Engine/World.h"
#include "PackageTools.h"
#include "Misc/FeedbackContext.h"
#include "Panels/ContentBrowserQuery.h"
#include "Editor/ContentBrowserItemTestSupport.h"
#include "ContentBrowserItemAttributeHelpers.h"
#include "Misc/UnifiedError.h"
#include "Editor/ContentBrowserQueryTestSupport.h"
#include <gtest/gtest.h>
#include "Editor/BrowserDefinitionTestSupport.h"

#include "ContentBrowser/ContentBrowserContracts.h"
#include "Panels/ContentBrowserExtensionPresentation.h"
#include "Panels/ContentBrowserItemView.h"
#include "Panels/AssetCreationDialog.h"
#include "Editor/ModalTestHost.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Asset/PackageSerialization.h"
#include "AssetTools/IAssetTools.h"
#include "Engine/Level.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/DObjectGlobals.h"
#include "NativeTestSupport.h"
#include "Misc/MountPathTestSupport.h"
#include "AssetDefinition/AssetDefinition.h"
#include "AssetDefinition/AssetDefinitionRegistry.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"

namespace Durin
{
	IMPLEMENT_CLASS_NO_AUTO_REGISTRATION(FBrowserTestDefinition)
}


namespace Durin::ContentBrowser
{
	TEST(FContentBrowserExtensionRegistryTests, ScopedPresentationIsolatesHostsAndDrainsExpiredOwnerOnce)
	{
		auto Owner = std::make_shared<uint8>(0), Other = std::make_shared<uint8>(0);
		FScopedHostPresentation Presentation;
		Presentation.Bind({.Lifetime = Owner, .bHasLifetime = true});
		int Draws = 0, Stops = 0;
		auto Draw = [&] { ++Draws; };
		auto Stop = [&] { ++Stops; };
		Presentation.Draw({.Lifetime = Other, .bHasLifetime = true}, Draw, Stop);
		Presentation.Stop(Other, Stop);
		EXPECT_EQ(0, Draws); EXPECT_EQ(0, Stops);
		Presentation.Draw({.Lifetime = Owner, .bHasLifetime = true}, Draw, Stop);
		EXPECT_EQ(1, Draws);
		const std::weak_ptr<void> Expired = Owner;
		Owner.reset();
		Presentation.Draw({.Lifetime = Other, .bHasLifetime = true}, Draw, Stop);
		Presentation.Stop(Expired, Stop);
		EXPECT_EQ(1, Draws); EXPECT_EQ(1, Stops);
		Presentation.Bind({.Lifetime = Other, .bHasLifetime = true});
		Presentation.Stop(Other, Stop);
		Presentation.Stop(Other, Stop);
		EXPECT_EQ(2, Stops);
	}

	TEST(FContentBrowserExtensionRegistryTests, StopOnlyContributionsWithdraw)
	{
		auto Owner = std::make_shared<uint8>(0);
		auto Other = std::make_shared<uint8>(0);
		const std::weak_ptr<void> Lifetime = Owner;
		int Stops = 0;
		std::string Error;
		auto Registration = RegisterExtension({.Id = "test.stop-only", .Label = "Stop-only tool",
			.Mutation = EContentMutation::ReadOnly, .IsApplicable = [](const auto&) { return true; }, .Invoke = [](const auto&) {},
			.StopHostPresentation = [&](const auto& Stopped) { if (!Lifetime.owner_before(Stopped) && !Stopped.owner_before(Lifetime)) ++Stops; }}, Error);
		ASSERT_TRUE(Registration.IsValid()) << Error;
		StopHostPresentations(Other);
		EXPECT_EQ(0, Stops);
		StopHostPresentations(Lifetime);
		EXPECT_EQ(1, Stops);
		Registration.Reset();
		StopHostPresentations(Lifetime);
		EXPECT_EQ(1, Stops);
	}

	TEST(FContentBrowserExtensionRegistryTests, ImportCallbacksAndQueuedActionsStopWithTheirRequestingHost)
	{
		auto Lifetime = std::make_shared<uint8>(0);
		int Calls = 0;
		FExtensionInvocation Invocation{
			.RevealAsset = [&](std::string_view) { ++Calls; return true; },
			.ReportError = [&](std::string) { ++Calls; },
			.Host = {.Lifetime = Lifetime, .bHasLifetime = true}};
		const auto Callbacks = MakeImportDialogCallbacks(Invocation, {});
		Callbacks.NotifyAssetCreated("/Project/Asset.Asset");
		EXPECT_EQ(1, Calls);
		std::string Error;
		auto Registration = RegisterExtension({.Id = "test.host-lifetime", .Label = "Host command",
			.Mutation = EContentMutation::ReadOnly, .IsApplicable = [](const auto&) { return true; },
			.Invoke = [&](const auto&) { ++Calls; }}, Error);
		ASSERT_TRUE(Registration.IsValid()) << Error;
		const auto Entries = CaptureExtensions(EExtensionCategory::ContextMenu);
		const auto Entry = std::ranges::find(Entries, "test.host-lifetime", &FExtensionDescriptor::Id);
		ASSERT_NE(Entry, Entries.end());
		EXPECT_TRUE(InvokeExtension(*Entry, Invocation));
		Lifetime.reset();
		Callbacks.NotifyAssetCreated("/Project/Asset.Asset");
		Callbacks.Report("Retired host");
		EXPECT_FALSE(InvokeExtension(*Entry, Invocation));
		EXPECT_EQ(2, Calls);
	}

	TEST(FContentBrowserExtensionRegistryTests, BuiltInFilterShortcutsUseDefinitionCategoryPaths)
	{
		using namespace Private;
		const std::vector<std::pair<EContentBrowserTypeFilter, std::string>> Cases{
			{EContentBrowserTypeFilter::Levels, "Level"}, {EContentBrowserTypeFilter::StaticMeshes, "Meshes"},
			{EContentBrowserTypeFilter::Materials, "Material"}, {EContentBrowserTypeFilter::Textures, "Texture"}};
		for (const auto& [Filter, Category] : Cases)
		{
			auto* Definition = NewObject<FBrowserTestDefinition>();
			Definition->Categories = {{Category}};
			auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
			ASSERT_TRUE(Registration);
			FProviderQueryFixture ModelSource;
			const auto Snapshot = ModelSource.MakeSnapshot(ItemDescriptions({{.Kind = EContentBrowserItemKind::Asset,
				.Name = "Typed", .PhysicalPath = "/content/Typed.dasset", .AssetClassName = Definition->ClassPath}}));
			EXPECT_EQ(1u, ContentBrowserQuery::Project(Snapshot, "/content", {.TypeFilter = Filter}).size()) << Category;
			EXPECT_EQ(1u, ContentBrowserQuery::Project(Snapshot, "/content", {.CategoryPath = {Category}}).size()) << Category;
			Registration.Reset();
			EXPECT_TRUE(ContentBrowserQuery::Project(Snapshot, "/content", {.TypeFilter = Filter}).empty()) << Category;
		}
	}

	TEST(FContentBrowserExtensionRegistryTests, DefinitionsAndExtrasWithdrawIndependently)
	{
		auto* Definition = NewObject<FBrowserTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		std::string Error;
		auto Extras = RegisterAssetTypeExtras({.AssetClassName = Definition->ClassPath, .ThumbnailBadgeIcon = "badge"}, Error);
		ASSERT_TRUE(Extras.IsValid());
		const auto Both = FindAssetTypePresentation(Definition->ClassPath);
		ASSERT_TRUE(Both); EXPECT_EQ("Project fixture", Both->DisplayName); EXPECT_EQ("badge", Both->ThumbnailBadgeIcon);
		Extras.Reset();
		const auto Metadata = FindAssetTypePresentation(Definition->ClassPath);
		ASSERT_TRUE(Metadata); EXPECT_EQ("Project fixture", Metadata->DisplayName); EXPECT_TRUE(Metadata->ThumbnailBadgeIcon.empty());
		Extras = RegisterAssetTypeExtras({.AssetClassName = Definition->ClassPath, .ThumbnailBadgeIcon = "badge"}, Error);
		Registration.Reset();
		const auto ExtrasOnly = FindAssetTypePresentation(Definition->ClassPath);
		ASSERT_TRUE(ExtrasOnly); EXPECT_TRUE(ExtrasOnly->DisplayName.empty()); EXPECT_TRUE(ExtrasOnly->CategoryPaths.empty());
		EXPECT_EQ("badge", ExtrasOnly->ThumbnailBadgeIcon);
		Extras.Reset(); EXPECT_FALSE(FindAssetTypePresentation(Definition->ClassPath));
	}

	TEST(FContentBrowserExtensionRegistryTests, DefinitionsDriveMetadataAndNestedFiltersWithoutLoadingAssets)
	{
		auto* Definition = NewObject<FBrowserTestDefinition>();
		auto Registration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Registration);
		using namespace Private;
		FProviderQueryFixture ModelSource;
		const auto Snapshot = ModelSource.MakeSnapshot(ItemDescriptions({
			{.Kind = EContentBrowserItemKind::Asset, .Name = "Project", .PhysicalPath = "/content/Project.dasset", .AssetClassName = "Project::DCategoryFixture"},
			{.Kind = EContentBrowserItemKind::Asset, .Name = "Other", .PhysicalPath = "/content/Other.dasset", .AssetClassName = "Project::Other"}}));
		const auto ObjectRevision = GDObjectArray.GetRevision();
		const auto Type = FindAssetTypePresentation("Project::DCategoryFixture");
		ASSERT_TRUE(Type);
		EXPECT_EQ("Project fixture", Type->DisplayName);
		EXPECT_EQ("project-icon", Type->Icon);
		EXPECT_FLOAT_EQ(0.2f, Type->Color[1]);
		const auto Paths = CaptureAssetCategoryPaths();
		EXPECT_NE(Paths.end(), std::ranges::find(Paths, std::vector<std::string>{"Project", "Simulation"}));
		auto Items = ContentBrowserQuery::Project(Snapshot, "/content", {.CategoryPath = {"Project", "Simulation"}});
		ASSERT_EQ(1u, Items.size());
		EXPECT_EQ("Project", Items.front().GetItemName());
		Items = ContentBrowserQuery::Project(Snapshot, "/content", {.CategoryPath = {"Project", "Missing"}});
		EXPECT_TRUE(Items.empty());
		const auto Revision = GetPresentationRevision();
		EXPECT_EQ(ObjectRevision, GDObjectArray.GetRevision());
		Registration.Reset();
		EXPECT_GT(GetPresentationRevision(), Revision);
		Items = ContentBrowserQuery::Project(Snapshot, "/content", {.CategoryPath = {"Tools"}});
		EXPECT_TRUE(Items.empty());
		// The selected package paths do not exist: metadata and filtering never execute a load.
		EXPECT_FALSE(std::filesystem::exists("/content/Project.dasset"));
	}

	TEST(FContentBrowserExtensionRegistryTests, ReusesHostSnapshotAndRejectsRetiredRegistrations)
	{
		int Presentations = 0;
		std::string Error;
		auto Register = [&](std::string Id, int Order, bool bPresenter = true) {
			return RegisterExtension({
				.Id = std::move(Id), .Label = "Cached presenter", .Order = Order,
				.Mutation = EContentMutation::ReadOnly,
				.IsApplicable = [](const auto&) { return true; },
				.Invoke = [](const auto&) {},
				.PresentHost = bPresenter
					? std::function<void(const FExtensionHost&, bool)>{[&](const FExtensionHost&, bool) { ++Presentations; }}
					: std::function<void(const FExtensionHost&, bool)>{}}, Error);
		};
		auto Later = Register("test.cached.later", 20);
		auto Earlier = Register("test.cached.earlier", 10);
		ASSERT_TRUE(Later.IsValid()) << Error;
		ASSERT_TRUE(Earlier.IsValid()) << Error;
		const auto Snapshot = CaptureHostPresenters();
		EXPECT_EQ(CaptureHostPresenters(), Snapshot);
		const auto First = std::ranges::find(*Snapshot, "test.cached.earlier", &FExtensionDescriptor::Id);
		const auto Last = std::ranges::find(*Snapshot, "test.cached.later", &FExtensionDescriptor::Id);
		ASSERT_NE(First, Snapshot->end());
		ASSERT_NE(Last, Snapshot->end());
		EXPECT_LT(First, Last);
		EXPECT_FALSE(DispatchHostPresentation(*First, EHostPhase::Tick, true));
		EXPECT_TRUE(DispatchHostPresentation(*First, EHostPhase::Draw, false));
		EXPECT_TRUE(DispatchHostPresentation(*First, EHostPhase::Draw, true));
		EXPECT_EQ(Presentations, 2);

		// Unrelated commands do not invalidate the host presentation list.
		auto Command = Register("test.cached.command", 0, false);
		ASSERT_TRUE(Command.IsValid()) << Error;
		EXPECT_EQ(CaptureHostPresenters(), Snapshot);
		Command.Reset();
		EXPECT_EQ(CaptureHostPresenters(), Snapshot);

		Earlier.Reset();
		const auto Removed = CaptureHostPresenters();
		EXPECT_NE(Removed, Snapshot);
		EXPECT_EQ(std::ranges::find(*Removed, "test.cached.earlier", &FExtensionDescriptor::Id), Removed->end());
		EXPECT_FALSE(DispatchHostPresentation(*First, EHostPhase::Draw, true));
		auto Replacement = Register("test.cached.earlier", 10);
		ASSERT_TRUE(Replacement.IsValid()) << Error;
		const auto Replaced = CaptureHostPresenters();
		EXPECT_NE(Replaced, Removed);
		EXPECT_FALSE(DispatchHostPresentation(*First, EHostPhase::Draw, true));
		const auto Current = std::ranges::find(*Replaced, "test.cached.earlier", &FExtensionDescriptor::Id);
		ASSERT_NE(Current, Replaced->end());
		EXPECT_TRUE(DispatchHostPresentation(*Current, EHostPhase::Draw, true));
		EXPECT_EQ(Presentations, 3);
	}

	struct FCreationHost : Testing::FModalTestHost
	{
		FScopedExtensionRegistration Registration;
		FExtensionDescriptor Entry;

		explicit FCreationHost(FAssetCreationDescriptor Descriptor)
		{
			const auto Id = Descriptor.Id;
			std::string Error;
			Registration = Private::RegisterAssetCreationWithMount(std::move(Descriptor), Error,
				[this](const auto& Window, const auto& Content) { return Mount(Window, Content); });
			EXPECT_TRUE(Registration.IsValid()) << Error;
			const auto Entries = CaptureExtensions(EExtensionCategory::Create);
			auto Found = std::ranges::find(Entries, Id, &FExtensionDescriptor::Id);
			if (Found != Entries.end()) Entry = *Found;
			EXPECT_FALSE(Entry.PresentHost);
		}

		auto Type(std::string_view Text) -> void
		{
			for (char C : Text) App.GetMessageHandler()->OnKeyChar(App.GetActiveModalWindow()->GetNativeWindow(), C);
		}
		auto Press(EKey Code) -> void { Key(App.GetActiveModalWindow()->GetNativeWindow(), Code); }

		auto Run(const FExtensionInvocation& Invocation, std::initializer_list<std::function<void()>> Steps) -> void
		{
			auto Next = Steps.begin();
			Native->Pump = [&] {
				auto Window = App.GetActiveModalWindow();
				ASSERT_TRUE(Window);
				EXPECT_EQ(Window->GetParentWindow(), Owner);
				if (Next == Steps.end())
				{
					ADD_FAILURE() << "Creation dialog did not close";
					return Window->RequestDestroyWindow();
				}
				(*Next++)();
			};
			EXPECT_TRUE(InvokeExtension(Entry, Invocation));
			Native->Pump = {};
			EXPECT_EQ(Next, Steps.end());
			EXPECT_FALSE(App.GetActiveModalWindow());
			EXPECT_EQ(App.GetFocusedWindow(), Native);
		}
	};

	TEST(FContentBrowserExtensionRegistryTests, AssetCreationDefersPersistenceUntilFinalNameConfirmed)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("DeferredAssetCreation");
		const std::array Definitions{FMountPoint{
			.VirtualRoot = "/DeferredCreation/", .Owner = EMountOwner::Test,
			.Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Definitions);
		ASSERT_TRUE(Registry.IsValid());
		int Creations = 0;
		std::string Revealed;
		std::string Opened;
		DWorld* OpenedLevel = nullptr;
		std::string OpenError;
		DPackage* CreatedPackage = nullptr;
		struct FPackageCleanup
		{
			DPackage*& Package;
			~FPackageCleanup() { if (Package) ([&] { std::string Error; return Durin::DPackageTools::UnloadPackages(std::array{Package}, Error, true) && Error.empty(); }()); }
		} Cleanup{CreatedPackage};
		FCreationHost Dialog({
			.Id = "test.deferred-creation", .Label = "Level", .DefaultName = "NewLevel",
			.Create = [&](const FTopLevelAssetPath& Path, std::string& Error) {
				++Creations;
				std::string CreatedError;
				Durin::FFeedbackContext CreatedFeedback({}, [&](Durin::ELogLevel Level, std::string_view Message) {
					if (Level >= Durin::ELogLevel::Error) { if (!CreatedError.empty()) CreatedError += "\n"; CreatedError += Message; }
				});
				const auto Created = ([&] { Durin::FScopedFeedbackContext Scope(*(&CreatedFeedback)); const auto& PackagePath = (Path).GetPackagePath(); const auto Text = PackagePath.ToString(); return Durin::IAssetTools::Get().CreateAsset((Path).GetAssetName(), Text.substr(0, Text.find_last_of('/')), DWorld::StaticClass(), nullptr); }());
				if (!Created) { Error = CreatedError; return false; }
				CreatedPackage = Created->GetPackage();
				auto Saved = SavePackageDetailed(Created->GetPackage());
				Error = (Saved.Error ? Saved.Error->ToString() : std::string{});
				return Saved.Succeeded();
			},
			.AssetClassNameToOpen = DWorld::StaticClass()->GetQualifiedName().ToString()});
		const FExtensionInvocation Invocation{
			.Context = {.VirtualDirectory = "/DeferredCreation"},
			.RevealAsset = [&](std::string_view Path) { EXPECT_FALSE(Dialog.App.GetActiveModalWindow()); Revealed = Path; return true; },
			.OpenAsset = [&](std::string_view Path, std::string_view ClassName) {
				std::optional<Durin::UnifiedError::FError> ResultError;
				Opened = Path;
				EXPECT_EQ(ClassName, DWorld::StaticClass()->GetQualifiedName().ToString());
				FSoftObjectPath ObjectPath;
				if (const auto PathValidation = FSoftObjectPath::TryCreateWithDiagnostic(Path, ObjectPath); !PathValidation) { OpenError = Durin::ToString(PathValidation.error()); return false; }
				const auto Result = LoadObject<DWorld>(ObjectPath, &ResultError);
				OpenedLevel = Result;
				OpenError = ResultError ? ResultError->ToString() : "";
				return (Result != nullptr);
			},
			.ReportError = [&](std::string Message) { ADD_FAILURE() << Message; }};
		Dialog.Run(Invocation, {[&] { Dialog.Type("Discard"); Dialog.Press(EKey::Escape); }});
		Dialog.Run(Invocation, {[&] { Dialog.App.OnWindowCloseRequested(Dialog.App.GetActiveModalWindow()->GetNativeWindow()); }});
		Dialog.Run(Invocation, {[&] { Dialog.Press(EKey::Tab); Dialog.Press(EKey::Tab); Dialog.Press(EKey::Enter); }});
		EXPECT_EQ(Creations, 0);
		EXPECT_TRUE(std::filesystem::is_empty(Root));

		Dialog.Run(Invocation, {[&] { Dialog.Type("FinalLevel"); Dialog.Press(EKey::Enter); Dialog.Press(EKey::Enter); }});
		EXPECT_EQ(Creations, 1);
		EXPECT_EQ(Revealed, "/DeferredCreation/FinalLevel.FinalLevel");
		EXPECT_EQ(Opened, Revealed);
		ASSERT_NE(OpenedLevel, nullptr) << OpenError;
		EXPECT_TRUE(OpenError.empty());
		EXPECT_EQ(OpenedLevel->GetObjectPath(), Opened);
		EXPECT_TRUE(std::filesystem::is_regular_file(Root / "FinalLevel.dmap"));
		EXPECT_FALSE(std::filesystem::exists(Root / "NewLevel.dmap"));
		FPackagePath DefaultPath;
		ASSERT_TRUE(FPackagePath::TryCreate("/DeferredCreation/NewLevel", DefaultPath));
		EXPECT_FALSE(FindPackageExact(DefaultPath));
		EXPECT_EQ(FindResidentPackage(DefaultPath), nullptr);

		Dialog.Run(Invocation, {
			[&] { Dialog.Type("FinalLevel"); Dialog.Press(EKey::Enter); },
			[&] { Dialog.Press(EKey::Escape); }});
		EXPECT_EQ(Creations, 1);
	}

	TEST(FContentBrowserExtensionRegistryTests, CreationRechecksNamePermissionHostAndRegistrationAtSubmit)
	{
		const auto Root = Testing::CreateTestFixtureDirectory("AssetCreationRetry");
		const std::array Definitions{FMountPoint{
			.VirtualRoot = "/CreationRetry/", .Owner = EMountOwner::Test,
			.Root = Root, .bAutoScan = true, .bContentWritable = true}};
		Testing::FScopedMountRegistryFixture Registry(Definitions);
		ASSERT_TRUE(Registry.IsValid());
		int Attempts = 0;
		bool Allowed = true;
		auto Lifetime = std::make_shared<int>();
		FCreationHost Dialog({
			.Id = "test.creation-retry", .Label = "Asset", .DefaultName = "NewAsset",
			.Create = [&](const FTopLevelAssetPath& Path, std::string& Error) {
				EXPECT_EQ(Path.ToString(), "/CreationRetry/NewAsset.NewAsset");
				Error = "Provider refused";
				return ++Attempts == 2;
			}});
		FExtensionInvocation Invocation{.Context = {.VirtualDirectory = "/CreationRetry/"},
			.Host = {.Lifetime = Lifetime, .bHasLifetime = true, .CanMutateContent = [&] { return Allowed; }}};
		EXPECT_FALSE(InvokeExtension(Dialog.Entry, {.Context = Invocation.Context, .bAllowAssetMutation = false}));
		for (const auto* Name : {"", "../Escape", "Folder/Asset", "Asset.dasset"})
			Dialog.Run(Invocation, {
				[&] { Dialog.Press(EKey::Backspace); Dialog.Type(Name); Dialog.Press(EKey::Enter); },
				[&] { Dialog.Press(EKey::Escape); }});
		Dialog.Run(Invocation, {
			[&] { Allowed = false; Dialog.Press(EKey::Enter); },
			[&] { EXPECT_EQ(Attempts, 0); Allowed = true; Dialog.Press(EKey::Enter); },
			[&] { EXPECT_EQ(Attempts, 1); Dialog.Press(EKey::Tab); Dialog.Press(EKey::Enter); }});
		EXPECT_EQ(Attempts, 2);
		Dialog.Run(Invocation, {[&] { Lifetime.reset(); Dialog.Press(EKey::Enter); }});
		Invocation.Host = {};
		Dialog.Run(Invocation, {[&] { Dialog.Registration.Reset(); Dialog.Press(EKey::Enter); }});
		EXPECT_FALSE(InvokeExtension(Dialog.Entry, Invocation));
		EXPECT_EQ(Attempts, 2);
		EXPECT_TRUE(std::filesystem::is_empty(Root));
	}

	TEST(FContentBrowserExtensionRegistryTests, OrdersByOrderThenStableId)
	{
		std::string Error;
		auto B = RegisterExtension({
			.Id = "test.order.b", .Label = "B",
			.Category = EExtensionCategory::Import, .Order = 20,
			.Mutation = ::Durin::ContentBrowser::EContentMutation::MutatesContent,
			.IsApplicable = [](const auto&) { return true; },
			.Invoke = [](const auto&) {}}, Error);
		auto A = RegisterExtension({
			.Id = "test.order.a", .Label = "A",
			.Category = EExtensionCategory::Import, .Order = 20,
			.Mutation = ::Durin::ContentBrowser::EContentMutation::MutatesContent,
			.IsApplicable = [](const auto&) { return true; },
			.Invoke = [](const auto&) {}}, Error);
		auto First = RegisterExtension({
			.Id = "test.order.first", .Label = "First",
			.Category = EExtensionCategory::Import, .Order = 10,
			.Mutation = ::Durin::ContentBrowser::EContentMutation::MutatesContent,
			.IsApplicable = [](const auto&) { return true; },
			.Invoke = [](const auto&) {}}, Error);
		ASSERT_TRUE(A.IsValid());
		ASSERT_TRUE(B.IsValid());
		ASSERT_TRUE(First.IsValid());

		const auto Snapshot = CaptureExtensions(EExtensionCategory::Import);
		const auto FindIndex = [&Snapshot](std::string_view Id) {
			return std::distance(Snapshot.begin(), std::ranges::find(
				Snapshot, Id, &FExtensionDescriptor::Id));
		};
		EXPECT_LT(FindIndex("test.order.first"), FindIndex("test.order.a"));
		EXPECT_LT(FindIndex("test.order.a"), FindIndex("test.order.b"));
	}

	TEST(FContentBrowserExtensionRegistryTests, RejectsDuplicatesAndRemovesRegistration)
	{
		int Invocations = 0;
		std::string Error;
		auto Registration = RegisterExtension({
			.Id = "test.lifetime", .Label = "Lifetime",
			.Category = EExtensionCategory::Import,
			.Mutation = ::Durin::ContentBrowser::EContentMutation::MutatesContent,
			.IsApplicable = [](const auto& Context) {
				return !Context.VirtualDirectory.empty();
			},
			.Invoke = [&Invocations](const auto&) { ++Invocations; },
			}, Error);
		ASSERT_TRUE(Registration.IsValid());
		auto Duplicate = RegisterExtension({
			.Id = "test.lifetime", .Label = "Duplicate",
			.Category = EExtensionCategory::Import,
			.Mutation = ::Durin::ContentBrowser::EContentMutation::MutatesContent,
			.IsApplicable = [](const auto&) { return true; },
			.Invoke = [](const auto&) {}}, Error);
		EXPECT_FALSE(Duplicate.IsValid());
		EXPECT_FALSE(Error.empty());

		const auto Snapshot = CaptureExtensions(EExtensionCategory::Import);
		const auto Entry = std::ranges::find(
			Snapshot, "test.lifetime", &FExtensionDescriptor::Id);
		ASSERT_NE(Entry, Snapshot.end());
		EXPECT_TRUE(InvokeExtension(*Entry,
			{.Context = {.VirtualDirectory = "/Project"}}));
		EXPECT_EQ(Invocations, 1);
		Registration.Reset();
		const auto Remaining = CaptureExtensions(EExtensionCategory::Import);
		EXPECT_EQ(std::ranges::find(Remaining, "test.lifetime", &FExtensionDescriptor::Id),
			Remaining.end());
	}

	TEST(FContentBrowserExtensionRegistryTests, RegistersInvokesAndRemovesEveryCommandCategory)
	{
		const std::array Categories{
			EExtensionCategory::Create,
			EExtensionCategory::ContextMenu,
			EExtensionCategory::Import};
		std::vector<FScopedExtensionRegistration> Registrations;
		int Invocations = 0;
		for (size_t Index = 0; Index < Categories.size(); ++Index)
		{
			std::string Error;
			const std::string Id = std::format("test.category.{}", Index);
			auto Registration = RegisterExtension({
				.Id = Id,
				.Label = "Category",
				.Category = Categories[Index],
				.Mutation = ::Durin::ContentBrowser::EContentMutation::MutatesContent,
				.IsApplicable = [](const auto&) { return true; },
				.Invoke = [&Invocations](const auto&) { ++Invocations; },
				}, Error);
			ASSERT_TRUE(Registration.IsValid()) << Error;
			const auto Snapshot = CaptureExtensions(Categories[Index]);
			const auto Entry = std::ranges::find(
				Snapshot, Id, &FExtensionDescriptor::Id);
			ASSERT_NE(Entry, Snapshot.end());
			EXPECT_TRUE(InvokeExtension(*Entry, {}));
			Registrations.push_back(std::move(Registration));
		}
		EXPECT_EQ(Invocations, static_cast<int>(Categories.size()));

		for (size_t Index = Registrations.size(); Index > 0; --Index)
			Registrations[Index - 1].Reset();
		for (size_t Index = 0; Index < Categories.size(); ++Index)
		{
			const std::string Id = std::format("test.category.{}", Index);
			const auto Snapshot = CaptureExtensions(Categories[Index]);
			EXPECT_EQ(std::ranges::find(Snapshot, Id, &FExtensionDescriptor::Id),
				Snapshot.end());
		}
	}

	TEST(FContentBrowserExtensionRegistryTests,
		RejectsMutatingInvocationsAndRemovesHostPresenters)
	{
		int Invocations = 0;
		int Presentations = 0;
		bool bLastPresentationAllowedMutation = true;
		std::string Error;
		std::vector<FScopedExtensionRegistration> Registrations;
		for (const EExtensionCategory Category : {
			EExtensionCategory::Create, EExtensionCategory::Import})
		{
			const std::string Id = Category == EExtensionCategory::Create
				? "test.mutation-policy.create"
				: "test.mutation-policy.import";
			auto Registration = RegisterExtension({
				.Id = Id,
				.Label = "Mutation Policy",
				.Category = Category,
				.Mutation = ::Durin::ContentBrowser::EContentMutation::MutatesContent,
				.IsApplicable = [](const auto&) { return true; },
				.Invoke = [&Invocations](const auto&) { ++Invocations; },
				.PresentHost = Category == EExtensionCategory::Import
					? std::function<void(const FExtensionHost&, bool)>{[
						&Presentations,
						&bLastPresentationAllowedMutation](const FExtensionHost&, bool bAllowAssetMutation) {
						++Presentations;
						bLastPresentationAllowedMutation = bAllowAssetMutation;
					}}
					: std::function<void(const FExtensionHost&, bool)>{},
				}, Error);
			ASSERT_TRUE(Registration.IsValid()) << Error;

			const auto Extensions = CaptureExtensions(Category);
			const auto Entry = std::ranges::find(
				Extensions, Id, &FExtensionDescriptor::Id);
			ASSERT_NE(Entry, Extensions.end());
			EXPECT_FALSE(InvokeExtension(*Entry, {.bAllowAssetMutation = false}));
			EXPECT_TRUE(InvokeExtension(*Entry, {.bAllowAssetMutation = true}));
			Registrations.push_back(std::move(Registration));
		}
		EXPECT_EQ(Invocations, 2);

		const auto Presenters = CaptureHostPresenters();
		const auto Presenter = std::ranges::find(
			*Presenters, "test.mutation-policy.import", &FExtensionDescriptor::Id);
		ASSERT_NE(Presenter, Presenters->end());
		EXPECT_TRUE(DispatchHostPresentation(*Presenter, EHostPhase::Draw, false));
		EXPECT_EQ(Presentations, 1);
		EXPECT_FALSE(bLastPresentationAllowedMutation);

		Registrations.clear();
		const auto Remaining = CaptureHostPresenters();
		EXPECT_EQ(std::ranges::find(*Remaining, "test.mutation-policy.import",
			&FExtensionDescriptor::Id), Remaining->end());
		EXPECT_EQ(Presentations, 1);
	}
	TEST(FContentBrowserExtensionRegistryTests, PresentsUnknownTypeThroughProductionDetailsAndMenu)
	{
		using namespace Private;
		std::string Error;
		int Invocations = 0;
		auto* Definition = NewObject<FBrowserTestDefinition>();
		Definition->ClassPath = "Plugin::DNovelAsset"; Definition->DisplayName = "Novel Asset";
		Definition->Icon = "custom icon"; Definition->Categories = {{"Texture"}};
		auto DefinitionRegistration = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(DefinitionRegistration);
		auto Type = RegisterAssetTypeExtras({.AssetClassName = Definition->ClassPath,
			.Details = [](const FExtensionContext& Context) {
				return std::vector<FDetailRow>{{"Type detail", ItemAttributes::PhysicalPath(Context.Selection.front())}};
			}}, Error);
		ASSERT_TRUE(Type.IsValid()) << Error;
		auto Details = RegisterExtension({
			.Id = "test.details", .Label = "Details", .Category = EExtensionCategory::Details,
			.Mutation = EContentMutation::ReadOnly,
			.IsApplicable = [](const auto& Context) { return Context.Selection.size() == 1; },
			.Details = [](const auto&) { return std::vector<FDetailRow>{{"Extra", "Visible"}}; }}, Error);
		ASSERT_TRUE(Details.IsValid()) << Error;
		auto Command = RegisterExtension({
			.Id = "test.context", .Label = "Inspect", .Category = EExtensionCategory::ContextMenu,
			.Mutation = EContentMutation::ReadOnly,
			.IsApplicable = [](const auto& Context) {
				return Context.PrimaryItem && ItemAttributes::String(*Context.PrimaryItem, ContentBrowserItemAttributes::Class) == "Plugin::DNovelAsset";
			},
			.Invoke = [&](const auto& Invocation) {
				EXPECT_EQ(Invocation.Context.Selection.size(), 1);
				++Invocations;
			}}, Error);
		ASSERT_TRUE(Command.IsValid()) << Error;
		FProviderQueryFixture Provider;
		std::vector<FContentBrowserItem> Items = Durin::ContentBrowser::Private::ItemDescriptions({{.Kind = EContentBrowserItemKind::Asset,
			.Name = "Example", .VirtualPath = "/Project/Example", .PhysicalPath = "/content/Example.dasset",
			.AssetClassName = "Plugin::DNovelAsset"}});
		for (auto& Item : Items) Item = Provider.BindItemForTesting(std::move(Item));
		const auto Context = BuildExtensionContext(Items, {Items.front().GetItemKey()}, "/content", "/Project");
		const auto Rows = CaptureSelectionDetails(Context);
		ASSERT_EQ(Rows.size(), 2);
		EXPECT_EQ(Rows[0].Value, "/content/Example.dasset");
		EXPECT_EQ(Rows[1].Value, "Visible");
		FProviderQueryFixture TypeQuery;
		EXPECT_EQ(ContentBrowserItemView::TypeLabel(TypeQuery.BindItemForTesting(Items.front())), "Novel Asset");
		EXPECT_EQ(ContentBrowserItemView::Icon(Items.front()), "custom icon");
		int VisibleCommands = 0;
		PresentExtensionMenu(EExtensionCategory::ContextMenu, Context, false,
			[&](const FExtensionDescriptor& Entry, bool bEnabled) {
				EXPECT_EQ(Entry.Id, "test.context");
				EXPECT_TRUE(bEnabled);
				++VisibleCommands;
				return true;
			}, [&](const auto& Entry, const auto& SelectedContext) {
				EXPECT_TRUE(InvokeExtension(Entry, {.Context = SelectedContext, .bAllowAssetMutation = false}));
			});
		EXPECT_EQ(VisibleCommands, 1);
		EXPECT_EQ(Invocations, 1);
		Details.Reset();
		Type.Reset();
		DefinitionRegistration.Reset();
		Command.Reset();
		EXPECT_TRUE(CaptureSelectionDetails(Context).empty());
		PresentExtensionMenu(EExtensionCategory::ContextMenu, Context, true,
			[](const auto&, bool) { ADD_FAILURE() << "Unregistered menu entry remained visible"; return false; },
			[](const auto&, const auto&) { ADD_FAILURE(); });
	}

	TEST(FContentBrowserExtensionRegistryTests, BuildsMixedSelectionAndDirectoryDestinations)
	{
		using namespace Private;
		FProviderQueryFixture Provider;
		std::vector<FContentBrowserItem> Items = Durin::ContentBrowser::Private::ItemDescriptions({
			{.Kind = EContentBrowserItemKind::Asset, .VirtualPath = "/Project/Asset",
				.PhysicalPath = "/content/Asset.dasset", .AssetClassName = "Plugin::DAsset"},
			{.Kind = EContentBrowserItemKind::File, .PhysicalPath = "/content/source.png"},
			{.Kind = EContentBrowserItemKind::Folder, .VirtualPath = "/Project/Sub", .PhysicalPath = "/content/Sub"}});
		for (auto& Item : Items) Item = Provider.BindItemForTesting(std::move(Item));
		const auto Mixed = BuildExtensionContext(Items,
			{Items[0].GetItemKey(), Items[1].GetItemKey(), Items[2].GetItemKey()}, "/content", "/Project", &Items[1]);
		ASSERT_EQ(Mixed.Selection.size(), 3);
		EXPECT_TRUE(Mixed.Selection[0].IsAsset());
		EXPECT_FALSE(Mixed.Selection[1].IsFolder());
		EXPECT_FALSE(Mixed.Selection[1].IsAsset());
		EXPECT_TRUE(Mixed.Selection[2].IsFolder());
		EXPECT_EQ(ItemAttributes::PhysicalPath(*Mixed.PrimaryItem), "/content/source.png");
		EXPECT_EQ(Mixed.PhysicalDirectory, "/content");
		const auto Folder = BuildExtensionContext(Items, {}, "/content", "/Project", &Items[2]);
		EXPECT_EQ(Folder.PhysicalDirectory, "/content/Sub");
		EXPECT_EQ(Folder.VirtualDirectory, "/Project/Sub");
		const auto Tree = BuildExtensionContext(Items, {Items[0].GetItemKey()}, "/content", "/Project",
			nullptr, "/external/directory", "");
		ASSERT_EQ(Tree.Selection.size(), 1);
		EXPECT_TRUE(Tree.PrimaryItem->IsFolder());
		EXPECT_EQ(Tree.PhysicalDirectory, "/external/directory");
		EXPECT_TRUE(Tree.VirtualDirectory.empty());
		EXPECT_EQ(Tree.CurrentVirtualDirectory, "/Project");
		const auto Background = BuildExtensionContext(Items, {}, "/content", "/Project");
		EXPECT_TRUE(Background.Selection.empty());
		EXPECT_FALSE(Background.PrimaryItem);
		EXPECT_EQ(Background.PhysicalDirectory, "/content");
	}

	TEST(FContentBrowserExtensionRegistryTests, RejectsContextMutationsAtPresentationAndExecution)
	{
		std::string Error;
		int Invocations = 0;
		auto Registration = RegisterExtension({
			.Id = "test.context-write", .Label = "Modify", .Category = EExtensionCategory::ContextMenu,
			.Mutation = EContentMutation::MutatesContent,
			.IsApplicable = [](const auto&) { return true; },
			.Invoke = [&](const auto&) { ++Invocations; }}, Error);
		ASSERT_TRUE(Registration.IsValid());
		Private::PresentExtensionMenu(EExtensionCategory::ContextMenu, {}, false,
			[](const auto&, bool bEnabled) { EXPECT_FALSE(bEnabled); return true; },
			[](const auto&, const auto&) { ADD_FAILURE() << "Disabled command was queued"; });
		Private::PresentExtensionMenu(EExtensionCategory::ContextMenu, {}, true,
			[](const auto&, bool bEnabled) { EXPECT_TRUE(bEnabled); return true; },
			[](const auto& Entry, const auto& Context) {
				EXPECT_FALSE(InvokeExtension(Entry, {.Context = Context, .bAllowAssetMutation = false}));
			});
		EXPECT_EQ(Invocations, 0);
		auto Invalid = RegisterExtension({.Id = "test.unspecified", .Label = "Invalid",
			.IsApplicable = [](const auto&) { return true; }, .Invoke = [](const auto&) {}}, Error);
		EXPECT_FALSE(Invalid.IsValid());
	}

	TEST(FContentBrowserExtensionRegistryTests, RejectsQueuedSnapshotAfterUnregisterAndReplacement)
	{
		std::string Error;
		int Invocations = 0;
		auto Register = [&] {
			return RegisterExtension({.Id = "test.replacement", .Label = "Replaceable",
				.Category = EExtensionCategory::ContextMenu, .Mutation = EContentMutation::ReadOnly,
				.IsApplicable = [](const auto&) { return true; },
				.Invoke = [&](const auto&) { ++Invocations; }}, Error);
		};
		auto Registration = Register();
		ASSERT_TRUE(Registration.IsValid());
		const auto Snapshot = CaptureExtensions(EExtensionCategory::ContextMenu);
		const auto It = std::ranges::find(Snapshot, "test.replacement", &FExtensionDescriptor::Id);
		ASSERT_NE(It, Snapshot.end());
		Registration.Reset();
		EXPECT_FALSE(InvokeExtension(*It, {}));
		Registration = Register();
		ASSERT_TRUE(Registration.IsValid());
		EXPECT_FALSE(InvokeExtension(*It, {}));
		EXPECT_EQ(Invocations, 0);
	}

	TEST(FContentBrowserExtensionRegistryTests, FiltersByFullIdentityAndCategoryInsteadOfDisplayText)
	{
		using namespace Private;
		std::string Error;
		auto* Definition = NewObject<FBrowserTestDefinition>();
		Definition->ClassPath = "FilterTest::DVolumeTexture"; Definition->DisplayName = "Localized Material label";
		Definition->Icon = "texture"; Definition->Categories = {{"Texture"}};
		auto Type = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition);
		ASSERT_TRUE(Type);
		auto Duplicate = FAssetDefinitionRegistry::Get().RegisterAssetDefinition(*Definition, &Error);
		EXPECT_FALSE(Duplicate);
		FProviderQueryFixture ModelSource;
		const auto Snapshot = ModelSource.MakeSnapshot(ItemDescriptions({
			{.Kind = EContentBrowserItemKind::Asset, .Name = "Volume", .VirtualPath = "/Project/Volume",
				.PhysicalPath = "/content/Volume.dasset", .AssetClassName = "FilterTest::DVolumeTexture"},
			{.Kind = EContentBrowserItemKind::Asset, .Name = "Unrelated", .VirtualPath = "/Project/Other",
				.PhysicalPath = "/content/Other.dasset", .AssetClassName = "Plugin::DVolumeTexture"},
			{.Kind = EContentBrowserItemKind::Asset, .Name = "MaterialNamed", .VirtualPath = "/Project/Named",
				.PhysicalPath = "/content/Named.dasset", .AssetClassName = "Plugin::DMaterialNamed"}}));
		auto Items = ContentBrowserQuery::Project(Snapshot, "/content", {.TypeFilter = EContentBrowserTypeFilter::Textures});
		ASSERT_EQ(Items.size(), 1);
		EXPECT_EQ(Items.front().GetItemName(), "Volume");
		Items = ContentBrowserQuery::Project(Snapshot, "/content", {.TypeFilter = EContentBrowserTypeFilter::Materials});
		EXPECT_TRUE(Items.empty());
		Items = ContentBrowserQuery::Project(Snapshot, "/content", {.TypeFilter = EContentBrowserTypeFilter::OtherAssets});
		EXPECT_EQ(Items.size(), 2);
		const uint64 Revision = GetPresentationRevision();
		Type.Reset();
		EXPECT_GT(GetPresentationRevision(), Revision);
		Items = ContentBrowserQuery::Project(Snapshot, "/content", {.TypeFilter = EContentBrowserTypeFilter::Textures});
		EXPECT_TRUE(Items.empty());
	}

} // namespace Durin::ContentBrowser
