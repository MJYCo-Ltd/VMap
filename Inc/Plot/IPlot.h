#ifndef INTERFACE_PLOT_HEADER_H
#define INTERFACE_PLOT_HEADER_H

#include <string>
#include <SceneGraph/ISceneGroup.h>

enum SCENE_GROUP_TYPE
{
    ATTITUDE_GROUP, /// 调整位置、姿态
    FLASH_GROUP,    /// 闪烁
    LOD_GROUP,      /// 分级显示
    SCALE_GROUP,    /// 自动缩放
    SCREEN_GROUP,   /// 将节点显示在屏幕上
    CAMERA_GROUP,   /// 防止裁剪的节点
    VISUAL_GROUP,   /// 视域分析
    STANDARD_GROUP  /// 只是一个容器
};

/**
 * @brief 标绘管理类
 */
class IPlot
{
    friend class ISceneGraph;
public:

    CONSTRUCTOR(IPlot,m_pSceneGraph)

    /**
     * @brief 注册标绘类型
     */
    virtual void RegisterPlotType()=0;

    /**
     * @brief 根据不同的类型创建组节点
     * @return
     */
    virtual ISceneGroup* CreateSceneGroup(SCENE_GROUP_TYPE)=0;

    /**
     * @brief 根据类型创建节点
     * @return
     */
    virtual ISceneNode* CreateSceneNode(const std::string&)=0;

    /**
     * @brief 根据路径加载模型
     * @param1 相对路径或者绝对路径
     * @param2 bRef 是否是相对路径
     * @attention 相对路径对应的是exe所在目录中的Data目录
     * @return
     */
    virtual ISceneNode* LoadSceneNode(const std::string&,bool bRef=true)=0;

    /**
     * @brief 根据模型ID获取模型
     * @return
     */
    virtual ISceneNode* FindNodeByID(unsigned int unPickID)=0;

    /**
     * @brief 回收不再被场景、图层、HUD、跟踪或保留节点引用的工厂节点。
     * 工厂返回的是借用指针；未挂接的节点也会失效，不得在清理后继续使用。
     * 已开始的渲染帧结束后才实际析构；本接口不等待渲染回调退出。
     * 调用方需串行组织业务引用修改和清理，不得与其他业务线程并发使用借用节点。
     */
    virtual void FreeNoUseSceneNode()=0;
protected:
    virtual ~IPlot(){}
protected:
    ISceneGraph* m_pSceneGraph{};
};

#endif//INTERFACE_PLOT_HEADER_H
