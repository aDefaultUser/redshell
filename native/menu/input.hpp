#pragma once

#include "logic/navigation.hpp"

#include <algorithm>
#include <charconv>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace native::menu {
inline unsigned number(std::string_view s) {
    unsigned n{};
    auto r = std::from_chars(s.data(), s.data() + s.size(), n);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size())
        throw std::invalid_argument("Invalid display number " + std::string(s));
    return n;
}

using port::license::Input;
using Key = bool Input::*;
inline Key control(std::string_view name) {
    if (name=="A" || name=="2" || name=="confirm") return &Input::confirm;
    if (name=="B" || name=="1" || name=="back") return &Input::back;
    if (name=="plus" || name=="start") return &Input::plus;
    if (name=="L" || name=="costumePrev") return &Input::costumePrev;
    if (name=="R" || name=="costumeNext") return &Input::costumeNext;
    if (name=="brake" || name=="reverse") return &Input::brake;
    if (name=="drift" || name=="hop") return &Input::drift;
    if (name=="left") return &Input::left;
    if (name=="right") return &Input::right;
    if (name=="up") return &Input::up;
    if (name=="down") return &Input::down;
    if (name=="trickup") return &Input::trickUp;
    if (name=="trickdown") return &Input::trickDown;
    if (name=="trickleft") return &Input::trickLeft;
    if (name=="trickright") return &Input::trickRight;
    throw std::invalid_argument("Unknown menu control " + std::string(name));
}

class Script {
    struct Press { unsigned first, last; Key key; };
    std::vector<Press> presses;
public:
    void confirm(unsigned tick) {
        if(tick) presses.push_back({tick,tick,&Input::confirm});
    }
    void add(std::string_view value) {
        const auto colon=value.find(':');
        if(colon==value.npos) throw std::invalid_argument("Expected FIRST[-LAST]:CONTROL");
        const auto range=value.substr(0,colon);
        const auto dash=range.find('-');
        const auto first=number(range.substr(0,dash));
        const auto last=dash==range.npos ? first : number(range.substr(dash+1));
        if(!first || first>last) throw std::invalid_argument("Invalid button interval");
        value.remove_prefix(colon+1);
        for(;;) {
            const auto plus=value.find('+');
            presses.push_back({first,last,control(value.substr(0,plus))});
            if(plus==value.npos)break;
            value.remove_prefix(plus+1);
        }
    }
    Input apply(unsigned tick, Input state={}) const {
        for(const auto& p:presses) if(tick>=p.first && tick<=p.last) state.*p.key=true;
        return state;
    }
};
}  // namespace native::menu
