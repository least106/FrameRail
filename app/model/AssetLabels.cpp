#include "AssetLabels.h"
#include <QDir>
#include <QStringList>
#include <algorithm>

namespace cut {
QHash<AssetId,AssetLabel> assetLabels(const std::vector<Asset>& assets)
{
    struct Path { const Asset* asset;QString normalized,name;QStringList parents; };
    QHash<QString,std::vector<Path>> groups;
    for(const auto& asset:assets){
        const auto path=QDir::cleanPath(QString(asset.path).replace('\\','/'));
        auto parts=path.split('/',Qt::SkipEmptyParts);const auto name=parts.isEmpty()?path:parts.takeLast();
        // Keep the UNC server/share together as the root label.
        if(path.startsWith("//")&&parts.size()>=2){const auto root="//"+parts[0]+"/"+parts[1];parts.removeFirst();parts[0]=root;}
        groups[name.toCaseFolded()].push_back({&asset,path.toCaseFolded(),name,parts});
    }
    QHash<AssetId,AssetLabel> result;
    for(const auto& group:groups){
        QHash<AssetId,QString> fullLabels;
        for(const auto& path:group){
            const auto id=path.asset->id.toString(QUuid::Id128);int idLength=8;
            while(idLength<32&&std::any_of(group.begin(),group.end(),[&](const auto& other){return other.asset->id!=path.asset->id&&other.asset->id.toString(QUuid::Id128).left(idLength)==id.left(idLength);}))idLength+=4;
            AssetLabel label{path.name,{},id.left(idLength)};
            if(group.size()>1){
                int count=1;
                auto suffix=[&](const Path& p,int n){return p.parents.mid(std::max(0,int(p.parents.size())-n)).join('/');};
                while(count<path.parents.size()&&std::any_of(group.begin(),group.end(),[&](const auto& other){return other.normalized!=path.normalized&&suffix(path,count).compare(suffix(other,count),Qt::CaseInsensitive)==0;}))++count;
                const auto full=suffix(path,count);fullLabels[path.asset->id]=full;
                label.context=count>2?path.parents[path.parents.size()-count]+"/…/"+path.parents.back():full;
                const auto duplicates=std::count_if(group.begin(),group.end(),[&](const auto& other){return other.normalized==path.normalized;});
                if(duplicates>1)label.context+=(label.context.isEmpty()?QString():" · ")+QString("同一路径 · %1").arg(label.instance);
            }
            result[path.asset->id]=label;
        }
        // Abbreviating a middle component must never erase the only difference.
        for(const auto& path:group)for(const auto& other:group){
            if(path.normalized!=other.normalized&&result[path.asset->id].context.compare(result[other.asset->id].context,Qt::CaseInsensitive)==0){
                result[path.asset->id].context=fullLabels[path.asset->id];result[other.asset->id].context=fullLabels[other.asset->id];
            }
        }
    }
    return result;
}
}
