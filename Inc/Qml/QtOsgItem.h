#ifndef QT_OSG_ITEM_H
#define QT_OSG_ITEM_H

#include <QQuickItem>
#include <QPointer>
#include <SceneCore_Global.h>
#include <SceneGraph/ISceneGraph.h>

class QtSceneGraph;

class SCENECORESHARED_EXPORT QtOsgItem : public QQuickItem
{
    Q_OBJECT
    Q_PROPERTY(ItemType type MEMBER m_emType WRITE setType)
    Q_PROPERTY(int frameRate MEMBER m_nFrameRate WRITE setFrameRate)

public:
    enum ItemType
    {
        Item_2DMAP,
        Item_3DMAP,
        Item_User
    };
    Q_ENUM(ItemType)

    explicit QtOsgItem(QQuickItem* parent = nullptr);
    ~QtOsgItem() override;

    void setType(ItemType type);
    void setFrameRate(int nFrameRate);
    ISceneGraph* sceneGraph() const { return m_pSceneGraph; }

protected:
    void geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry) override;
    void itemChange(ItemChange change, const ItemChangeData& value) override;

private:
    void EnsureScene();
    void SyncWindow();

    ItemType m_emType{Item_3DMAP};
    int m_nFrameRate{60};
    ISceneGraph* m_pSceneGraph{};
};

#endif
