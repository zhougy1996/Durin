#include "ImportedSceneInternal.h"

#include <ufbx.h>

namespace Durin::AssetForge::Builtins::Private
{
	namespace
	{
		auto ToVector(ufbx_vec3 V) -> FVector3f
		{
			return FVector3f(V.x, V.y, V.z);
		}

		auto ToMatrix(const ufbx_matrix& Matrix) -> FMatrix4f
		{
			FMatrix4f Result(1);
			for (uint32 Column = 0; Column < 4; ++Column)
				Result[Column] = FVector4f(ToVector(Matrix.cols[Column]), Column == 3 ? 1.f : 0.f);
			return Result;
		}

		// One material has a single channel parameter per texture across all its mesh instances.
		auto FindUVChannel(const ufbx_material& Material, std::string_view Name) -> std::optional<uint32>
		{
			std::optional<uint32> Channel;
			for (const auto& Connection : Material.element.connections_src)
			{
				const auto* Node = ufbx_as_node(Connection.dst);
				if (!Node) continue;
				for (const auto* Attribute : Node->all_attribs)
				{
					const auto* Mesh = ufbx_as_mesh(Attribute);
					if (!Mesh) continue;
					const auto Count = std::min<size_t>(Mesh->uv_sets.count, MaximumMeshDescriptionUVChannels);
					uint32 Index = 0;
					while (Index < Count && Name != Mesh->uv_sets[Index].name.data) ++Index;
					if (Index == Count || (Channel && *Channel != Index)) return {};
					Channel = Index;
				}
			}
			return Channel;
		}

		auto ReadMaterials(FImportedSceneContext& Context, const ufbx_scene& Scene, bool bImportSurface) -> bool
		{
			std::unordered_map<std::string, uint32> Images;
			uint64 EmbeddedBytes = 0;
			for (const auto* Source : Scene.materials)
			{
				if (CheckSceneDecodeCancellation(Context, "materials")) return false;
				auto& Material = Context.Document.Materials.emplace_back();
				Material.SourceName = Source->name.data;
				if (!bImportSurface) continue;

				using Semantic = EImportedTextureSemantic;
				const auto& FBX = Source->fbx;
				const auto& PBR = Source->pbr;
				const bool Bistro = Context.Options.bBistroSurface;
				const auto& Diffuse = FBX.diffuse_color.has_value ? FBX.diffuse_color : PBR.base_color;
				const auto Color = Diffuse.has_value ? ToVector(Diffuse.value_vec3) : FVector3f(1);
				const auto Opacity = ufbx_find_real(&Source->props, "Opacity", PBR.opacity.has_value ? PBR.opacity.value_real : 1.0);
				const auto Factor = FBX.diffuse_factor.has_value ? static_cast<float>(FBX.diffuse_factor.value_real) : 1.f;
				Material.BaseColorFactor = FVector4f(Color * Factor, Opacity);
				Material.MetallicFactor = PBR.metalness.has_value ? static_cast<float>(PBR.metalness.value_real) : 0.f;
				Material.RoughnessFactor = PBR.roughness.has_value ? static_cast<float>(PBR.roughness.value_real) : 1.f;
				const auto& Emission = FBX.emission_color.has_value ? FBX.emission_color : PBR.emission_color;
				if (Emission.has_value) Material.EmissiveFactor = ToVector(Emission.value_vec3);
				if (FBX.emission_factor.has_value) Material.EmissiveFactor *= static_cast<float>(FBX.emission_factor.value_real);
				const auto Warn = [&](std::string Input, std::string Message) {
					return AddDiagnostic(Context.Document, EImportDiagnosticSeverity::Warning,
						ESceneImportDiagnosticCategory::UnsupportedMaterialProperty,
						std::format("material:{}", Source->typed_id), std::move(Input), std::move(Message));
				};
				if (!Bistro && Source->shader_type == UFBX_SHADER_FBX_PHONG &&
					!Warn("Phong", "Phong specular and shininess are not metallic and roughness inputs.")) return false;
				if (Source->shader_type == UFBX_SHADER_UNKNOWN &&
					!Warn("unmapped-material-properties", "Unrecognized FBX shading model. Only supported inputs are imported.")) return false;

				std::vector<std::pair<Semantic, const ufbx_texture*>> Inputs;
				// Track the property connection, since one texture may feed several inputs.
				std::vector<bool> Handled(Source->textures.count);
				const auto Bind = [&](Semantic Role, const ufbx_material_map& Map, std::string_view Property = {}) {
					if (!Map.texture) return false;
					for (size_t Index = 0; Index < Source->textures.count; ++Index)
					{
						const auto& Input = Source->textures[Index];
						if (Handled[Index] || Input.texture != Map.texture) continue;
						if (!Property.empty() && Property != Input.material_prop.data) continue;
						Handled[Index] = true;
						break;
					}
					if (!Map.texture_enabled || Map.feature_disabled) return false;
					Inputs.emplace_back(Role, Map.texture);
					return true;
				};
				const auto BindStandardOrShader = [&](Semantic Role, const ufbx_material_map& Standard,
					const ufbx_material_map& Shader, std::string_view Property) {
					return Standard.texture ? Bind(Role, Standard, Property) : Bind(Role, Shader);
				};
				const bool Base = BindStandardOrShader(Semantic::BaseColor, FBX.diffuse_color, PBR.base_color, "DiffuseColor");
				BindStandardOrShader(Semantic::Normal, FBX.normal_map, PBR.normal_map, "NormalMap");
				const bool Emissive = BindStandardOrShader(Semantic::Emissive, FBX.emission_color, PBR.emission_color, "EmissiveColor");
				if (Bistro && Base) Material.AlphaMode = EImportedAlphaMode::MaskIfTransparent;
				else if (Opacity < 1.0) Material.AlphaMode = EImportedAlphaMode::Blend;
				if (Emissive && (!Emission.has_value || (Bistro && Material.EmissiveFactor == FVector3f(0))))
					Material.EmissiveFactor = FVector3f(1);
				// Bistro 5.2 leaves Specular.R black. Only G and B carry surface data.
				if (Bistro && Bind(Semantic::MetallicRoughness, FBX.specular_color, "SpecularColor"))
				{
					Material.MetallicFactor = Material.RoughnessFactor = 1.f;
				}
				else
				{
					if (Bind(Semantic::Metallic, PBR.metalness) && !PBR.metalness.has_value) Material.MetallicFactor = 1.f;
					Bind(Semantic::Roughness, PBR.roughness);
					Bind(Semantic::Occlusion, PBR.ambient_occlusion);
				}
				for (size_t Index = 0; Index < Handled.size(); ++Index)
				{
					if (Handled[Index]) continue;
					const auto* Property = Source->textures[Index].material_prop.data;
					if (!Warn(Property, std::format("FBX texture input '{}' is not mapped.", Property))) return false;
				}
				for (const auto& [Role, Texture] : Inputs)
				{
					if (Texture->file_textures.count != 1)
					{
						if (!Warn(Texture->name.data, "Layered texture cannot be mapped to one surface input.")) return false;
						continue;
					}
					const auto& File = *Texture->file_textures[0];
					const std::string Path = File.relative_filename.length ? File.relative_filename.data : File.filename.data;
					const auto Key = File.content.size ? std::format("embedded-{}", File.file_index) : Path;
					auto& Binding = Material.TextureBindings.emplace_back();
					Binding.Semantic = Role;
					if (File.wrap_u == UFBX_WRAP_CLAMP) Binding.Sampler.WrapU = EImportedSamplerWrap::ClampToEdge;
					if (File.wrap_v == UFBX_WRAP_CLAMP) Binding.Sampler.WrapV = EImportedSamplerWrap::ClampToEdge;
					if (File.uv_set.length)
					{
						if (const auto Channel = FindUVChannel(*Source, File.uv_set.data)) Binding.UVChannel = *Channel;
						else if (!Warn(Texture->name.data, std::format(
							"UV set '{}' is unavailable or inconsistent across meshes. Using UV0.", File.uv_set.data))) return false;
					}
					if (File.has_uv_transform)
					{
						// FBX UVs are reflected about V=0.5 when reading geometry.
						const auto& UV = File.uv_to_texture;
						const auto X = ToVector(UV.cols[0]);
						const auto Y = ToVector(UV.cols[1]);
						const auto SX = glm::length(X);
						if (SX == 0 || glm::length(Y) == 0 || std::abs(glm::dot(X, Y)) > 1.e-5f * SX * glm::length(Y))
						{
							if (!Warn(Path, "Unsupported FBX UV shear or singular scale. Using identity UVs.")) return false;
						}
						else
						{
							Binding.Scale = {SX, (X.x * Y.y - X.y * Y.x) / SX};
							Binding.RotationRadians = std::atan2(-X.y, X.x);
							Binding.Offset = FVector2f(UV.cols[3].x + Y.x, 1.0 - UV.cols[3].y - Y.y);
						}
					}
					if (!ImportSceneImage(Context, Key, {static_cast<const std::byte*>(File.content.data), File.content.size},
						Path, Images, EmbeddedBytes, Binding.ImageIndex)) return false;
				}
			}
			return true;
		}

		auto ReadPart(const ufbx_mesh& Mesh, const ufbx_mesh_part& Part, FMeshDescriptionSection& Section,
			const FMatrix4f& Basis, std::string& Error) -> bool
		{
			Section.Name = Mesh.name.data;
			Section.SourceMaterialIndex = Part.index;
			Section.Indices.reserve(Part.num_triangles * 3);
			std::vector<uint32> Triangles(Mesh.max_face_triangles * 3);
			std::unordered_map<uint32, uint32> Positions;
			const auto UVCount = std::min<size_t>(Mesh.uv_sets.count, MaximumMeshDescriptionUVChannels);
			for (const auto FaceIndex : Part.face_indices)
			{
				if (IsSceneImportCancellationRequested())
				{
					Error = "FBX geometry decoding canceled.";
					return false;
				}
				const auto Face = Mesh.faces[FaceIndex];
				if (Face.num_indices < 3) continue;
				const auto Count = ufbx_triangulate_face(Triangles.data(), Triangles.size(), &Mesh, Face);
				const auto Base = static_cast<uint32>(Section.VertexInstanceVertices.size());
				for (uint32 I = 0; I < Count * 3; ++I)
					Section.Indices.push_back(Base + (Triangles[I] - Face.index_begin));

				// A position can have different UVs, normals and colors at each polygon corner.
				for (uint32 I = Face.index_begin; I < Face.index_begin + Face.num_indices; ++I)
				{
					const auto [It, Added] = Positions.try_emplace(Mesh.vertex_indices[I], static_cast<uint32>(Section.Positions.size()));
					if (Added) Section.Positions.push_back(ToVector(Mesh.vertex_position[I]));
					Section.VertexInstanceVertices.push_back(It->second);
					const auto Normal = ToVector(Mesh.vertex_normal[I]);
					Section.Normals.push_back(Normal);
					if (Mesh.vertex_tangent.exists && Mesh.vertex_bitangent.exists)
					{
						const auto T = ToVector(Mesh.vertex_tangent[I]);
						const auto B = ToVector(Mesh.vertex_bitangent[I]);
						// Flipping V reverses the tangent frame.
						Section.Tangents.emplace_back(T, glm::dot(glm::cross(Normal, T), B) < 0 ? 1.f : -1.f);
					}
					if (Mesh.vertex_color.exists)
					{
						const auto Color = Mesh.vertex_color[I];
						Section.Colors.emplace_back(Color.x, Color.y, Color.z, Color.w);
					}
					for (size_t Channel = 0; Channel < UVCount; ++Channel)
					{
						const auto UV = Mesh.uv_sets[Channel].vertex_uv[I];
						Section.UVChannels[Channel].emplace_back(UV.x, 1.0 - UV.y);
					}
				}
			}
			return TransformPrimitive(Section, Basis, Error);
		}
	}

	auto ImportFbxFormat(FImportedSceneContext& Context, FByteView Bytes, bool bImportSurface) -> bool
	{
		ufbx_load_opts Options{};
		Options.file_format = UFBX_FILE_FORMAT_FBX;
		Options.generate_missing_normals = true;
		Options.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_HELPER_NODES;
		Options.progress_cb.fn = [](void*, const ufbx_progress*) {
			return IsSceneImportCancellationRequested() ? UFBX_PROGRESS_CANCEL : UFBX_PROGRESS_CONTINUE;
		};
		ufbx_error Failure{};
		const std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> Scene(
			ufbx_load_memory(Bytes.data(), Bytes.size(), &Options, &Failure), ufbx_free_scene);
		using Category = ESceneImportDiagnosticCategory;
		if (!Scene) return FailImport(Context, Category::MalformedSource, "root", Failure.description.data);
		if (Scene->meshes.count > MaxImportedSourceMeshes || Scene->nodes.count > MaxImportedSceneNodes
			|| Scene->materials.count > MaxImportedSourceMaterials)
			return FailImport(Context, Category::ResourceLimitExceeded, "root", "FBX scene exceeds the resource limits.");
		if (Scene->skin_deformers.count || Scene->blend_deformers.count)
			return FailImport(Context, Category::UnsupportedFeature, "root", "Static FBX import does not support skin or blend deformers.");
		if (Scene->anim_curves.count && !AddDiagnostic(Context.Document, EImportDiagnosticSeverity::Warning,
			Category::UnsupportedFeature, "root", "Animation",
			"Static FBX import uses authored default transforms. Animation curves are ignored.")) return false;
		if (!ReadMaterials(Context, *Scene, bImportSurface)) return false;

		auto& Document = Context.Document;
		Document.MetersPerUnit = Scene->settings.unit_meters;
		const auto& Basis = Context.Options.SourceToEngine;
		std::optional<uint32> DefaultMaterial;
		Document.Meshes.resize(Scene->meshes.count);
		for (const auto* Mesh : Scene->meshes)
		{
			auto& Resource = Document.Meshes[Mesh->typed_id];
			Resource.SourceName = Mesh->name.data;
			if (Resource.SourceName.empty() && Mesh->instances.count) Resource.SourceName = Mesh->instances[0]->name.data;
			Resource.SlotMaterials.resize(Mesh->material_parts.count);
			for (const auto& Part : Mesh->material_parts)
			{
				if (!Part.num_triangles) continue;
				if (Part.index < Mesh->materials.count)
				{
					const auto* Material = Mesh->materials[Part.index];
					Resource.SlotMaterials[Part.index] = Material->typed_id;
				}
				else
				{
					if (!DefaultMaterial)
					{
						if (Document.Materials.size() >= MaxImportedSourceMaterials)
							return FailImport(Context, Category::ResourceLimitExceeded, "materials", "No room for a default material.");
						DefaultMaterial = static_cast<uint32>(Document.Materials.size());
						Document.Materials.push_back({.SourceName = "Default"});
					}
					Resource.SlotMaterials[Part.index] = *DefaultMaterial;
				}
				std::string Error;
				if (!ReadPart(*Mesh, Part, Resource.Primitives.emplace_back(), Basis, Error))
					return FailImport(Context, Category::InvalidValue, Resource.SourceName, std::move(Error));
			}
		}

		const auto InverseBasis = glm::inverse(Basis);
		Document.Nodes.resize(Scene->nodes.count);
		for (const auto* Source : Scene->nodes)
		{
			auto& Node = Document.Nodes[Source->typed_id];
			if (Source->parent) Node.ParentNodeIndex = static_cast<int32>(Source->parent->typed_id);
			Node.SourceName = Source->name.data;
			for (const auto* Material : Source->materials)
				Node.SlotMaterials.push_back(Material->typed_id);
			Node.LocalTransform = Basis * ToMatrix(Source->node_to_parent) * InverseBasis;
			Node.GlobalTransform = Basis * ToMatrix(Source->node_to_world) * InverseBasis;
			for (const auto* Attribute : Source->all_attribs)
				if (const auto* Mesh = ufbx_as_mesh(Attribute)) Node.MeshIndices.push_back(Mesh->typed_id);
		}
		Document.Scenes.push_back({.SourceName = Scene->root_node->name.data, .RootNodeIndices = {Scene->root_node->typed_id}});
		return true;
	}
}
