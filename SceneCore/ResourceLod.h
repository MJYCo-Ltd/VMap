#ifndef VMAP_RESOURCELOD_H
#define VMAP_RESOURCELOD_H

#include <Inner/ILoadResource.h>

class CResourceLod : public ILoadResouce
{
public:
    void InitPath(const std::string& path) override;
    const std::string& GetPath() override { return m_path; }
    vsg::ref_ptr<vsg::Node> LoadNode(const std::string& path, bool relative, bool refresh) override;
    vsg::ref_ptr<vsg::ImageInfo> LoadTexture(const std::string& path, bool relative) override;
    vsg::ref_ptr<vsg::ImageInfo> LoadTexture(vsg::Data*) override { return {}; }
    vsg::ref_ptr<vsg::Font> LoadFont(const std::string& path, bool relative) override;
    vsg::ref_ptr<vsg::Data> LoadImage(const std::string& path, int width, int height, bool relative) override;
    vsg::ref_ptr<vsg::Data> LoadImage(const QImage& image) override;
    vsg::ref_ptr<vsg::Data> LoadImage(const RGBAData*) override { return {}; }
    vsg::ref_ptr<vsg::Node> CreateImageNode(const std::string&, int, int, bool) override { return {}; }
    vsg::ref_ptr<vsg::Node> CreateImageNode(const QImage&) override { return {}; }
    vsg::ref_ptr<vsg::Node> CreateImageNode(const RGBAData*) override { return {}; }
    std::string FindQImageKey(const QImage&) override { return {}; }
    vsg::ref_ptr<vsg::Node> GetOrCreateStateSet(unsigned) override { return {}; }
    void ClearNoUse() override {}

private:
    std::string m_path;
};

#endif
