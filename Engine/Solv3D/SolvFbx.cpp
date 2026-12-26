/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of SOLVFX (Natron fork) by AGUAPANELA FX.
 * GNU General Public License v2 or later.
 * ***** END LICENSE BLOCK ***** */

#include "SolvFbx.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <set>

#include "ufbx/ufbx.h"

namespace Solv3D {
namespace {
namespace fs = std::filesystem;

std::string
text(const ufbx_string& s)
{
    return std::string(s.data, s.length);
}

Vec3
vec(const ufbx_vec3& v)
{
    return Vec3(v.x, v.y, v.z);
}

Mat4
matrix(const ufbx_matrix& a)
{
    Mat4 m;
    for (int c = 0; c < 4; ++c) {
        m.m[0][c] = a.cols[c].x;
        m.m[1][c] = a.cols[c].y;
        m.m[2][c] = a.cols[c].z;
    }

    return m;
}

struct SceneFree { void operator()(ufbx_scene* s) const { ufbx_free_scene(s); } };
typedef std::unique_ptr<ufbx_scene, SceneFree> ScenePtr;

// a part of a mesh with one material
struct Piece
{
    std::string name;
    std::shared_ptr<Mesh> mesh;
};
typedef std::vector<Piece> Pieces;

struct File
{
    std::string name;
    long long stamp = 0;
    bool keepUnits = false;
    ScenePtr scene;
    std::map<std::pair<unsigned int, std::vector<unsigned int> >, Pieces> still;   // mesh and materials -> made once
    std::map<unsigned int, std::string> textures;                                  // texture -> file on disk
    std::mutex m;
};

long long
stampOf(const std::string& file)
{
    std::error_code e;
    const fs::path p = fs::u8path(file);
    const auto t = fs::last_write_time(p, e);
    if (e) {
        return -1;
    }
    const auto n = fs::file_size(p, e);

    return (long long)t.time_since_epoch().count() ^ ( (long long)n << 20 );
}

std::shared_ptr<File>
fileFor(const std::string& name, bool keepUnits, std::string* error)
{
    static std::mutex m;
    static std::list<std::shared_ptr<File> > kept;
    const long long stamp = stampOf(name);
    if (stamp == -1) {
        *error = "cannot open " + name;

        return std::shared_ptr<File>();
    }
    std::lock_guard<std::mutex> l(m);
    for (std::list<std::shared_ptr<File> >::iterator it = kept.begin(); it != kept.end(); ++it) {
        if ( ( (*it)->name == name ) && ( (*it)->keepUnits == keepUnits ) ) {
            if ( (*it)->stamp != stamp ) {
                kept.erase(it);
                break;
            }
            kept.splice(kept.begin(), kept, it);

            return kept.front();
        }
    }
    ufbx_load_opts o = {};
    o.load_external_files = true;           // geometry caches next to the file
    o.ignore_missing_external_files = true;
    o.generate_missing_normals = true;
    o.normalize_normals = true;
    o.geometry_transform_handling = UFBX_GEOMETRY_TRANSFORM_HANDLING_MODIFY_GEOMETRY;
    o.inherit_mode_handling = UFBX_INHERIT_MODE_HANDLING_COMPENSATE;
    o.pivot_handling = UFBX_PIVOT_HANDLING_RETAIN;
    if (!keepUnits) {
        o.space_conversion = UFBX_SPACE_CONVERSION_TRANSFORM_ROOT;
        o.target_axes = ufbx_axes_right_handed_y_up;
        o.target_unit_meters = (ufbx_real)0.01;
    }
    // cameras and lights look down -Z ('front' is the side they turn their back to)
    o.target_camera_axes = o.target_light_axes = ufbx_axes_right_handed_y_up;
    ufbx_error e;
    ScenePtr s( ufbx_load_file_len(name.data(), name.size(), &o, &e) );
    if (!s) {
        *error = name + ": " + text(e.description) + ( e.info_length ? " (" + std::string(e.info, e.info_length) + ")" : std::string() );

        return std::shared_ptr<File>();
    }
    std::shared_ptr<File> f = std::make_shared<File>();
    f->name = name;
    f->stamp = stamp;
    f->keepUnits = keepUnits;
    f->scene = std::move(s);
    kept.push_front(f);
    if (kept.size() > 3) {
        kept.pop_back();
    }

    return f;
}

const ufbx_anim_stack*
stackOf(const ufbx_scene& s, const std::string& take)
{
    for (size_t i = 0; !take.empty() && i < s.anim_stacks.count; ++i) {
        if (text(s.anim_stacks.data[i]->name) == take) {
            return s.anim_stacks.data[i];
        }
    }
    for (size_t i = 0; i < s.anim_stacks.count; ++i) {
        if (s.anim_stacks.data[i]->anim == s.anim) {
            return s.anim_stacks.data[i];
        }
    }

    return s.anim_stacks.count ? s.anim_stacks.data[0] : nullptr;
}

double
fpsOf(const ufbx_scene& s)
{
    return s.settings.frames_per_second > 0. ? s.settings.frames_per_second : 24.;
}

// last part of a path, of any system
std::string
baseName(const std::string& p)
{
    const size_t i = p.find_last_of("/\\");

    return i == std::string::npos ? p : p.substr(i + 1);
}

// where a texture is now: the paths in the file are often from another computer
std::string
textureFile(File* f, const ufbx_texture* t)
{
    if ( t && (t->file_textures.count > 0) ) {
        t = t->file_textures.data[0];
    }
    if (!t) {
        return std::string();
    }
    const std::map<unsigned int, std::string>::const_iterator known = f->textures.find(t->element_id);
    if ( known != f->textures.end() ) {
        return known->second;
    }
    std::string& r = f->textures[t->element_id];
    std::error_code e;
    const fs::path here = fs::u8path(f->name).parent_path();
    std::string rel = text(t->relative_filename), any = text(t->filename), full = text(t->absolute_filename);
    std::replace(rel.begin(), rel.end(), '\\', '/');
    const std::string base = baseName( !rel.empty() ? rel : (!full.empty() ? full : any) );
    if ( base.empty() ) {
        return r;
    }
    const fs::path b = fs::u8path(base), stem = fs::u8path(f->name).stem();
    std::vector<fs::path> places;
    places.push_back( fs::u8path(any) );
    places.push_back( here / fs::u8path(rel) );
    places.push_back( fs::u8path(full) );
    places.push_back(here / b);
    for (const char* d : { "textures", "Textures", "texture", "maps", "tex", "sourceimages" }) {
        places.push_back(here / d / b);
        places.push_back(here.parent_path() / d / b);
    }
    places.push_back( here / ( stem.u8string() + ".fbm" ) / b );
    for (const fs::path& p : places) {
        if ( !p.empty() && fs::is_regular_file(p, e) ) {
            r = p.lexically_normal().u8string();

            return r;
        }
    }
    // inside of the file: written out once
    if (t->content.size > 0) {
        const size_t h = std::hash<std::string>()(f->name + "|" + std::to_string(f->stamp) + "|" + std::to_string(t->element_id) );
        const fs::path d = fs::temp_directory_path(e) / "solvfx_fbx" / std::to_string(h);
        fs::create_directories(d, e);
        const fs::path p = d / b;
        std::ofstream o(p, std::ios::binary);
        o.write( (const char*)t->content.data, (std::streamsize)t->content.size );
        o.close();
        if (o) {
            r = p.u8string();
        }
    }

    return r;
}

double
number(const ufbx_material_map& m, double def)
{
    return m.has_value ? (double)m.value_real : def;
}

void
putMaterial(File* f, const ufbx_material* mat, Mesh* m)
{
    Material& o = m->material;
    o.emission = 0.;
    o.baseColor = Vec3(0.5, 0.5, 0.5);
    if (mat) {
        const ufbx_material_pbr_maps& p = mat->pbr;
        const double w = number(p.base_factor, 1.);
        m->textureFile = p.base_color.texture_enabled || p.base_color.texture ? textureFile(f, p.base_color.texture) : std::string();
        // the texture takes the place of the colour
        o.baseColor = !m->textureFile.empty() ? Vec3(1, 1, 1) : (p.base_color.has_value ? vec(p.base_color.value_vec3) * w : o.baseColor);
        o.metalness = std::max( 0., std::min( 1., number(p.metalness, 0.) ) );
        o.roughness = std::max( 0., std::min( 1., number(p.roughness, 0.5) ) );
        if (number(p.specular_ior, 0.) >= 1.) {
            o.ior = number(p.specular_ior, 1.5);
        }
        const bool matt = mat->shader_type == UFBX_SHADER_FBX_LAMBERT;
        o.specular = matt || (o.metalness > 0.) ? 0. : 0.5 * (1. - o.roughness);
        o.opacity = std::max( 0., std::min( 1., number(p.opacity, 1.) ) );
        const Vec3 e = p.emission_color.has_value ? vec(p.emission_color.value_vec3) : Vec3();
        const double ew = number(p.emission_factor, 1.);
        if ( (ew > 0.) && (e.x + e.y + e.z > 0.) ) {
            o.emissionColor = e;
            o.emissionWeight = ew;
        }
        o.coat = std::max( 0., std::min( 1., number(p.coat_factor, 0.) ) );
        o.coatRoughness = number(p.coat_roughness, 0.1);
    }
    m->displayColor = o.baseColor;
}

// the faces of a part, with only the points they use
std::shared_ptr<Mesh>
makePiece(File* f, const ufbx_mesh& s, const ufbx_mesh_part* part, const ufbx_material* mat, const Mat4* back)
{
    std::shared_ptr<Mesh> m = std::make_shared<Mesh>();
    putMaterial(f, mat, m.get());
    const bool deformed = s.skinned_position.exists;
    const ufbx_vertex_vec3& P = deformed ? s.skinned_position : s.vertex_position;
    const ufbx_vertex_vec3& N = deformed && s.skinned_normal.exists ? s.skinned_normal : s.vertex_normal;
    // normals: transposed inverse of 'back'
    const Mat4 turn = back ? back->inverse().transposed() : Mat4();
    // uvs: the set that the texture asks for
    const ufbx_texture* tex = mat ? mat->pbr.base_color.texture : nullptr;
    const ufbx_vertex_vec2* uv = s.vertex_uv.exists ? &s.vertex_uv : nullptr;
    for (size_t i = 0; tex && tex->uv_set.length && i < s.uv_sets.count; ++i) {
        if ( text(s.uv_sets.data[i].name) == text(tex->uv_set) ) {
            uv = &s.uv_sets.data[i].vertex_uv;
        }
    }
    const bool moved = tex && tex->has_uv_transform;
    const size_t faces = part ? part->num_faces : s.num_faces;
    std::vector<int> to(P.values.count, -1);
    for (size_t k = 0; k < faces; ++k) {
        const ufbx_face face = s.faces.data[part ? part->face_indices.data[k] : k];
        if (face.num_indices < 3) {
            continue;
        }
        m->faceVertexCounts.push_back( (int)face.num_indices );
        for (unsigned int c = 0; c < face.num_indices; ++c) {
            const size_t i = face.index_begin + c;
            const unsigned int v = P.indices.data[i];
            if (to[v] < 0) {
                to[v] = (int)m->points.size();
                const Vec3 p = vec(P.values.data[v]);
                m->points.push_back(back ? back->point(p) : p);
            }
            m->faceVertexIndices.push_back(to[v]);
            if (N.exists) {
                const Vec3 n = vec( ufbx_get_vertex_vec3(&N, i) );
                m->normals.push_back( normalize(back ? turn.vector(n) : n) );
            }
            if (uv) {
                ufbx_vec2 t = ufbx_get_vertex_vec2(uv, i);
                if (moved) {
                    const ufbx_vec3 q = { t.x, t.y, 0 }, w = ufbx_transform_position(&tex->uv_to_texture, q);
                    t.x = w.x;
                    t.y = w.y;
                }
                m->st.push_back( Vec2{ t.x, t.y } );
            }
        }
    }
    if ( m->normals.empty() ) {
        m->computeFlatNormals();
    }

    return m;
}

struct MeshFree { void operator()(ufbx_mesh* m) const { ufbx_free_mesh(m); } };
typedef std::unique_ptr<ufbx_mesh, MeshFree> MeshPtr;

Pieces
makePieces(File* f, const ufbx_node& n, const ufbx_mesh& mesh, const Mat4* back)
{
    // (smooth previews of the file are left out: ufbx 0.25 writes out of bounds when it subdivides some meshes)
    const ufbx_mesh& s = mesh;
    Pieces r;
    const auto materialAt = [&](size_t i) -> const ufbx_material* {
        return i < n.materials.count ? n.materials.data[i] : (i < s.materials.count ? s.materials.data[i] : nullptr);
    };
    size_t used = 0;
    for (size_t i = 0; i < s.material_parts.count; ++i) {
        used += s.material_parts.data[i].num_triangles > 0 ? 1 : 0;
    }
    if (used <= 1) {
        size_t at = 0;
        for (size_t i = 0; i < s.material_parts.count; ++i) {
            if (s.material_parts.data[i].num_triangles > 0) {
                at = i;
            }
        }
        r.push_back( Piece{ std::string(), makePiece(f, s, nullptr, materialAt(at), back) } );

        return r;
    }
    for (size_t i = 0; i < s.material_parts.count; ++i) {
        const ufbx_mesh_part& p = s.material_parts.data[i];
        if (p.num_triangles > 0) {
            const ufbx_material* mat = materialAt(p.index);
            r.push_back( Piece{ mat && mat->name.length ? text(mat->name) : "part" + std::to_string(i), makePiece(f, s, &p, mat, back) } );
        }
    }

    return r;
}

bool
deforms(const ufbx_mesh& m)
{
    return (m.skin_deformers.count > 0) || (m.blend_deformers.count > 0) || (m.cache_deformers.count > 0);
}

// something in the take changes with time
bool
moves(const ufbx_scene& s, const ufbx_anim_stack* stack)
{
    for (size_t l = 0; stack && l < stack->layers.count; ++l) {
        const ufbx_anim_layer& y = *stack->layers.data[l];
        for (size_t v = 0; v < y.anim_values.count; ++v) {
            for (int c = 0; c < 3; ++c) {
                const ufbx_anim_curve* k = y.anim_values.data[v]->curves[c];
                if ( k && (k->keyframes.count > 1) && (k->max_value > k->min_value) ) {
                    return true;
                }
            }
        }
    }

    return s.cache_deformers.count > 0;
}

double
determinant(const Mat4& a)
{
    const double (*m)[4] = a.m;

    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

std::shared_ptr<Camera>
makeCamera(const ufbx_camera& s, double units)
{
    std::shared_ptr<Camera> c = std::make_shared<Camera>();
    // the back that gives the angle of view of the file, with its gate and squeeze
    c->focalLength = s.focal_length_mm > 0. ? s.focal_length_mm : 35.;
    c->horizontalAperture = 2. * s.field_of_view_tan.x * c->focalLength;
    c->verticalAperture = 2. * s.field_of_view_tan.y * c->focalLength;
    if (s.projection_mode == UFBX_PROJECTION_MODE_ORTHOGRAPHIC) {
        c->projectionMode = 1;
        c->horizontalAperture = s.orthographic_size.x * 10. * units;
        c->verticalAperture = s.orthographic_size.y * 10. * units;
    }
    if ( !(c->horizontalAperture > 0.) || !(c->verticalAperture > 0.) ) {
        c->horizontalAperture = 36.;
        c->verticalAperture = 24.;
    }
    if (s.near_plane > 0.) {
        c->nearClip = s.near_plane * units;
    }
    if (s.far_plane * units > c->nearClip) {
        c->farClip = s.far_plane * units;
    }
    const double focus = ufbx_find_real(&s.props, "FocusDistance", 0);
    if ( ufbx_find_bool(&s.props, "UseDepthOfField", false) && (focus > 0.) ) {
        c->focusDistance = focus * units;
    }

    return c;
}

std::shared_ptr<Light>
makeLight(const ufbx_light& s)
{
    std::shared_ptr<Light> l = std::make_shared<Light>();
    l->kind = s.type == UFBX_LIGHT_SPOT ? "spot" : (s.type == UFBX_LIGHT_DIRECTIONAL ? "distant" : "point");
    l->color = vec(s.color);
    l->intensity = s.intensity;
    l->falloff = l->kind == "distant" ? 0 : (s.decay == UFBX_LIGHT_DECAY_NONE ? 0 : (s.decay == UFBX_LIGHT_DECAY_LINEAR ? 1 : 2) );
    const double in = std::min(s.inner_angle, s.outer_angle), out = std::max(s.inner_angle, s.outer_angle);
    l->coneAngle = (in + out) * 0.5;
    l->conePenumbra = (out - in) * 0.5;
    l->castShadows = false;                 // shadows are switched on in SOLVFX (off by default)

    return l;
}
} // namespace

bool
isFbxName(const std::string& f)
{
    std::string e = f.size() > 4 ? f.substr(f.size() - 4) : std::string();
    std::transform( e.begin(), e.end(), e.begin(), [](unsigned char c) { return (char)std::tolower(c); } );

    return e == ".fbx";
}

bool
readFbx(const std::string& file, double frame, const std::string& take, const std::string& root, Scene* scene, std::string* error, bool keepUnits)
{
    const std::shared_ptr<File> f = fileFor(file, keepUnits, error);
    if (!f) {
        return false;
    }
    std::lock_guard<std::mutex> l(f->m);
    const ufbx_anim_stack* stack = stackOf(*f->scene, take);
    ufbx_evaluate_opts o = {};
    o.evaluate_skinning = true;
    o.evaluate_caches = true;
    o.load_external_files = true;
    ufbx_error e;
    const ScenePtr now( ufbx_evaluate_scene(f->scene.get(), stack ? stack->anim : f->scene->anim, frame / fpsOf(*f->scene), &o, &e) );
    if (!now) {
        *error = file + ": " + text(e.description);

        return false;
    }
    const double units = keepUnits ? 1. : f->scene->settings.original_unit_meters > 0. ? f->scene->settings.original_unit_meters / 0.01 : 1.;
    std::map<const ufbx_node*, std::string> paths;
    // parents come first in the list
    for (size_t i = 0; i < now->nodes.count; ++i) {
        const ufbx_node& n = *now->nodes.data[i];
        if (n.is_root) {
            paths[&n] = root;
            continue;
        }
        const std::map<const ufbx_node*, std::string>::const_iterator up = paths.find(n.parent);
        const std::string parent = up == paths.end() ? root : up->second, own = parent + "/" + makeValidName( text(n.name) );
        std::string path = own;
        for (int k = 1; scene->find(path); ++k) {
            path = own + "_" + std::to_string(k);
        }
        paths[&n] = path;
        Prim& p = scene->define(path, PrimType::Xform);
        p.local = matrix(n.node_to_parent);
        if (n.parent && n.parent->is_root) {
            // the root holds the change of units and axes
            p.local = matrix(n.parent->node_to_parent) * p.local;
        }
        p.visible = n.visible;
        if (n.camera) {
            p.type = PrimType::Camera;
            p.camera = makeCamera(*n.camera, units);
        } else if (n.light) {
            p.type = PrimType::Light;
            p.light = makeLight(*n.light);
        } else if ( ( n.mesh && (n.mesh->num_triangles > 0) ) || ( n.attrib_type == UFBX_ELEMENT_NURBS_SURFACE ) ) {
            Pieces made;
            const Pieces* pieces = &made;
            if (!n.mesh) {
                // NURBS: polygons
                const MeshPtr m( ufbx_tessellate_nurbs_surface( (const ufbx_nurbs_surface*)n.attrib, nullptr, nullptr ) );
                if (m) {
                    made = makePieces(f.get(), n, *m, nullptr);
                }
            } else if ( deforms(*n.mesh) ) {
                // the points can come in world space
                const Mat4 world = matrix(n.geometry_to_world);
                if ( n.mesh->skinned_is_local || (std::fabs( determinant(world) ) < 1e-30) ) {
                    made = makePieces(f.get(), n, *n.mesh, nullptr);
                } else {
                    const Mat4 back = world.inverse();
                    made = makePieces(f.get(), n, *n.mesh, &back);
                }
            } else {
                std::pair<unsigned int, std::vector<unsigned int> > key;
                key.first = n.mesh->element_id;
                for (size_t k = 0; k < n.materials.count; ++k) {
                    key.second.push_back(n.materials.data[k] ? n.materials.data[k]->element_id : ~0u);
                }
                Pieces& s = f->still[key];
                if ( s.empty() ) {
                    s = makePieces(f.get(), n, *n.mesh, nullptr);
                }
                pieces = &s;
            }
            if ( pieces->empty() ) {
                continue;
            }
            if (pieces->size() == 1) {
                p.type = PrimType::Mesh;
                p.mesh = pieces->front().mesh;
            } else {
                for (const Piece& q : *pieces) {
                    const std::string first = path + "/" + makeValidName(q.name);
                    std::string at = first;
                    for (int k = 1; scene->find(at); ++k) {
                        at = first + "_" + std::to_string(k);
                    }
                    scene->define(at, PrimType::Mesh).mesh = q.mesh;
                }
            }
        }
    }

    return true;
}

bool
fbxInfo(const std::string& file, const std::string& take, FbxInfo* info, std::string* error)
{
    const std::shared_ptr<File> f = fileFor(file, false, error);
    if (!f) {
        return false;
    }
    const ufbx_scene& s = *f->scene;
    *info = FbxInfo();
    info->fps = fpsOf(s);
    info->metersPerUnit = s.settings.original_unit_meters > 0. ? s.settings.original_unit_meters : 0.01;
    const ufbx_coordinate_axis up = s.settings.original_axis_up != UFBX_COORDINATE_AXIS_UNKNOWN ? s.settings.original_axis_up : s.settings.axes.up;
    info->up = (up == UFBX_COORDINATE_AXIS_POSITIVE_Z) || (up == UFBX_COORDINATE_AXIS_NEGATIVE_Z) ? 'Z' :
               (up == UFBX_COORDINATE_AXIS_POSITIVE_X) || (up == UFBX_COORDINATE_AXIS_NEGATIVE_X) ? 'X' : 'Y';
    for (size_t i = 0; i < s.anim_stacks.count; ++i) {
        info->takes.push_back( text(s.anim_stacks.data[i]->name) );
    }
    if ( const ufbx_anim_stack* k = stackOf(s, take) ) {
        info->animated = moves(s, k);
        info->first = k->time_begin * info->fps;
        info->last = k->time_end * info->fps;
    } else {
        info->animated = moves(s, nullptr);
    }
    // geometry caches have their own frames
    for (size_t i = 0; i < s.cache_deformers.count; ++i) {
        const ufbx_geometry_cache* c = s.cache_deformers.data[i]->external_cache ? s.cache_deformers.data[i]->external_cache :
                                       (s.cache_deformers.data[i]->file ? s.cache_deformers.data[i]->file->external_cache : nullptr);
        if ( c && (c->frames.count > 1) ) {
            double a = 1e300, b = -1e300;
            for (size_t k = 0; k < c->frames.count; ++k) {
                a = std::min(a, c->frames.data[k].time);
                b = std::max(b, c->frames.data[k].time);
            }
            const bool none = !(info->last > info->first);
            info->first = none ? a * info->fps : std::min(info->first, a * info->fps);
            info->last = none ? b * info->fps : std::max(info->last, b * info->fps);
        }
    }
    const auto left = [&](size_t n, const char* what) {
        if (n > 0) {
            info->notes += ( info->notes.empty() ? "not read: " : ", " ) + std::to_string(n) + " " + what;
        }
    };
    left(s.nurbs_curves.count + s.line_curves.count, "curves");
    left(s.nurbs_trim_surfaces.count, "trimmed surfaces");

    return true;
}
} // namespace Solv3D
