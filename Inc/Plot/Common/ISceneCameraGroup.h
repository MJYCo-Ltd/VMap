#ifndef INTERFACE_SCENE_CAMERA_GROUP_HEARDER_H
#define INTERFACE_SCENE_CAMERA_GROUP_HEARDER_H

#include <SceneGraph/ISceneGroup.h>
/**
 * @brief 自动计算远近裁剪面的节点
 */
class ISceneCameraGroup:public ISceneGroup
{
public:
    CONSTRUCTOR(ISceneCameraGroup,ISceneGroup)

    /**
     * @brief 转换成相机组
     * @return
     */
    ISceneCameraGroup* AsSceneCameraGroup(){return(this);}

protected:
    virtual ~ISceneCameraGroup(){}

};

#endif//INTERFACE_SCENE_CAMERA_GROUP_HEARDER_H
