#ifndef INCLUDE_HEADER_LOADRESOURCE_H
#define INCLUDE_HEADER_LOADRESOURCE_H
#include <string>
#include <vsg/core/ref_ptr.h>
#include <vsg/nodes/Node.h>
#include <vsg/state/ImageInfo.h>
#include <vsg/text/Font.h>

class QImage;
struct RGBAData;

enum STATESET_TYPE
{
    BLEND_STATE=1,
    LINE_STATE=1<<1,
    FACE_STATE=1<<2,
    POLYGON_OFFSET_STATE=1<<3,
    GLOBAL_DRAW_STATE=1<<4,
    FLASH_DRAW_STATE=1<<5,
    ATMOSPHERE_DRAW_STATE=1<<6,
    POINT_DRAW_STATE=1<<7,
    LINE_DRAW_STATE=1<<8,
    PULSE_DRAW_STATE=1<<9,
    STAR_DRAW_STATE=1<<10,
    SPACEENV_STATE=1<<11,
    PHONGLIGHTING_STATE=1<<12,
    VISUAL_STATE=1<<13,
    FLAT_STATE=1<<14,
    LIGHTING_STATE=1<<15,
    CULL_BACK=1<<16,
    DEPTH_TEST_OFF=1<<17,
    DONT_WRIT_DEPTH=1<<18
};

class ILoadResouce
{
public:
	virtual ~ILoadResouce(){}
    virtual void InitPath(const std::string& csAppPath)=0;
    virtual const std::string& GetPath()=0;

    virtual vsg::ref_ptr<vsg::Node> LoadNode(const std::string& sModelPath,bool bIsRef=true,bool bRefresh=false)=0;
    virtual vsg::ref_ptr<vsg::ImageInfo> LoadTexture(const std::string& sTexturePath, bool bIsRef=true)=0;
    virtual vsg::ref_ptr<vsg::ImageInfo> LoadTexture(vsg::Data* image)=0;
    virtual vsg::ref_ptr<vsg::Font> LoadFont(const std::string& sFontPath,bool bIsRef=true)=0;
    virtual vsg::ref_ptr<vsg::Data> LoadImage(const std::string& sImagePath, int nWidth=0, int nHeight=0,bool bIsRef=true)=0;
    virtual vsg::ref_ptr<vsg::Data> LoadImage(const QImage& rQImage)=0;
    virtual vsg::ref_ptr<vsg::Data> LoadImage(const RGBAData*)=0;
    virtual vsg::ref_ptr<vsg::Node> CreateImageNode(const std::string& sImagePath, int nWidth=0 , int nHeight=0, bool bIsRef=true)=0;
    virtual vsg::ref_ptr<vsg::Node> CreateImageNode(const QImage& rQImage)=0;
    virtual vsg::ref_ptr<vsg::Node> CreateImageNode(const RGBAData*)=0;
    virtual std::string FindQImageKey(const QImage& rQImage)=0;
    virtual vsg::ref_ptr<vsg::Node> GetOrCreateStateSet(unsigned enType)=0;
    virtual void ClearNoUse()=0;
};

#endif
