#ifndef APPGLOBAL_H
#define APPGLOBAL_H

#include <QObject>
#include <QPointer>

class QQuickItem;
class CPlotMap;

class QAppGlobal : public QObject
{
    Q_OBJECT
public:
    explicit QAppGlobal(QObject* parent = nullptr);
    ~QAppGlobal() override;
    Q_INVOKABLE void setOsgItem(QQuickItem* item);
    Q_INVOKABLE void plotALine();
    Q_INVOKABLE void clearPlot();

private:
    CPlotMap* m_pPlotMap{};
    QPointer<QQuickItem> m_pOsgItem;
};

#endif
