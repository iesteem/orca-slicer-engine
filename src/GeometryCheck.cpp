#include "GeometryCheck.hpp"
#include "Types.hpp"

#include <boost/log/trivial.hpp>

#include "libslic3r/MeshBoolean.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"

namespace
{

// Helper: build a warning Issue for a given volume (delegates to make_warning in Types.hpp)
Issue make_issue(int plate_id, const std::string& object_name, const std::string& code, const std::string& message,
                 const std::string& suggestion = "")
{
    return make_warning(plate_id, code, message, object_name, suggestion);
}

void check_non_manifold(const Slic3r::ModelVolume& volume, const std::string& obj_name, int plate_id,
                        std::vector<Issue>& out)
{
    size_t total_edges = volume.mesh().its.indices.size() * 3;
    size_t open_edges = Slic3r::its_num_open_edges(volume.mesh().its);
    if (open_edges > 0)
    {
        double pct = total_edges > 0 ? 100.0 * open_edges / total_edges : 100.0;
        char pct_buf[16];
        snprintf(pct_buf, sizeof(pct_buf), "%.1f", pct);
        out.push_back(make_issue(plate_id, obj_name, "GEOM_NON_MANIFOLD",
                                 "Non-manifold mesh: " + std::to_string(open_edges) + " open edge(s) out of " +
                                     std::to_string(total_edges) + " total edges (" + pct_buf +
                                     "%). "
                                     "The mesh is not watertight and will cause slicing artifacts.",
                                 "Repair the model with Netfabb (autodesk.com/netfabb), "
                                 "MeshMixer, Microsoft 3D Builder, or online services like formware.co. "
                                 "In CAD software: close all gaps and ensure the solid body is fully sealed."));
    }
}

void check_degenerate_faces(const Slic3r::ModelVolume& volume, const std::string& obj_name, int plate_id,
                            std::vector<Issue>& out)
{
    const size_t total_faces = volume.mesh().its.indices.size();
    // FIXME(libslic3r-upstream): counting degenerate faces requires copying
    // the whole mesh (its_remove_degenerate_faces mutates in place), which is
    // expensive for large models. No engine-side alternative: this fork's
    // libslic3r exposes neither its_count_degenerate_faces() nor a read-only
    // count. Replace with it (or an in-place index scan counting zero-area
    // triangles, vertices with equal indices) once available. Revisit: next
    // fork rebase.
    indexed_triangle_set its_copy = volume.mesh().its;
    size_t removed = Slic3r::its_remove_degenerate_faces(its_copy);
    if (removed > 0)
    {
        double pct = total_faces > 0 ? 100.0 * removed / total_faces : 0;
        char pct_buf[16];
        snprintf(pct_buf, sizeof(pct_buf), "%.1f", pct);
        out.push_back(make_issue(plate_id, obj_name, "GEOM_DEGENERATE",
                                 "Degenerate faces: " + std::to_string(removed) + " zero-area triangle(s) removed (" +
                                     pct_buf + "% of " + std::to_string(total_faces) +
                                     " total faces). "
                                     "These cause zero-width extrusion paths and slicing gaps.",
                                 "Use Edit Mode or a mesh repair tool to remove duplicate vertices "
                                 "and collapsed edges. In Blender: Select All > Mesh > Clean Up > "
                                 "Degenerate Dissolve."));
    }
}

#ifdef _MSC_VER
// Standalone helper: wraps the CGAL call in SEH __try/__except.
// Must NOT use C++ try/catch and must NOT construct/destroy any C++
// objects — otherwise MSVC refuses to compile (C2712/C2713).
static bool cgal_self_intersect_safe(const Slic3r::TriangleMesh& mesh, bool* crashed)
{
    *crashed = false;
    __try
    {
        return Slic3r::MeshBoolean::cgal::does_self_intersect(mesh);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        *crashed = true;
        return false;
    }
}
#endif

bool check_self_intersect(const Slic3r::ModelVolume& volume, const std::string& obj_name, int plate_id,
                          std::vector<Issue>& out)
{
#ifdef _MSC_VER
    bool crashed = false;
    bool self_intersects = cgal_self_intersect_safe(volume.mesh(), &crashed);
    if (crashed)
    {
        BOOST_LOG_TRIVIAL(warning) << "GeometryCheck: CGAL self-intersect check crashed (SEH) for \"" << obj_name
                                   << "\" — skipping";
        // Check failure must reach the JSON report, not only the log —
        // headless consumers read the report (smell E7, 2026-11-06).
        out.push_back(make_warning(plate_id, "GEOM_SELF_INTERSECT_CHECK_FAILED",
                                   "Self-intersection check crashed and could not complete", obj_name,
                                   "The mesh may be too degenerate for the intersection test. Run a mesh "
                                   "repair tool (Netfabb, Blender 3D Print Toolbox); if it reports the "
                                   "model clean, this warning is benign."));
    }
    else if (self_intersects)
    {
        out.push_back(make_issue(plate_id, obj_name, "GEOM_SELF_INTERSECT",
                                 "Self-intersecting mesh: faces penetrate each other. "
                                 "This will cause incorrect slicing results.",
                                 "Repair with Netfabb (autodesk.com/netfabb) or Blender 3D Print Toolbox. "
                                 "In CAD: check for overlapping extrusions, non-manifold Boolean operations, "
                                 "or imported mesh assemblies with intersecting parts."));
        return true;
    }
    return false;
#else
    try
    {
        if (Slic3r::MeshBoolean::cgal::does_self_intersect(volume.mesh()))
        {
            out.push_back(make_issue(plate_id, obj_name, "GEOM_SELF_INTERSECT",
                                     "Self-intersecting mesh: faces penetrate each other. "
                                     "This will cause incorrect slicing results.",
                                     "Repair with Netfabb (autodesk.com/netfabb) or Blender 3D Print Toolbox. "
                                     "In CAD: check for overlapping extrusions, non-manifold Boolean operations, "
                                     "or imported mesh assemblies with intersecting parts."));
            return true;
        }
    }
    catch (const std::exception& e)
    {
        BOOST_LOG_TRIVIAL(warning) << "GeometryCheck: CGAL self-intersect check failed for \"" << obj_name
                                   << "\": " << e.what();
        // The check itself failed (CGAL predicate error, usually degenerate
        // input): surface it in the JSON report, not only the log — headless
        // consumers read the report and would otherwise see nothing (smell
        // E7, 2026-11-06). Warning, not error: an advisory check failing to
        // run does not invalidate the slice.
        out.push_back(make_warning(plate_id, "GEOM_SELF_INTERSECT_CHECK_FAILED",
                                   std::string("Self-intersection check could not run: ") + e.what(), obj_name,
                                   "The mesh may be too degenerate for the intersection test. Run a mesh "
                                   "repair tool (Netfabb, Blender 3D Print Toolbox); if it reports the "
                                   "model clean, this warning is benign."));
    }
    catch (...)
    {
        BOOST_LOG_TRIVIAL(warning) << "GeometryCheck: CGAL self-intersect check failed for \"" << obj_name
                                   << "\" (unknown error)";
        out.push_back(make_warning(plate_id, "GEOM_SELF_INTERSECT_CHECK_FAILED",
                                   "Self-intersection check could not run (unknown error)", obj_name,
                                   "The mesh may be too degenerate for the intersection test. Run a mesh "
                                   "repair tool (Netfabb, Blender 3D Print Toolbox); if it reports the "
                                   "model clean, this warning is benign."));
    }
    return false;
#endif
}

void check_multi_component(const Slic3r::ModelVolume& volume, const std::string& obj_name, int plate_id,
                           std::vector<Issue>& out)
{
    size_t patches = Slic3r::its_number_of_patches(volume.mesh().its);
    if (patches > 1)
    {
        out.push_back(make_issue(plate_id, obj_name, "GEOM_MULTI_COMPONENT",
                                 "Disconnected mesh: " + std::to_string(patches) +
                                     " separate component(s). Consider splitting the model for "
                                     "better orientation and support control per component.",
                                 "Use OrcaSlicer's split-to-parts (right-click > Split > To Parts) "
                                 "to separate components into individual objects. In CAD: export each "
                                 "part as a separate STL/STEP file for best results."));
    }
}

void check_inverted_normals(double mesh_volume, const std::string& obj_name, int plate_id, std::vector<Issue>& out)
{
    if (mesh_volume < 0.0)
    {
        out.push_back(make_issue(plate_id, obj_name, "GEOM_INVERTED",
                                 "Inverted normals: mesh volume is negative (" + std::to_string(mesh_volume) +
                                     " mm³). Face winding (inside/outside) "
                                     "may be reversed, causing incorrect perimeter generation.",
                                 "In most slicers: right-click the object and select 'Fix model' or "
                                 "'Flip normals'. In CAD: ensure all faces point outward (solid body). "
                                 "In Blender: Edit mode > Select All > Mesh > Normals > Recalculate Outside."));
    }
}

void check_empty(const Slic3r::ModelVolume& volume, const std::string& obj_name, int plate_id, std::vector<Issue>& out)
{
    if (volume.mesh().its.indices.empty())
    {
        out.push_back(make_issue(plate_id, obj_name, "GEOM_EMPTY",
                                 "Empty mesh: no triangles in model volume. "
                                 "The object has no geometry and cannot be sliced.",
                                 "Remove the empty object from the project. "
                                 "Check the original CAD export — the part may have been empty "
                                 "or excluded from the export selection."));
    }
}

void check_zero_volume(const Slic3r::ModelVolume& volume, double mesh_volume, const std::string& obj_name,
                       int plate_id, std::vector<Issue>& out)
{
    // Threshold matching Model::removed_objects_with_zero_volume (1e-10)
    if (!volume.mesh().its.indices.empty() && std::abs(mesh_volume) < 1e-10)
    {
        out.push_back(make_issue(plate_id, obj_name, "GEOM_ZERO_VOLUME",
                                 "Zero-volume mesh: the computed volume (" + std::to_string(mesh_volume) +
                                     " mm³) is effectively zero. "
                                     "This object cannot produce any extrusion.",
                                 "Verify the model is a solid 3D body, not a 2D surface or a single plane. "
                                 "In CAD: ensure the model has thickness in all three dimensions. "
                                 "Common cause: exported a sketch or surface instead of a solid body."));
    }
}

} // namespace

std::vector<Issue> run_geometry_checks(const Slic3r::Model& model, int plate_id)
{
    std::vector<Issue> issues;

    for (Slic3r::ModelObject* obj : model.objects)
    {
        if (obj == nullptr)
            continue;

        for (size_t vi = 0; vi < obj->volumes.size(); ++vi)
        {
            Slic3r::ModelVolume* vol = obj->volumes[vi];
            if (vol == nullptr || !vol->is_model_part())
                continue;

            std::string name = obj->name;
            if (obj->volumes.size() > 1)
                name += "[" + std::to_string(vi) + "]";

            // its_volume is a full O(triangles) pass and both zero-volume
            // and inverted-normals need it — compute once, share (E7).
            const double mesh_volume = Slic3r::its_volume(vol->mesh().its);
            check_empty(*vol, name, plate_id, issues);
            check_zero_volume(*vol, mesh_volume, name, plate_id, issues);
            check_non_manifold(*vol, name, plate_id, issues);
            check_degenerate_faces(*vol, name, plate_id, issues);
            check_self_intersect(*vol, name, plate_id, issues);
            check_multi_component(*vol, name, plate_id, issues);
            check_inverted_normals(mesh_volume, name, plate_id, issues);
        }
    }

    return issues;
}
