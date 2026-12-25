#ifndef VMAP_STARCATALOG_H
#define VMAP_STARCATALOG_H

#include <vsg/maths/vec3.h>
#include <vsg/maths/vec4.h>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

struct StarSample
{
    vsg::dvec3 j2000;
    float mag{6.0f};
    vsg::vec4 color{1.0f, 1.0f, 1.0f, 1.0f};
    int hip{-1};
};

struct ConstellationSegment
{
    int hip0{-1};
    int hip1{-1};
};

struct StarName
{
    int hip{-1};
    std::string name;
};

struct BoundaryStrip
{
    std::vector<vsg::dvec3> j2000;
};

class StarCatalog
{
public:
    bool Load(const std::string& starsDir);
    const std::vector<StarSample>& Stars() const { return m_stars; }
    const std::vector<ConstellationSegment>& Constellations() const { return m_constellations; }
    const std::vector<StarName>& Names() const { return m_names; }
    const std::vector<BoundaryStrip>& Boundaries() const { return m_boundaries; }
    const std::unordered_map<int, vsg::dvec3>& HipPositions() const { return m_hipPos; }
    bool Loaded() const { return m_loaded; }

private:
    bool LoadCat(const std::string& path);
    bool LoadConstellations(const std::string& path);
    bool LoadNames(const std::string& path);
    bool LoadBoundaries(const std::string& path);

    bool m_loaded{false};
    std::vector<StarSample> m_stars;
    std::vector<ConstellationSegment> m_constellations;
    std::vector<StarName> m_names;
    std::vector<BoundaryStrip> m_boundaries;
    std::unordered_map<int, vsg::dvec3> m_hipPos;
};

#endif
