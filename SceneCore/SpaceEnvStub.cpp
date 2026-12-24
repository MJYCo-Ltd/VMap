#include "SpaceEnvStub.h"

CSpaceBackGroundStub::CSpaceBackGroundStub(ISceneGraph* scene):
    ISpaceBackGround(scene)
{
}

CSpaceEnvStub::CSpaceEnvStub(ISceneGraph* scene):
    ISpaceEnv(scene),
    m_background(scene),
    m_sun(1)
{
}

ISpaceBackGround* CSpaceEnvStub::GetSpaceBackGround()
{
    return &m_background;
}

const Math::CVector& CSpaceEnvStub::GetSunPos()
{
    return m_sun;
}

bool CSpaceEnvStub::AddSceneNode(ISceneNode*)
{
    return false;
}

bool CSpaceEnvStub::RemoveSceneNode(ISceneNode*)
{
    return false;
}
