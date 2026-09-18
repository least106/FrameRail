#pragma once
#include "model/Project.h"
#include <algorithm>
#include <set>

namespace cut {
struct RangePiece {
    Range span;
    int row = 0;
    bool operator==(const RangePiece&) const = default;
};
struct RangeLayout {
    std::vector<std::vector<RangePiece>> lines;
    int depth = 0;
};
// Each interval keeps one row from start to end. Disjoint intervals reuse rows.
inline RangeLayout layoutRanges(const std::vector<Range>& spans) {
    std::vector<size_t> order;for(size_t i=0;i<spans.size();++i)if(spans[i].valid())order.push_back(i);
    std::stable_sort(order.begin(),order.end(),[&](size_t a,size_t b){return spans[a].start<spans[b].start;});
    RangeLayout result;result.lines.resize(spans.size());
    std::set<std::pair<int,int>> occupied;std::set<int> freeRows;
    for(auto i:order){
        while(!occupied.empty()&&occupied.begin()->first<=spans[i].start.value){freeRows.insert(occupied.begin()->second);occupied.erase(occupied.begin());}
        const int row=freeRows.empty()?result.depth++:*freeRows.begin();freeRows.erase(row);
        result.lines[i].push_back({spans[i],row});occupied.insert({spans[i].end.value,row});
    }
    return result;
}
}
