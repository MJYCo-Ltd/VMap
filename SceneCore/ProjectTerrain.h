#ifndef VMAP_PROJECT_TERRAIN_H
#define VMAP_PROJECT_TERRAIN_H
#include <Plot/Map/ProjectTerrain.h>
#include <vsg/maths/vec3.h>
#include <memory>
#include <GisMath/TerrainGrid.h>
#include <Math/TriangleMesh.h>

class ProjectTerrain
{
public:
    ProjectTerrain(const ProjectTerrain&) = delete;
    ProjectTerrain& operator=(const ProjectTerrain&) = delete;
    ProjectTerrain(ProjectTerrain&&) = delete;
    ProjectTerrain& operator=(ProjectTerrain&&) = delete;
    static bool ValidateSampleLimits(const VMapTerrain::Grid&, std::string& error);
    static std::shared_ptr<const ProjectTerrain> Create(const VMapTerrain::Grid&, std::string& error);
    static bool ReadAscii(const std::string&, const VMapTerrain::Metadata&, VMapTerrain::Grid&, std::string&);
    const vsg::dvec3& Origin() const { return m_origin; }
    const std::vector<vsg::vec3>& Vertices() const { return m_vertices; }
    const std::vector<std::uint32_t>& Indices() const { return m_indices; }
    const VMapTerrain::Metadata& Metadata() const { return m_grid.metadata; }
    const VMapTerrain::Grid& Grid() const { return m_grid; }
    double Height(double lon, double lat) const;
    VMapTerrain::Sample Query(double lon, double lat) const;
    bool Intersect(const vsg::dvec3& origin, const vsg::dvec3& direction, vsg::dvec3& hit) const;
    bool Equals(const ProjectTerrain&) const;
    // Compatibility only: snap float inputs to a boundary within one float ULP.
    double LegacyHeight(float lon, float lat) const;
private:
    ProjectTerrain() = default;
    VMapTerrain::Grid m_grid;
    // This view references m_grid.elevations. Neither owner nor vector moves
    // after initialization; only shared_ptr<const ProjectTerrain> is published.
    GisMath::TerrainGrid m_sampler;
    vsg::dvec3 m_origin;
    std::vector<vsg::vec3> m_vertices;
    std::vector<std::uint32_t> m_indices;
    Math::TriangleMeshIndex m_meshIndex;
};
#endif
