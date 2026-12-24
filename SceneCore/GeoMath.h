#ifndef VMAP_GEOMATH_H
#define VMAP_GEOMATH_H

#include <vsg/maths/mat4.h>
#include <vsg/maths/vec3.h>
#include <optional>

namespace GeoMath
{
double SemiMajorAxis();
double SemiMinorAxis();

vsg::dvec3 GeodeticToEcef(double lonDeg, double latDeg, double height);
void EcefToGeodetic(const vsg::dvec3& ecef, double& lonDeg, double& latDeg, double& height);
std::optional<vsg::dvec3> IntersectEllipsoid(const vsg::dvec3& origin, const vsg::dvec3& direction);
vsg::dmat4 LocalToWorldMatrix(double lonDeg, double latDeg, const vsg::dvec3& origin);
}

#endif
