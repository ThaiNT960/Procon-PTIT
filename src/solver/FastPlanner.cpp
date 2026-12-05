#include "solver/FastPlanner.hpp"
#include "solver/Validator.hpp"
#include <algorithm>
#include <limits>
#include <queue>
#include <tuple>

using namespace std;
namespace { constexpr int unreachable = numeric_limits<int>::max()/4; }

const FastPlanner::Cached* FastPlanner::trees(int source, int kind, const Deadline& deadline) {
    for (const auto& cached : cache_)
        if (cached.source==source && cached.kind==kind) return &cached;
    Cached entry; entry.source=source; entry.kind=kind;
    const int cells=map_.getWidth()*map_.getHeight();
    for (int mode=0; mode<(kind==1 ? 1 : 2); ++mode) {
        auto& tree=entry.trees[mode];
        tree.steps.assign(cells,unreachable); tree.fuel.assign(cells,unreachable);
        tree.parent.assign(cells,-1); tree.direction.assign(cells,-1);
        tree.steps[source]=tree.fuel[source]=0;
        using Item=tuple<int,int,int>;
        priority_queue<Item,vector<Item>,greater<Item>> queue;
        queue.emplace(0,0,source);
        while (!queue.empty()) {
            if (deadline.searchExpired()) return nullptr; // Tuyệt đối không cache cây tìm kiếm chưa hoàn thành.
            auto [first,second,cell]=queue.top(); queue.pop();
            if (first!=(mode ? tree.fuel[cell] : tree.steps[cell]) ||
                second!=(mode ? tree.steps[cell] : tree.fuel[cell])) continue;
            const auto cost=map_.movementCost(cell,kind,traffic_);
            const int steps=tree.steps[cell]+cost.steps, fuel=tree.fuel[cell]+cost.fuel;
            for (int direction=0; direction<6; ++direction) {
                const int next=map_.neighbor(cell,direction);
                if (next<0) continue;
                const auto candidate=mode ? make_pair(fuel,steps) : make_pair(steps,fuel);
                const auto previous=mode ? make_pair(tree.fuel[next],tree.steps[next])
                                         : make_pair(tree.steps[next],tree.fuel[next]);
                if (candidate>=previous) continue;
                tree.steps[next]=steps; tree.fuel[next]=fuel;
                tree.parent[next]=cell; tree.direction[next]=direction;
                queue.emplace(candidate.first,candidate.second,next);
            }
        }
    }
    if (cache_.size()>=32) cache_.pop_front();
    cache_.push_back(move(entry));
    return &cache_.back();
}

Route FastPlanner::route(const Cached& cached, int target, int mode) const {
    const auto& tree=cached.trees[mode];
    Route result{cached.source,target,tree.steps[target],tree.fuel[target],{}, {}};
    if (result.steps>=unreachable) return result;
    for (int cell=target; cell>=0; cell=tree.parent[cell]) {
        result.cells.push_back(cell);
        if (tree.parent[cell]>=0) result.directions.push_back(tree.direction[cell]);
    }
    reverse(result.cells.begin(),result.cells.end());
    reverse(result.directions.begin(),result.directions.end());
    return result;
}

FastPlanResult FastPlanner::prepare(const GameConfig& config, const GameState& state,
    const set<int>& history, const Deadline& deadline, bool rescue) {
    FastPlanResult result;
    auto& plan=result.plan;
    plan.day=state.day;
    plan.source="fast-stock-seed";
    if (state.day<0 || state.day>=static_cast<int>(config.daySteps.size())) {
        result.complete=false;
        plan.source="wait-all";
        plan.simulation=Validator::validate(config,state,plan.actions,history);
        return result;
    }
    const int steps=config.daySteps.at(state.day);
    plan.actions.resize(state.agents.size());
    if (steps>0) for (auto& actions : plan.actions) actions.push_back(-steps);
    plan.simulation=Validator::validate(config,state,plan.actions,history);
    if (!plan.simulation.valid) { result.complete=false; return result; }
    const auto traffic=map_.trafficStatuses(state.traffics);
    if (traffic!=traffic_) {traffic_=traffic;cache_.clear();}
    vector<int> stock,spotAt(map_.getWidth()*map_.getHeight(),-1);
    for (size_t i=0;i<config.spots.size();++i) {
        stock.push_back(config.spots[i].stocks);
        spotAt[config.spots[i].pos]=static_cast<int>(i);
    }
    set<int> dailyBrands;
    for (size_t index=0;index<state.agents.size();++index) {
        const size_t agent=(index+static_cast<size_t>(state.day))%state.agents.size();
        if (state.agents[agent].kind!=0) continue;
        if (deadline.searchExpired()) {result.complete=false;break;}
        int pos=state.agents[agent].pos, fuel=state.agents[agent].fuel, used=0;
        vector<bool> visited(config.spots.size(),false);
        auto collect=[&](int cell) {
            const int spot=spotAt[cell];
            if (spot<0 || visited[spot]) return;
            visited[spot]=true;
            if (stock[spot]>0) {--stock[spot];dailyBrands.insert(config.spots[spot].brand);}
        };
        vector<int> actions;
        if (steps>0 && spotAt[pos]>=0 && stock[spotAt[pos]]>0) {
            actions.push_back(-1); ++used; collect(pos);
        }
        while (used<steps && fuel>0) {
            if (deadline.searchExpired()) {result.complete=false;break;}
            ++result.routeQueries;
            const auto* paths=trees(pos,0,deadline);
            if (!paths) {result.complete=false;break;}
            int bestSpot=-1,bestMode=-1;
            tuple<int,int,int,int,int> bestKey;
            for (size_t j=0;j<config.spots.size();++j) {
                if (visited[j] || stock[j]<=0) continue;
                for (int mode=0;mode<2;++mode) {
                    const auto& tree=paths->trees[mode];
                    const int target=config.spots[j].pos;
                    const int distance=tree.steps[target], cost=tree.fuel[target];
                    if (distance<=0 || distance>steps-used || cost>fuel) continue;
                    const bool newDaily=!dailyBrands.count(config.spots[j].brand);
                    const auto key=make_tuple(newDaily && !history.count(config.spots[j].brand),
                                              newDaily,-distance,-cost,-static_cast<int>(j));
                    if (bestSpot<0 || bestKey<key) {bestKey=key;bestSpot=static_cast<int>(j);bestMode=mode;}
                }
            }
            if (bestSpot<0) break;
            const auto leg=route(*paths,config.spots[bestSpot].pos,bestMode);
            actions.insert(actions.end(),leg.directions.begin(),leg.directions.end());
            for (size_t j=1;j<leg.cells.size();++j) collect(leg.cells[j]);
            used+=leg.steps; fuel-=leg.fuelUsed; pos=leg.end;
        }
        if (used<steps) actions.push_back(-(steps-used));
        plan.actions[agent]=move(actions);
    }
    plan.simulation=Validator::validate(config,state,plan.actions,history);
    if (!plan.simulation.valid) {result.complete=false;return result;}
    if (rescue) plan=improveTankers(config,state,history,deadline,move(plan));
    // Chất lượng được đánh giá theo nguồn gốc chứ không chỉ điểm số: ngay cả WAIT khẩn cấp cũng có thể ăn udon
    // ở ô xuất phát. Tuyệt đối không đánh dấu một seed chưa hoàn thiện là đã đo lường hoàn chỉnh.
    if (!result.complete) plan.source="wait-all";
    return result;
}

PreparedPlan FastPlanner::improveTankers(const GameConfig& config, const GameState& state,
    const set<int>& history, const Deadline& deadline, PreparedPlan plan) {
    if (!plan.simulation.valid) return plan;
    if (state.day<0 || state.day>=static_cast<int>(config.daySteps.size())) return plan;
    const auto traffic=map_.trafficStatuses(state.traffics);
    if (traffic!=traffic_) {traffic_=traffic;cache_.clear();}
    const int steps=config.daySteps.at(state.day);
    // Giữ nguyên toàn bộ hành động của xe tuần tra. Nếu nó phụ thuộc vào tuyến tiếp tế của tanker,
    // bước kiểm chứng toàn diện sẽ từ chối việc đè tuyến làm mất lượng nhiên liệu cần thiết.
    if (state.day+1<static_cast<int>(config.daySteps.size())) {
        for (size_t tanker=0;tanker<state.agents.size() && !deadline.searchExpired();++tanker) {
            if (state.agents[tanker].kind!=1) continue;
            const auto* paths=trees(state.agents[tanker].pos,1,deadline);
            if (!paths) break;
            PreparedPlan best=plan;
            for (size_t patrol=0;patrol<state.agents.size() && !deadline.searchExpired();++patrol) {
                const auto& terminal=plan.simulation.finalAgents[patrol];
                if (terminal.kind!=0 || terminal.fuel>=config.fuelLimit) continue;
                const auto leg=route(*paths,terminal.pos,0);
                if (leg.steps>steps) continue;
                PreparedPlan candidate=plan;
                candidate.actions[tanker]=leg.directions;
                if (leg.steps<steps) candidate.actions[tanker].push_back(-(steps-leg.steps));
                candidate.simulation=Validator::validate(config,state,candidate.actions,history);
                if (candidate.simulation.valid && best.simulation.score<candidate.simulation.score) {
                    candidate.source="tanker-rescue";
                    best=move(candidate);
                }
            }
            plan=move(best);
        }
    }
    return plan;
}
