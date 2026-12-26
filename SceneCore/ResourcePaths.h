#pragma once

#include <ISceneCore.h>
#include <QFileInfo>
#include <QString>

namespace ResourcePaths
{
enum class Search { Direct, Data };

// Relative lookup policy is explicit; absolute names always retain their identity.
inline QString Resolve(const std::string& path, Search search)
{
    const QString requested = QString::fromStdString(path);
    if(requested.isEmpty() || QFileInfo(requested).isAbsolute() || search == Search::Direct)
        return requested;
    return QString::fromStdString(GetDataPath()) + requested;
}

inline std::string ImageryTemplate()
{
    const std::string candidates[] = {
        GetDataPath() + "Earth\\earth-image",
        GetDataPath() + "Earth/earth-image"
    };
    for(const auto& path : candidates)
    {
        if(QFileInfo::exists(QString::fromStdString(path + "/tms.xml")) ||
           QFileInfo::exists(QString::fromStdString(path + "\\tms.xml")))
            return path;
    }
    return candidates[0];
}
}
