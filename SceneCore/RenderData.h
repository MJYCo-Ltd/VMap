#ifndef VMAP_RENDERDATA_H
#define VMAP_RENDERDATA_H
#include <QImage>
#include <Math/VecMat.h>
#include <Satellite/CoorSys.h>
#include <vsg/all.h>
namespace MapRendererDetail
{
inline Math::CMatrix SkyRotationMatrix(double mjd, const Math::CMatrix& custom)
{
    if(custom.Row() >= 3 && custom.Col() >= 3 && !custom.IsId()) return custom;
    return Aerospace::CCoorSys::J20002ECF(mjd);
}
// VersionMath uses matrix times column vector. Preserve position magnitude.
inline vsg::dvec3 TransformJ2000(const vsg::dvec3& position, const Math::CMatrix& matrix)
{
    if(matrix.Row() < 3 || matrix.Col() < 3) return position;
    const auto out = matrix * Math::CVector(position.x, position.y, position.z);
    if(out.Size() < 3) return position;
    return vsg::dvec3(out.GetX(), out.GetY(), out.GetZ());
}
inline vsg::ref_ptr<vsg::ubvec4Array2D> ConvertRgbaImage(
    const QImage& source, VkFormat format = VK_FORMAT_R8G8B8A8_UNORM,
    bool flipY = false, bool opaque = false)
{
    if(source.isNull()) return {};
    const QImage image = source.convertToFormat(QImage::Format_RGBA8888);
    if(image.isNull()) return {};
    auto data = vsg::ubvec4Array2D::create(static_cast<uint32_t>(image.width()),
                                         static_cast<uint32_t>(image.height()));
    data->properties.format = format;
    data->properties.dataVariance = vsg::STATIC_DATA;
    for(int y = 0; y < image.height(); ++y)
    {
        const auto* line = image.constScanLine(flipY ? image.height() - 1 - y : y);
        for(int x = 0; x < image.width(); ++x)
        {
            (*data)(x, y) = vsg::ubvec4(line[x * 4], line[x * 4 + 1],
                                       line[x * 4 + 2], opaque ? 255 : line[x * 4 + 3]);
        }
    }
    return data;
}
}
#endif
