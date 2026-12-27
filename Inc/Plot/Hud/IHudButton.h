#ifndef INTERFACE_HUD_BUTTON_HEARDER_H
#define INTERFACE_HUD_BUTTON_HEARDER_H

#include <string>
#include <Hud/IHudNode.h>

class IHudButtonObserver
{
public:
    virtual ~IHudButtonObserver(){}
    virtual void ButtonOnClick(const class IHudButton*)=0;
};

/**
 * @brief 视口的屏显类
 */
class IHudButton:public IHudNode
{
    friend class CHudNodeBase;
public:
    CONSTRUCTOR(IHudButton,IHudNode)

    /**
     * @brief 设置显示内容
     * @attention utf-8编码方式
     */
    void SetText(const std::string& sText){std::lock_guard<std::mutex> lock(m_propertyMutex);JUDGE_EQUAL_CALL_FUNCTION(sText,m_sText,TextChanged)}
    std::string Text()const{std::lock_guard<std::mutex> lock(m_propertyMutex);return(m_sText);}

    /**
     * @brief 设置字体
     */
    void SetFont(const std::string& sFont){std::lock_guard<std::mutex> lock(m_propertyMutex);JUDGE_EQUAL_CALL_FUNCTION(sFont,m_sFont,FontChanged)}
    std::string Font()const{std::lock_guard<std::mutex> lock(m_propertyMutex);return(m_sFont);}

    /**
     * @brief 设置字体填充颜色
     */
    void SetColor(const SceneColor& rColor){std::lock_guard<std::mutex> lock(m_propertyMutex);JUDGE_EQUAL_CALL_FUNCTION(rColor,m_stColor,ColorChanged)}
    SceneColor Color()const{std::lock_guard<std::mutex> lock(m_propertyMutex);return(m_stColor);}

    /**
     * @brief 设置字体边框颜色
     */
    void SetOutColor(const SceneColor& rColor){std::lock_guard<std::mutex> lock(m_propertyMutex);JUDGE_EQUAL_CALL_FUNCTION(rColor,m_stOutLineColor,OutColorChanged)}
    SceneColor OutLineColor()const{std::lock_guard<std::mutex> lock(m_propertyMutex);return(m_stOutLineColor);}

    /**
     * @brief 设置字体大小
     */
    void SetFontSize(int nFontSize){std::lock_guard<std::mutex> lock(m_propertyMutex);JUDGE_EQUAL_CALL_FUNCTION(nFontSize,m_nFontSize,FontSizeChanged)}
    int  FontSize() const{std::lock_guard<std::mutex> lock(m_propertyMutex);return(m_nFontSize);}
    /**
     * @brief 订阅或取消观察者
     */
    virtual bool SubObserver(IHudButtonObserver* pObserver)=0;
    virtual bool UnSubObserver(IHudButtonObserver* pObserver)=0;
protected:
    virtual ~IHudButton(){}

    virtual void FontSizeChanged()=0;
    virtual void TextChanged()=0;
    virtual void FontChanged()=0;
    virtual void ColorChanged()=0;
    virtual void OutColorChanged()=0;

protected:
    int         m_nFontSize{30};
    std::string m_sText;
    std::string m_sFont;
    SceneColor  m_stColor;
    SceneColor  m_stOutLineColor;
};

#endif// INTERFACE_HUD_BUTTON_HEARDER_H
