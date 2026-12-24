#include "ResourceLod.h"
#include <QFileInfo>
#include <QImage>
#include <vsg/all.h>
#include <vsgXchange/all.h>

namespace
{
std::string ResolvePath(const std::string& root, const std::string& path, bool relative)
{
    if(!relative || QFileInfo(QString::fromStdString(path)).isAbsolute())
    {
        return path;
    }
    return root + path;
}

vsg::ref_ptr<vsg::Options> LoadOptions()
{
    auto options = vsg::Options::create();
    options->add(vsgXchange::all::create());
    return options;
}
}

void CResourceLod::InitPath(const std::string& path)
{
    m_path = path;
}

vsg::ref_ptr<vsg::Node> CResourceLod::LoadNode(const std::string& path, bool relative, bool)
{
    return vsg::read_cast<vsg::Node>(ResolvePath(m_path, path, relative), LoadOptions());
}

vsg::ref_ptr<vsg::Data> CResourceLod::LoadImage(const std::string& path, int, int, bool relative)
{
    return vsg::read_cast<vsg::Data>(ResolvePath(m_path, path, relative), LoadOptions());
}

vsg::ref_ptr<vsg::Data> CResourceLod::LoadImage(const QImage& image)
{
    if(image.isNull())
    {
        return {};
    }
    const QImage rgba = image.convertToFormat(QImage::Format_RGBA8888);
    auto data = vsg::ubvec4Array2D::create(static_cast<uint32_t>(rgba.width()), static_cast<uint32_t>(rgba.height()));
    for(int y = 0; y < rgba.height(); ++y)
    {
        for(int x = 0; x < rgba.width(); ++x)
        {
            const QRgb pixel = rgba.pixel(x, y);
            data->set(static_cast<uint32_t>(x), static_cast<uint32_t>(y),
                      vsg::ubvec4(static_cast<uint8_t>(qRed(pixel)),
                                  static_cast<uint8_t>(qGreen(pixel)),
                                  static_cast<uint8_t>(qBlue(pixel)),
                                  static_cast<uint8_t>(qAlpha(pixel))));
        }
    }
    return data;
}

vsg::ref_ptr<vsg::ImageInfo> CResourceLod::LoadTexture(const std::string& path, bool relative)
{
    if(auto data = LoadImage(path, 0, 0, relative))
    {
        return vsg::ImageInfo::create(vsg::Sampler::create(), data);
    }
    return {};
}

vsg::ref_ptr<vsg::Font> CResourceLod::LoadFont(const std::string& path, bool relative)
{
    return vsg::read_cast<vsg::Font>(ResolvePath(m_path, path, relative), LoadOptions());
}
