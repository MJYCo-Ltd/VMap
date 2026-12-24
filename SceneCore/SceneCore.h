#ifndef VMAP_SCENECORE_H
#define VMAP_SCENECORE_H

#include <ISceneCore.h>

class CSceneGraphManager;

class CSceneCore : public ISceneCore
{
public:
    CSceneCore();
    ~CSceneCore() override;
    ISceneGraphManager* GetSceneGraphManager() override;

private:
    CSceneGraphManager* m_pSceneGraphManger{};
};

#endif
