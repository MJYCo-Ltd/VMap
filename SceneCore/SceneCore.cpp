#include "SceneCore.h"
#include "SceneGraphManager.h"
#include <vsgXchange/all.h>

#include <QCoreApplication>
#include <QThread>
#include <QString>
#include <QStringConverter>
#include <vulkan/vulkan.h>
#include <cstring>
#include <string>
#include <utility>

#ifdef Q_OS_WIN
static const char s_cSeparator('\\');
#else
static const char s_cSeparator('/');
#endif

static CSceneCore* s_gMapCore = nullptr;
static bool s_gBChecked = false;
static std::string s_strPath("./");
static std::string s_strData("./Data/");

CSceneCore::CSceneCore():
    m_pSceneGraphManger(new CSceneGraphManager)
{
    // Register VSG exchange types before scene workers can access the shared ObjectFactory.
    vsgXchange::init();
}

CSceneCore::~CSceneCore()
{
    delete m_pSceneGraphManger;
}

ISceneGraphManager* CSceneCore::GetSceneGraphManager()
{
    return m_pSceneGraphManger;
}

ISceneCore* GetSceneCore()
{
    if(!s_gBChecked)
    {
        return nullptr;
    }
    if(s_gMapCore == nullptr)
    {
        s_gMapCore = new CSceneCore;
    }
    return s_gMapCore;
}

CSceneCore* ExistingSceneCore()
{
    return s_gMapCore;
}

void CloseSceneCore()
{
    QCoreApplication* application = QCoreApplication::instance();
    if(application && QThread::currentThread() != application->thread())
    {
        QMetaObject::invokeMethod(application, []() { CloseSceneCore(); }, Qt::QueuedConnection);
        return;
    }
    delete std::exchange(s_gMapCore, nullptr);
}

bool CheckPC(char* argv[])
{
    if(!s_gBChecked)
    {
        if(argv == nullptr || argv[0] == nullptr)
        {
            return false;
        }
        const char* pStr = strrchr(argv[0], s_cSeparator);
        if(pStr == nullptr)
        {
            s_strPath = "./";
        }
        else
        {
            s_strPath = std::string(argv[0], pStr - argv[0] + 1);
        }
        s_strData = s_strPath + "Data" + s_cSeparator;

        VkApplicationInfo appInfo{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        appInfo.pApplicationName = "VMap";
        appInfo.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo createInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        createInfo.pApplicationInfo = &appInfo;
        VkInstance instance = VK_NULL_HANDLE;
        if(vkCreateInstance(&createInfo, nullptr, &instance) != VK_SUCCESS)
        {
            return false;
        }
        uint32_t count = 0;
        vkEnumeratePhysicalDevices(instance, &count, nullptr);
        vkDestroyInstance(instance, nullptr);
        s_gBChecked = count > 0;
    }
    return s_gBChecked;
}

std::string Convert2Utf8(const std::string& sPath)
{
    return QString::fromLocal8Bit(sPath.c_str()).toUtf8().toStdString();
}

std::string Convert2Local(const std::string& sPath)
{
    return QString::fromUtf8(sPath.c_str()).toLocal8Bit().toStdString();
}

const std::string& GetExePath()
{
    return s_strPath;
}

const std::string& GetDataPath()
{
    return s_strData;
}
