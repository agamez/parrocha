#include "object.hpp"

#include <algorithm>

namespace parrocha {

Store::Store() {
    static const char *const fixed[] = {
#define PARROCHA_STR(n) #n,
        PARROCHA_NAMES(PARROCHA_STR)
#undef PARROCHA_STR
    };
    for (u32 i = 0; i < n_count_; i++) {
        std::string s = fixed[i];
        if (s == "N_") s = "N";
        names_.push_back(s);
        name_ids_.emplace(s, i);
    }
}

u32 Store::intern(std::string_view s) {
    auto it = name_ids_.find(s);
    if (it != name_ids_.end()) return it->second;
    u32 id = u32(names_.size());
    names_.emplace_back(s);
    name_ids_.emplace(std::string(s), id);
    return id;
}

Obj Store::add_string(std::string_view s) {
    Obj o;
    o.kind = Kind::String;
    o.u = bytes_.size();
    o.a = u32(s.size());
    bytes_.insert(bytes_.end(), s.begin(), s.end());
    return o;
}

Obj Store::add_array(std::span<const Obj> items) {
    Obj o;
    o.kind = Kind::Array;
    o.u = arrays_.size();
    o.a = u32(items.size());
    arrays_.insert(arrays_.end(), items.begin(), items.end());
    return o;
}

Obj Store::add_dict(std::vector<DictEntry> &e) { return add_dict(e.data(), e.size()); }

Obj Store::add_dict(DictEntry *e, size_t cnt) {
    // Stable sort (insertion sort: dicts are small), then keep the LAST duplicate.
    for (size_t i = 1; i < cnt; i++) {
        DictEntry x = e[i];
        size_t j = i;
        while (j > 0 && e[j - 1].key > x.key) { e[j] = e[j - 1]; j--; }
        e[j] = x;
    }
    Obj o;
    o.kind = Kind::Dict;
    o.u = dicts_.size();
    u32 n = 0;
    for (size_t i = 0; i < cnt; i++) {
        if (i + 1 < cnt && e[i + 1].key == e[i].key) continue;
        dicts_.push_back(e[i]);
        n++;
    }
    o.a = n;
    return o;
}

Obj Store::add_stream(const Obj &dict, u64 off, u64 len) {
    Obj o;
    o.kind = Kind::Stream;
    o.u = streams_.size();
    streams_.push_back({dict, off, len});
    return o;
}

Obj Store::get(const Obj &d, u32 key) const {
    Obj dict = d;
    if (d.kind == Kind::Stream) dict = streams_[d.u].dict;
    if (dict.kind != Kind::Dict) return Obj::null();
    auto es = this->dict(dict);
    size_t lo = 0, hi = es.size();
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (es[mid].key < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo < es.size() && es[lo].key == key) return es[lo].val;
    return Obj::null();
}

}  // namespace parrocha
