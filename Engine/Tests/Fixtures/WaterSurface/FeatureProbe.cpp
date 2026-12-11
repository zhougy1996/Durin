#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "RendererModule.h"
#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "WaterSurfaceActor.h"
#include "WaterSurfaceComponent.h"
#include "WaterSurfaceResources.h"
#include "WaterMaterialRecipe.h"
#include "WaterWaves.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Package.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "Engine/Level.h"
#include "Interfaces/IProjectManager.h"
#include "Modules/ModuleManager.h"
#include "Misc/MountPaths.h"
#include "Math/Operations.h"
#include "Asset/Load.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/PackageSerialization.h"
#include "Asset/PackageCollection.h"
#include "AssetRegistry/Scan.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Shader/ShaderData.h"
#include "Materials/MaterialInterface.h"
#include "Threading/TaskRuntime.h"
#include "AuthorWaterMaterial.h"
#include "Materials/MaterialAttributeDefinitionMap.h"

#if DURIN_WITH_EDITOR
#include "Editor/EditorEngineTestSupport.h"
#include "Engine/World.h"
#include "Misc/Paths.h"
#include "PythonRuntime.h"
#include "Tools/EditorToolSubsystem.h"
#include "Actors/SkyLightActor.h"
#include "Actors/StaticMeshActor.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Math/Transform.h"
#include "StaticMesh/StaticMesh.h"
#include "Texture/TextureCube.h"
#endif

namespace
{
	using namespace Durin;
	auto Require(bool Value, std::string_view Message) -> void { if (!Value) throw std::runtime_error(std::string(Message)); }
	auto Length(FVector3 V) -> double { return std::sqrt(Math::Dot(V, V)); }

#if DURIN_WITH_EDITOR
	auto PopulateWaterDemo(DWorld& World) -> void
	{
		auto& Modules = FModuleManager::Get();
		Modules.LoadModuleChecked("Engine");
		Modules.LoadModuleChecked("DurinEd");
		Modules.LoadModuleChecked("DurinPython");
		TStrongObjectPtr<DEditorEngine> Host(NewObject<DEditorEngine>());
		FEditorEngineTestAccess::StartEditorWithInitializedAssets(*Host);
		struct FShutdown { DEditorEngine& Host; ~FShutdown() { Host.PreExit(); } } Shutdown{*Host};
		World.SetWorldType(EWorldType::Editor);
		World.InitializeSubsystems(Host.Get());
		Require(World.SetRootLevel(World.GetPersistentLevel()), "Cannot attach water demo level.");
		FEditorEngineTestAccess::SetEditorWorld(*Host, &World);
		auto* Tools = Host->GetEditorSubsystem<DEditorToolSubsystem>();
		Require(Tools, "Editor tools are unavailable.");
		FPythonRuntime Runtime;
		const auto Started = Runtime.Start();
		Require(bool(Started), Started ? "" : Started.error());
		const auto Session = Runtime.CreateSession(Tools->GetService(), EToolSource::External, {},
			{.EditPolicy = EPythonEditPolicy::WritableWithoutRegisteredPolicy});
		Require(bool(Session), Session ? "" : Session.error());
		const auto Script = std::filesystem::path(FPaths::EngineContentDir()) / "Scripts/Examples/CreateSingleLayerWaterDemo.py";
		const auto Job = Runtime.RunFile(*Session, Script);
		Require(bool(Job), Job ? "" : Job.error());
		Tools->TickScripts();
		const auto Result = Runtime.GetJobResult(*Job);
		Require(bool(Result), Result ? "" : Result.error());
		Require(Result->State == EPythonJobState::Succeeded, "Water demo script failed: " + Result->Error);
	}

	auto AuthorWaterDemoLevel() -> void
	{
		Require(bool(RefreshAssetRegistry()), "Asset registry scan failed.");
		FPackagePath Path;
		Require(FPackagePath::TryCreate("/Game/Levels/SingleLayerWaterDemo", Path), "Invalid demo level path.");
		auto* Package = CreatePackage(Path);
		auto* World = NewObject<DWorld>(Package, "SingleLayerWaterDemo", EObjectFlags::Public);
		auto* Level = World->GetPersistentLevel();
		PopulateWaterDemo(*World);
		const auto ActorCount = Level->GetActors().size();
		Require(bool(SavePackage(Package)), "Demo level save failed.");
		const auto Unloaded = CollectPackageExports(std::array{TWeakObjectPtr<DPackage>(Package)});
		Require(bool(Unloaded.Admission) && Unloaded.CollectedCount > 0, "Demo level unload failed.");
		const auto Loaded = LoadPackage(Path);
		auto* LoadedWorld = Loaded ? Cast<DWorld>(Loaded->FindTopLevelAsset("SingleLayerWaterDemo")) : nullptr;
		auto* Reloaded = LoadedWorld ? LoadedWorld->GetPersistentLevel() : nullptr;
		Require(ActorCount == 11 && Reloaded && Reloaded->GetActors().size() == ActorCount, "Demo level actors did not reopen.");
		auto* ReloadedWater = Cast<AWaterSurfaceActor>(Reloaded->FindActorByName("Water"));
		auto Settings = FWaterSurfaceSettings{};
		Settings.Extent = {16, 12};
		Require(ReloadedWater && ReloadedWater->GetWaterComponent()->GetSettings() == Settings, "Demo wave settings did not persist.");
		for (const auto* Name : {"Bed025cm", "Bed100cm", "Bed200cm", "PierShallow", "PierDeep", "ObservationDeck"})
		{
			auto* Piece = Cast<AStaticMeshActor>(Reloaded->FindActorByName(Name));
			auto* Mesh = Piece ? Piece->GetStaticMeshComponent()->GetStaticMesh() : nullptr;
			Require(Mesh && Mesh->GetObjectPath() == "/Engine/Models/Box.Box", std::string("Missing demo box: ") + Name);
		}
		for (const auto& [Name, Depth] : {std::pair{"Bed025cm", .25}, {"Bed100cm", 1.0}, {"Bed200cm", 2.0}})
		{
			auto* Bed = Cast<AStaticMeshActor>(Reloaded->FindActorByName(Name));
			const auto Pose = Bed->GetActorTransform();
			const auto Side = Bed->GetStaticMeshComponent()->GetStaticMesh()->GetNormalizedSize();
			const double Top = Pose.Translation.z + .5 * Pose.Scale3D.z * Side;
			Require(std::abs(Top + Depth) < 1.e-5, std::string("Incorrect depth after reload: ") + Name);
		}
		auto* Studio = Cast<ASkyLightActor>(Reloaded->FindActorByName("StudioSky"));
		auto* Cube = Studio ? Studio->GetSkyLightComponent()->GetTextureCube() : nullptr;
		Require(Cube && Cube->GetObjectPath() == "/Engine/Renderer/DefaultStudioCube.DefaultStudioCube", "Demo sky did not persist.");
		std::cout << "SingleLayerWaterDemo saved and reopened with " << ActorCount << " actors\n";
	}
#endif

	// Independent Float32 evaluation of the material recipe, including its normal
	// decode. It does not call the CPU wave evaluator or inverse query.
	auto EvaluateMaterial(const MIR::FCompilerInput& Input, const FResolvedWaterSurface& S, FVector2 P, double Time)
		-> std::pair<FVector3, FVector3>
	{
		std::vector<FVector4f> V;
		const auto Parameters = PackWaterWaveData(S);
		const auto Instance = PackWaterInstanceWaveData(S);
		for (const auto& N : Input.IR.Nodes)
		{
			auto A = [&](uint32 I) -> FVector4f { return V.at(N.Inputs.at(I)); };
			FVector4f R(0);
			do
			{
				if (MIR::Matches(N.GetInstruction(), MIR::FConstant{}))
				{
					{ const auto C = N.GetLiteral(); R = {C.X, C.Y, C.Z, C.W}; break; }
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EExternal::UVChannel))
				{
					R = {float(P.x), float(P.y), 0, 0}; break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EExternal::WorldPosition))
				{
					R = {float(P.x), float(P.y), float(S.Elevation), 1}; break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::ETransform::TransformPosition))
				{
					R = A(0); break; // Identity view for the reference sample.
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Saturate))
				{
					R.x = std::clamp(A(0).x, 0.f, 1.f); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Lerp))
				{
					R.x = std::lerp(A(0).x, A(1).x, A(2).x); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EExternal::Time))
				{
					R.x = float(Time); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::ECustomData::InstanceCustomData))
				{
					R.x = Instance.at(std::get<MIR::FCustomDataRead>(N.Instruction).Index); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::ECustomData::PrimitiveCustomData))
				{
					R.x = Parameters.at(std::get<MIR::FCustomDataRead>(N.Instruction).Index); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::FSwizzle{}))
				{
					{ const auto Sw = N.GetSwizzle(); for (uint8 I = 0; I < Sw.Length; ++I) R[I] = A(0)[Sw.Components[I]]; break; }
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EComposite::Splat3))
				{
					R = FVector4f(A(0).x); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EComposite::MakeFloat3))
				{
					R = {A(0).x, A(1).x, A(2).x, 0}; break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Multiply))
				{
					R = A(0) * A(1); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Divide))
				{
					R.x = A(0).x / A(1).x; break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Add))
				{
					R = A(0) + A(1); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Subtract))
				{
					R = A(0) - A(1); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Sqrt))
				{
					R.x = std::sqrt(A(0).x); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Step))
				{
					R.x = A(0).x <= A(1).x ? 1.f : 0.f; break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Sine))
				{
					R.x = std::sin(A(0).x); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Cosine))
				{
					R.x = std::cos(A(0).x); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Cross))
				{
					R = FVector4f(Math::Cross(FVector3f(A(0)), FVector3f(A(1))), 0); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::Normalize))
				{
					R = FVector4f(Math::Normalize(FVector3f(A(0))), 0); break;
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::ETransform::TransformDirection))
				{
					R = A(0); break; // Identity component transform in this comparison.
				}
				else if (MIR::Matches(N.GetInstruction(), MIR::EOperator::DecodeNormalRG))
				{
					{
					const auto XY = FVector2f(A(0)) * 2.f - FVector2f(1);
					R = FVector4f(XY, std::sqrt(std::max(0.f, 1.f - Math::Dot(XY, XY))), 0); break;
					}
				}
				else
				{
					throw std::runtime_error("Unhandled Water material operation in independent evaluator.");
				}
			} while (false);
			V.push_back(R);
		}
		const auto Offset = FVector3(V.at(Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex));
		const auto& Refraction = Input.IR.GetAttribute(EMaterialProperty::MP_Refraction);
		Require(Refraction.bExpression && std::abs(V.at(Refraction.ExpressionIndex).x
			- std::lerp(1.15f, 1.02f, std::clamp(float(P.x) / 50.f, 0.f, 1.f))) < 1.e-5f,
			"Default water refraction differs from the view-depth curve.");
		const auto Normal = FVector3(V.at(Input.IR.GetAttribute(EMaterialProperty::MP_Normal).ExpressionIndex));
		return {FVector3(P, S.Elevation) + Offset, Normal};
	}

	auto CheckQueries(const MIR::FCompilerInput& Input = WaterMaterialRecipe::BuildInput()) -> void
	{
		std::array<FResolvedWaterSurface, 8> Cases;
		auto* Generator = NewObject<DWaterWaves>();
		const auto& Group = Generator->GetWaveGroup().value();
		Cases[0].Amplitude = Group.BaseAmplitude;
		Cases[0].Wavelength = Group.BaseWavelength;
		Cases[0].Waves = Group.Waves;
		Cases[1] = Cases[0];
		Require(Cases[0].Waves.size() == 16, "Default water must have sixteen waves.");
		Cases[7].Waves.assign(MaxWaterWaves, {});
		Cases[7].Waves.back() = {{-.6, .8}, .75f, 1.f};
		Cases[7].Amplitude = .15f;
		Cases[2].Waves = Cases[3].Waves = {{{1, 0}, .6f, 1.f}, {{.6, .8}, .3f, 1.37f}, {{-.8, .6}, .1f, .73f}};
		Cases[4].Amplitude = Cases[5].Amplitude = .15f;
		Cases[1].Amplitude = 0;
		Cases[2].Extent = {128, 128}; Cases[2].Wavelength = 64; Cases[2].Amplitude = 2; Cases[2].Steepness = 1;
		Cases[3].Extent = {8, 8}; Cases[3].Wavelength = 2; Cases[3].Amplitude = .29f; Cases[3].Steepness = .5f; Cases[3].Speed = 4;
		Cases[4].Waves = {{{2, -1}, .75f, .8f}, {{0, 1}, .25f, 1.4f}};
		Cases[5].Wavelength = 20.f;
		Cases[5].Waves.resize(MaxWaterWaves);
		for (uint32 I = 0; I < MaxWaterWaves; ++I)
			Cases[5].Waves[I] = {{1, double(I) - 3}, 1.f / MaxWaterWaves, .25f + .2f * I};
		Cases[6].Waves.clear();
		for (const auto& S : Cases)
		{
			Require(bool(ValidateWaterSurface(S)), "Valid water settings rejected.");
			for (double T : {0., .75, 17., 3599.}) for (const FVector2 Fraction : {FVector2(0), FVector2(.43, -.39), FVector2(-.45, .45)})
			{
				const auto P = S.Extent * Fraction;
				const auto Forward = EvaluateWaterSurface(S, P, T);
				const auto Query = QueryWaterSurface(S, FVector2(Forward.Position), T);
				Require(Query && Length(Query->Position - Forward.Position) < 1.e-7, "Gerstner inverse failed.");
				Require(Length(Query->Normal - Forward.Normal) < 1.e-7, "Inverse normal disagrees.");
				const double H = 1.e-4;
				const auto TX = EvaluateWaterSurface(S, P + FVector2(H, 0), T).Position - EvaluateWaterSurface(S, P - FVector2(H, 0), T).Position;
				const auto TY = EvaluateWaterSurface(S, P + FVector2(0, H), T).Position - EvaluateWaterSurface(S, P - FVector2(0, H), T).Position;
				Require(Length(Math::Normalize(Math::Cross(TX, TY)) - Forward.Normal) < 1.e-6, "Analytic normal disagrees with finite differences.");
				const auto [GPU, Normal] = EvaluateMaterial(Input, S, P, T);
				Require(Length(GPU - Forward.Position) < .005, "Material/CPU position exceeds 5 mm tolerance.");
				Require(Length(Normal - Forward.Normal) < .02, "Material/CPU normal exceeds 0.02 vector tolerance.");
			}
			Require(!QueryWaterSurface(S, S.Extent * 2., 0), "Outside extent query returned water.");
			Require(!QueryWaterSurface(S, {0, 0}, std::numeric_limits<double>::infinity()), "Nonfinite time accepted.");
			if (!S.Waves.empty())
				Require(!QueryWaterSurface(S, {0, 0}, std::numeric_limits<double>::max()), "Overflowing phase returned a nonfinite surface.");
			auto Grid = MakeWaterGrid(S);
			Require(Grid && Grid->LODResources[0].GetNumVertices() <= 257 * 257, "Grid allocation bound exceeded.");
			if (S.Waves.empty())
				Require(Grid->LODResources[0].GetNumVertices() == 4, "Flat wave group needs only one cell.");
			const auto UVs = Grid->LODResources[0].VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.GetTexCoords()[0];
			const auto Indices = Grid->LODResources[0].IndexBuffer.GetIndices();
			for (size_t I = 0; I + 2 < Indices.size(); I += 3 * std::max<size_t>(1, Indices.size() / 300))
			{
				FVector3 TrianglePoint(0);
				for (uint32 J = 0; J < 3; ++J) TrianglePoint += EvaluateWaterSurface(S, FVector2(UVs[Indices[I + J]]), .75).Position / 3.;
				const auto Q = QueryWaterSurface(S, FVector2(TrianglePoint), .75);
				Require(Q && std::abs(Q->Position.z - TrianglePoint.z) < .02, "Rendered triangle/query height exceeds 2 cm tessellation tolerance.");
			}
		}
		auto Invalid = Cases[0]; Invalid.Amplitude = std::numeric_limits<float>::quiet_NaN();
		Require(!ValidateWaterSurface(Invalid), "Nonfinite settings accepted.");
		Invalid = Cases[0]; Invalid.Wavelength = 2; Invalid.Amplitude = 2; Invalid.Steepness = 1;
		Require(!ValidateWaterSurface(Invalid), "Overturning waves accepted.");
		Invalid = Cases[0]; Invalid.Extent = {128, 128}; Invalid.Wavelength = 2;
		Require(!ValidateWaterSurface(Invalid), "Unbounded grid accepted.");
		Invalid = Cases[0]; Invalid.Waves.resize(MaxWaterWaves + 1);
		Require(!ValidateWaterSurface(Invalid), "Wave group exceeding GPU capacity accepted.");
		Invalid = Cases[0]; Invalid.Waves.front().Direction = {0, 0};
		Require(!ValidateWaterSurface(Invalid), "Zero wave direction accepted.");
		Invalid = Cases[0]; Invalid.Waves.front().AmplitudeRatio = 1;
		Require(!ValidateWaterSurface(Invalid), "Excessive total wave weight accepted.");
		auto* Component = NewObject<DWaterSurfaceComponent>();
		Require(bool(Component->SetWaveAsset(nullptr)), "Could not clear preset before registration.");
		FWaterSurfaceSettings S;
		S.Elevation = 7;
		Invalid.Extent.x = 0;
		Require(bool(Component->SetSettings(S)), "Parameter edit failed.");
		Require(std::abs(Component->QuerySurface({0, 0, 0}, .75)->Position.z - 7) < 1.e-8, "Query retained stale edited settings.");
		Require(!Component->SetSettings(Invalid), "Invalid edit accepted.");
		Require(Component->GetSettings() == S, "Rejected edit mutated settings.");
		const auto* Property = Component->GetClass()->FindPropertyByName("Settings");
		Require(Property != nullptr, "Water settings are not reflected.");
		auto* Draft = NewObject<DWaterSurfaceComponent>();
		*Property->ContainerPtrToValuePtr<FWaterSurfaceSettings>(Draft) = Invalid;
		FPropertyEditProposal Proposal;
		Proposal.MemberProperty = Proposal.LeafProperty = Proposal.DraftRootProperty = Property;
		Proposal.DraftRootContainer = Draft;
		Require(!Component->PreEditChangeProperty(Proposal), "Invalid reflected edit proposal accepted.");
		*Property->ContainerPtrToValuePtr<FWaterSurfaceSettings>(Draft) = S;
		Require(bool(Component->PreEditChangeProperty(Proposal)), "Valid reflected edit proposal rejected.");
		Require(Component->GetSettings() == S, "Edit proposal mutated the live component.");
		FTransform Transform;
		Transform.Translation = {5, 8, 9}; Transform.Scale3D = FVector3(2);
		Transform.Rotation = Math::MakeQuaternionFromAxisAngleRadians(.4, FVector3(0, 1, 0));
		Component->SetRelativeTransform(Transform);
		const auto Matrix = Transform.ToMatrix();
		const auto WorldQuery = Component->QuerySurface(FVector3(Matrix * FVector4(0, 0, 0, 1)), .75);
		Require(WorldQuery && Length(WorldQuery->Position - FVector3(Matrix * FVector4(0, 0, 7, 1))) < 1.e-7,
			"World query projection disagrees with the component transform.");
		Require(Length(WorldQuery->Normal - Math::RotateVector(Transform.Rotation, FVector3(0, 0, 1))) < 1.e-7,
			"World normal disagrees with the component transform.");
		Transform.Scale3D.y = 3; Component->SetRelativeTransform(Transform);
		Require(!Component->QuerySurface({0, 0, 0}, 0), "Unsupported nonuniform transform produced a query surface.");
		std::cout << "Water queries: inversion, normals, material agreement, bounds, edits passed\n";
	}

	auto SavedWaveSettings() -> FWaterWavesSettings
	{
		FWaterWavesSettings Settings;
		Settings.Seed = 42;
		Settings.NumWaves = 4;
		Settings.MinWavelength = 10.f;
		Settings.MaxWavelength = 26.f;
		Settings.MinAmplitude = .03f;
		Settings.MaxAmplitude = .07f;
		return Settings;
	}

	auto CheckSavedWaveAsset(const DLevel& Level) -> void
	{
		Require(Level.GetActors().size() == 4, "Saved shared water actors did not load.");
		auto* First = Cast<AWaterSurfaceActor>(Level.FindActorByName("WaterA"));
		auto* Second = Cast<AWaterSurfaceActor>(Level.FindActorByName("WaterB"));
		Require(First && Second, "Saved wave asset owners did not load.");
		auto* Asset = First->GetWaterComponent()->GetWaveAsset();
		Require(Asset && Asset == Second->GetWaterComponent()->GetWaveAsset(), "Saved water actors did not resolve the same wave asset.");
		Require(Asset->GetGeneratorSettings() == SavedWaveSettings(), "Saved wave generator settings changed.");
		const auto FirstQuery = First->GetWaterComponent()->QuerySurface({0, 0, 0}, .75);
		const auto SecondQuery = Second->GetWaterComponent()->QuerySurface({0, 0, 0}, .75);
		Require(FirstQuery && SecondQuery && FirstQuery->Position == SecondQuery->Position && FirstQuery->Normal == SecondQuery->Normal,
			"Saved shared water surfaces disagree.");
	}

	auto CheckWaveAssetGeneration() -> void
	{
		auto* Asset = NewObject<DWaterWaves>();
		auto* Copy = NewObject<DWaterWaves>();
		const auto& Default = Asset->GetWaveGroup();
		Require(Default && Default->Waves.size() == 16, "Default generator must produce sixteen waves.");
		Require(Default->Waves[0].Direction == FVector2(1, 0)
			&& std::abs(Default->BaseAmplitude - .2540625f) < 1.e-5f
			&& std::abs(Default->BaseWavelength / Default->Waves[0].WavenumberRatio - 60.f) < 1.e-5f
			&& std::abs(Default->Waves[1].Direction.x + .664813) < 1.e-5
			&& std::abs(Default->Waves[1].Direction.y - .747010) < 1.e-5,
			"Unexpected default Water Waves spectrum.");
		auto Settings = SavedWaveSettings();
		Require(bool(Asset->SetGeneratorSettings(Settings)) && bool(Copy->SetGeneratorSettings(Settings)), "Valid wave asset settings rejected.");
		const auto Initial = Asset->GetWaveGroup();
		const auto& Other = Copy->GetWaveGroup();
		Require(Initial && Other && Initial->Waves.size() == Settings.NumWaves && Initial->Waves == Other->Waves
			&& Initial->BaseAmplitude == Other->BaseAmplitude && Initial->BaseWavelength == Other->BaseWavelength,
			"Identical inputs did not generate identical waves.");
		for (const auto& Wave : Initial->Waves)
		{
			const float Wavelength = Initial->BaseWavelength / Wave.WavenumberRatio;
			const float Amplitude = Initial->BaseAmplitude * Wave.AmplitudeRatio;
			Require(Wavelength >= Settings.MinWavelength - 1.e-5f && Wavelength <= Settings.MaxWavelength + 1.e-5f
				&& Amplitude >= Settings.MinAmplitude - 1.e-6f && Amplitude <= Settings.MaxAmplitude + 1.e-6f,
				"Generated waves were outside the authored ranges.");
		}
		++Settings.Seed;
		Require(bool(Asset->SetGeneratorSettings(Settings)) && Asset->GetWaveGroup()->Waves != Initial->Waves,
			"Changing the seed did not regenerate the wave group.");
		auto Invalid = Settings;
		Invalid.MaxAmplitude = -1.f;
		Require(!Asset->SetGeneratorSettings(Invalid) && Asset->GetGeneratorSettings() == Settings,
			"Invalid generator settings changed the asset.");
	}
}

int main(int Argc, char** Argv)
{
	using namespace Durin;
	FRendererModule ShaderInventory;
	if (Argc < 3) return 2;
	GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true; FNameInit();
	InitializeTaskScheduler(2);
	auto& Projects = IProjectManager::Get(); auto& Modules = FModuleManager::Get();
	try
	{
		Require(Projects.LoadProjectFile(Argv[1]) && Projects.PreparePluginStartup(), Projects.GetLastError());
		std::string Error;
		Require(FMountPaths::InitDefaultMountPoints(&Error), Error);
		const std::string Mode = Argv[2];
		const bool Cooked = Mode == "load-cooked";
		InitDObject();
#if DURIN_WITH_EDITOR
		if (!Cooked) Modules.LoadModuleChecked("DerivedDataCache");
#endif
		auto Configuration = FAssetRuntimeConfiguration::Authored();
		if (Cooked)
		{
			Require(Argc >= 4, "Expected absolute Cook directory.");
			Require(bool(FAssetRuntimeConfiguration::Cooked(Argv[3], Configuration)), "Invalid Cook directory.");
			Require(bool(InitializeShaderData(FShaderDataConfiguration::Cooked(Argv[3]))), "Cooked Shader library initialization failed.");
		}
		Require(bool(InitializeAssetRuntime(std::move(Configuration))), "Asset runtime initialization failed.");
		InitializeDObjectClasses();
		const bool NeedsAssetCompilers = Cooked || Mode == "author-demo-level";
		if (NeedsAssetCompilers) InitializeAssetCompilingManager();
		Require(Projects.LoadModulesForProject(ELoadingPhase::Providers), Projects.GetLastError());
		if (Mode == "queries")
		{
			CheckQueries();
			CheckWaveAssetGeneration();
		}
		else if (Mode == "load" || Mode == "load-cooked")
		{
			std::optional<Durin::UnifiedError::FError> LoadedError;
			if (Mode == "load") Require(bool(RefreshAssetRegistry()), "Asset registry scan failed.");
			FPackagePath Path; Require(FPackagePath::TryCreate("/Game/WaterSurfaceLevel", Path), "Invalid level path.");
			const auto Loaded = LoadPackage(Path, nullptr, &LoadedError);
			Require(bool(Loaded), Loaded ? "" : LoadedError->ToString());
			auto* LoadedWorld = Loaded ? Cast<DWorld>(Loaded->FindTopLevelAsset("WaterSurfaceLevel")) : nullptr;
			auto* Level = LoadedWorld ? LoadedWorld->GetPersistentLevel() : nullptr;
			Require(Level, "Saved water level did not load.");
			CheckSavedWaveAsset(*Level);
			auto* Actor = Cast<AWaterSurfaceActor>(Level->GetActors()[0].Get());
			Require(Actor && Actor->GetRootComponent() == Actor->GetWaterComponent(), "Saved water actor composition changed.");
			auto Expected = FWaterSurfaceSettings{}; Expected.Extent = {24, 20}; Expected.Elevation = 2.5f;
			Require(!Actor->GetWaterComponent()->GetWaveAsset(), "Cleared wave source did not persist.");
			const auto Flat = Actor->GetWaterComponent()->QuerySurface({0, 0, 0}, 1.);
			Require(Flat && Flat->Position.z == Expected.Elevation && Flat->Normal == FVector3(0, 0, 1), "Cleared water has waves.");
			auto* WithPreset = Cast<AWaterSurfaceActor>(Level->FindActorByName("PresetWater"));
			Require(WithPreset && WithPreset->GetWaterComponent()->GetWaveAsset()
				&& WithPreset->GetWaterComponent()->GetWaveAsset()->GetWaveGroup()->Waves.size() == 16,
				"Default preset did not survive the runtime boundary.");
			Require(Actor->GetWaterComponent()->GetSettings() == Expected, "Saved water parameters changed across the runtime boundary.");
			Require(Actor->GetWaterComponent()->QuerySurface({0, 0, 0}, .75).has_value(), "Saved water query failed.");
			if (Cooked)
			{
				std::optional<Durin::UnifiedError::FError> MaterialError;
				FSoftObjectPath MaterialPath;
				Require(FSoftObjectPath::TryCreate("/Plugins/Water/Materials/DefaultWater.DefaultWater", MaterialPath), "Invalid material path.");
				const auto Material = LoadObject<DMaterialInterface>(MaterialPath, nullptr, &MaterialError);
				Require(bool(Material), Material ? "" : MaterialError->ToString());
				(void)FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
				Require(bool(Material->GetGameThreadShaderMap()), "Cooked Water material has no accepted platform program.");
				Require(Material->GetStaticProperties().ShadingModel == EMaterialShadingModel::SingleLayerWater,
					"Cooked Water material has the wrong shading model.");
			}
			std::cout << "Saved water level and queries loaded in " << DURIN_RUNTIME_VARIANT << '\n';
		}
#if DURIN_WITH_EDITOR
		else if (Mode == "material")
		{
			std::optional<Durin::UnifiedError::FError> LoadedError;
			Require(bool(RefreshAssetRegistry()), "Asset registry scan failed.");
			FSoftObjectPath Path;
			Require(FSoftObjectPath::TryCreate("/Plugins/Water/Materials/DefaultWater.DefaultWater", Path), "Invalid material path.");
			const auto Loaded = LoadObject<DMaterial>(Path, nullptr, &LoadedError);
			Require(bool(Loaded), Loaded ? "" : LoadedError->ToString());
			const auto Snapshot = SnapshotMaterialCompilerInput(*Loaded, {});
			Require(bool(Snapshot), FormatMaterialProgramDiagnostics(Snapshot.Diagnostics));
			Require(std::ranges::any_of(Snapshot.Snapshot->FunctionOwners, [](const auto& Owner) {
				return Owner.AssetPath == "/Plugins/Water/Materials/GerstnerWaves.GerstnerWaves";
			}), "DefaultWater must evaluate the Water plugin wave function.");
			const auto Recipe = WaterMaterialRecipe::BuildInput();
			const auto& Input = Snapshot.Snapshot->Input;
			Require(Input.StaticProperties == Recipe.StaticProperties, "Saved Water material static properties differ from the recipe.");
			Require(Input.IR.GetAttribute(EMaterialProperty::MP_Opacity).Literal.X == 0.f, "Saved Water opacity changed.");
			for (const auto& Definition : DMaterialExpressionSingleLayerWaterOutput::GetStaticOutputDefinition().Outputs)
			{
				const auto& Actual = Input.IR.GetCustomOutput(Definition.Id);
				const auto& Expected = Recipe.IR.GetCustomOutput(Definition.Id);
				Require(Actual.bExpression && Input.IR.Nodes.at(Actual.ExpressionIndex).GetLiteral()
					== Recipe.IR.Nodes.at(Expected.ExpressionIndex).GetLiteral(), "Saved Water optical coefficients differ from the recipe.");
			}
			CheckQueries(Snapshot.Snapshot->Input);
		}
		else if (Mode == "author-wave-preset")
		{
			FPackagePath Path;
			Require(FPackagePath::TryCreate("/Plugins/Water/Waves/DefaultWaterWaves", Path), "Invalid preset path.");
			auto* Package = CreatePackage(Path);
			auto* Waves = NewObject<DWaterWaves>(Package, "DefaultWaterWaves", EObjectFlags::Public);
			FByteBuffer Bytes;
			Require(Argc == 4 && Waves && SerializeAssetPackageBytes(Package, Bytes)
				&& FFileHelper::SaveArrayToFileAtomically(Bytes, Argv[3]), "Failed to write default wave preset.");
		}
		else if (Mode == "author-waves")
		{
			Require(Argc == 4, "Expected wave function destination.");
			AuthorWaterWaveFunction(Argv[3]);
		}
		else if (Mode == "author-material")
		{
			Require(Argc == 4, "Expected source material output path.");
			AuthorWaterMaterial(Argv[3]);
			std::cout << "Authored Water source material (no compiled platform data)\n";
		}
		else if (Mode == "author-demo-level")
		{
			Modules.LoadModuleChecked("MeshBuilder");
			Modules.LoadModuleChecked("TextureCompressor");
			Modules.LoadModuleChecked("AssetForgeBuiltins");
			AuthorWaterDemoLevel();
		}
		else if (Mode == "persist")
		{
			if (!Projects.LoadModulesForProject(ELoadingPhase::EngineReady)
				|| !Projects.LoadModulesForProject(ELoadingPhase::EditorReady))
				throw std::runtime_error(Projects.GetLastError());
			Require(Modules.IsModuleLoaded("WaterEditor"), "Water Waves editor provider did not load.");
			std::optional<Durin::UnifiedError::FError> LoadedError;
			FPackagePath Path; Require(FPackagePath::TryCreate("/Game/WaterSurfaceLevel", Path), "Invalid level path.");
			auto* Package = CreatePackage(Path);
			auto* Level = NewObject<DWorld>(Package, "WaterSurfaceLevel", EObjectFlags::Public)->GetPersistentLevel();
			auto* Water = Level->SpawnActor<AWaterSurfaceActor>("Water");
			Require(Water && Water->GetWaterComponent(), "Water actor construction failed.");
			auto S = Water->GetWaterComponent()->GetSettings(); S.Extent = {24, 20}; S.Elevation = 2.5f;
			Require(bool(Water->GetWaterComponent()->SetWaveAsset(nullptr)), "Failed to clear waves.");
			Require(Level->SpawnActor<AWaterSurfaceActor>("PresetWater") != nullptr, "Could not create preset water.");
			Require(bool(Water->GetWaterComponent()->SetSettings(S)), "Settings mutation failed.");
			FPackagePath WavesPath;
			Require(FPackagePath::TryCreate("/Game/SharedWaterWaves", WavesPath), "Invalid wave asset path.");
			auto* WavesPackage = CreatePackage(WavesPath);
			auto* Asset = NewObject<DWaterWaves>(WavesPackage, "SharedWaterWaves", EObjectFlags::Public);
			Require(bool(Asset->SetGeneratorSettings(SavedWaveSettings())), "Wave asset settings mutation failed.");
			Require(bool(SavePackage(WavesPackage)), "Wave asset save failed.");
			for (const auto* Name : {"WaterA", "WaterB"})
			{
				auto* SharedWater = Level->SpawnActor<AWaterSurfaceActor>(Name);
				Require(SharedWater && bool(SharedWater->GetWaterComponent()->SetWaveAsset(Asset)), "Wave asset assignment failed.");
			}
			Require(bool(SavePackage(Package)), "Level save failed.");
			const auto Unloaded = CollectPackageExports(std::array{TWeakObjectPtr<DPackage>(Package)});
			Require(bool(Unloaded.Admission) && Unloaded.CollectedCount > 0, "Level unload failed.");
			const auto Loaded = LoadPackage(Path, nullptr, &LoadedError);
			Require(bool(Loaded), Loaded ? "" : LoadedError->ToString());
			auto* LoadedWorld = Loaded ? Cast<DWorld>(Loaded->FindTopLevelAsset("WaterSurfaceLevel")) : nullptr;
			auto* Reloaded = LoadedWorld ? LoadedWorld->GetPersistentLevel() : nullptr;
			Require(Reloaded, "Level did not reopen.");
			CheckSavedWaveAsset(*Reloaded);
			auto* Actor = Cast<AWaterSurfaceActor>(Reloaded->GetActors()[0].Get());
			Require(Actor && Actor->GetWaterComponent()->GetSettings() == S, "Water settings did not persist.");
			Require(Actor->GetRootComponent() == Actor->GetWaterComponent(), "Actor component ownership changed after load.");
			std::cout << "Water level save/reopen passed\n";
		}
#endif
		else throw std::runtime_error("Unknown water probe mode.");
		if (Cooked) Require(!Modules.IsModuleLoaded("ShaderBuild"), "Cooked content loaded a compiler service.");
		if (NeedsAssetCompilers) ShutdownAssetCompilingManager();
		ShutdownAssetRuntime(); Modules.ShutdownModulesAtExit(); ShutdownTaskScheduler();
		return 0;
	}
	catch (const std::exception& Error) { std::cerr << Error.what() << '\n'; return 1; }
}
